/*
 * Horton Cam – mDNS/DNS-SD felderítés (Windows DNS Service API, Windows 10 1809+)
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A felderítés csak a telefon CÍMÉT adja; hogy valóban a párosított telefon-e,
 * azt mindig a TLS-tanúsítvány ujjlenyomata dönti el (hc-conn.c).
 * Minden közös állapotot a mutex véd; a függő Windows-kéréseket leállításkor megvárjuk.
 */
#include "hc-mdns.h"

#include <winsock2.h>
#include <windows.h>
#include <windns.h>
#include <ws2tcpip.h>
#include <obs-module.h>
#include <plugin-support.h>
#include <util/threading.h>
#include <util/platform.h>
#include <util/bmem.h>
#include <stdio.h>
#include <string.h>

#define SERVICE_QUERY L"_hortoncam._tcp.local"
#define MAX_ENTRIES 32
#define MAX_RESOLVES 64
#define ENTRY_TTL_NS (24ULL * 3600ULL * 1000000000ULL)
#define REBROWSE_MIN_NS (15ULL * 1000000000ULL)

struct entry {
	bool used;
	wchar_t instance[256];
	char ip[INET_ADDRSTRLEN];
	uint16_t port;
	char t[200]; /* napi azonosítók: 16 hex karakterenként, egymás után */
	char pr[40];
	uint64_t seen_ns;
};

/* Az aszinkron feloldás végéig élő adat: a név saját másolata. */
struct resolve_ctx {
	wchar_t name[256];
	DNS_SERVICE_CANCEL cancel;
	bool active;
};

static struct entry entries[MAX_ENTRIES];
static struct resolve_ctx *resolves[MAX_RESOLVES];
static pthread_mutex_t mutex;
static volatile long mutex_ok;
static DNS_SERVICE_CANCEL browse_cancel;
static bool browsing;
static volatile bool stopping;
static uint64_t last_browse_ns;
static volatile long outstanding; /* futó Windows-visszahívások száma */

static void copy_ascii(char *dst, size_t size, const wchar_t *src)
{
	/* Csak biztonságos karakterek: betű, szám, kötőjel, aláhúzás, pont. */
	size_t j = 0;
	for (size_t i = 0; src && src[i] && j + 1 < size; i++) {
		wchar_t ch = src[i];
		if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9') ||
		    ch == L'-' || ch == L'_' || ch == L'.')
			dst[j++] = (char)ch;
	}
	dst[j] = '\0';
}

static void remove_instance_locked(const wchar_t *name)
{
	for (int i = 0; i < MAX_ENTRIES; i++)
		if (entries[i].used && _wcsicmp(entries[i].instance, name) == 0)
			entries[i].used = false;
}

