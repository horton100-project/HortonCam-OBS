/*
 * Horton Cam mag – videódekóder (FFmpeg, hardveres gyorsítással ahol elérhető)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum hc_pixfmt {
	HC_PIX_NV12,
	HC_PIX_I420,
};

/* Egy dekódolt képkocka; az adatok csak a visszahívás idejére érvényesek. */
struct hc_frame {
	uint32_t width;
	uint32_t height;
	enum hc_pixfmt format;
	const uint8_t *data[3];
	uint32_t linesize[3];
	bool full_range; /* különben „TV” (16–235) */
	bool bt601;      /* különben BT.709 */
	int64_t pts_us;
};

typedef void (*hc_frame_cb)(void *ctx, const struct hc_frame *f);

typedef struct hc_decoder hc_decoder;

/* hevc = true: H.265, különben H.264. Hardveres dekódolást próbál
 * (Windows: D3D11VA, Linux: VAAPI, macOS: VideoToolbox), szoftveresre visszalép. */
hc_decoder *hc_decoder_create(bool hevc);
void hc_decoder_destroy(hc_decoder *d);
bool hc_decoder_is_hevc(const hc_decoder *d);
bool hc_decoder_is_hw(const hc_decoder *d);
/* A bejelentett képméret: ennél nagyobb (igazítással együtt) képkockát eldob. */
void hc_decoder_set_limit(hc_decoder *d, int width, int height);

/* Egy Annex-B csomag dekódolása (a puffer végén 64 bájt nullás kitöltés kell);
 * a kész képkockákat a visszahívás kapja. */
bool hc_decoder_decode(hc_decoder *d, const uint8_t *data, size_t size, int64_t pts_us, hc_frame_cb cb, void *cb_ctx,
		       uint64_t *frames_out);

#ifdef __cplusplus
}
#endif
