/*
 * Horton Cam mag – az mDNS-ben látott telefonok közös táblája (minden platform ezt tölti)
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A felderítés csak a telefon CÍMÉT adja; hogy valóban a párosított telefon-e, azt mindig a
 * TLS-tanúsítvány ujjlenyomata dönti el (hc-conn.c).
 */
#pragma once

#include "hc-mdns.h"

#include <stdbool.h>
#include <stdint.h>

#define HC_MDNS_MAX_ENTRIES 32
#define HC_MDNS_ENTRY_TTL_NS (24ULL * 3600ULL * 1000000000ULL)

void hc_mdns_table_init(void);
/* Egy feloldott hirdetés. instance: UTF-8 példánynév; t / pr: a TXT értékei (NULL = nincs).
 * A szövegeket megtisztítja (csak [A-Za-z0-9._-]). */
void hc_mdns_table_store(const char *instance, const char *ip, uint16_t port, const char *t, const char *pr,
			 uint64_t now_ns);
/* „Viszlát” üzenet: a példány törlése. */
void hc_mdns_table_remove(const char *instance);
int hc_mdns_table_find(const char *key, const char *value, struct hc_mdns_hit *out, int max, uint64_t now_ns);
void hc_mdns_table_forget(const char *ip, uint16_t port);
void hc_mdns_table_clear(void);
