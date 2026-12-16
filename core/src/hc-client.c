/*
 * Horton Cam mag – egy telefon kapcsolata: párosítás (QR), titkosított kapcsolat, kép fogadása és dekódolása
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Biztonság: kölcsönös TLS 1.3. A telefon tanúsítványát a QR-kódos párosításkor rögzített
 * ujjlenyomattal ellenőrizzük (docs/PROTOKOLL.md). Titkosítatlan kapcsolat nincs.
 */
#include "hc-client.h"
#include "hc-conn.h"
#include "hc-mdns.h"
#include "hc-pair.h"
#include "hc-platform.h"
#include "hc-proto.h"
#include "hc-util.h"

#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAIRING_TTL_NS (5ULL * 60ULL * 1000000000ULL)
#define MAX_HITS 4
#define MAX_PAIR_HITS 16
#define PAIR_REPLY_WAIT_MS 4000

struct hc_client {
	const struct hc_identity *id;
	struct hc_client_callbacks cb;
	char app[64];

	hc_mutex mutex;
	hc_mutex life_mx; /* hc_client_update / destroy sorosítása (több szálról is hívhatják) */
	struct hc_client_settings settings;

	hc_thread thread;
	bool thread_active;
	volatile bool stop;

	/* párosítás: QR-kód csak kérésre (új forrás / „Párosítás indítása” gomb), 5 percig */
	volatile bool pair_request;
	/* párosítási munkamenet (csak a szál használja) */
	bool pairing_active;
	uint8_t pair_id[HC_PAIR_ID_LEN];
	uint8_t pair_secret[HC_PAIR_SECRET_LEN];
	uint64_t pair_created_ns;
	bool pair_wait_logged; /* „várakozás a jóváhagyásra” csak egyszer kerüljön a naplóba */
	/* ebben a párosításban már sikertelen címek: a következő körben a sor végére kerülnek
	 * (hamis hirdetések ne tarthassák fel a valódi telefont) */
	struct hc_mdns_hit pair_failed[MAX_PAIR_HITS];
	int pair_failed_count;

	hc_decoder *dec;
	uint8_t *rx;
	size_t rx_cap;
	uint8_t *codec_config;
	size_t codec_config_size;
	uint8_t *pkt;
	size_t pkt_cap;
	bool got_keyframe;

	uint64_t frames_decoded;
	uint64_t last_stats_ns;
	double rtt_ms;
	/* a telefon által jelentett eldobott képkockák (torlódás-figyelmeztetéshez; csak a szál használja) */
	long long last_dropped;
	bool congestion_warned;

	/* képirány (mutex védi: cfg_view, view_dirty, view_init) */
	struct hc_view cfg_view;
	bool view_dirty;
	bool view_init;
	/* készenlét: senki nem nézi a képet, a telefon ne közvetítsen (hc_client_set_idle) */
	volatile long idle;
	volatile long connected; /* titkosított kapcsolat él a telefonnal */
	/* a kirajzoláshoz (a telefon által jelentett tényleges érték) */
	volatile long r_rot;
	volatile long r_flip_h;
	volatile long r_flip_v;

	/* fény: amit a telefon jelentett (mutex védi) */
	int light_max;
	char light_kind[16];

	/* a telefon kamerái a HELLO-ból (mutex védi) */
	struct hc_cam cams[HC_MAX_CAMS];
	int cam_count;

	/* hővédelem (mutex védi: thermal_text) */
	int thermal_step;
	char thermal_text[128];

	/* a telefont egy másik kliens használja (mutex védi) */
	bool in_use_elsewhere;

	/* Az utolsó cím, ahol a párosított telefon elérhető volt (csak a szál használja): párosítás után és
	 * újrakapcsolódáskor ezt próbáljuk először, nem várunk a felderítés következő körére.
	 * Biztonsági szempontból közömbös: a telefont mindig a tanúsítványa azonosítja. */
	bool have_last_good;
	uint8_t last_good_fp[32];
	struct hc_mdns_hit last_good;
};

/* ------------------------------------------------------------------ egy telefon = egy kliens
 * A telefon ugyanattól a géptől mindig az újabb kapcsolatot fogadja el. Ha két forrás ugyanahhoz a
 * telefonhoz van párosítva, folyamatosan kiütnék egymást – ezért a programon belül egy telefont
 * egyszerre csak egy kliens használhat. */

#define MAX_CLAIMS 64
static hc_mutex claim_mx = HC_MUTEX_INIT;
static const hc_client *claim_owner[MAX_CLAIMS];
static uint8_t claim_fp[MAX_CLAIMS][32];

/* true: ez a kliens használhatja a telefont (megszerezte vagy már az övé). */
static bool claim_phone(const hc_client *c, const uint8_t fp[32])
{
	bool ok = true;
	int free_slot = -1, mine = -1;
	hc_mutex_lock(&claim_mx);
	for (int i = 0; i < MAX_CLAIMS; i++) {
		if (!claim_owner[i]) {
			if (free_slot < 0)
				free_slot = i;
		} else if (memcmp(claim_fp[i], fp, 32) == 0) {
			if (claim_owner[i] == c)
				mine = i;
			else
				ok = false;
		}
	}
	if (ok && mine < 0) {
		if (free_slot >= 0) {
			claim_owner[free_slot] = c;
			memcpy(claim_fp[free_slot], fp, 32);
		} else {
			ok = false; /* 64 egyidejű telefon felett: nem kapcsolódunk */
		}
	}
	hc_mutex_unlock(&claim_mx);
	return ok;
}

/* Sikeres (újra)párosítás után a telefon ehhez a klienshez kerül: a felhasználó itt párosította.
 * Az előző gazda a következő próbálkozásnál „másik forrás használja” állapotba kerül. */
