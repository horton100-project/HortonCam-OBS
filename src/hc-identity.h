/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

/* A gép (OBS) tartós TLS-identitása: ECDSA P-256 kulcs + önaláírt tanúsítvány. */
struct hc_identity {
	mbedtls_pk_context key;
	mbedtls_x509_crt cert;
	uint8_t fingerprint[32]; /* SHA-256 a DER tanúsítványon */
	bool loaded;
};

/* Betölti a meglévőt vagy újat készít (kulcs: DPAPI-val titkosítva a plugin konfigmappájában). */
bool hc_identity_init(struct hc_identity *id);
void hc_identity_free(struct hc_identity *id);

/* Közös véletlenszám-generátor (kriptográfiai). */
bool hc_random(uint8_t *out, size_t len);
