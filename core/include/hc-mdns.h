/*
 * Horton Cam mag – a telefonok felderítése (mDNS/DNS-SD, _hortoncam._tcp)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A hálózaton hirdetett Horton Cam telefonok (_hortoncam._tcp) figyelése. */
bool hc_mdns_start(void);
void hc_mdns_stop(void);

struct hc_mdns_hit {
	char ip[46];
	uint16_t port;
};

/*
 * Keresés a TXT rekord alapján:
 *  key = "t":  párosított telefon – a value (16 hex) szerepel-e a telefon napi azonosítói között,
 *  key = "pr": párosítási módban lévő telefon (QR-kód azonosítója).
 * Az összes találatot visszaadja (egy hamis hirdetés nem takarhatja el a valódi telefont).
 */
int hc_mdns_find_all(const char *key, const char *value, struct hc_mdns_hit *out, int max);

/* Egy cím elfelejtése (pl. ha ott nem a várt tanúsítvány jelentkezett). */
void hc_mdns_forget(const char *ip, uint16_t port);

void hc_mdns_refresh(void);

#ifdef __cplusplus
}
#endif