static void take_phone(const hc_client *c, const uint8_t fp[32])
{
	hc_mutex_lock(&claim_mx);
	int free_slot = -1;
	for (int i = 0; i < MAX_CLAIMS; i++) {
		if (claim_owner[i] && (claim_owner[i] == c || memcmp(claim_fp[i], fp, 32) == 0))
			claim_owner[i] = NULL;
		if (!claim_owner[i] && free_slot < 0)
			free_slot = i;
	}
	if (free_slot >= 0) {
		claim_owner[free_slot] = c;
		memcpy(claim_fp[free_slot], fp, 32);
	}
	hc_mutex_unlock(&claim_mx);
}

static void release_phone(const hc_client *c)
{
	hc_mutex_lock(&claim_mx);
	for (int i = 0; i < MAX_CLAIMS; i++)
		if (claim_owner[i] == c)
			claim_owner[i] = NULL;
	hc_mutex_unlock(&claim_mx);
}

static void set_in_use_elsewhere(hc_client *c, bool v, const char *name)
{
	hc_mutex_lock(&c->mutex);
	bool changed = c->in_use_elsewhere != v;
	c->in_use_elsewhere = v;
	hc_mutex_unlock(&c->mutex);
	if (changed && v)
		hc_log(HC_LOG_WARNING,
		       "%s: ezt a telefont egy másik Horton Cam forrás már használja – ez a forrás nem kapcsolódik "
		       "(egy telefon egyszerre egy forrásban lehet)",
		       name);
	else if (changed)
		hc_log(HC_LOG_INFO, "%s: a telefon felszabadult, ez a forrás veszi át", name);
}

/* ------------------------------------------------------------------ segédek */

static const char *tr(hc_client *c, const char *key)
{
	const char *t = c->cb.text ? c->cb.text(c->cb.ctx, key) : NULL;
	return t ? t : key;
}

static bool ensure_cap(uint8_t **buf, size_t *cap, size_t need)
{
	if (need <= *cap)
		return true;
	size_t n = need + need / 4;
	uint8_t *p = realloc(*buf, n);
	if (!p)
		return false;
	*buf = p;
	*cap = n;
	return true;
}

bool hc_view_mode_valid(long long m)
{
	return m == HC_VIEW_AUTO || m == 0 || m == 90 || m == 180 || m == 270;
}

bool hc_cam_id_valid(const char *s)
{
	if (!s || !*s || strlen(s) >= 16)
		return false;
	for (; *s; s++)
		if (*s < '0' || *s > '9')
			return false;
	return true;
}

/* ---- JSON (jansson): hiányzó vagy rossz típusú mező = üres/0/hamis */

static const char *j_str(const json_t *o, const char *k)
{
	const json_t *v = json_object_get(o, k);
	return json_is_string(v) ? json_string_value(v) : "";
}

static long long j_int(const json_t *o, const char *k)
{
	const json_t *v = json_object_get(o, k);
	if (json_is_integer(v))
		return (long long)json_integer_value(v);
	if (json_is_real(v)) {
		double d = json_real_value(v);
		return (d > -9.2e18 && d < 9.2e18) ? (long long)d : 0;
	}
	return 0;
}

static double j_dbl(const json_t *o, const char *k)
{
	const json_t *v = json_object_get(o, k);
	return json_is_number(v) ? json_number_value(v) : 0.0;
}

static bool j_bool(const json_t *o, const char *k)
{
	return json_is_true(json_object_get(o, k));
}

static bool j_has_num(const json_t *o, const char *k)
{
	return json_is_number(json_object_get(o, k));
}

static json_t *parse_json(const uint8_t *p, uint32_t len)
{
	json_error_t err;
	json_t *d = json_loadb((const char *)p, len, JSON_REJECT_DUPLICATES, &err);
	if (d && !json_is_object(d)) {
		json_decref(d);
		return NULL;
	}
	return d;
}

static void send_json(struct hc_conn *conn, uint8_t type, json_t *data)
{
	char *json = json_dumps(data, JSON_COMPACT);
	if (!json)
		return;
	size_t len = strlen(json);
	if (len <= HC_MAX_OTHER_PAYLOAD)
		hc_conn_send_frame(conn, type, 0, json, (uint32_t)len);
	free(json);
}

static void send_config(struct hc_conn *conn, const struct hc_client_settings *st, bool pause)
{
	json_t *d = json_object();
	/* Készenlét: a régi telefon-app nem ismeri, figyelmen kívül hagyja (és közvetít). */
	json_object_set_new(d, "pause", json_boolean(pause));
	/* A kamerát a telefon tárolja; váltás: CONTROL. */
	json_object_set_new(d, "width", json_integer(st->width));
	json_object_set_new(d, "height", json_integer(st->height));
	json_object_set_new(d, "fps", json_integer(st->fps));
	json_object_set_new(d, "codec", json_string(st->codec));
	json_object_set_new(d, "bitrate", json_integer((json_int_t)st->bitrate_mbps * 1000000));
	send_json(conn, HC_MSG_CONFIG, d);
	json_decref(d);
}

static void send_pause(struct hc_conn *conn, bool pause)
{
	const char *msg = pause ? "{\"pause\":true}" : "{\"pause\":false}";
	hc_conn_send_frame(conn, HC_MSG_CONTROL, 0, msg, (uint32_t)strlen(msg));
}

static void request_keyframe(struct hc_conn *conn)
{
	static const char msg[] = "{\"keyframe\":true}";
	hc_conn_send_frame(conn, HC_MSG_CONTROL, 0, msg, (uint32_t)(sizeof(msg) - 1));
}

/* Egy teljes üzenet beolvasása; false = bontani kell. */
static bool read_message(hc_client *c, struct hc_conn *conn, uint8_t *type, uint8_t *flags, uint32_t *len)
{
	uint8_t hdr[HC_HEADER_SIZE];
	if (!hc_conn_read(conn, hdr, sizeof(hdr), &c->stop))
		return false;
	*type = hdr[0];
	*flags = hdr[1];
	*len = ((uint32_t)hdr[4] << 24) | ((uint32_t)hdr[5] << 16) | ((uint32_t)hdr[6] << 8) | hdr[7];
	if (*len > hc_max_payload(*type)) {
		hc_log(HC_LOG_ERROR, "Túl nagy üzenet (típus 0x%02x, %u bájt) – kapcsolat bontva", *type, *len);
		return false;
	}
	if (!ensure_cap(&c->rx, &c->rx_cap, (size_t)*len + 1))
		return false;
	return *len == 0 || hc_conn_read(conn, c->rx, *len, &c->stop);
}

