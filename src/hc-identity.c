/*
 * Horton Cam – a gép TLS-identitása
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-identity.h"

#include <obs-module.h>
#include <plugin-support.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <time.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ecp.h>
#include <mbedtls/sha256.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <string.h>

#define KEY_FILE "identity-key.bin"
#define CERT_FILE "identity-cert.pem"

bool hc_random(uint8_t *out, size_t len)
{
	return BCRYPT_SUCCESS(BCryptGenRandom(NULL, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

static int rng_cb(void *ctx, unsigned char *out, size_t len)
{
	UNUSED_PARAMETER(ctx);
	return hc_random(out, len) ? 0 : MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
}

/* --- DPAPI: a kulcs csak ennek a Windows-felhasználónak olvasható --- */

static bool dpapi_protect(const uint8_t *in, size_t len, DATA_BLOB *out)
{
	DATA_BLOB src = {(DWORD)len, (BYTE *)in};
	return CryptProtectData(&src, L"Horton Cam identity", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, out);
}

static bool dpapi_unprotect(const uint8_t *in, size_t len, DATA_BLOB *out)
{
	DATA_BLOB src = {(DWORD)len, (BYTE *)in};
	return CryptUnprotectData(&src, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, out);
}

static bool read_file(const char *path, uint8_t **data, size_t *len)
{
	FILE *f = os_fopen(path, "rb");
	if (!f)
		return false;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (n <= 0 || n > 65536) {
		fclose(f);
		return false;
	}
	*data = bmalloc((size_t)n + 1);
	bool ok = fread(*data, 1, (size_t)n, f) == (size_t)n;
	fclose(f);
	(*data)[n] = 0;
	*len = (size_t)n;
	if (!ok) {
		bfree(*data);
		*data = NULL;
	}
	return ok;
}

static bool write_file(const char *path, const uint8_t *data, size_t len)
{
	char tmp[1024];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = os_fopen(tmp, "wb");
	if (!f)
		return false;
	bool ok = fwrite(data, 1, len, f) == len;
	ok = fclose(f) == 0 && ok;
	if (ok)
		ok = os_safe_replace(path, tmp, NULL) == 0;
	return ok;
}

static void compute_fp(struct hc_identity *id)
{
	mbedtls_sha256(id->cert.raw.p, id->cert.raw.len, id->fingerprint, 0);
}

static bool load_existing(struct hc_identity *id, const char *key_path, const char *cert_path)
{
	uint8_t *enc = NULL, *pem = NULL;
	size_t enc_len = 0, pem_len = 0;
	if (!read_file(key_path, &enc, &enc_len) || !read_file(cert_path, &pem, &pem_len)) {
		bfree(enc);
		bfree(pem);
		return false;
	}
	DATA_BLOB plain = {0};
	bool ok = dpapi_unprotect(enc, enc_len, &plain);
	bfree(enc);
	if (!ok) {
		obs_log(LOG_WARNING, "A gépazonosító kulcsa nem fejthető vissza (másik Windows-felhasználó?)");
	} else {
		/* A PEM formátumú kulcsot az mbedTLS lezáró nullával együtt várja – ezért kell a másolat. */
		size_t n = plain.cbData;
		uint8_t *buf = bmalloc(n + 1);
		memcpy(buf, plain.pbData, n);
		buf[n] = 0;
		SecureZeroMemory(plain.pbData, plain.cbData);
		LocalFree(plain.pbData);
		int r = mbedtls_pk_parse_key(&id->key, buf, n + 1, NULL, 0, rng_cb, NULL);
		SecureZeroMemory(buf, n + 1);
		bfree(buf);
		ok = r == 0;
		if (!ok)
			obs_log(LOG_WARNING, "A gépazonosító kulcsa sérült (mbedTLS -0x%04x)", (unsigned)-r);
	}
	if (ok) {
		int r = mbedtls_x509_crt_parse(&id->cert, pem, pem_len + 1);
		ok = r == 0;
		if (!ok)
			obs_log(LOG_WARNING, "A gépazonosító tanúsítványa sérült (mbedTLS -0x%04x)", (unsigned)-r);
	}
	bfree(pem);
	return ok;
}

