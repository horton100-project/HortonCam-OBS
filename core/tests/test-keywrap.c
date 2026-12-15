/*
 * Horton Cam mag – a kulcscsomagolás (AES-256-GCM) tesztje
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "hc-test.h"
#include "../src/hc-keywrap.h"
#include "hc-platform.h"
#include "hc-threading.h"

#include <psa/crypto.h>

int main(void)
{
	hc_threading_init();
	CHECK(psa_crypto_init() == PSA_SUCCESS);
	uint8_t key[32], other[32];
	CHECK(hc_random(key, 32) && hc_random(other, 32));
	const char *pem = "-----BEGIN EC PRIVATE KEY-----\nTESZT\n-----END EC PRIVATE KEY-----\n";
	size_t n = strlen(pem);

	uint8_t *sealed = NULL, *opened = NULL;
	size_t sl = 0, ol = 0;
	CHECK(hc_wrap_seal(key, (const uint8_t *)pem, n, &sealed, &sl));
	CHECK(sl == n + HC_WRAP_OVERHEAD && memcmp(sealed, "HCK1", 4) == 0);
	CHECK(hc_wrap_kind_of(sealed, sl) == HC_WRAP_SEALED);
	CHECK(!memmem(sealed, sl, "TESZT", 5)); /* a titok nem olvasható ki */
	CHECK(hc_wrap_open(key, sealed, sl, &opened, &ol) && ol == n && memcmp(opened, pem, n) == 0);
	hc_free_secret(opened, ol);

	/* két csomagolás ugyanarról különbözik (véletlen nonce) */
	uint8_t *sealed2 = NULL;
	size_t sl2 = 0;
	CHECK(hc_wrap_seal(key, (const uint8_t *)pem, n, &sealed2, &sl2) && memcmp(sealed, sealed2, sl) != 0);
	hc_free_secret(sealed2, sl2);

	/* rossz kulcs, módosított titkosított adat / címke / nonce: mind elutasítva */
	CHECK(!hc_wrap_open(other, sealed, sl, &opened, &ol));
	size_t pos[] = {4, 16, sl - 1};
	for (int i = 0; i < 3; i++) {
		sealed[pos[i]] ^= 0x01;
		CHECK(!hc_wrap_open(key, sealed, sl, &opened, &ol));
		sealed[pos[i]] ^= 0x01;
	}
	CHECK(!hc_wrap_open(key, sealed, sl - 1, &opened, &ol)); /* csonkolt */
	CHECK(!hc_wrap_open(key, sealed, 10, &opened, &ol));
	hc_free_secret(sealed, sl);

	/* kulcstár nélküli forma */
	uint8_t *plain = NULL;
	size_t pl = 0;
	CHECK(hc_wrap_plain((const uint8_t *)pem, n, &plain, &pl) && memcmp(plain, "HCP0", 4) == 0);
	CHECK(hc_wrap_kind_of(plain, pl) == HC_WRAP_PLAIN);
	CHECK(hc_wrap_unplain(plain, pl, &opened, &ol) && ol == n && memcmp(opened, pem, n) == 0);
	hc_free_secret(opened, ol);
	CHECK(!hc_wrap_open(key, plain, pl, &opened, &ol)); /* sima formát nem „nyit” titkosítottként */
	hc_free_secret(plain, pl);

	/* ismeretlen formátum */
	CHECK(hc_wrap_kind_of((const uint8_t *)"-----BEGIN", 10) == HC_WRAP_INVALID);
	CHECK(hc_wrap_kind_of((const uint8_t *)"HC", 2) == HC_WRAP_INVALID);
	CHECK(hc_wrap_kind_of((const uint8_t *)"HCK1short", 9) == HC_WRAP_INVALID);

	mbedtls_psa_crypto_free();
	hc_threading_free();
	TEST_END();
}
