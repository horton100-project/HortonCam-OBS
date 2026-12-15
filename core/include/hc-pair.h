/*
 * Horton Cam mag – párosítás és napi azonosító (docs/PROTOKOLL.md)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HC_PAIR_ID_LEN 8
#define HC_PAIR_SECRET_LEN 16
#define HC_PAIR_URL_MAX 512

/* hcam://pair?v=1&id=…&pc=…&s=…&n=… – a titkot tartalmazza, használat után hc_secure_zero()! */
bool hc_pair_url(const uint8_t id[HC_PAIR_ID_LEN], const uint8_t pc_fp[32], const uint8_t secret[HC_PAIR_SECRET_LEN],
		 const char *pc_name, char *out, size_t out_size);

/* HMAC-SHA256(secret, label ‖ id ‖ fp_a ‖ fp_b) */
bool hc_pair_proof(const uint8_t secret[HC_PAIR_SECRET_LEN], const char *label, const uint8_t id[HC_PAIR_ID_LEN],
		   const uint8_t fp_a[32], const uint8_t fp_b[32], uint8_t out[32]);
#define HC_PAIR_LABEL_PC "HCAM-PAIR-PC-v1"
#define HC_PAIR_LABEL_PHONE "HCAM-PAIR-PHONE-v1"

/* A telefon napi azonosítója az mDNS-ben (nem követhető napok és hálózatok között):
 * SHA-256("HCAM-TAG-v1" ‖ telefon ujjlenyomat ‖ gép ujjlenyomat ‖ "ÉÉÉÉHHNN" UTC) első 8 bájtja, hexben. */
bool hc_day_tag_at(const uint8_t fp_phone[32], const uint8_t fp_pc[32], time_t when, char out[17]);
bool hc_day_tag(const uint8_t fp_phone[32], const uint8_t fp_pc[32], int day_offset, char out[17]);

#ifdef __cplusplus
}
#endif