/* ------------------------------------------------------------------ QR / párosítás */

static void show_pairing_qr(hc_client *c)
{
	char host[64];
	hc_computer_name(host, sizeof(host));
	char url[HC_PAIR_URL_MAX];
	if (hc_pair_url(c->pair_id, c->id->fingerprint, c->pair_secret, host, url, sizeof(url)) && c->cb.qr_show)
		c->cb.qr_show(c->cb.ctx, url);
	/* A titkot tartalmazó szöveget azonnal töröljük a memóriából. */
	hc_secure_zero(url, sizeof(url));
}

static void start_pairing(hc_client *c)
{
	if (!hc_random(c->pair_id, sizeof(c->pair_id)) || !hc_random(c->pair_secret, sizeof(c->pair_secret))) {
		/* Véletlen titok nélkül nincs párosítás (kitalálható QR-kód lenne). */
		hc_secure_zero(c->pair_secret, sizeof(c->pair_secret));
		hc_log(HC_LOG_ERROR, "A rendszer véletlenszám-forrása nem működik – a párosítás nem indítható");
		return;
	}
	c->pair_created_ns = hc_time_ns();
	c->pairing_active = true;
	c->pair_wait_logged = false;
	c->pair_failed_count = 0;
	show_pairing_qr(c);
	const uint8_t *f = c->id->fingerprint;
	hc_log(HC_LOG_INFO,
	       "Párosításra vár: olvasd be a QR-kódot a Horton Cam apppal (5 percig érvényes). "
	       "Gépazonosító: %02x%02x %02x%02x",
	       f[0], f[1], f[2], f[3]);
}

static void end_pairing(hc_client *c)
{
	hc_secure_zero(c->pair_secret, sizeof(c->pair_secret));
	bool was_showing = c->pairing_active;
	c->pairing_active = false;
	if (c->cb.qr_hide)
		c->cb.qr_hide(c->cb.ctx, was_showing); /* a régi (már érvénytelen) QR-kód ne maradjon a képen */
}

static void clear_picture(hc_client *c)
{
	if (c->cb.clear)
		c->cb.clear(c->cb.ctx);
}

/* A sikeres párosítás eredményét a gazdaprogram menti; a futó kapcsolat innen már ezzel dolgozik. */
static void save_pairing(hc_client *c, const uint8_t fp[32], const char *name)
{
	take_phone(c, fp);
	if (c->cb.paired)
		c->cb.paired(c->cb.ctx, fp, name);

	hc_mutex_lock(&c->mutex);
	c->settings.paired = true;
	memcpy(c->settings.fp, fp, 32);
	hc_to_hex(fp, 8, c->settings.id_hex);
	snprintf(c->settings.name, sizeof(c->settings.name), "%s", name);
	hc_mutex_unlock(&c->mutex);
}

static void mark_pair_failed(hc_client *c, const char *ip, uint16_t port)
{
	for (int i = 0; i < c->pair_failed_count; i++)
		if (c->pair_failed[i].port == port && strcmp(c->pair_failed[i].ip, ip) == 0)
			return;
	if (c->pair_failed_count < MAX_PAIR_HITS) {
		struct hc_mdns_hit *h = &c->pair_failed[c->pair_failed_count++];
		snprintf(h->ip, sizeof(h->ip), "%s", ip);
		h->port = port;
	}
}

static bool pair_failed_before(const hc_client *c, const struct hc_mdns_hit *h)
{
	for (int i = 0; i < c->pair_failed_count; i++)
		if (c->pair_failed[i].port == h->port && strcmp(c->pair_failed[i].ip, h->ip) == 0)
			return true;
	return false;
}

/* Véletlen sorrend, a már sikertelen címek a végére. */
static void order_pair_hits(const hc_client *c, struct hc_mdns_hit *hits, int n)
{
	for (int i = n - 1; i > 0; i--) {
		uint32_t r = 0;
		hc_random((uint8_t *)&r, sizeof(r));
		int j = (int)(r % (uint32_t)(i + 1));
		struct hc_mdns_hit t = hits[i];
		hits[i] = hits[j];
		hits[j] = t;
	}
	int k = 0;
	for (int i = 0; i < n; i++) {
		if (!pair_failed_before(c, &hits[i])) {
			struct hc_mdns_hit t = hits[k];
			hits[k] = hits[i];
			hits[i] = t;
			k++;
		}
	}
}

static void remember_address(hc_client *c, const uint8_t fp[32], const char *ip, uint16_t port)
{
	memcpy(c->last_good_fp, fp, 32);
	size_t n = strnlen(ip, sizeof(c->last_good.ip) - 1);
	memcpy(c->last_good.ip, ip, n);
	c->last_good.ip[n] = '\0';
	c->last_good.port = port;
	c->have_last_good = true;
}

