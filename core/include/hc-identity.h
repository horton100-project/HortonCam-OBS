/*
 * Horton Cam mag – a gép tartós TLS-identitása
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "hc-platform.h"

#include <stdbool.h>
#include <stdint.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/version.h>

/* A struktúra mérete az mbedTLS-verziótól függ: a magnak és a használójának ugyanazt kell látnia. */
#if MBEDTLS_VERSION_NUMBER < 0x03060800
#error "Horton Cam: legalább mbedTLS 3.6.8 kell (rossz mbedTLS fejlécek az útvonalon?)"
#endif
#if !defined(MBEDTLS_THREADING_C) || !defined(MBEDTLS_THREADING_ALT)
#error "Horton Cam: szálbiztos mbedTLS kell (MBEDTLS_THREADING_C + _ALT)"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ECDSA P-256 kulcs + önaláírt tanúsítvány. */
struct hc_identity {
	mbedtls_pk_context key;
	mbedtls_x509_crt cert;
	uint8_t fingerprint[32]; /* SHA-256 a DER tanúsítványon */
	bool loaded;
};

/*
 * Betölti a meglévőt a config_dir mappából, vagy újat készít.
 * A kulcs a platform kulcsvédelmével kerül lemezre (Windows: DPAPI), a mappa létrejön, ha hiányzik.
 * common_name: a tanúsítvány neve (pl. "Horton Cam OBS").
 */
bool hc_identity_init(struct hc_identity *id, const char *config_dir, const char *common_name);
void hc_identity_free(struct hc_identity *id);

#ifdef __cplusplus
}
#endif
