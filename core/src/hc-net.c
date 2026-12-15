/*
 * Horton Cam mag – hálózati réteg (TCP; Windows: Winsock, POSIX: BSD socket)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "hc-net.h"
#include "hc-proto.h"

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define SOCK_FAILED(r) ((r) == SOCKET_ERROR)
#define LAST_WOULD_BLOCK() (WSAGetLastError() == WSAEWOULDBLOCK)
#define CONNECT_IN_PROGRESS() (WSAGetLastError() == WSAEWOULDBLOCK)
#define CLOSE_SOCKET closesocket
#define SHUT_BOTH SD_BOTH
#else
#define SOCK_FAILED(r) ((r) < 0)
#define LAST_WOULD_BLOCK() (errno == EAGAIN || errno == EWOULDBLOCK)
#define CONNECT_IN_PROGRESS() (errno == EINPROGRESS)
#define CLOSE_SOCKET close
#define SHUT_BOTH SHUT_RDWR
#endif

#if defined(MSG_NOSIGNAL)
#define SEND_FLAGS MSG_NOSIGNAL /* Linux: bontott kapcsolatnál ne jöjjön SIGPIPE */
#else
#define SEND_FLAGS 0
#endif

bool hc_net_init(void)
{
#ifdef _WIN32
	WSADATA wsa;
	return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
	return true;
#endif
}

void hc_net_shutdown(void)
{
#ifdef _WIN32
	WSACleanup();
#endif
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

bool hc_sock_set_nonblock(hc_socket_t s, bool on)
{
#ifdef _WIN32
	u_long v = on ? 1 : 0;
	return ioctlsocket(s, FIONBIO, &v) == 0;
#else
	int fl = fcntl(s, F_GETFL, 0);
	if (fl < 0)
		return false;
	return fcntl(s, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) == 0;
#endif
}

/* Írhatóvá válás (kapcsolódás vége) várása; 1 = kész, 0 = még nem, -1 = hiba. */
static int wait_connect(hc_socket_t s, int timeout_ms)
{
#ifdef _WIN32
	fd_set wfds, efds;
	FD_ZERO(&wfds);
	FD_ZERO(&efds);
	FD_SET(s, &wfds);
	FD_SET(s, &efds);
	struct timeval tv = {0, timeout_ms * 1000};
	int r = select(0, NULL, &wfds, &efds, &tv);
	if (r < 0 || (r > 0 && FD_ISSET(s, &efds)))
		return -1;
	return r > 0 ? 1 : 0;
#else
	struct pollfd p = {s, POLLOUT, 0};
	int r = poll(&p, 1, timeout_ms);
	if (r < 0)
		return errno == EINTR ? 0 : -1;
	if (r == 0)
		return 0;
	int err = 0;
	socklen_t el = sizeof(err);
	if ((p.revents & (POLLERR | POLLHUP | POLLNVAL)) || getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el) != 0 ||
	    err != 0)
		return -1;
	return 1;
#endif
}

hc_socket_t hc_connect(const char *ip, uint16_t port, int timeout_ms, volatile bool *stop)
{
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
	if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1)
		return HC_INVALID_SOCKET;

#if defined(SOCK_CLOEXEC)
	hc_socket_t s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
#else
	hc_socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#endif
	if (s == HC_INVALID_SOCKET)
		return HC_INVALID_SOCKET;
#if defined(SO_NOSIGPIPE)
	int nosig = 1; /* macOS: bontott kapcsolatnál ne jöjjön SIGPIPE */
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#endif

	hc_sock_set_nonblock(s, true);
	int r = connect(s, (struct sockaddr *)&sa, sizeof(sa));
	if (SOCK_FAILED(r) && !CONNECT_IN_PROGRESS()) {
		CLOSE_SOCKET(s);
		return HC_INVALID_SOCKET;
	}

	/* 100 ms-os szeletekben várunk, hogy leállításkor (OBS bezárása, beállítás módosítása) azonnal kilépjünk. */
	int w = SOCK_FAILED(r) ? 0 : 1;
	for (int waited = 0; waited < timeout_ms && w == 0; waited += 100) {
		if (stop && *stop)
			break;
		w = wait_connect(s, 100);
	}
	if (w <= 0) {
		CLOSE_SOCKET(s);
		return HC_INVALID_SOCKET;
	}
	hc_sock_set_nonblock(s, false);

	/* Küldési időkorlát: ha a túloldal nem olvas, ne akadjon el a szál (és vele az OBS bezárása). */
