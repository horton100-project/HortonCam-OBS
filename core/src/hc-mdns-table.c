/*
 * Horton Cam mag – az mDNS-ben látott telefonok közös táblája
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-mdns-table.h"
#include "hc-platform.h"

#include <stdio.h>
#include <string.h>

struct entry {
	bool used;
	char instance[256];
	char ip[46];
	uint16_t port;
	char t[200]; /* napi azonosítók: 16 hex karakterenként, egymás után */
	char pr[40];
	uint64_t seen_ns;
};

static struct entry entries[HC_MDNS_MAX_ENTRIES];
static hc_mutex mutex = HC_MUTEX_INIT;

void hc_mdns_table_init(void)
{
	hc_mdns_table_clear();
}

/* Csak biztonságos karakterek: betű, szám, kötőjel, aláhúzás, pont. */
static void copy_safe(char *dst, size_t size, const char *src)
{
	size_t j = 0;
	for (size_t i = 0; src && src[i] && j + 1 < size; i++) {
		char ch = src[i];
		if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
		    ch == '_' || ch == '.')
			dst[j++] = ch;
	}
	dst[j] = '\0';
}

/* ASCII kis-nagybetű-független összehasonlítás (az mDNS-nevek így egyeznek). */
static bool name_eq(const char *a, const char *b)
{
	for (; *a && *b; a++, b++) {
		char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
		char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
		if (x != y)
			return false;
	}
	return *a == *b;
}

void hc_mdns_table_store(const char *instance, const char *ip, uint16_t port, const char *t, const char *pr,
			 uint64_t now_ns)
{
	if (!instance || !*instance || !ip || !*ip || strlen(ip) >= sizeof(entries[0].ip))
		return;
	struct entry e;
	memset(&e, 0, sizeof(e));
	e.used = true;
	snprintf(e.instance, sizeof(e.instance), "%s", instance);
	snprintf(e.ip, sizeof(e.ip), "%s", ip);
	e.port = port;
	copy_safe(e.t, sizeof(e.t), t);
	copy_safe(e.pr, sizeof(e.pr), pr);
	e.seen_ns = now_ns;

	hc_mutex_lock(&mutex);
	int slot = -1, oldest = 0;
	for (int i = 0; i < HC_MDNS_MAX_ENTRIES; i++) {
		if (entries[i].used && name_eq(entries[i].instance, e.instance)) {
			slot = i;
			break;
		}
		if (slot < 0 && !entries[i].used)
			slot = i;
		if (entries[i].seen_ns < entries[oldest].seen_ns)
			oldest = i;
	}
	if (slot < 0)
		slot = oldest;
	entries[slot] = e;
	hc_mutex_unlock(&mutex);
}

void hc_mdns_table_remove(const char *instance)
{
	if (!instance)
		return;
	hc_mutex_lock(&mutex);
	for (int i = 0; i < HC_MDNS_MAX_ENTRIES; i++)
		if (entries[i].used && name_eq(entries[i].instance, instance))
			entries[i].used = false;
	hc_mutex_unlock(&mutex);
}

static bool tag_in_list(const char *list, const char *tag)
{
	if (strlen(tag) != 16)
		return false;
	for (const char *p = list; strlen(p) >= 16; p += 16) {
		bool eq = true;
		for (int k = 0; k < 16 && eq; k++) {
			char x = (p[k] >= 'A' && p[k] <= 'Z') ? (char)(p[k] + 32) : p[k];
			char y = (tag[k] >= 'A' && tag[k] <= 'Z') ? (char)(tag[k] + 32) : tag[k];
			eq = x == y;
		}
		if (eq)
			return true;
	}
	return false;
}

int hc_mdns_table_find(const char *key, const char *value, struct hc_mdns_hit *out, int max, uint64_t now_ns)
{
	if (!key || !value || !*value || max <= 0)
		return 0;
	int n = 0;
	bool by_tag = strcmp(key, "t") == 0;
	hc_mutex_lock(&mutex);
	for (int i = 0; i < HC_MDNS_MAX_ENTRIES && n < max; i++) {
		struct entry *e = &entries[i];
		if (!e->used || now_ns - e->seen_ns > HC_MDNS_ENTRY_TTL_NS)
			continue;
		bool match = by_tag ? tag_in_list(e->t, value) : (e->pr[0] && strcmp(e->pr, value) == 0);
		if (match) {
			snprintf(out[n].ip, sizeof(out[n].ip), "%s", e->ip);
			out[n].port = e->port;
			n++;
		}
	}
	hc_mutex_unlock(&mutex);
	return n;
}

void hc_mdns_table_forget(const char *ip, uint16_t port)
{
	if (!ip)
		return;
	hc_mutex_lock(&mutex);
	for (int i = 0; i < HC_MDNS_MAX_ENTRIES; i++)
		if (entries[i].used && entries[i].port == port && strcmp(entries[i].ip, ip) == 0)
			entries[i].used = false;
	hc_mutex_unlock(&mutex);
}

void hc_mdns_table_clear(void)
{
	hc_mutex_lock(&mutex);
	memset(entries, 0, sizeof(entries));
	hc_mutex_unlock(&mutex);
}
