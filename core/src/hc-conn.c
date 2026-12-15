/*
 * Horton Cam mag – TLS 1.3 kapcsolat (mbedTLS), ujjlenyomat-rögzítéssel
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-conn.h"
#include "hc-proto.h"

#include "hc-platform.h"
#include <mbedtls/sha256.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/version.h>
#include <mbedtls/threading.h>
#include <string.h>

/* Csak a saját, javított és szálbiztos mbedTLS-sel fordul (CMakeLists.txt). */
#if MBEDTLS_VERSION_NUMBER < 0x03060800
#error "Horton Cam: legalább mbedTLS 3.6.8 kell (biztonsági javítások)"
#endif
#if !defined(MBEDTLS_THREADING_C) || !defined(MBEDTLS_THREADING_ALT)
#error "Horton Cam: szálbiztos mbedTLS kell (MBEDTLS_THREADING_C + _ALT)"
#endif

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
	struct hc_conn *c = ctx;
	int r = hc_sock_send(c->sock, buf, len);
	if (r == HC_IO_WOULD_BLOCK)
		return MBEDTLS_ERR_SSL_WANT_WRITE;
	if (r < 0)
		return MBEDTLS_ERR_NET_SEND_FAILED;
	return r;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
	struct hc_conn *c = ctx;
	int r = hc_sock_recv(c->sock, buf, len);
	if (r == 0)
		return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
	if (r == HC_IO_WOULD_BLOCK)
		return MBEDTLS_ERR_SSL_WANT_READ;
	if (r < 0)
		return MBEDTLS_ERR_NET_RECV_FAILED;
	return r;
}

static int rng(void *ctx, unsigned char *out, size_t len)
{
	(void)ctx;
	return hc_random(out, len) ? 0 : -1;
}

/* Ujjlenyomat-ellenőrzés már a kézfogás KÖZBEN: idegen tanúsítványnál a gép nem küldi el a saját
 * tanúsítványát, és a kézfogás azonnal megszakad. (A kézfogás utáni ellenőrzés is megmarad.) */
static int verify_pin(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
	struct hc_conn *c = ctx;
	if (depth != 0) {
		*flags = 0;
		return 0;
	}
	if (!c->expected_fp) {
		*flags = 0; /* párosítás: a HMAC-lépés hitelesít */
		return 0;
	}
	uint8_t fp[32];
	mbedtls_sha256(crt->raw.p, crt->raw.len, fp, 0);
	uint8_t diff = 0;
	for (int i = 0; i < 32; i++)
		diff |= (uint8_t)(fp[i] ^ c->expected_fp[i]);
	if (diff != 0) {
		c->pin_failed = true;
		return MBEDTLS_ERR_X509_FATAL_ERROR; /* nem engedhető hiba: a kézfogás azonnal megszakad */
	}
	*flags = 0;
	return 0;
}

bool hc_conn_open(struct hc_conn *c, const struct hc_identity *id, const char *ip, uint16_t port,
		  const uint8_t expected_fp[32], volatile bool *stop)
{
	memset(c, 0, sizeof(*c));
	c->sock = HC_INVALID_SOCKET;
	c->expected_fp = expected_fp;
	c->stop = stop;
	mbedtls_ssl_init(&c->ssl);
	mbedtls_ssl_config_init(&c->conf);

	c->sock = hc_connect(ip, port, HC_CONNECT_TIMEOUT_MS, stop);
	if (c->sock == HC_INVALID_SOCKET)
		goto fail;

	if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
					MBEDTLS_SSL_PRESET_DEFAULT) != 0)
		goto fail;
	/* Csak TLS 1.3. */
	mbedtls_ssl_conf_min_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_3);
	mbedtls_ssl_conf_max_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_3);
	/* Nincs CA: a telefon önaláírt tanúsítványát a kézfogás UTÁN ujjlenyomat alapján ellenőrizzük. */
	mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
	mbedtls_ssl_conf_rng(&c->conf, rng, NULL);
	if (mbedtls_ssl_conf_own_cert(&c->conf, (mbedtls_x509_crt *)&id->cert, (mbedtls_pk_context *)&id->key) != 0)
		goto fail;
	if (mbedtls_ssl_setup(&c->ssl, &c->conf) != 0)
		goto fail;
	mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
	mbedtls_ssl_set_verify(&c->ssl, verify_pin, c);

	/* Kézfogás időkorláttal (10 mp). */
	hc_sock_set_nonblock(c->sock, true);
	int waited = 0, r;
	while ((r = mbedtls_ssl_handshake(&c->ssl)) != 0) {
		if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) {
			if (c->pin_failed) {
				hc_log(HC_LOG_ERROR,
					"A(z) %s:%u címen NEM a párosított telefon jelentkezett – kapcsolat elutasítva", ip,
					port);
				goto fail;
			}
			char err[128];
			mbedtls_strerror(r, err, sizeof(err));
			hc_log(HC_LOG_WARNING, "TLS kézfogás sikertelen (%s:%u): %s", ip, port, err);
			goto fail;
		}
		if ((stop && *stop) || waited >= 10000)
			goto fail;
		hc_wait_readable(c->sock, 50);
		waited += 50;
	}
	/* A socket nem blokkoló marad: lásd hc-conn.h. */

	const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&c->ssl);
	if (!peer)
		goto fail;
	mbedtls_sha256(peer->raw.p, peer->raw.len, c->peer_fp, 0);
	if (expected_fp) {
		/* Állandó idejű összehasonlítás. */
		uint8_t diff = 0;
		for (int i = 0; i < 32; i++)
			diff |= (uint8_t)(c->peer_fp[i] ^ expected_fp[i]);
		if (diff != 0) {
			c->pin_failed = true;
			hc_log(HC_LOG_ERROR, "A telefon tanúsítványa NEM egyezik a párosítottal (%s:%u) – kapcsolat elutasítva",
				ip, port);
			goto fail;
		}
	}
	c->open = true;
	return true;

