/*
 * Horton Cam mag – mDNS/DNS-SD felderítés Linuxon (Avahi)
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Az Avahi saját szálán (threaded poll) érkeznek a találatok; a közös táblába kerülnek
 * (hc-mdns-table.c). Ha az avahi-daemon nem fut, kézi cím használható.
 */
#include "hc-mdns.h"
#include "../hc-mdns-table.h"
#include "hc-platform.h"

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-common/address.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/strlst.h>
#include <avahi-common/thread-watch.h>

#include <stdio.h>
#include <string.h>

#define SERVICE_TYPE "_hortoncam._tcp"
#define MAX_RESOLVES 64
#define REBROWSE_MIN_NS (15ULL * 1000000000ULL)

static hc_mutex life = HC_MUTEX_INIT; /* start/stop/refresh több szálról */
static AvahiThreadedPoll *tpoll;
static AvahiClient *client;
static AvahiServiceBrowser *browser;
static volatile long resolving; /* függő feloldások (elárasztás ellen korlátozva) */
static uint64_t last_browse_ns;
static bool warned_unavailable; /* az „Avahi nem érhető el” csak egyszer kerüljön a naplóba */

/* A TXT egy kulcsának értéke (legfeljebb size-1 bájt), lezárva; "" ha nincs. */
static void txt_value(AvahiStringList *txt, const char *key, char *out, size_t size)
{
	out[0] = '\0';
	AvahiStringList *item = avahi_string_list_find(txt, key);
	if (!item)
		return;
	char *k = NULL, *v = NULL;
	size_t vlen = 0;
	if (avahi_string_list_get_pair(item, &k, &v, &vlen) == 0 && v) {
		size_t n = vlen < size - 1 ? vlen : size - 1;
		memcpy(out, v, n);
		out[n] = '\0';
	}
	avahi_free(k);
	avahi_free(v);
}

static void resolve_cb(AvahiServiceResolver *r, AvahiIfIndex iface, AvahiProtocol proto, AvahiResolverEvent ev,
		       const char *name, const char *type, const char *domain, const char *host,
		       const AvahiAddress *addr, uint16_t port, AvahiStringList *txt, AvahiLookupResultFlags flags,
		       void *ud)
{
	(void)iface;
	(void)proto;
	(void)type;
	(void)domain;
	(void)host;
	(void)flags;
	(void)ud;
	if (ev == AVAHI_RESOLVER_FOUND && addr && addr->proto == AVAHI_PROTO_INET && name) {
		char ip[AVAHI_ADDRESS_STR_MAX], t[200], pr[40];
		avahi_address_snprint(ip, sizeof(ip), addr);
		txt_value(txt, "t", t, sizeof(t));
		txt_value(txt, "pr", pr, sizeof(pr));
		hc_mdns_table_store(name, ip, port, t, pr, hc_time_ns());
	}
	avahi_service_resolver_free(r);
	hc_atomic_dec(&resolving);
}

static void browse_cb(AvahiServiceBrowser *b, AvahiIfIndex iface, AvahiProtocol proto, AvahiBrowserEvent ev,
		      const char *name, const char *type, const char *domain, AvahiLookupResultFlags flags, void *ud)
{
	(void)b;
	(void)flags;
	(void)ud;
	switch (ev) {
	case AVAHI_BROWSER_NEW:
		if (hc_atomic_inc(&resolving) > MAX_RESOLVES) {
			hc_atomic_dec(&resolving); /* túl sok egyszerre (pl. elárasztás): ezt kihagyjuk */
			break;
		}
		if (!avahi_service_resolver_new(client, iface, proto, name, type, domain, AVAHI_PROTO_INET, 0,
						resolve_cb, NULL))
			hc_atomic_dec(&resolving);
		break;
	case AVAHI_BROWSER_REMOVE:
		/* „Viszlát” üzenet: a telefon leállt, töröljük. */
		hc_mdns_table_remove(name);
		break;
	case AVAHI_BROWSER_FAILURE:
		hc_log(HC_LOG_WARNING, "mDNS-keresés hiba (Avahi): %s",
		       avahi_strerror(avahi_client_errno(client)));
		break;
	default:
		break;
	}
}

