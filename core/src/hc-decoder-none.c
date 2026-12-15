/*
 * Horton Cam mag – dekóder nélküli fordításhoz (tesztek, FFmpeg nélküli környezet)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-decoder.h"
#include "hc-platform.h"

hc_decoder *hc_decoder_create(bool hevc)
{
	(void)hevc;
	hc_log(HC_LOG_ERROR, "Ez a változat videódekóder nélkül készült");
	return NULL;
}

void hc_decoder_destroy(hc_decoder *d)
{
	(void)d;
}

bool hc_decoder_is_hevc(const hc_decoder *d)
{
	(void)d;
	return false;
}

bool hc_decoder_is_hw(const hc_decoder *d)
{
	(void)d;
	return false;
}

void hc_decoder_set_limit(hc_decoder *d, int width, int height)
{
	(void)d;
	(void)width;
	(void)height;
}

bool hc_decoder_decode(hc_decoder *d, const uint8_t *data, size_t size, int64_t pts_us, hc_frame_cb cb, void *cb_ctx,
		       uint64_t *frames_out)
{
	(void)d;
	(void)data;
	(void)size;
	(void)pts_us;
	(void)cb;
	(void)cb_ctx;
	(void)frames_out;
	return false;
}
