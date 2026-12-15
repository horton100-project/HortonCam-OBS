/*
 * Horton Cam mag – kis segédfüggvények (hex, base64url, szövegtisztítás)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* out legalább 2*n+1 bájt */
void hc_to_hex(const uint8_t *in, size_t n, char *out);
/* Pontosan 2*n kisbetűs hex karakter; különben false. */
bool hc_from_hex(const char *s, uint8_t *out, size_t n);
/* Base64url kitöltés nélkül; a kimenet lezárt. false, ha nem fér el. */
bool hc_b64url(const uint8_t *in, size_t n, char *out, size_t out_size);
/* Állandó idejű összehasonlítás. */
bool hc_ct_equal(const uint8_t *a, const uint8_t *b, size_t n);
uint64_t hc_be64(const uint8_t *p);
/* A telefontól jött szöveg tisztítása (napló, felület, mentett beállítás): vezérlőkarakterek helyett '?',
 * hosszkorlát, és nem vágunk félbe UTF-8 karaktert. src == NULL: üres szöveg. */
void hc_clean_str(char *dst, size_t size, const char *src);

#ifdef __cplusplus
}
#endif