static bool create_new(struct hc_identity *id, const char *key_path, const char *cert_path)
{
	int r = mbedtls_pk_setup(&id->key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
	if (r == 0)
		r = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(id->key), rng_cb, NULL);
	if (r != 0)
		return false;

	mbedtls_x509write_cert crt;
	mbedtls_x509write_crt_init(&crt);
	mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
	mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
	mbedtls_x509write_crt_set_subject_key(&crt, &id->key);
	mbedtls_x509write_crt_set_issuer_key(&crt, &id->key);
	r = mbedtls_x509write_crt_set_subject_name(&crt, "CN=Horton Cam OBS");
	if (r == 0)
		r = mbedtls_x509write_crt_set_issuer_name(&crt, "CN=Horton Cam OBS");
	uint8_t serial[16];
	hc_random(serial, sizeof(serial));
	serial[0] &= 0x7F;
	if (r == 0)
		r = mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial));
	if (r == 0)
		r = mbedtls_x509write_crt_set_validity(&crt, "20260101000000", "20460101000000");

	unsigned char cert_pem[4096];
	unsigned char key_pem[2048];
	if (r == 0)
		r = mbedtls_x509write_crt_pem(&crt, cert_pem, sizeof(cert_pem), rng_cb, NULL);
	mbedtls_x509write_crt_free(&crt);
	if (r == 0)
		r = mbedtls_pk_write_key_pem(&id->key, key_pem, sizeof(key_pem));
	if (r != 0)
		return false;

	DATA_BLOB enc = {0};
	bool ok = dpapi_protect(key_pem, strlen((char *)key_pem), &enc);
	SecureZeroMemory(key_pem, sizeof(key_pem));
	if (ok) {
		ok = write_file(key_path, enc.pbData, enc.cbData);
		LocalFree(enc.pbData);
	}
	ok = ok && write_file(cert_path, cert_pem, strlen((char *)cert_pem));
	ok = ok && mbedtls_x509_crt_parse(&id->cert, cert_pem, strlen((char *)cert_pem) + 1) == 0;
	return ok;
}

bool hc_identity_init(struct hc_identity *id)
{
	memset(id, 0, sizeof(*id));
	mbedtls_pk_init(&id->key);
	mbedtls_x509_crt_init(&id->cert);
	if (psa_crypto_init() != PSA_SUCCESS)
		return false;

	char *dir = obs_module_config_path("");
	char *key_path = obs_module_config_path(KEY_FILE);
	char *cert_path = obs_module_config_path(CERT_FILE);
	os_mkdirs(dir);

	bool had_files = os_file_exists(key_path) || os_file_exists(cert_path);
	bool ok = load_existing(id, key_path, cert_path);
	if (!ok && had_files) {
		/* Létező, de nem olvasható azonosító: NEM írjuk felül, hanem félretesszük (.bak), hogy visszaállítható legyen. */
		char suffix[64];
		snprintf(suffix, sizeof(suffix), ".bak-%llu", (unsigned long long)time(NULL));
		struct dstr bk = {0}, bc = {0};
		dstr_printf(&bk, "%s%s", key_path, suffix);
		dstr_printf(&bc, "%s%s", cert_path, suffix);
		os_rename(key_path, bk.array);
		os_rename(cert_path, bc.array);
		obs_log(LOG_ERROR,
			"A gépazonosító nem olvasható (másik Windows-felhasználó vagy sérült fájl). "
			"A régi fájlok félretéve: %s – új azonosító készül, a telefonokat újra párosítani kell.",
			bk.array);
		dstr_free(&bk);
		dstr_free(&bc);
	}
	if (!ok) {
		mbedtls_pk_free(&id->key);
		mbedtls_x509_crt_free(&id->cert);
		mbedtls_pk_init(&id->key);
		mbedtls_x509_crt_init(&id->cert);
		ok = create_new(id, key_path, cert_path);
		if (ok)
			obs_log(LOG_WARNING, "Új gépazonosító készült – a korábban párosított telefonokat újra párosítani kell");
	}
	bfree(dir);
	bfree(key_path);
	bfree(cert_path);

	if (ok) {
		compute_fp(id);
		id->loaded = true;
		obs_log(LOG_INFO, "Gépazonosító betöltve (ujjlenyomat %02x%02x%02x%02x…)", id->fingerprint[0],
			id->fingerprint[1], id->fingerprint[2], id->fingerprint[3]);
	} else {
		obs_log(LOG_ERROR, "A gépazonosító nem tölthető be és nem is hozható létre");
	}
	return ok;
}

void hc_identity_free(struct hc_identity *id)
{
	mbedtls_pk_free(&id->key);
	mbedtls_x509_crt_free(&id->cert);
	id->loaded = false;
}
