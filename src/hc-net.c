/*
 * Horton Cam – hálózati réteg (Winsock, TCP)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-net.h"
#include "hc-proto.h"

#include <ws2tcpip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool hc_net_init(void)
{
	WSADATA wsa;
	return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

void hc_net_shutdown(void)
{
	WSACleanup();
}

bool hc_parse_address(const char *text, char *ip_out, size_t ip_out_size, uint16_t *port_out)
{
	if (!text || !ip_out || ip_out_size < INET_ADDRSTRLEN || !port_out)
		return false;

	char buf[64];
	size_t n = strlen(text);
	if (n == 0 || n >= sizeof(buf))
		return false;
	memcpy(buf, text, n + 1);

	/* Csak számjegy, pont és kettőspont engedett (IPv4[:port]). */
	for (size_t i = 0; i < n; i++) {
		char c = buf[i];
		if (!((c >= '0' && c <= '9') || c == '.' || c == ':'))
			return false;
	}

	uint16_t port = HC_DEFAULT_PORT;
	char *colon = strchr(buf, ':');
	if (colon) {
		*colon = '\0';
		const char *p = colon + 1;
		if (*p == '\0' || strlen(p) > 5 || strchr(p, ':'))
			return false;
		unsigned long v = strtoul(p, NULL, 10);
		if (v < 1 || v > 65535)
			return false;
		port = (uint16_t)v;
	}

	struct in_addr addr;
	if (inet_pton(AF_INET, buf, &addr) != 1)
		return false;

	snprintf(ip_out, ip_out_size, "%s", buf);
	*port_out = port;
	return true;
}

hc_socket_t hc_connect(const char *ip, uint16_t port, int timeout_ms, volatile bool *stop)
{
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
	if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1)
		return HC_INVALID_SOCKET;

	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET)
		return HC_INVALID_SOCKET;

	u_long nonblock = 1;
	ioctlsocket(s, FIONBIO, &nonblock);

	int r = connect(s, (struct sockaddr *)&sa, sizeof(sa));
	if (r == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) {
		closesocket(s);
		return HC_INVALID_SOCKET;
	}

	/* 100 ms-os szeletekben várunk, hogy leállításkor (OBS bezárása, beállítás módosítása) azonnal kilépjünk. */
	fd_set wfds, efds;
	r = 0;
	for (int waited = 0; waited < timeout_ms && r == 0; waited += 100) {
		if (stop && *stop)
			break;
		FD_ZERO(&wfds);
		FD_ZERO(&efds);
		FD_SET(s, &wfds);
		FD_SET(s, &efds);
		struct timeval tv = {0, 100 * 1000};
		r = select(0, NULL, &wfds, &efds, &tv);
	}
	if (r <= 0 || FD_ISSET(s, &efds)) {
		closesocket(s);
		return HC_INVALID_SOCKET;
	}

	nonblock = 0;
	ioctlsocket(s, FIONBIO, &nonblock);

	/* Küldési időkorlát: ha a túloldal nem olvas, ne akadjon el a szál (és vele az OBS bezárása). */
	DWORD sndtimeo = 3000;
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&sndtimeo, sizeof(sndtimeo));

	BOOL nodelay = TRUE;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
	int rcvbuf = 4 * 1024 * 1024;
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvbuf, sizeof(rcvbuf));
	return s;
}

void hc_close(hc_socket_t *s)
{
	if (*s != HC_INVALID_SOCKET) {
		shutdown(*s, SD_BOTH);
		closesocket(*s);
		*s = HC_INVALID_SOCKET;
	}
}

int hc_wait_readable(hc_socket_t s, int timeout_ms)
{
	fd_set rfds;
	FD_ZERO(&rfds);
	FD_SET(s, &rfds);
	struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
	int r = select(0, &rfds, NULL, NULL, &tv);
	if (r == SOCKET_ERROR)
		return -1;
	return r > 0 ? 1 : 0;
}

bool hc_recv_all(hc_socket_t s, uint8_t *buf, size_t len, volatile bool *stop)
{
	size_t got = 0;
	int idle_ms = 0;
	while (got < len) {
		if (stop && *stop)
			return false;
		int w = hc_wait_readable(s, 200);
		if (w < 0)
			return false;
		if (w == 0) {
			idle_ms += 200;
			if (idle_ms >= 15000)
				return false; /* egy üzenet közepén elakadt a kapcsolat */
			continue;
		}
		idle_ms = 0;
		size_t want = len - got;
		int chunk = want > (1 << 20) ? (1 << 20) : (int)want;
		int r = recv(s, (char *)buf + got, chunk, 0);
		if (r <= 0)
			return false;
		got += (size_t)r;
	}
	return true;
}

static bool send_all(hc_socket_t s, const uint8_t *data, size_t len)
{
	size_t sent = 0;
	while (sent < len) {
		int r = send(s, (const char *)data + sent, (int)(len - sent), 0);
		if (r <= 0)
			return false;
		sent += (size_t)r;
	}
	return true;
}

bool hc_send_frame(hc_socket_t s, uint8_t type, uint8_t flags, const void *payload, uint32_t len)
{
	if (len > hc_max_payload(type))
		return false;
	uint8_t hdr[HC_HEADER_SIZE] = {type,
				       flags,
				       0,
				       0,
				       (uint8_t)(len >> 24),
				       (uint8_t)(len >> 16),
				       (uint8_t)(len >> 8),
				       (uint8_t)len};
	if (!send_all(s, hdr, sizeof(hdr)))
		return false;
	return len == 0 || send_all(s, (const uint8_t *)payload, len);
}