#ifdef _WIN32
	DWORD sndtimeo = 3000;
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&sndtimeo, sizeof(sndtimeo));
	BOOL nodelay = TRUE;
#else
	struct timeval sndtimeo = {3, 0};
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &sndtimeo, sizeof(sndtimeo));
	int nodelay = 1;
#endif
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
	int rcvbuf = 4 * 1024 * 1024;
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvbuf, sizeof(rcvbuf));
	return s;
}

void hc_close(hc_socket_t *s)
{
	if (*s != HC_INVALID_SOCKET) {
		shutdown(*s, SHUT_BOTH);
		CLOSE_SOCKET(*s);
		*s = HC_INVALID_SOCKET;
	}
}

int hc_wait_readable(hc_socket_t s, int timeout_ms)
{
#ifdef _WIN32
	fd_set rfds;
	FD_ZERO(&rfds);
	FD_SET(s, &rfds);
	struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
	int r = select(0, &rfds, NULL, NULL, &tv);
	if (r == SOCKET_ERROR)
		return -1;
	return r > 0 ? 1 : 0;
#else
	/* poll: nincs FD_SETSIZE-korlát (nagy fájlleíró-számnál a select memóriát írna felül). */
	struct pollfd p = {s, POLLIN, 0};
	int r = poll(&p, 1, timeout_ms);
	if (r < 0)
		return errno == EINTR ? 0 : -1;
	if (r == 0)
		return 0;
	if (p.revents & POLLNVAL)
		return -1;
	return 1; /* POLLIN vagy POLLHUP/POLLERR: a recv dönti el */
#endif
}

int hc_wait_writable(hc_socket_t s, int timeout_ms)
{
#ifdef _WIN32
	fd_set wfds, efds;
	FD_ZERO(&wfds);
	FD_ZERO(&efds);
	FD_SET(s, &wfds);
	FD_SET(s, &efds);
	struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
	int r = select(0, NULL, &wfds, &efds, &tv);
	if (r == SOCKET_ERROR || (r > 0 && FD_ISSET(s, &efds)))
		return -1;
	return r > 0 ? 1 : 0;
#else
	struct pollfd p = {s, POLLOUT, 0};
	int r = poll(&p, 1, timeout_ms);
	if (r < 0)
		return errno == EINTR ? 0 : -1;
	if (r == 0)
		return 0;
	if (p.revents & (POLLERR | POLLNVAL))
		return -1;
	return 1;
#endif
}

int hc_sock_send(hc_socket_t s, const uint8_t *buf, size_t len)
{
	int n = (int)(len > 0x7FFFFFFF ? 0x7FFFFFFF : len);
	int r = (int)send(s, (const char *)buf, n, SEND_FLAGS);
	if (SOCK_FAILED(r))
		return LAST_WOULD_BLOCK() ? HC_IO_WOULD_BLOCK : HC_IO_ERROR;
	return r;
}

int hc_sock_recv(hc_socket_t s, uint8_t *buf, size_t len)
{
	int n = (int)(len > 0x7FFFFFFF ? 0x7FFFFFFF : len);
	int r = (int)recv(s, (char *)buf, n, 0);
	if (SOCK_FAILED(r))
		return LAST_WOULD_BLOCK() ? HC_IO_WOULD_BLOCK : HC_IO_ERROR;
	return r;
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
		size_t chunk = want > (1u << 20) ? (1u << 20) : want;
		int r = hc_sock_recv(s, buf + got, chunk);
		if (r == HC_IO_WOULD_BLOCK)
			continue;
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
		int r = hc_sock_send(s, data + sent, len - sent);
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
