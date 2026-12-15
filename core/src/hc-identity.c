/*
 * Horton Cam mag – a gép TLS-identitása
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-identity.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/sha256.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define KEY_FILE "identity-key.bin"
#define CERT_FILE "identity-cert.pem"
#define MAX_FILE 65536

static int rng_cb(void *ctx, unsigned char *out, size_t len)
{
	(void)ctx;
	return hc_random(out, len) ? 0 : MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
}

static void compute_fp(struct hc_identity *id)
{
	mbedtls_sha256(id->cert.raw.p, id->cert.raw.len, id->fingerprint, 0);
}

static bool load_existing(struct hc_identity *id, const char *key_path, const char *cert_path)
{
	uint8_t *enc = NULL, *pem = NULL;
	size_t enc_len = 0, pem_len = 0;
	if (!hc_file_read(key_path, MAX_FILE, &enc, &enc_len) || !hc_file_read(cert_path, MAX_FILE, &pem, &pem_len)) {
		free(enc);
		free(pem);
		return false;
	}
	uint8_t *plain = NULL;
	size_t plain_len = 0;
	bool ok = hc_unprotect(enc, enc_len, &plain, &plain_len);
	free(enc);
	if (!ok) {
		hc_log(HC_LOG_WARNING, "A gépazonosító kulcsa nem fejthető vissza (másik felhasználó?)");
	} else {
		/* A PEM formátumú kulcsot az mbedTLS lezáró nullával együtt várja – ezért kell a másolat. */
		uint8_t *buf = malloc(plain_len + 1);
		if (!buf) {
			ok = false;
		} else {
			memcpy(buf, plain, plain_len);
			buf[plain_len] = 0;
			int r = mbedtls_pk_parse_key(&id->key, buf, plain_len + 1, NULL, 0, rng_cb, NULL);
			hc_free_secret(buf, plain_len + 1);
			ok = r == 0;
			if (!ok)
				hc_log(HC_LOG_WARNING, "A gépazonosító kulcsa sérült (mbedTLS -0x%04x)", (unsigned)-r);
		}
		hc_free_secret(plain, plain_len);
	}
	if (ok) {
		/* hc_file_read lezáró nullát tesz a végére: pem_len + 1 bájt olvasható */
		int r = mbedtls_x509_crt_parse(&id->cert, pem, pem_len + 1);
		ok = r == 0;
		if (!ok)
			hc_log(HC_LOG_WARNING, "A gépazonosító tanúsítványa sérült (mbedTLS -0x%04x)", (unsigned)-r);
	}
	free(pem);
	return ok;
}

static bool create_new(struct hc_identity *id, const char *key_path, const char *cert_path, const char *cn)
{
	int r = mbedtls_pk_setup(&id->key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
	if (r == 0)
		r = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(id->key), rng_cb, NULL);
	if (r != 0)
		return false;

	char subject[128];
	snprintf(subject, sizeof(subject), "CN=%s", cn);

	mbedtls_x509write_cert crt;
	mbedtls_x509write_crt_init(&crt);
	mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
	mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
	mbedtls_x509write_crt_set_subject_key(&crt, &id->key);
	mbedtls_x509write_crt_set_issuer_key(&crt, &id->key);
	r = mbedtls_x509write_crt_set_subject_name(&crt, subject);
	if (r == 0)
		r = mbedtls_x509write_crt_set_issuer_name(&crt, subject);
	uint8_t serial[16];
	if (r == 0 && !hc_random(serial, sizeof(serial)))
		r = -1;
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
	if (r != 0) {
		hc_secure_zero(key_pem, sizeof(key_pem));
		return false;
	}

	uint8_t *enc = NULL;
	size_t enc_len = 0;
	bool ok = hc_protect(key_pem, strlen((char *)key_pem), &enc, &enc_len);
	hc_secure_zero(key_pem, sizeof(key_pem));
	if (ok) {
		ok = hc_file_write_atomic(key_path, enc, enc_len, true);
		hc_free_secret(enc, enc_len);
	}
	ok = ok && hc_file_write_atomic(cert_path, cert_pem, strlen((char *)cert_pem), false);
	ok = ok && mbedtls_x509_crt_parse(&id->cert, cert_pem, strlen((char *)cert_pem) + 1) == 0;
	return ok;
}

static bool join_path(char *out, size_t size, const char *dir, const char *name)
{
	size_t n = strlen(dir);
	bool sep = n > 0 && (dir[n - 1] == '/' || dir[n - 1] == '\\');
	int w = snprintf(out, size, "%s%s%s", dir, sep ? "" : "/", name);
	return w > 0 && (size_t)w < size;
}

bool hc_identity_init(struct hc_identity *id, const char *config_dir, const char *common_name)
{
	memset(id, 0, sizeof(*id));
	mbedtls_pk_init(&id->key);
	mbedtls_x509_crt_init(&id->cert);
	if (psa_crypto_init() != PSA_SUCCESS)
		return false;

	char key_path[1024], cert_path[1024];
	if (!config_dir || !join_path(key_path, sizeof(key_path), config_dir, KEY_FILE) ||
	    !join_path(cert_path, sizeof(cert_path), config_dir, CERT_FILE)) {
		hc_log(HC_LOG_ERROR, "A gépazonosító mappája érvénytelen");
		return false;
	}
	hc_mkdirs(config_dir);

	bool had_files = hc_file_exists(key_path) || hc_file_exists(cert_path);
	bool ok = load_existing(id, key_path, cert_path);
	if (!ok && had_files) {
		/* Létező, de nem olvasható azonosító: NEM írjuk felül, hanem félretesszük (.bak), hogy visszaállítható legyen. */
		char bk[1100], bc[1100];
		unsigned long long t = (unsigned long long)time(NULL);
		snprintf(bk, sizeof(bk), "%s.bak-%llu", key_path, t);
		snprintf(bc, sizeof(bc), "%s.bak-%llu", cert_path, t);
		hc_file_rename(key_path, bk);
		hc_file_rename(cert_path, bc);
		hc_log(HC_LOG_ERROR,
		       "A gépazonosító nem olvasható (másik felhasználó vagy sérült fájl). "
		       "A régi fájlok félretéve: %s – új azonosító készül, a telefonokat újra párosítani kell.",
		       bk);
	}
	if (!ok) {
		mbedtls_pk_free(&id->key);
		mbedtls_x509_crt_free(&id->cert);
		mbedtls_pk_init(&id->key);
		mbedtls_x509_crt_init(&id->cert);
		ok = create_new(id, key_path, cert_path, common_name ? common_name : "Horton Cam");
		if (ok)
			hc_log(HC_LOG_WARNING, "Új gépazonosító készült – a korábban párosított telefonokat újra párosítani kell");
	}

	if (ok) {
		compute_fp(id);
		id->loaded = true;
		hc_log(HC_LOG_INFO, "Gépazonosító betöltve (ujjlenyomat %02x%02x%02x%02x…)", id->fingerprint[0],
		       id->fingerprint[1], id->fingerprint[2], id->fingerprint[3]);
	} else {
		hc_log(HC_LOG_ERROR, "A gépazonosító nem tölthető be és nem is hozható létre");
	}
	return ok;
}

void hc_identity_free(struct hc_identity *id)
{
	mbedtls_pk_free(&id->key);
	mbedtls_x509_crt_free(&id->cert);
	id->loaded = false;
}
