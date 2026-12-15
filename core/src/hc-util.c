/*
 * Horton Cam mag – kis segédfüggvények
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-util.h"

#include <string.h>

void hc_to_hex(const uint8_t *in, size_t n, char *out)
{
	static const char h[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[2 * i] = h[in[i] >> 4];
		out[2 * i + 1] = h[in[i] & 15];
	}
	out[2 * n] = '\0';
}

bool hc_from_hex(const char *s, uint8_t *out, size_t n)
{
	if (!s || strlen(s) != 2 * n)
		return false;
	for (size_t i = 0; i < n; i++) {
		int v = 0;
		for (int k = 0; k < 2; k++) {
			char c = s[2 * i + k];
			int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
			if (d < 0)
				return false;
			v = v * 16 + d;
		}
		out[i] = (uint8_t)v;
	}
	return true;
}

bool hc_b64url(const uint8_t *in, size_t n, char *out, size_t out_size)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	size_t need = (n / 3) * 4 + (n % 3 ? n % 3 + 1 : 0) + 1;
	if (!out || out_size < need)
		return false;
	size_t i = 0, j = 0;
	while (i + 2 < n) {
		uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
		out[j++] = t[v >> 18];
		out[j++] = t[(v >> 12) & 63];
		out[j++] = t[(v >> 6) & 63];
		out[j++] = t[v & 63];
		i += 3;
	}
	if (n - i == 1) {
		uint32_t v = (uint32_t)in[i] << 16;
		out[j++] = t[v >> 18];
		out[j++] = t[(v >> 12) & 63];
	} else if (n - i == 2) {
		uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
		out[j++] = t[v >> 18];
		out[j++] = t[(v >> 12) & 63];
		out[j++] = t[(v >> 6) & 63];
	}
	out[j] = '\0';
	return true;
}

bool hc_ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
	uint8_t d = 0;
	for (size_t i = 0; i < n; i++)
		d |= (uint8_t)(a[i] ^ b[i]);
	return d == 0;
}

uint64_t hc_be64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

void hc_clean_str(char *dst, size_t size, const char *src)
{
	if (!size)
		return;
	size_t j = 0;
	for (size_t i = 0; src && src[i] && j + 1 < size; i++) {
		unsigned char ch = (unsigned char)src[i];
		dst[j++] = (ch < 0x20 || ch == 0x7f) ? '?' : (char)ch;
	}
	/* Az utolsó karakter teljes-e? (A vágás egy többbájtos UTF-8 karakter közepére eshetett.) */
	if (j > 0) {
		size_t k = j - 1;
		while (k > 0 && ((unsigned char)dst[k] & 0xC0) == 0x80)
			k--;
		unsigned char lead = (unsigned char)dst[k];
		size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
		if (j - k < need)
			j = k; /* csonka karakter: levágjuk */
	}
	dst[j] = '\0';
}