static void client_cb(AvahiClient *c, AvahiClientState state, void *ud)
{
	(void)ud;
	if (state == AVAHI_CLIENT_FAILURE)
		hc_log(HC_LOG_WARNING, "Az Avahi-kapcsolat megszakadt: %s – kézi cím használható",
		       avahi_strerror(avahi_client_errno(c)));
}

static bool start_locked(void)
{
	if (tpoll)
		return true;
	tpoll = avahi_threaded_poll_new();
	if (!tpoll)
		return false;
	int err = 0;
	client = avahi_client_new(avahi_threaded_poll_get(tpoll), 0, client_cb, NULL, &err);
	if (!client) {
		if (!warned_unavailable)
			hc_log(HC_LOG_WARNING,
			       "mDNS-felderítés nem indult: az Avahi nem érhető el (%s). Fut az avahi-daemon? Addig kézi cím kell.",
			       avahi_strerror(err));
		warned_unavailable = true;
		avahi_threaded_poll_free(tpoll);
		tpoll = NULL;
		return false;
	}
	browser = avahi_service_browser_new(client, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, SERVICE_TYPE, NULL, 0, browse_cb,
					    NULL);
	if (!browser)
		hc_log(HC_LOG_WARNING, "mDNS-keresés nem indult (Avahi): %s", avahi_strerror(avahi_client_errno(client)));
	last_browse_ns = hc_time_ns();
	if (warned_unavailable)
		hc_log(HC_LOG_INFO, "mDNS-felderítés elindult (Avahi)");
	warned_unavailable = false;
	if (avahi_threaded_poll_start(tpoll) < 0) {
		avahi_client_free(client);
		client = NULL;
		browser = NULL;
		avahi_threaded_poll_free(tpoll);
		tpoll = NULL;
		return false;
	}
	return true;
}

static void stop_locked(void)
{
	if (!tpoll)
		return;
	avahi_threaded_poll_stop(tpoll); /* utána már nem fut visszahívás */
	avahi_client_free(client);       /* a keresőt és a függő feloldásokat is felszabadítja */
	client = NULL;
	browser = NULL;
	avahi_threaded_poll_free(tpoll);
	tpoll = NULL;
	hc_atomic_set(&resolving, 0);
}

bool hc_mdns_start(void)
{
	hc_mutex_lock(&life);
	bool ok = start_locked();
	hc_mutex_unlock(&life);
	return ok;
}

void hc_mdns_stop(void)
{
	hc_mutex_lock(&life);
	stop_locked();
	hc_mutex_unlock(&life);
}

int hc_mdns_find_all(const char *key, const char *value, struct hc_mdns_hit *out, int max)
{
	return hc_mdns_table_find(key, value, out, max, hc_time_ns());
}

void hc_mdns_forget(const char *ip, uint16_t port)
{
	hc_mdns_table_forget(ip, port);
}

void hc_mdns_refresh(void)
{
	/* Új keresés (legfeljebb 15 mp-enként), hogy a frissen bekapcsolt telefonok is látszódjanak.
	 * Ha az Avahi korábban nem volt elérhető, most újra megpróbáljuk. */
	hc_mutex_lock(&life);
	if (hc_time_ns() - last_browse_ns >= REBROWSE_MIN_NS) {
		last_browse_ns = hc_time_ns();
		if (!tpoll) {
			start_locked();
		} else {
			avahi_threaded_poll_lock(tpoll);
			if (browser)
				avahi_service_browser_free(browser);
			browser = avahi_service_browser_new(client, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, SERVICE_TYPE, NULL,
							    0, browse_cb, NULL);
			avahi_threaded_poll_unlock(tpoll);
		}
	}
	hc_mutex_unlock(&life);
}
