/*
 * Horton Cam mag – párosítás és napi azonosító
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-pair.h"
#include "hc-platform.h"
#include "hc-util.h"

#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <string.h>

static bool append(char *out, size_t size, size_t *pos, const char *s)
{
	size_t n = strlen(s);
	if (*pos + n + 1 > size)
		return false;
	memcpy(out + *pos, s, n + 1);
	*pos += n;
	return true;
}

static bool append_b64(char *out, size_t size, size_t *pos, const uint8_t *in, size_t n)
{
	if (*pos >= size || !hc_b64url(in, n, out + *pos, size - *pos))
		return false;
	*pos += strlen(out + *pos);
	return true;
}

bool hc_pair_url(const uint8_t id[HC_PAIR_ID_LEN], const uint8_t pc_fp[32], const uint8_t secret[HC_PAIR_SECRET_LEN],
		 const char *pc_name, char *out, size_t out_size)
{
	size_t pos = 0;
	if (!out || !out_size)
		return false;
	out[0] = '\0';
	const char *name = (pc_name && *pc_name) ? pc_name : "OBS";
	size_t name_len = strlen(name);
	if (name_len > 128)
		name_len = 128;
	bool ok = append(out, out_size, &pos, "hcam://pair?v=1&id=") &&
		  append_b64(out, out_size, &pos, id, HC_PAIR_ID_LEN) && append(out, out_size, &pos, "&pc=") &&
		  append_b64(out, out_size, &pos, pc_fp, 32) && append(out, out_size, &pos, "&s=") &&
		  append_b64(out, out_size, &pos, secret, HC_PAIR_SECRET_LEN) && append(out, out_size, &pos, "&n=") &&
		  append_b64(out, out_size, &pos, (const uint8_t *)name, name_len);
	if (!ok)
		hc_secure_zero(out, out_size);
	return ok;
}

bool hc_pair_proof(const uint8_t secret[HC_PAIR_SECRET_LEN], const char *label, const uint8_t id[HC_PAIR_ID_LEN],
		   const uint8_t fp_a[32], const uint8_t fp_b[32], uint8_t out[32])
{
	const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
	mbedtls_md_context_t ctx;
	mbedtls_md_init(&ctx);
	bool ok = md && mbedtls_md_setup(&ctx, md, 1) == 0 &&
		  mbedtls_md_hmac_starts(&ctx, secret, HC_PAIR_SECRET_LEN) == 0 &&
		  mbedtls_md_hmac_update(&ctx, (const unsigned char *)label, strlen(label)) == 0 &&
		  mbedtls_md_hmac_update(&ctx, id, HC_PAIR_ID_LEN) == 0 && mbedtls_md_hmac_update(&ctx, fp_a, 32) == 0 &&
		  mbedtls_md_hmac_update(&ctx, fp_b, 32) == 0 && mbedtls_md_hmac_finish(&ctx, out) == 0;
	mbedtls_md_free(&ctx);
	return ok;
}

bool hc_day_tag_at(const uint8_t fp_phone[32], const uint8_t fp_pc[32], time_t when, char out[17])
{
	struct tm tmv;
	if (!hc_gmtime(when, &tmv))
		return false;
	char day[32];
	snprintf(day, sizeof(day), "%04d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
	uint8_t h[32];
	mbedtls_sha256_context ctx;
	mbedtls_sha256_init(&ctx);
	bool ok = mbedtls_sha256_starts(&ctx, 0) == 0 &&
		  mbedtls_sha256_update(&ctx, (const unsigned char *)"HCAM-TAG-v1", 11) == 0 &&
		  mbedtls_sha256_update(&ctx, fp_phone, 32) == 0 && mbedtls_sha256_update(&ctx, fp_pc, 32) == 0 &&
		  mbedtls_sha256_update(&ctx, (const unsigned char *)day, 8) == 0 && mbedtls_sha256_finish(&ctx, h) == 0;
	mbedtls_sha256_free(&ctx);
	if (ok)
		hc_to_hex(h, 8, out);
	return ok;
}

bool hc_day_tag(const uint8_t fp_phone[32], const uint8_t fp_pc[32], int day_offset, char out[17])
{
	return hc_day_tag_at(fp_phone, fp_pc, time(NULL) + (time_t)day_offset * 86400, out);
}