static bool try_pair(hc_client *c, const char *ip, uint16_t port)
{
	struct hc_conn conn;
	if (!hc_conn_open(&conn, c->id, ip, port, NULL, &c->stop)) {
		mark_pair_failed(c, ip, port);
		return false;
	}

	bool ok = false;
	uint8_t proof[32], expect[32];
	if (hc_pair_proof(c->pair_secret, HC_PAIR_LABEL_PC, c->pair_id, c->id->fingerprint, conn.peer_fp, proof) &&
	    hc_conn_send_frame(&conn, HC_MSG_PAIR_PROOF, 0, proof, 32)) {
		uint8_t type, flags;
		uint32_t len;
		int w = 0;
		for (int waited = 0; waited < PAIR_REPLY_WAIT_MS && w == 0 && !c->stop; waited += 200)
			w = hc_conn_wait(&conn, 200); /* megszakítható várakozás (leállítás, beállítás módosítása) */
		bool got = w == 1 && read_message(c, &conn, &type, &flags, &len);
		if (!got || type != HC_MSG_PAIR_OK) {
			/* Nincs párosító válasz: a telefonon még nyitva a jóváhagyó ablak (válasz nélkül zár),
			 * vagy a telefon (régebbi app) ezt a gépet már párosítottnak tekinti, és közvetítést kezd.
			 * Ez nem támadás és nem hiba – újrapróbáljuk. */
			if (!c->pair_wait_logged) {
				hc_log(HC_LOG_INFO, "Várakozás a telefon jóváhagyására (a telefonon: „Párosítás” gomb)");
				c->pair_wait_logged = true;
			}
		} else if (len >= 32 && len <= 32 + 512 &&
			   hc_pair_proof(c->pair_secret, HC_PAIR_LABEL_PHONE, c->pair_id, conn.peer_fp,
					 c->id->fingerprint, expect) &&
			   hc_ct_equal(expect, c->rx, 32)) {
			char name[64] = "Android";
			json_t *d = parse_json(c->rx + 32, len - 32);
			if (d) {
				const char *n = j_str(d, "name");
				if (*n)
					hc_clean_str(name, sizeof(name), n);
				json_decref(d);
			}
			save_pairing(c, conn.peer_fp, name);
			remember_address(c, conn.peer_fp, ip, port);
			hc_log(HC_LOG_INFO, "Sikeres párosítás: %s", name);
			ok = true;
		} else {
			hc_log(HC_LOG_WARNING, "Párosítás sikertelen: a telefon válasza nem hiteles");
		}
	}
	hc_secure_zero(proof, sizeof(proof));
	hc_secure_zero(expect, sizeof(expect));
	hc_conn_close(&conn);
	if (!ok)
		mark_pair_failed(c, ip, port);
	return ok;
}

/* ------------------------------------------------------------------ képirány és hővédelem */

static void send_view(struct hc_conn *conn, const struct hc_view *v)
{
	json_t *d = json_object();
	json_t *view = json_object();
	json_object_set_new(view, "mode", json_integer(v->mode));
	json_object_set_new(view, "flipH", json_boolean(v->flip_h));
	json_object_set_new(view, "flipV", json_boolean(v->flip_v));
	json_object_set_new(view, "light", json_boolean(v->light));
	json_object_set_new(view, "lightLevel", json_integer(v->light_level));
	json_object_set_new(d, "view", view);
	if (v->camera[0])
		json_object_set_new(d, "camera", json_string(v->camera));
	send_json(conn, HC_MSG_CONTROL, d);
	json_decref(d);
}

/* A telefon jelentette a képirányt: ezt rajzoljuk, és a gazdaprogram beállításait is ehhez igazítjuk. */
static void apply_phone_view(hc_client *c, const json_t *view)
{
	long long mode = j_int(view, "mode");
	long long rot = j_int(view, "rot");
	if (!hc_view_mode_valid(mode) || !(rot == 0 || rot == 90 || rot == 180 || rot == 270))
		return;
	struct hc_view v;
	memset(&v, 0, sizeof(v)); /* memcmp miatt a kitöltő bájtok is nullák legyenek */
	v.mode = (int)mode;
	v.flip_h = j_bool(view, "flipH");
	v.flip_v = j_bool(view, "flipV");
	const char *cam = j_str(view, "camera");
	if (hc_cam_id_valid(cam))
		snprintf(v.camera, sizeof(v.camera), "%s", cam);
	v.light = j_bool(view, "light");
	long long lvl = j_int(view, "lightLevel");
	long long lmax = j_int(view, "lightMax");
	if (lmax < 1 || lmax > 100)
		lmax = 1;
	v.light_level = (lvl >= 1 && lvl <= lmax) ? (int)lvl : 0;
	const char *kind = j_str(view, "lightKind");
	bool kind_ok = strcmp(kind, "led") == 0 || strcmp(kind, "screen") == 0;
	hc_atomic_set(&c->r_rot, (long)rot);
	hc_atomic_set(&c->r_flip_h, v.flip_h);
	hc_atomic_set(&c->r_flip_v, v.flip_v);

	hc_mutex_lock(&c->mutex);
	c->light_max = (int)lmax;
	snprintf(c->light_kind, sizeof(c->light_kind), "%s", kind_ok ? kind : "none");
	bool sync = !c->view_dirty && memcmp(&v, &c->cfg_view, sizeof(v)) != 0;
	if (sync)
		c->cfg_view = v;
	hc_mutex_unlock(&c->mutex);
	if (sync) {
		if (c->cb.view_from_phone)
			c->cb.view_from_phone(c->cb.ctx, &v);
		hc_log(HC_LOG_INFO, "Beállítás a telefonról: kamera %s, képirány %s, forgatás %lld°, tükrözés %s/%s",
		       v.camera[0] ? v.camera : "?", v.mode == HC_VIEW_AUTO ? "automatikus" : "kézi", rot,
		       v.flip_h ? "igen" : "nem", v.flip_v ? "igen" : "nem");
		hc_log(HC_LOG_INFO, "Fény: %s (%s)", v.light ? "BE" : "KI", kind_ok ? kind : "nincs");
	}
}

static const char *thermal_step_text(hc_client *c, int step)
{
	switch (step) {
	case 0:
		return tr(c, "HortonCam.Thermal0");
	case 1:
		return tr(c, "HortonCam.Thermal1");
	case 2:
		return tr(c, "HortonCam.Thermal2");
	default:
		return tr(c, "HortonCam.Thermal3");
	}
}

