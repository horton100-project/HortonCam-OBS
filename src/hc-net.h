/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
typedef SOCKET hc_socket_t;
#define HC_INVALID_SOCKET INVALID_SOCKET
#endif

bool hc_net_init(void);
void hc_net_shutdown(void);

/* "a.b.c.d:port" vagy "a.b.c.d" (alapport) szigorú ellenőrzése. */
bool hc_parse_address(const char *text, char *ip_out, size_t ip_out_size, uint16_t *port_out);

hc_socket_t hc_connect(const char *ip, uint16_t port, int timeout_ms, volatile bool *stop);
void hc_close(hc_socket_t *s);

/* 1 = olvasható, 0 = időtúllépés, -1 = hiba */
int hc_wait_readable(hc_socket_t s, int timeout_ms);

/* Pontosan len bájtot olvas; false hiba vagy leállítás esetén. */
bool hc_recv_all(hc_socket_t s, uint8_t *buf, size_t len, volatile bool *stop);

bool hc_send_frame(hc_socket_t s, uint8_t type, uint8_t flags, const void *payload, uint32_t len);