static void store_instance(PDNS_SERVICE_INSTANCE inst)
{
	if (!inst || !inst->ip4Address || !inst->pszInstanceName)
		return;
	struct entry e;
	memset(&e, 0, sizeof(e));
	e.used = true;
	wcsncpy_s(e.instance, 256, inst->pszInstanceName, _TRUNCATE);
	struct in_addr a;
	a.s_addr = *inst->ip4Address;
	inet_ntop(AF_INET, &a, e.ip, sizeof(e.ip));
	e.port = inst->wPort;
	for (DWORD i = 0; i < inst->dwPropertyCount; i++) {
		const wchar_t *k = inst->keys[i];
		const wchar_t *v = inst->values[i];
		if (!k || !v)
			continue;
		if (wcscmp(k, L"t") == 0)
			copy_ascii(e.t, sizeof(e.t), v);
		else if (wcscmp(k, L"pr") == 0)
			copy_ascii(e.pr, sizeof(e.pr), v);
	}
	e.seen_ns = os_gettime_ns();

	pthread_mutex_lock(&mutex);
	int slot = -1, oldest = 0;
	for (int i = 0; i < MAX_ENTRIES; i++) {
		if (entries[i].used && wcscmp(entries[i].instance, e.instance) == 0) {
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
	pthread_mutex_unlock(&mutex);
}

static void WINAPI resolve_done(DWORD status, PVOID ctx, PDNS_SERVICE_INSTANCE inst)
{
	struct resolve_ctx *rc = ctx;
	if (status == ERROR_SUCCESS && inst && !stopping)
		store_instance(inst);
	if (inst)
		DnsServiceFreeInstance(inst);
	pthread_mutex_lock(&mutex);
	for (int i = 0; i < MAX_RESOLVES; i++)
		if (resolves[i] == rc)
			resolves[i] = NULL;
	pthread_mutex_unlock(&mutex);
	bfree(rc);
	os_atomic_dec_long(&outstanding);
}

static void resolve_name(const wchar_t *name)
{
	struct resolve_ctx *rc = bzalloc(sizeof(*rc));
	wcsncpy_s(rc->name, 256, name, _TRUNCATE);

	pthread_mutex_lock(&mutex);
	int slot = -1;
	for (int i = 0; i < MAX_RESOLVES && slot < 0; i++)
		if (!resolves[i])
			slot = i;
	if (slot >= 0)
		resolves[slot] = rc;
	pthread_mutex_unlock(&mutex);
	if (slot < 0) {
		bfree(rc); /* túl sok egyszerre (pl. elárasztás): ezt kihagyjuk */
		return;
	}

	DNS_SERVICE_RESOLVE_REQUEST req = {0};
	req.Version = DNS_QUERY_REQUEST_VERSION1;
	req.InterfaceIndex = 0;
	req.QueryName = rc->name;
	req.pResolveCompletionCallback = resolve_done;
	req.pQueryContext = rc;
	os_atomic_inc_long(&outstanding);
	if (DnsServiceResolve(&req, &rc->cancel) != DNS_REQUEST_PENDING) {
		/* nem indult el: a visszahívás sem fog lefutni */
		pthread_mutex_lock(&mutex);
		resolves[slot] = NULL;
		pthread_mutex_unlock(&mutex);
		bfree(rc);
		os_atomic_dec_long(&outstanding);
		return;
	}
	pthread_mutex_lock(&mutex);
	if (resolves[slot] == rc)
		rc->active = true;
	pthread_mutex_unlock(&mutex);
}

static void WINAPI browse_cb(DWORD status, PVOID ctx, PDNS_RECORD records)
{
	UNUSED_PARAMETER(ctx);
	if (status == ERROR_SUCCESS && !stopping) {
		for (PDNS_RECORD r = records; r; r = r->pNext) {
			if (r->wType != DNS_TYPE_PTR || !r->Data.PTR.pNameHost)
				continue;
			if (r->dwTtl == 0) {
				/* „Viszlát” üzenet: a telefon leállt, töröljük. */
				pthread_mutex_lock(&mutex);
				remove_instance_locked(r->Data.PTR.pNameHost);
				pthread_mutex_unlock(&mutex);
			} else {
				resolve_name(r->Data.PTR.pNameHost);
			}
		}
	}
	if (records)
		DnsRecordListFree(records, DnsFreeRecordList);
}

static void ensure_mutex(void)
{
	if (os_atomic_load_long(&mutex_ok))
		return;
	pthread_mutex_init(&mutex, NULL);
	os_atomic_set_long(&mutex_ok, 1);
}

bool hc_mdns_start(void)
{
	ensure_mutex(); /* első hívás: a modul betöltésekor, egy szálon */
	pthread_mutex_lock(&mutex);
	if (browsing) {
		pthread_mutex_unlock(&mutex);
		return true;
	}
	stopping = false;
	DNS_SERVICE_BROWSE_REQUEST req = {0};
	req.Version = DNS_QUERY_REQUEST_VERSION1;
	req.InterfaceIndex = 0;
	req.QueryName = SERVICE_QUERY;
	req.pBrowseCallback = browse_cb;
	req.pQueryContext = NULL;
	DNS_STATUS s = DnsServiceBrowse(&req, &browse_cancel);
	browsing = (s == DNS_REQUEST_PENDING);
	last_browse_ns = os_gettime_ns();
	pthread_mutex_unlock(&mutex);
	if (!browsing)
		obs_log(LOG_WARNING, "mDNS-felderítés nem indult (%ld) – kézi cím megadása szükséges", (long)s);
	return browsing;
}

void hc_mdns_stop(void)
{
	if (!os_atomic_load_long(&mutex_ok))
		return;
	stopping = true;
	/* A visszavonásokat a zár NÉLKÜL hívjuk (a visszahívás ugyanezt a zárat kéri). */
	DNS_SERVICE_CANCEL bc;
	bool had_browse = false;
	DNS_SERVICE_CANCEL rcs[MAX_RESOLVES];
	int nrc = 0;
	pthread_mutex_lock(&mutex);
	if (browsing) {
		bc = browse_cancel;
		had_browse = true;
		browsing = false;
	}
	for (int i = 0; i < MAX_RESOLVES; i++)
		if (resolves[i] && resolves[i]->active)
			rcs[nrc++] = resolves[i]->cancel;
	pthread_mutex_unlock(&mutex);
	if (had_browse)
		DnsServiceBrowseCancel(&bc);
	for (int i = 0; i < nrc; i++)
		DnsServiceResolveCancel(&rcs[i]);
	/* A visszahívások befejezését megvárjuk (legfeljebb 2 mp), hogy kilépéskor ne fussanak a modul után. */
	for (int w = 0; w < 2000 && os_atomic_load_long(&outstanding) > 0; w += 20)
		os_sleep_ms(20);
}

static bool tag_in_list(const char *list, const char *tag)
{
	size_t n = strlen(tag);
	if (n != 16)
		return false;
	for (const char *p = list; strlen(p) >= 16; p += 16)
		if (_strnicmp(p, tag, 16) == 0)
			return true;
	return false;
}

int hc_mdns_find_all(const char *key, const char *value, struct hc_mdns_hit *out, int max)
{
	if (!os_atomic_load_long(&mutex_ok) || !value || !*value || max <= 0)
		return 0;
	int n = 0;
	uint64_t now = os_gettime_ns();
	bool by_tag = strcmp(key, "t") == 0;
	pthread_mutex_lock(&mutex);
	for (int i = 0; i < MAX_ENTRIES && n < max; i++) {
		struct entry *e = &entries[i];
		if (!e->used || now - e->seen_ns > ENTRY_TTL_NS)
			continue;
		bool match = by_tag ? tag_in_list(e->t, value) : (e->pr[0] && strcmp(e->pr, value) == 0);
		if (match) {
			snprintf(out[n].ip, sizeof(out[n].ip), "%s", e->ip);
			out[n].port = e->port;
			n++;
		}
	}
	pthread_mutex_unlock(&mutex);
	return n;
}

void hc_mdns_forget(const char *ip, uint16_t port)
{
	if (!os_atomic_load_long(&mutex_ok))
		return;
	pthread_mutex_lock(&mutex);
	for (int i = 0; i < MAX_ENTRIES; i++)
		if (entries[i].used && entries[i].port == port && strcmp(entries[i].ip, ip) == 0)
			entries[i].used = false;
	pthread_mutex_unlock(&mutex);
}

void hc_mdns_refresh(void)
{
	/* Új keresés indítása (legfeljebb 15 mp-enként), hogy a frissen bekapcsolt telefonok is látszódjanak. */
	static volatile long busy = 0;
	if (!os_atomic_load_long(&mutex_ok))
		return;
	pthread_mutex_lock(&mutex);
	bool too_soon = os_gettime_ns() - last_browse_ns < REBROWSE_MIN_NS;
	pthread_mutex_unlock(&mutex);
	if (too_soon)
		return;
	if (!os_atomic_compare_swap_long(&busy, 0, 1))
		return; /* egy másik forrás szála épp frissít */
	hc_mdns_stop();
	hc_mdns_start();
	os_atomic_set_long(&busy, 0);
}