static void apply_thermal(hc_client *c, const json_t *d)
{
	if (!j_has_num(d, "thermalStep"))
		return;
	long long step = j_int(d, "thermalStep");
	if (step < 0 || step > 3)
		return;
	if (step != c->thermal_step) {
		if (step > 0)
			hc_log(HC_LOG_WARNING, "HŐVÉDELEM – %s: %s", c->settings.name, thermal_step_text(c, (int)step));
		else
			hc_log(HC_LOG_INFO, "Hővédelem vége – %s: %s", c->settings.name, thermal_step_text(c, (int)step));
		if (step >= 3)
			clear_picture(c); /* ne egy befagyott kép menjen adásba */
		c->thermal_step = (int)step;
	}
	hc_mutex_lock(&c->mutex);
	if (j_has_num(d, "thermal"))
		snprintf(c->thermal_text, sizeof(c->thermal_text), "%s %lld – %s", tr(c, "HortonCam.ThermalState"),
			 j_int(d, "thermal"), thermal_step_text(c, (int)step));
	hc_mutex_unlock(&c->mutex);
}

/* ------------------------------------------------------------------ üzenetkezelés (párosított kapcsolat) */

static void handle_hello(hc_client *c, const json_t *d)
{
	char pname[64], papp[48];
	hc_clean_str(pname, sizeof(pname), j_str(d, "name"));
	hc_clean_str(papp, sizeof(papp), j_str(d, "app"));
	hc_log(HC_LOG_INFO, "Telefon: %s (app %s, protokoll %lld)", pname, papp, j_int(d, "pv"));
	const json_t *arr = json_object_get(d, "cameras");
	if (!json_is_array(arr))
		return;
	struct hc_cam cams[HC_MAX_CAMS];
	int n = 0;
	size_t cnt = json_array_size(arr);
	for (size_t i = 0; i < cnt && n < HC_MAX_CAMS; i++) {
		const json_t *it = json_array_get(arr, i);
		if (!json_is_object(it))
			continue;
		const char *id = j_str(it, "id");
		const char *label = j_str(it, "label");
		if (!hc_cam_id_valid(id))
			continue;
		memset(&cams[n], 0, sizeof(cams[n]));
		snprintf(cams[n].id, sizeof(cams[n].id), "%s", id);
		char clabel[80];
		hc_clean_str(clabel, sizeof(clabel), *label ? label : "Kamera");
		snprintf(cams[n].label, sizeof(cams[n].label), "%s (%s)", clabel, id);
		const char *lk = j_str(it, "light");
		long long tm = j_int(it, "torchMax");
		hc_log(HC_LOG_INFO, "  kamera %s: %s%s", id, cams[n].label,
		       strcmp(lk, "led") == 0      ? (tm > 1 ? " – LED, fényereje állítható"
							     : " – LED, csak be/ki (fényereje nem állítható)")
		       : strcmp(lk, "screen") == 0 ? " – képernyő-fény"
						   : "");
		n++;
	}
	hc_mutex_lock(&c->mutex);
	memcpy(c->cams, cams, sizeof(struct hc_cam) * (size_t)n);
	c->cam_count = n;
	hc_mutex_unlock(&c->mutex);
}

static void handle_config_ack(hc_client *c, const json_t *d)
{
	if (!j_bool(d, "ok")) {
		char err[128];
		hc_clean_str(err, sizeof(err), j_str(d, "error"));
		hc_log(HC_LOG_ERROR, "A telefon nem tudta elindítani a kamerát: %s", err);
		return;
	}
	bool hevc = strcmp(j_str(d, "codec"), "h265") == 0;
	char enc[64];
	hc_clean_str(enc, sizeof(enc), j_str(d, "encoder"));
	long long aw = j_int(d, "width"), ah = j_int(d, "height");
	hc_log(HC_LOG_INFO, "Közvetítés: %lldx%lld %lld FPS %s %lld Mbps (enkóder: %s)", aw, ah, j_int(d, "fps"),
	       hevc ? "H.265" : "H.264", j_int(d, "bitrate") / 1000000, enc);
	/* Új dekóder: a hővédelem miatt a felbontás is változhat. */
	hc_decoder_destroy(c->dec);
	c->dec = hc_decoder_create(hevc);
	/* A telefon által bejelentett méretnél nagyobb képkockát nem fogadunk el. */
	if (aw > 0 && ah > 0 && aw <= 7680 && ah <= 4320)
		hc_decoder_set_limit(c->dec, (int)aw, (int)ah);
	else
		hc_decoder_set_limit(c->dec, 7680, 4320); /* nincs (érvényes) méret: a legnagyobb engedett */
	c->got_keyframe = false;
}

/* A telefon nem tudja időben kiküldeni a képet: eldob képkockákat, és nő a késés.
 * Ez szinte mindig a telefon hálózati kapcsolatán múlik – a naplóban érthetően jelezzük (kapcsolatonként egyszer). */
static void check_congestion(hc_client *c, const json_t *d)
{
	if (!j_has_num(d, "dropped"))
		return;
	long long dropped = j_int(d, "dropped");
	long long delta = dropped - c->last_dropped;
	c->last_dropped = dropped;
	if (delta >= 30 && !c->congestion_warned) {
		hc_log(HC_LOG_WARNING,
		       "%s: a telefon nem tudja időben kiküldeni a képet (%lld eldobott képkocka, késés %.0f ms). "
		       "Ok lehet a gyenge vagy túlterhelt Wi-Fi, vagy a telefon hálózata akadt be (segíthet az eszköz "
		       "újraindítása). Próbálj kisebb bitrátát vagy felbontást.",
		       c->settings.name, delta, c->rtt_ms);
		c->congestion_warned = true;
	}
}

