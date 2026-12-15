/*
 * Horton Cam mag – gépazonosító: létrehozás, újratöltés (ugyanaz az ujjlenyomat), sérült fájl kezelése
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-test.h"
#include "hc-identity.h"
#include "hc-threading.h"

#include <mbedtls/sha256.h>
#include <psa/crypto.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static bool exists(const char *dir, const char *name)
{
	char p[512];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	return access(p, F_OK) == 0;
}

int main(void)
{
	hc_threading_init();
	char dir[256];
	snprintf(dir, sizeof(dir), "/tmp/hc-test-id-%d/sub/dir", (int)getpid());

	struct hc_identity a, b, c;
	CHECK(hc_identity_init(&a, dir, "Horton Cam Teszt"));
	CHECK(a.loaded);
	CHECK(exists(dir, "identity-key.bin") && exists(dir, "identity-cert.pem"));

	/* a kulcsfájl csak a tulajdonosé */
	char kp[512];
	snprintf(kp, sizeof(kp), "%s/identity-key.bin", dir);
	struct stat st;
	CHECK(stat(kp, &st) == 0 && (st.st_mode & 0077) == 0);
	/* a kulcsfájl csomagolt formátumú (kulcstárral titkosított vagy jelölt sima), nem nyers PEM */
	FILE *kf = fopen(kp, "rb");
	char magic[5] = {0};
	CHECK(kf && fread(magic, 1, 4, kf) == 4);
	if (kf)
		fclose(kf);
	CHECK(strcmp(magic, "HCK1") == 0 || strcmp(magic, "HCP0") == 0);

	/* újratöltés: ugyanaz az ujjlenyomat (nem kell újra párosítani) */
	CHECK(hc_identity_init(&b, dir, "Horton Cam Teszt"));
	CHECK(memcmp(a.fingerprint, b.fingerprint, 32) == 0);
	uint8_t fp[32];
	mbedtls_sha256(b.cert.raw.p, b.cert.raw.len, fp, 0);
	CHECK(memcmp(fp, b.fingerprint, 32) == 0);
	CHECK(mbedtls_pk_can_do(&b.key, MBEDTLS_PK_ECKEY));

	/* sérült kulcs: félreteszi (.bak), újat készít */
	FILE *f = fopen(kp, "wb");
	fputs("nem kulcs", f);
	fclose(f);
	CHECK(hc_identity_init(&c, dir, "Horton Cam Teszt"));
	CHECK(c.loaded && memcmp(a.fingerprint, c.fingerprint, 32) != 0);
	char cmd[600];
	snprintf(cmd, sizeof(cmd), "ls %s | grep -c 'identity-key.bin.bak-' | grep -q 1", dir);
	CHECK(system(cmd) == 0);

	hc_identity_free(&a);
	hc_identity_free(&b);
	hc_identity_free(&c);
	snprintf(cmd, sizeof(cmd), "rm -rf /tmp/hc-test-id-%d", (int)getpid());
	CHECK(system(cmd) == 0);
	mbedtls_psa_crypto_free();
	hc_threading_free();
	TEST_END();
}
