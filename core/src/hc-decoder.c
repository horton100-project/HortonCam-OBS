/*
 * Horton Cam mag – videódekóder (FFmpeg)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-decoder.h"
#include "hc-platform.h"

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <stdlib.h>

#if defined(_WIN32)
#define HC_HW_TYPE AV_HWDEVICE_TYPE_D3D11VA
#define HC_HW_FMT AV_PIX_FMT_D3D11
#define HC_HW_NAME "D3D11VA"
#elif defined(__APPLE__)
#define HC_HW_TYPE AV_HWDEVICE_TYPE_VIDEOTOOLBOX
#define HC_HW_FMT AV_PIX_FMT_VIDEOTOOLBOX
#define HC_HW_NAME "VideoToolbox"
#else
#define HC_HW_TYPE AV_HWDEVICE_TYPE_VAAPI
#define HC_HW_FMT AV_PIX_FMT_VAAPI
#define HC_HW_NAME "VAAPI"
#endif

struct hc_decoder {
	AVCodecContext *ctx;
	AVBufferRef *hw_device;
	AVPacket *pkt;
	AVFrame *frame;
	AVFrame *sw_frame;
	bool hevc;
	bool hw;
	int max_w;
	int max_h;
};

static enum AVPixelFormat get_hw_format(AVCodecContext *ctx, const enum AVPixelFormat *fmts)
{
	(void)ctx;
	for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
		if (*p == HC_HW_FMT)
			return *p;
	}
	/* Nincs hardveres formátum: az első szoftveres formátum. */
	for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
		const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(*p);
		if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL))
			return *p;
	}
	return AV_PIX_FMT_NONE;
}

static AVCodecContext *open_ctx(const AVCodec *codec, AVBufferRef *hw_device)
{
	AVCodecContext *ctx = avcodec_alloc_context3(codec);
	if (!ctx)
		return NULL;
	ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
	ctx->flags2 |= AV_CODEC_FLAG2_FAST;
	if (hw_device) {
		ctx->hw_device_ctx = av_buffer_ref(hw_device);
		ctx->get_format = get_hw_format;
		ctx->thread_count = 1;
	} else {
		ctx->thread_count = 0; /* automatikus, szoftveres dekódolásnál több szál */
	}
	if (avcodec_open2(ctx, codec, NULL) < 0) {
		avcodec_free_context(&ctx);
		return NULL;
	}
	return ctx;
}

hc_decoder *hc_decoder_create(bool hevc)
{
	const AVCodec *codec = avcodec_find_decoder(hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
	if (!codec) {
		hc_log(HC_LOG_ERROR, "Nincs %s dekóder az FFmpeg-ben", hevc ? "HEVC" : "H.264");
		return NULL;
	}

	hc_decoder *d = calloc(1, sizeof(*d));
	if (!d)
		return NULL;
	d->hevc = hevc;

	if (av_hwdevice_ctx_create(&d->hw_device, HC_HW_TYPE, NULL, NULL, 0) >= 0) {
		d->ctx = open_ctx(codec, d->hw_device);
		d->hw = d->ctx != NULL;
	}
	if (!d->ctx) {
		hc_log(HC_LOG_WARNING, "Hardveres dekódolás nem elérhető, szoftveres dekódolás");
		if (d->hw_device)
			av_buffer_unref(&d->hw_device);
		d->ctx = open_ctx(codec, NULL);
	}
	d->pkt = av_packet_alloc();
	d->frame = av_frame_alloc();
	d->sw_frame = av_frame_alloc();
	if (!d->ctx || !d->pkt || !d->frame || !d->sw_frame) {
		hc_decoder_destroy(d);
		return NULL;
	}
	hc_log(HC_LOG_INFO, "Dekóder: %s, %s", hevc ? "H.265" : "H.264",
	       d->hw ? "hardveres (" HC_HW_NAME ")" : "szoftveres");
	return d;
}

void hc_decoder_destroy(hc_decoder *d)
{
	if (!d)
		return;
	av_frame_free(&d->sw_frame);
	av_frame_free(&d->frame);
	av_packet_free(&d->pkt);
	avcodec_free_context(&d->ctx);
	if (d->hw_device)
		av_buffer_unref(&d->hw_device);
	free(d);
}

bool hc_decoder_is_hevc(const hc_decoder *d)
{
	return d && d->hevc;
}

bool hc_decoder_is_hw(const hc_decoder *d)
{
	return d && d->hw;
}

void hc_decoder_set_limit(hc_decoder *d, int width, int height)
{
	if (!d)
		return;
	d->max_w = width + 64; /* kódolói igazítás (pl. 2160 → 2176) */
	d->max_h = height + 64;
}

static void output_frame(AVFrame *f, int64_t pts_us, hc_frame_cb cb, void *cb_ctx)
{
	if (f->format != AV_PIX_FMT_NV12 && f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)
		return;
	if (f->width <= 0 || f->height <= 0)
		return;

	struct hc_frame out = {0};
	out.width = (uint32_t)f->width;
	out.height = (uint32_t)f->height;
	out.format = f->format == AV_PIX_FMT_NV12 ? HC_PIX_NV12 : HC_PIX_I420;
	for (int i = 0; i < 3 && f->data[i]; i++) {
		out.data[i] = f->data[i];
		out.linesize[i] = (uint32_t)f->linesize[i];
	}
	out.full_range = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
	out.bt601 = f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M;
	out.pts_us = pts_us;
	cb(cb_ctx, &out);
}

bool hc_decoder_decode(hc_decoder *d, const uint8_t *data, size_t size, int64_t pts_us, hc_frame_cb cb, void *cb_ctx,
		       uint64_t *frames_out)
{
	if (!d || !data || size == 0 || size > INT32_MAX || !cb)
		return false;

	d->pkt->data = (uint8_t *)data;
	d->pkt->size = (int)size;
	d->pkt->pts = pts_us;
	int r = avcodec_send_packet(d->ctx, d->pkt);
	d->pkt->data = NULL;
	d->pkt->size = 0;
	if (r < 0 && r != AVERROR(EAGAIN))
		return false;

	for (;;) {
		r = avcodec_receive_frame(d->ctx, d->frame);
		if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
			break;
		if (r < 0)
			return false;

		AVFrame *f = d->frame;
		if (d->frame->format == HC_HW_FMT) {
			av_frame_unref(d->sw_frame);
			if (av_hwframe_transfer_data(d->sw_frame, d->frame, 0) < 0) {
				av_frame_unref(d->frame);
				return false;
			}
			d->sw_frame->color_range = d->frame->color_range;
			d->sw_frame->colorspace = d->frame->colorspace;
			d->sw_frame->width = d->frame->width;
			d->sw_frame->height = d->frame->height;
			f = d->sw_frame;
		}
		if (d->max_w > 0 && (f->width > d->max_w || f->height > d->max_h)) {
			av_frame_unref(d->frame);
			return false; /* nem a bejelentett méret: eldobjuk, kulcskockát kérünk */
		}
		output_frame(f, d->frame->pts != AV_NOPTS_VALUE ? d->frame->pts : pts_us, cb, cb_ctx);
		if (frames_out)
			(*frames_out)++;
		av_frame_unref(d->frame);
	}
	return true;
}
