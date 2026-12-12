/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <obs-module.h>

typedef struct hc_decoder hc_decoder;

/* hevc = true: H.265, különben H.264. Hardveres (D3D11VA) dekódolást próbál, szoftveresre visszalép. */
hc_decoder *hc_decoder_create(bool hevc);
void hc_decoder_destroy(hc_decoder *d);
bool hc_decoder_is_hevc(const hc_decoder *d);
bool hc_decoder_is_hw(const hc_decoder *d);
/* A bejelentett képméret: ennél nagyobb (igazítással együtt) képkockát eldob. */
void hc_decoder_set_limit(hc_decoder *d, int width, int height);

/* Egy Annex-B csomag dekódolása; a kész képkockákat az OBS-forrásnak adja. */
bool hc_decoder_decode(hc_decoder *d, const uint8_t *data, size_t size, int64_t pts_us, obs_source_t *source,
		       uint64_t *frames_out);