static void handle_status(hc_client *c, const json_t *d)
{
	check_congestion(c, d);
	const json_t *view = json_object_get(d, "view");
	if (json_is_object(view))
		apply_phone_view(c, view);
	apply_thermal(c, d);
	uint64_t now = hc_time_ns();
	if (j_has_num(d, "fps") && now - c->last_stats_ns >= 10000000000ULL) {
		hc_log(HC_LOG_INFO,
		       "Állapot: telefon %lld FPS, %lld kbps, eldobott %lld, akku %lld%%%s, %.1f °C, "
		       "hőállapot %lld | dekódolt %llu, RTT %.1f ms",
		       j_int(d, "fps"), j_int(d, "kbps"), j_int(d, "dropped"), j_int(d, "battery"),
		       j_bool(d, "charging") ? " (töltés)" : "", j_dbl(d, "tempC"), j_int(d, "thermal"),
		       (unsigned long long)c->frames_decoded, c->rtt_ms);
		c->last_stats_ns = now;
	}
}

static void on_frame(void *ctx, const struct hc_frame *f)
{
	hc_client *c = ctx;
	if (c->cb.frame)
		c->cb.frame(c->cb.ctx, f);
}

static bool handle_message(hc_client *c, struct hc_conn *conn, uint8_t type, uint8_t flags, const uint8_t *p,
			   uint32_t len)
{
	switch (type) {
	case HC_MSG_HELLO:
	case HC_MSG_CONFIG_ACK:
	case HC_MSG_STATUS:
	case HC_MSG_BYE: {
		json_t *d = parse_json(p, len);
		if (!d) {
			hc_log(HC_LOG_WARNING, "Hibás JSON üzenet (típus 0x%02x)", type);
			return true;
		}
		bool keep = true;
		if (type == HC_MSG_HELLO) {
			handle_hello(c, d);
		} else if (type == HC_MSG_CONFIG_ACK) {
			handle_config_ack(c, d);
		} else if (type == HC_MSG_STATUS) {
			handle_status(c, d);
		} else {
			char msg[128], code[32];
			hc_clean_str(msg, sizeof(msg), j_str(d, "message"));
			hc_clean_str(code, sizeof(code), j_str(d, "code"));
			hc_log(HC_LOG_WARNING, "A telefon bontotta a kapcsolatot: %s (%s)", msg, code);
			keep = false;
		}
		json_decref(d);
		return keep;
	}

	case HC_MSG_VIDEO_CONFIG:
		if (len > HC_MAX_CODEC_CONFIG)
			return false;
		free(c->codec_config);
		c->codec_config = NULL;
		c->codec_config_size = 0;
		if (len) {
			c->codec_config = malloc(len);
			if (!c->codec_config)
				return false;
			memcpy(c->codec_config, p, len);
			c->codec_config_size = len;
		}
		return true;

	case HC_MSG_VIDEO_FRAME: {
		if (len < 8 || !c->dec)
			return true;
		int64_t pts = (int64_t)hc_be64(p);
		const uint8_t *data = p + 8;
		size_t size = len - 8;
		bool key = (flags & HC_FLAG_KEYFRAME) != 0;

		if (!c->got_keyframe) {
			if (!key)
				return true;
			c->got_keyframe = true;
		}
		size_t extra = (key && c->codec_config) ? c->codec_config_size : 0;
		if (!ensure_cap(&c->pkt, &c->pkt_cap, extra + size + 64))
			return false;
		if (extra)
			memcpy(c->pkt, c->codec_config, extra);
		memcpy(c->pkt + extra, data, size);
		memset(c->pkt + extra + size, 0, 64); /* FFmpeg kitöltés */
		if (!hc_decoder_decode(c->dec, c->pkt, extra + size, pts, on_frame, c, &c->frames_decoded)) {
			hc_log(HC_LOG_WARNING, "Dekódolási hiba, kulcskockát kérek");
			c->got_keyframe = false;
			request_keyframe(conn);
		}
		return true;
	}

	case HC_MSG_PONG:
		if (len == 8) {
			uint64_t sent = hc_be64(p), now = hc_time_ns();
			if (now > sent)
				c->rtt_ms = (double)(now - sent) / 1e6;
		}
		return true;

	default:
		return true; /* ismeretlen típus: előre kompatibilitás */
	}
}

