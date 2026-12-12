/*
 * Horton Cam – videódekóder (FFmpeg, D3D11VA hardveres gyorsítással)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-decoder.h"

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <plugin-support.h>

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
	UNUSED_PARAMETER(ctx);
	for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
		if (*p == AV_PIX_FMT_D3D11)
			return *p;
	}
	/* Nincs D3D11 formátum: az első szoftveres formátum. */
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
		obs_log(LOG_ERROR, "Nincs %s dekóder az FFmpeg-ben", hevc ? "HEVC" : "H.264");
		return NULL;
	}

	hc_decoder *d = bzalloc(sizeof(*d));
	d->hevc = hevc;

	if (av_hwdevice_ctx_create(&d->hw_device, AV_HWDEVICE_TYPE_D3D11VA, NULL, NULL, 0) >= 0) {
		d->ctx = open_ctx(codec, d->hw_device);
		d->hw = d->ctx != NULL;
	}
	if (!d->ctx) {
		obs_log(LOG_WARNING, "Hardveres dekódolás nem elérhető, szoftveres dekódolás");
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
	obs_log(LOG_INFO, "Dekóder: %s, %s", hevc ? "H.265" : "H.264", d->hw ? "hardveres (D3D11VA)" : "szoftveres");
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
	bfree(d);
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

static void output_frame(AVFrame *f, obs_source_t *source)
{
	if (f->format != AV_PIX_FMT_NV12 && f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)
		return;

	struct obs_source_frame out = {0};
	out.width = (uint32_t)f->width;
	out.height = (uint32_t)f->height;
	out.timestamp = os_gettime_ns();
	for (int i = 0; i < 3 && f->data[i]; i++) {
		out.data[i] = f->data[i];
		out.linesize[i] = (uint32_t)f->linesize[i];
	}
	out.format = f->format == AV_PIX_FMT_NV12 ? VIDEO_FORMAT_NV12 : VIDEO_FORMAT_I420;

	bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
	enum video_colorspace cs = (f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M)
					   ? VIDEO_CS_601
					   : VIDEO_CS_709;
	enum video_range_type range = full ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
	video_format_get_parameters_for_format(cs, range, out.format, out.color_matrix, out.color_range_min,
					       out.color_range_max);
	out.full_range = full;
	obs_source_output_video(source, &out);
}

bool hc_decoder_decode(hc_decoder *d, const uint8_t *data, size_t size, int64_t pts_us, obs_source_t *source,
		       uint64_t *frames_out)
{
	if (!d || !data || size == 0 || size > INT32_MAX)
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
		if (d->frame->format == AV_PIX_FMT_D3D11) {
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
		output_frame(f, source);
		if (frames_out)
			(*frames_out)++;
		av_frame_unref(d->frame);
	}
	return true;
}
