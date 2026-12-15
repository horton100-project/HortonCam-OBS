/*
 * Horton Cam mag – TLS 1.3 kapcsolat a telefonhoz
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "hc-net.h"
#include "hc-identity.h"
#include <mbedtls/ssl.h>

/* TLS 1.3 kapcsolat a telefonhoz; a telefon tanúsítványát ujjlenyomat alapján ellenőrizzük. */
struct hc_conn {
	hc_socket_t sock;
	mbedtls_ssl_context ssl;
	mbedtls_ssl_config conf;
	uint8_t peer_fp[32];
	const uint8_t *expected_fp; /* a kézfogás közbeni ellenőrzéshez */
	bool open;
	bool pin_failed;            /* a telefon tanúsítványa nem a párosított (pl. hamis mDNS-hirdetés) */
	volatile bool *stop;        /* leállításjelző (a megnyitáskor kapott) */
};

/*
 * expected_fp == NULL: párosítás (a telefon ujjlenyomata még ismeretlen, a HMAC-lépés hitelesíti).
 * Egyébként csak pontosan ezzel az ujjlenyomattal fogad el kapcsolatot.
 */
bool hc_conn_open(struct hc_conn *c, const struct hc_identity *id, const char *ip, uint16_t port,
		  const uint8_t expected_fp[32], volatile bool *stop);
void hc_conn_close(struct hc_conn *c);

/*
 * A socket a kézfogás után is nem blokkoló: egy félbeszakadt TLS-rekord (pl. a telefon épp küldés közben
 * esik le a Wi-Fi-ről) nem akaszthatja meg a szálat. Olvasás/írás: 15 s / 5 s előrehaladás nélkül = hiba.
 */
/* 1 = olvasható adat van, 0 = időtúllépés, -1 = hiba */
int hc_conn_wait(struct hc_conn *c, int timeout_ms);
bool hc_conn_read(struct hc_conn *c, uint8_t *buf, size_t len, volatile bool *stop);
bool hc_conn_send_frame(struct hc_conn *c, uint8_t type, uint8_t flags, const void *payload, uint32_t len);