/* 1 = volt kapcsolat, 0 = nem sikerült kapcsolódni, -1 = a címen nem a párosított telefon van */
static int run_session(hc_client *c, const struct hc_client_settings *st, const char *ip, uint16_t port)
{
	struct hc_conn conn;
	if (!hc_conn_open(&conn, c->id, ip, port, st->fp, &c->stop))
		return conn.pin_failed ? -1 : 0;
	hc_log(HC_LOG_INFO, "Titkosított kapcsolat: %s (%s:%u)", st->name, ip, port);
	hc_atomic_set(&c->connected, 1);
	c->last_dropped = 0;
	c->congestion_warned = false;

	json_t *hello = json_object();
	json_object_set_new(hello, "pv", json_integer(HC_PROTOCOL_VERSION));
	json_object_set_new(hello, "app", json_string(c->app));
	send_json(&conn, HC_MSG_HELLO, hello);
	json_decref(hello);
	bool idle_sent = hc_atomic_load(&c->idle) != 0;
	send_config(&conn, st, idle_sent);
	if (idle_sent)
		hc_log(HC_LOG_INFO, "Készenlét: a képet most senki nem nézi, a telefon nem közvetít");

	uint64_t last_rx = hc_time_ns(), last_ping = 0;
	while (!c->stop) {
		uint64_t now = hc_time_ns();
		if (now - last_ping >= HC_PING_INTERVAL_NS) {
			uint8_t ts[8];
			for (int i = 0; i < 8; i++)
				ts[i] = (uint8_t)(now >> (56 - 8 * i));
			if (!hc_conn_send_frame(&conn, HC_MSG_PING, 0, ts, 8))
				break;
			last_ping = now;
		}
		bool idle = hc_atomic_load(&c->idle) != 0;
		if (idle != idle_sent) {
			send_pause(&conn, idle);
			idle_sent = idle;
			c->got_keyframe = false; /* folytatáskor kulcskockától dekódolunk */
			hc_log(HC_LOG_INFO, idle ? "Készenlét: a képet most senki nem nézi, a telefon szünetel"
						 : "Készenlét vége: a telefon kamerája indul");
		}
		struct hc_view pv;
		hc_mutex_lock(&c->mutex);
		bool push = c->view_dirty;
		pv = c->cfg_view;
		c->view_dirty = false;
		hc_mutex_unlock(&c->mutex);
		if (push) {
			send_view(&conn, &pv);
			hc_log(HC_LOG_INFO, "Beállítás a gépről: kamera %s, képirány %d, tükrözés %s/%s, fény %s",
			       pv.camera[0] ? pv.camera : "-", pv.mode, pv.flip_h ? "igen" : "nem",
			       pv.flip_v ? "igen" : "nem", pv.light ? "BE" : "KI");
		}
		if (now - last_rx > HC_IDLE_TIMEOUT_NS) {
			hc_log(HC_LOG_WARNING, "Nincs adat 15 mp óta, újracsatlakozás");
			break;
		}
		int w = hc_conn_wait(&conn, 200);
		if (w < 0)
			break;
		if (w == 0)
			continue;
		uint8_t type, flags;
		uint32_t len;
		if (!read_message(c, &conn, &type, &flags, &len))
			break;
		last_rx = hc_time_ns();
		if (!handle_message(c, &conn, type, flags, c->rx, len))
			break;
	}

	if (c->stop) {
		static const char bye[] = "{\"code\":\"closing\",\"message\":\"A gép leállította a forrást\"}";
		hc_conn_send_frame(&conn, HC_MSG_BYE, 0, bye, (uint32_t)(sizeof(bye) - 1));
	}
	hc_conn_close(&conn);
	hc_atomic_set(&c->connected, 0);
	c->got_keyframe = false;
	c->thermal_step = 0;
	hc_mutex_lock(&c->mutex);
	c->thermal_text[0] = '\0';
	hc_mutex_unlock(&c->mutex);
	hc_log(HC_LOG_INFO, "Kapcsolat lezárva: %s", st->name);
	return 1;
}

/* ------------------------------------------------------------------ kapcsolat szál */

static void wait_ms(hc_client *c, int ms)
{
	for (int w = 0; w < ms && !c->stop; w += 100)
		hc_sleep_ms(100);
}

static void *connection_thread(void *param)
{
	hc_client *c = param;
	hc_thread_set_name("horton-cam-net");
	int backoff_ms = 1000;

	while (!c->stop) {
		struct hc_client_settings st;
		hc_mutex_lock(&c->mutex);
		st = c->settings;
		hc_mutex_unlock(&c->mutex);

		if (!c->id->loaded) {
			wait_ms(c, 2000);
			continue;
		}

		if (!st.paired) {
			/* ---- párosítás: QR-kód csak kérésre, 5 percig */
			if (c->pairing_active && hc_time_ns() - c->pair_created_ns > PAIRING_TTL_NS) {
				end_pairing(c);
				clear_picture(c);
				hc_log(HC_LOG_INFO, "A párosítási QR-kód lejárt. Új kód: forrás tulajdonságai → Párosítás indítása");
			}
			if (!c->pairing_active) {
				if (!c->pair_request) {
					wait_ms(c, 500);
					continue;
				}
				c->pair_request = false;
				start_pairing(c);
				if (!c->pairing_active) {
					wait_ms(c, 2000);
					continue;
				}
			}
			char hex[17];
			hc_to_hex(c->pair_id, 8, hex);
			struct hc_mdns_hit hits[MAX_PAIR_HITS];
			int n = 0;
			if (st.manual_valid) {
				snprintf(hits[0].ip, sizeof(hits[0].ip), "%s", st.manual_ip);
				hits[0].port = st.manual_port;
				n = 1;
			} else {
				n = hc_mdns_find_all("pr", hex, hits, MAX_PAIR_HITS);
				order_pair_hits(c, hits, n);
			}
			bool paired = false;
			for (int i = 0; i < n && !paired && !c->stop; i++)
				paired = try_pair(c, hits[i].ip, hits[i].port);
			if (paired) {
				end_pairing(c);
				clear_picture(c); /* QR eltüntetése */
				backoff_ms = 1000;
				continue;
			}
			if (!n)
				hc_mdns_refresh();
			wait_ms(c, 1000);
			continue;
		}

		/* ---- egy telefon = egy forrás */
		if (!claim_phone(c, st.fp)) {
			set_in_use_elsewhere(c, true, st.name);
			wait_ms(c, 2000);
			continue;
		}
		set_in_use_elsewhere(c, false, st.name);

		/* ---- párosított telefon keresése (napi azonosító: tegnap/ma/holnap, óraeltérés ellen) */
		struct hc_mdns_hit hits[MAX_HITS * 3 + 1];
		int n = 0;
		bool first_is_last_good = false;
		if (st.manual_valid) {
			snprintf(hits[0].ip, sizeof(hits[0].ip), "%s", st.manual_ip);
			hits[0].port = st.manual_port;
			n = 1;
		} else {
			if (c->have_last_good && memcmp(c->last_good_fp, st.fp, 32) == 0) {
				hits[n++] = c->last_good; /* az utoljára működő cím elsőként */
				first_is_last_good = true;
			}
			struct hc_mdns_hit found[MAX_HITS * 3];
			int m = 0;
			for (int d = 0; d <= 2 && m < MAX_HITS * 3; d++) {
				char tag[17];
				if (hc_day_tag(st.fp, c->id->fingerprint, d == 0 ? 0 : (d == 1 ? -1 : 1), tag))
					m += hc_mdns_find_all("t", tag, found + m, MAX_HITS * 3 - m);
			}
			for (int i = 0; i < m; i++) {
				bool dup = first_is_last_good && found[i].port == hits[0].port &&
					   strcmp(found[i].ip, hits[0].ip) == 0;
				if (!dup)
					hits[n++] = found[i];
			}
		}
		bool connected = false;
		for (int i = 0; i < n && !connected && !c->stop; i++) {
			uint64_t start = hc_time_ns();
			int r = run_session(c, &st, hits[i].ip, hits[i].port);
			if (r < 0 && !st.manual_valid)
				hc_mdns_forget(hits[i].ip, hits[i].port); /* hamis hirdetés: ne próbáljuk újra */
			if (r <= 0 && i == 0 && first_is_last_good)
				c->have_last_good = false; /* a telefon már nem itt van (pl. új IP-cím): felderítés */
			if (r > 0 && !st.manual_valid)
				remember_address(c, st.fp, hits[i].ip, hits[i].port);
			if (r > 0) {
				connected = true;
				if (hc_time_ns() - start > 10000000000ULL)
					backoff_ms = 1000;
			}
		}
		if (!n || (n == 1 && first_is_last_good && !connected))
			hc_mdns_refresh();
		wait_ms(c, backoff_ms);
		backoff_ms = backoff_ms >= 8000 ? 10000 : backoff_ms * 2;
	}
	release_phone(c);
	/* Beállítás-módosítás miatti újraindulás: a folyamatban lévő párosítás ne vesszen el csendben
	 * (az új szál új QR-kódot mutat). */
	if (c->pairing_active)
		c->pair_request = true;
	end_pairing(c);
	return NULL;
}