fail:
	hc_conn_close(c);
	return false;
}

void hc_conn_close(struct hc_conn *c)
{
	if (c->open)
		mbedtls_ssl_close_notify(&c->ssl);
	c->open = false;
	mbedtls_ssl_free(&c->ssl);
	mbedtls_ssl_config_free(&c->conf);
	hc_close(&c->sock);
}

int hc_conn_wait(struct hc_conn *c, int timeout_ms)
{
	if (mbedtls_ssl_get_bytes_avail(&c->ssl) > 0)
		return 1;
	return hc_wait_readable(c->sock, timeout_ms);
}

#define READ_STALL_NS (15ULL * 1000000000ULL)
#define WRITE_STALL_NS (5ULL * 1000000000ULL)

/* Valós időben mérünk: a csepegtetett adat (olvasható jelzés, de nincs kész rekord) nem számít haladásnak. */
bool hc_conn_read(struct hc_conn *c, uint8_t *buf, size_t len, volatile bool *stop)
{
	size_t got = 0;
	uint64_t last_progress = hc_time_ns();
	while (got < len) {
		if (stop && *stop)
			return false;
		if (hc_time_ns() - last_progress > READ_STALL_NS) {
			/* egy üzenet közepén elakadt a kapcsolat */
			hc_log(HC_LOG_WARNING, "15 mp óta nem érkezett adat egy üzenet közepén – a telefon hálózata "
					       "akadt be (gyenge Wi-Fi?); újracsatlakozás");
			return false;
		}
		int r = mbedtls_ssl_read(&c->ssl, buf + got, len - got);
		if (r > 0) {
			got += (size_t)r;
			last_progress = hc_time_ns();
			continue;
		}
		if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
			if (hc_wait_readable(c->sock, 200) < 0)
				return false;
			continue;
		}
		if (r == MBEDTLS_ERR_SSL_WANT_WRITE) {
			if (hc_wait_writable(c->sock, 200) < 0)
				return false;
			continue;
		}
		return false; /* bontás vagy hiba */
	}
	return true;
}

static bool write_all(struct hc_conn *c, const uint8_t *data, size_t len)
{
	size_t sent = 0;
	uint64_t last_progress = hc_time_ns();
	while (sent < len) {
		if (c->stop && *c->stop)
			return false;
		if (hc_time_ns() - last_progress > WRITE_STALL_NS) {
			/* a telefon nem olvas: ne akadjon el a szál */
			hc_log(HC_LOG_WARNING, "A telefon 5 mp óta nem fogad adatot – újracsatlakozás");
			return false;
		}
		int r = mbedtls_ssl_write(&c->ssl, data + sent, len - sent);
		if (r > 0) {
			sent += (size_t)r;
			last_progress = hc_time_ns();
			continue;
		}
		if (r == MBEDTLS_ERR_SSL_WANT_WRITE) {
			if (hc_wait_writable(c->sock, 200) < 0)
				return false;
			continue;
		}
		if (r == MBEDTLS_ERR_SSL_WANT_READ) {
			if (hc_wait_readable(c->sock, 200) < 0)
				return false;
			continue;
		}
		return false;
	}
	return true;
}

bool hc_conn_send_frame(struct hc_conn *c, uint8_t type, uint8_t flags, const void *payload, uint32_t len)
{
	if (!c->open || len > hc_max_payload(type))
		return false;
	uint8_t hdr[HC_HEADER_SIZE] = {type,
				       flags,
				       0,
				       0,
				       (uint8_t)(len >> 24),
				       (uint8_t)(len >> 16),
				       (uint8_t)(len >> 8),
				       (uint8_t)len};
	return write_all(c, hdr, sizeof(hdr)) && (len == 0 || write_all(c, (const uint8_t *)payload, len));
}
