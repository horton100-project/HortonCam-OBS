/*
 * Horton Cam mag – titkos adat becsomagolása egy kulccsal (AES-256-GCM)
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Formátum: "HCK1" ‖ nonce (12) ‖ titkosított adat ‖ hitelesítő címke (16). A kulcs a rendszer kulcstárában van.
 * "HCP0" ‖ adat: kulcstár nélkül (a fájl jogosultsága véd).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HC_WRAP_KEY_LEN 32
#define HC_WRAP_OVERHEAD (4 + 12 + 16)

/* A kimenet malloc-kal készül (hc_free_secret-tel szabadítandó). */
bool hc_wrap_seal(const uint8_t key[HC_WRAP_KEY_LEN], const uint8_t *in, size_t len, uint8_t **out, size_t *out_len);
bool hc_wrap_open(const uint8_t key[HC_WRAP_KEY_LEN], const uint8_t *in, size_t len, uint8_t **out, size_t *out_len);
bool hc_wrap_plain(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len);

enum hc_wrap_kind { HC_WRAP_INVALID, HC_WRAP_SEALED, HC_WRAP_PLAIN };
enum hc_wrap_kind hc_wrap_kind_of(const uint8_t *in, size_t len);
/* HC_WRAP_PLAIN tartalmának kinyerése. */
bool hc_wrap_unplain(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len);