static void stop_thread(hc_client *c)
{
	if (!c->thread_active)
		return;
	c->stop = true;
	hc_thread_join(&c->thread);
	c->thread_active = false;
	c->stop = false;
}

static void start_thread(hc_client *c)
{
	c->stop = false;
	/* Új beállítások (pl. új párosítás): a korábbi „foglalt” állapot nem érvényes. */
	hc_mutex_lock(&c->mutex);
	c->in_use_elsewhere = false;
	hc_mutex_unlock(&c->mutex);
	if (hc_thread_create(&c->thread, connection_thread, c))
		c->thread_active = true;
}

/* ------------------------------------------------------------------ nyilvános felület */

hc_client *hc_client_create(const struct hc_identity *id, const char *app, const struct hc_client_callbacks *cb,
			    bool pair_request)
{
	if (!id || !cb)
		return NULL;
	hc_client *c = calloc(1, sizeof(*c));
	if (!c)
		return NULL;
	c->id = id;
	c->cb = *cb;
	snprintf(c->app, sizeof(c->app), "%s", app ? app : "horton-cam");
	c->pair_request = pair_request;
	hc_mutex_init(&c->mutex);
	hc_mutex_init(&c->life_mx);
	return c;
}

void hc_client_destroy(hc_client *c)
{
	if (!c)
		return;
	hc_mutex_lock(&c->life_mx);
	stop_thread(c);
	hc_mutex_unlock(&c->life_mx);
	release_phone(c);
	hc_decoder_destroy(c->dec);
	free(c->rx);
	free(c->pkt);
	free(c->codec_config);
	hc_secure_zero(c->pair_secret, sizeof(c->pair_secret));
	hc_mutex_destroy(&c->life_mx);
	hc_mutex_destroy(&c->mutex);
	free(c);
}

void hc_client_set_view(hc_client *c, const struct hc_view *v)
{
	hc_mutex_lock(&c->mutex);
	if (!c->view_init) {
		/* Első betöltés: a telefon fogja megmondani a tényleges irányt. */
		c->cfg_view = *v;
		c->view_init = true;
		if (v->mode != HC_VIEW_AUTO) {
			hc_atomic_set(&c->r_rot, v->mode);
			hc_atomic_set(&c->r_flip_h, v->flip_h);
			hc_atomic_set(&c->r_flip_v, v->flip_v);
		}
	} else if (memcmp(v, &c->cfg_view, sizeof(*v)) != 0) {
		/* A felhasználó a gépen állította át: elküldjük a telefonnak. */
		c->cfg_view = *v;
		c->view_dirty = true;
	}
	hc_mutex_unlock(&c->mutex);
}

void hc_client_set_idle(hc_client *c, bool idle)
{
	hc_atomic_set(&c->idle, idle ? 1 : 0);
}

void hc_client_update(hc_client *c, const struct hc_client_settings *st)
{
	hc_mutex_lock(&c->life_mx);
	hc_mutex_lock(&c->mutex);
	bool same = c->thread_active && memcmp(&c->settings, st, sizeof(*st)) == 0;
	hc_mutex_unlock(&c->mutex);
	if (!same) {
		stop_thread(c);
		hc_mutex_lock(&c->mutex);
		c->settings = *st;
		hc_mutex_unlock(&c->mutex);
		start_thread(c);
	}
	hc_mutex_unlock(&c->life_mx);
}

void hc_client_request_pairing(hc_client *c)
{
	c->pair_request = true;
}

void hc_client_get_info(hc_client *c, struct hc_client_info *out)
{
	memset(out, 0, sizeof(*out));
	hc_mutex_lock(&c->mutex);
	out->paired = c->settings.paired;
	snprintf(out->name, sizeof(out->name), "%s", c->settings.name);
	snprintf(out->thermal_text, sizeof(out->thermal_text), "%s", c->thermal_text);
	out->light_max = c->light_max;
	snprintf(out->light_kind, sizeof(out->light_kind), "%s", c->light_kind);
	memcpy(out->cams, c->cams, sizeof(out->cams));
	out->cam_count = c->cam_count;
	out->in_use_elsewhere = c->in_use_elsewhere;
	hc_mutex_unlock(&c->mutex);
	out->connected = hc_atomic_load(&c->connected) != 0;
}

void hc_client_render_view(hc_client *c, long *rot, bool *flip_h, bool *flip_v)
{
	*rot = hc_atomic_load(&c->r_rot);
	*flip_h = hc_atomic_load(&c->r_flip_h) != 0;
	*flip_v = hc_atomic_load(&c->r_flip_v) != 0;
}
