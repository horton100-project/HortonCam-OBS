/*
 * Horton Cam mag – hálózati réteg (TCP, IPv4)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
typedef SOCKET hc_socket_t;
#define HC_INVALID_SOCKET INVALID_SOCKET
#else
typedef int hc_socket_t;
#define HC_INVALID_SOCKET (-1)
#endif

#ifdef __cplusplus
extern "C" {
#endif

bool hc_net_init(void);
void hc_net_shutdown(void);

/* "a.b.c.d:port" vagy "a.b.c.d" (alapport) szigorú ellenőrzése. */
bool hc_parse_address(const char *text, char *ip_out, size_t ip_out_size, uint16_t *port_out);

hc_socket_t hc_connect(const char *ip, uint16_t port, int timeout_ms, volatile bool *stop);
void hc_close(hc_socket_t *s);

/* 1 = olvasható, 0 = időtúllépés, -1 = hiba */
int hc_wait_readable(hc_socket_t s, int timeout_ms);
/* 1 = írható, 0 = időtúllépés, -1 = hiba */
int hc_wait_writable(hc_socket_t s, int timeout_ms);

/* Pontosan len bájtot olvas; false hiba vagy leállítás esetén. */
bool hc_recv_all(hc_socket_t s, uint8_t *buf, size_t len, volatile bool *stop);

bool hc_send_frame(hc_socket_t s, uint8_t type, uint8_t flags, const void *payload, uint32_t len);

/* A TLS-réteg nyers I/O-ja: >0 bájtszám, 0 = a túloldal lezárta, HC_IO_WOULD_BLOCK, HC_IO_ERROR. */
#define HC_IO_WOULD_BLOCK (-2)
#define HC_IO_ERROR (-1)
int hc_sock_send(hc_socket_t s, const uint8_t *buf, size_t len);
int hc_sock_recv(hc_socket_t s, uint8_t *buf, size_t len);
bool hc_sock_set_nonblock(hc_socket_t s, bool on);

#ifdef __cplusplus
}
#endif
