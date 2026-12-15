/*
 * Horton Cam mag – mDNS helyettesítő azokra a rendszerekre, ahol a felderítés még nincs kész
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Linux (Avahi) és macOS (dns_sd) felderítés: következő lépés (docs/TERV.md).
 * Addig a forrás beállításaiban a kézi cím használható.
 */
#include "hc-mdns.h"
#include "hc-platform.h"

bool hc_mdns_start(void)
{
	hc_log(HC_LOG_WARNING, "mDNS-felderítés ezen a rendszeren még nincs – kézi cím megadása szükséges");
	return false;
}

void hc_mdns_stop(void) {}

int hc_mdns_find_all(const char *key, const char *value, struct hc_mdns_hit *out, int max)
{
	(void)key;
	(void)value;
	(void)out;
	(void)max;
	return 0;
}

void hc_mdns_forget(const char *ip, uint16_t port)
{
	(void)ip;
	(void)port;
}

void hc_mdns_refresh(void) {}
