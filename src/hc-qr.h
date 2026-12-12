/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* BGRA kép (width*height*4): fehér háttér, középen a QR-kód. A hívó bfree()-vel szabadítja. NULL hiba esetén. */
uint8_t *hc_qr_render(const char *text, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif
