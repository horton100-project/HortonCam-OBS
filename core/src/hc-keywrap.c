/*
 * Horton Cam mag – titkos adat becsomagolása (AES-256-GCM)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-keywrap.h"
#include "hc-platform.h"

#include <mbedtls/gcm.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t MAGIC_SEALED[4] = {'H', 'C', 'K', '1'};
static const uint8_t MAGIC_PLAIN[4] = {'H', 'C', 'P', '0'};
static const char AAD[] = "HCAM-ID-v1";

enum hc_wrap_kind hc_wrap_kind_of(const uint8_t *in, size_t len)
{
	if (!in || len < 4)
		return HC_WRAP_INVALID;
	if (memcmp(in, MAGIC_SEALED, 4) == 0 && len >= HC_WRAP_OVERHEAD)
		return HC_WRAP_SEALED;
	if (memcmp(in, MAGIC_PLAIN, 4) == 0)
		return HC_WRAP_PLAIN;
	return HC_WRAP_INVALID;
}

bool hc_wrap_seal(const uint8_t key[HC_WRAP_KEY_LEN], const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	*out = NULL;
	if (len > (1u << 20))
		return false;
	uint8_t *buf = malloc(len + HC_WRAP_OVERHEAD);
	if (!buf)
		return false;
	memcpy(buf, MAGIC_SEALED, 4);
	uint8_t *nonce = buf + 4, *ct = buf + 16, *tag = buf + 16 + len;
	if (!hc_random(nonce, 12)) {
		free(buf);
		return false;
	}
	mbedtls_gcm_context g;
	mbedtls_gcm_init(&g);
	bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, HC_WRAP_KEY_LEN * 8) == 0 &&
		  mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, len, nonce, 12, (const uint8_t *)AAD,
					    sizeof(AAD) - 1, in, ct, 16, tag) == 0;
	mbedtls_gcm_free(&g);
	if (!ok) {
		hc_free_secret(buf, len + HC_WRAP_OVERHEAD);
		return false;
	}
	*out = buf;
	*out_len = len + HC_WRAP_OVERHEAD;
	return true;
}

bool hc_wrap_open(const uint8_t key[HC_WRAP_KEY_LEN], const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	*out = NULL;
	if (hc_wrap_kind_of(in, len) != HC_WRAP_SEALED)
		return false;
	size_t n = len - HC_WRAP_OVERHEAD;
	uint8_t *buf = malloc(n ? n : 1);
	if (!buf)
		return false;
	mbedtls_gcm_context g;
	mbedtls_gcm_init(&g);
	/* A hitelesítő címke ellenőrzése: módosított vagy más kulccsal készült adat → hiba. */
	bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, HC_WRAP_KEY_LEN * 8) == 0 &&
		  mbedtls_gcm_auth_decrypt(&g, n, in + 4, 12, (const uint8_t *)AAD, sizeof(AAD) - 1, in + 16 + n, 16,
					   in + 16, buf) == 0;
	mbedtls_gcm_free(&g);
	if (!ok) {
		hc_free_secret(buf, n ? n : 1);
		return false;
	}
	*out = buf;
	*out_len = n;
	return true;
}

bool hc_wrap_plain(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	*out = malloc(len + 4);
	if (!*out)
		return false;
	memcpy(*out, MAGIC_PLAIN, 4);
	memcpy(*out + 4, in, len);
	*out_len = len + 4;
	return true;
}

bool hc_wrap_unplain(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	*out = NULL;
	if (hc_wrap_kind_of(in, len) != HC_WRAP_PLAIN)
		return false;
	size_t n = len - 4;
	*out = malloc(n ? n : 1);
	if (!*out)
		return false;
	memcpy(*out, in + 4, n);
	*out_len = n;
	return true;
}
