/*
 * Horton Cam – OBS-forrás: párosítás (QR), titkosított kapcsolat, kép fogadása és dekódolása
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Biztonság: kölcsönös TLS 1.3. A telefon tanúsítványát a QR-kódos párosításkor rögzített
 * ujjlenyomattal ellenőrizzük (docs/PROTOKOLL.md). Titkosítatlan kapcsolat nincs.
 */
#include "hc-net.h"
#include "hc-conn.h"
#include "hc-mdns.h"
#include "hc-qr.h"
#include "hc-proto.h"
#include "hc-decoder.h"

#include <obs-module.h>
#include <plugin-support.h>
#include <util/bmem.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <time.h>
#include <graphics/math-defs.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- beállítás-kulcsok */
#define S_MANUAL_ADDR "manual_address"
#define S_PAIRED_FP "paired_fp"
#define S_PAIRED_ID "paired_id"
#define S_PAIRED_NAME "paired_name"
#define S_CAMERA "camera"
#define S_RESOLUTION "resolution"
#define S_FPS "fps"
#define S_CODEC "codec"
#define S_BITRATE "bitrate_mbps"
#define S_ROTATION "rotation"
#define S_FLIP_H "flip_h"
#define S_FLIP_V "flip_v"
#define S_LIGHT "light_on"
#define S_LIGHT_LEVEL "light_level"
#define VIEW_AUTO (-1)

#define PAIRING_TTL_NS (5ULL * 60ULL * 1000000000ULL)
#define QR_W 1280
#define QR_H 720

extern struct hc_identity hc_global_identity;

struct hc_settings {
	bool paired;
	uint8_t fp[32];
	char id_hex[17];
	char name[64];
	bool manual_valid;
	char manual_ip[64];
	uint16_t manual_port;
	int width, height, fps, bitrate_mbps; /* width = height = 0: a kamera legnagyobb mérete */
	char codec[8];
};

/* Képirány: a telefon a gazda, az OBS-ben állított érték változtatási kérés (docs/PROTOKOLL.md). */
struct hc_view {
	int mode; /* VIEW_AUTO, 0, 90, 180, 270 */
	bool flip_h;
	bool flip_v;
	char camera[16]; /* "" = a telefon döntse el */
	bool light;      /* LED (hátlapi) vagy képernyő-fény (előlapi) */
	int light_level; /* 0 = legerősebb */
};

#define MAX_CAMS 12
struct hc_cam {
	char id[16];
	char label[96];
};

struct hc_source {
	obs_source_t *source;
	obs_source_t *feed; /* belső, aszinkron forrás: ide megy a dekódolt kép, mi forgatva rajzoljuk ki */
	pthread_mutex_t mutex;
	struct hc_settings settings;

	pthread_t thread;
	bool thread_active;
	volatile bool stop;

	/* párosítás: QR-kód csak kérésre (új forrás / „Párosítás indítása” gomb), 5 percig */
	volatile bool pair_request;
	/* párosítási munkamenet (csak a szál használja) */
	bool pairing_active;
	uint8_t pair_id[8];
	uint8_t pair_secret[16];
	uint64_t pair_created_ns;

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

	/* képirány (mutex védi: cfg_view, view_dirty, view_init) */
	struct hc_view cfg_view;
	bool view_dirty;
	bool view_init;
	/* a kirajzoláshoz (a telefon által jelentett tényleges érték) */
	volatile long r_rot;
	volatile long r_flip_h;
	volatile long r_flip_v;
	volatile long show_qr;
	volatile long out_w;
	volatile long out_h;

	/* fény: amit a telefon jelentett (mutex védi) */
	int light_max;
	char light_kind[16];

	/* a telefon kamerái a HELLO-ból (mutex védi) */
	struct hc_cam cams[MAX_CAMS];
	int cam_count;

	/* hővédelem (mutex védi: thermal_text) */
	int thermal_step;
	char thermal_text[128];
};

/* ------------------------------------------------------------------ segédek */

static bool ensure_cap(uint8_t **buf, size_t *cap, size_t need)
{
	if (need <= *cap)
		return true;
	size_t n = need + need / 4;
	uint8_t *p = brealloc(*buf, n);
	if (!p)
		return false;
	*buf = p;
	*cap = n;
	return true;
}

static uint64_t be64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

static void to_hex(const uint8_t *in, size_t n, char *out)
{
	static const char h[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[2 * i] = h[in[i] >> 4];
		out[2 * i + 1] = h[in[i] & 15];
	}
	out[2 * n] = '\0';
}

static bool from_hex(const char *s, uint8_t *out, size_t n)
{
	if (!s || strlen(s) != 2 * n)
		return false;
	for (size_t i = 0; i < n; i++) {
		int v = 0;
		for (int k = 0; k < 2; k++) {
			char c = s[2 * i + k];
			int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
			if (d < 0)
				return false;
			v = v * 16 + d;
		}
		out[i] = (uint8_t)v;
	}
	return true;
}

static void b64url(const uint8_t *in, size_t n, struct dstr *out)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	size_t i = 0;
	while (i + 2 < n) {
		uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
		char c[5] = {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63], t[v & 63], 0};
		dstr_cat(out, c);
		i += 3;
	}
	if (n - i == 1) {
		uint32_t v = (uint32_t)in[i] << 16;
		char c[3] = {t[v >> 18], t[(v >> 12) & 63], 0};
		dstr_cat(out, c);
	} else if (n - i == 2) {
		uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
		char c[4] = {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63], 0};
		dstr_cat(out, c);
	}
}

static bool hmac_sha256(const uint8_t *key, size_t key_len, const char *label, const uint8_t *id,
			const uint8_t *fp_a, const uint8_t *fp_b, uint8_t out[32])
{
	const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
	mbedtls_md_context_t ctx;
	mbedtls_md_init(&ctx);
	bool ok = mbedtls_md_setup(&ctx, md, 1) == 0 && mbedtls_md_hmac_starts(&ctx, key, key_len) == 0 &&
		  mbedtls_md_hmac_update(&ctx, (const unsigned char *)label, strlen(label)) == 0 &&
		  mbedtls_md_hmac_update(&ctx, id, 8) == 0 && mbedtls_md_hmac_update(&ctx, fp_a, 32) == 0 &&
		  mbedtls_md_hmac_update(&ctx, fp_b, 32) == 0 && mbedtls_md_hmac_finish(&ctx, out) == 0;
	mbedtls_md_free(&ctx);
	return ok;
}

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
	uint8_t d = 0;
	for (size_t i = 0; i < n; i++)
		d |= (uint8_t)(a[i] ^ b[i]);
	return d == 0;
}

/* A telefontól jött szöveg tisztítása (napló, felület, mentett beállítás): vezérlőkarakterek helyett '?',
 * hosszkorlát, és nem vágunk félbe UTF-8 karaktert. */
static void clean_str(char *dst, size_t size, const char *src)
{
	if (!size)
		return;
	size_t j = 0;
	for (size_t i = 0; src && src[i] && j + 1 < size; i++) {
		unsigned char ch = (unsigned char)src[i];
		dst[j++] = (ch < 0x20 || ch == 0x7f) ? '?' : (char)ch;
	}
	while (j > 0 && ((unsigned char)dst[j - 1] & 0xC0) == 0x80) {
		size_t k = j - 1;
		while (k > 0 && ((unsigned char)dst[k] & 0xC0) == 0x80)
			k--;
		unsigned char lead = (unsigned char)dst[k];
		size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
		if (j - k >= need)
			break;
		j = k; /* csonka karakter: levágjuk */
	}
	dst[j] = '\0';
}

/* A telefon napi azonosítója az mDNS-ben (nem követhető napok és hálózatok között):
 * SHA-256("HCAM-TAG-v1" ‖ telefon ujjlenyomat ‖ gép ujjlenyomat ‖ "ÉÉÉÉHHNN" UTC) első 8 bájtja, hexben. */
static void day_tag(const uint8_t fp_phone[32], const uint8_t fp_pc[32], int day_offset, char out[17])
{
	time_t now = time(NULL) + (time_t)day_offset * 86400;
	struct tm tmv;
	gmtime_s(&tmv, &now);
	char day[16];
	snprintf(day, sizeof(day), "%04d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
	uint8_t h[32];
	mbedtls_sha256_context ctx;
	mbedtls_sha256_init(&ctx);
	mbedtls_sha256_starts(&ctx, 0);
	mbedtls_sha256_update(&ctx, (const unsigned char *)"HCAM-TAG-v1", 11);
	mbedtls_sha256_update(&ctx, fp_phone, 32);
	mbedtls_sha256_update(&ctx, fp_pc, 32);
	mbedtls_sha256_update(&ctx, (const unsigned char *)day, 8);
	mbedtls_sha256_finish(&ctx, h);
	mbedtls_sha256_free(&ctx);
	to_hex(h, 8, out);
}

/* ---- Beállítások írása az OBS felületi szálán (a hálózati szál nem nyúlhat a forrás obs_data-jához). */

enum settings_kind { SET_PAIRING, SET_VIEW };

struct settings_task {
	obs_weak_source_t *weak;
	enum settings_kind kind;
	char fp_hex[65];
	char id_hex[17];
	char name[64];
	struct hc_view view;
};

static void settings_task_run(void *param)
{
	struct settings_task *t = param;
	obs_source_t *src = obs_weak_source_get_source(t->weak);
	if (src) {
		obs_data_t *s = obs_source_get_settings(src);
		if (t->kind == SET_PAIRING) {
			obs_data_set_string(s, S_PAIRED_FP, t->fp_hex);
			obs_data_set_string(s, S_PAIRED_ID, t->id_hex);
			obs_data_set_string(s, S_PAIRED_NAME, t->name);
		} else {
			obs_data_set_int(s, S_ROTATION, t->view.mode);
			obs_data_set_bool(s, S_FLIP_H, t->view.flip_h);
			obs_data_set_bool(s, S_FLIP_V, t->view.flip_v);
			if (t->view.camera[0])
				obs_data_set_string(s, S_CAMERA, t->view.camera);
			obs_data_set_bool(s, S_LIGHT, t->view.light);
			obs_data_set_int(s, S_LIGHT_LEVEL, t->view.light_level);
		}
		obs_data_release(s);
		obs_source_release(src);
	}
	obs_weak_source_release(t->weak);
	bfree(t);
}

static void queue_settings(struct hc_source *hc, struct settings_task *t)
{
	t->weak = obs_source_get_weak_source(hc->source);
	obs_queue_task(OBS_TASK_UI, settings_task_run, t, false);
}

static void send_json(struct hc_conn *c, uint8_t type, obs_data_t *data)
{
	const char *json = obs_data_get_json(data);
	size_t len = strlen(json);
	if (len <= HC_MAX_OTHER_PAYLOAD)
		hc_conn_send_frame(c, type, 0, json, (uint32_t)len);
}

static void send_config(struct hc_conn *c, const struct hc_settings *st)
{
	obs_data_t *d = obs_data_create();
	/* A kamerát a telefon tárolja; váltás: CONTROL. */
	obs_data_set_int(d, "width", st->width);
	obs_data_set_int(d, "height", st->height);
	obs_data_set_int(d, "fps", st->fps);
	obs_data_set_string(d, "codec", st->codec);
	obs_data_set_int(d, "bitrate", (long long)st->bitrate_mbps * 1000000LL);
	send_json(c, HC_MSG_CONFIG, d);
	obs_data_release(d);
}

static void request_keyframe(struct hc_conn *c)
{
	static const char msg[] = "{\"keyframe\":true}";
	hc_conn_send_frame(c, HC_MSG_CONTROL, 0, msg, (uint32_t)(sizeof(msg) - 1));
}

/* Egy teljes üzenet beolvasása; false = bontani kell. */
static bool read_message(struct hc_source *hc, struct hc_conn *c, uint8_t *type, uint8_t *flags, uint32_t *len)
{
	uint8_t hdr[HC_HEADER_SIZE];
	if (!hc_conn_read(c, hdr, sizeof(hdr), &hc->stop))
		return false;
	*type = hdr[0];
	*flags = hdr[1];
	*len = ((uint32_t)hdr[4] << 24) | ((uint32_t)hdr[5] << 16) | ((uint32_t)hdr[6] << 8) | hdr[7];
	if (*len > hc_max_payload(*type)) {
		obs_log(LOG_ERROR, "Túl nagy üzenet (típus 0x%02x, %u bájt) – kapcsolat bontva", *type, *len);
		return false;
	}
	if (!ensure_cap(&hc->rx, &hc->rx_cap, (size_t)*len + 1))
		return false;
	return *len == 0 || hc_conn_read(c, hc->rx, *len, &hc->stop);
}

static obs_data_t *parse_json(const uint8_t *p, uint32_t len)
{
	char *json = bmalloc((size_t)len + 1);
	memcpy(json, p, len);
	json[len] = '\0';
	obs_data_t *d = obs_data_create_from_json(json);
	bfree(json);
	return d;
}

/* ------------------------------------------------------------------ QR / párosítás */

static void show_pairing_qr(struct hc_source *hc)
{
	struct dstr url = {0};
	dstr_copy(&url, "hcam://pair?v=1&id=");
	b64url(hc->pair_id, sizeof(hc->pair_id), &url);
	dstr_cat(&url, "&pc=");
	b64url(hc_global_identity.fingerprint, 32, &url);
	dstr_cat(&url, "&s=");
	b64url(hc->pair_secret, sizeof(hc->pair_secret), &url);

	char host[64] = "OBS";
	DWORD hn = sizeof(host);
	GetComputerNameA(host, &hn);
	dstr_cat(&url, "&n=");
	b64url((const uint8_t *)host, strlen(host), &url);

	uint8_t *img = hc_qr_render(url.array, QR_W, QR_H);
	/* A titkot tartalmazó szöveget azonnal töröljük a memóriából. */
	SecureZeroMemory(url.array, url.len);
	dstr_free(&url);
	if (!img)
		return;

	struct obs_source_frame f = {0};
	f.width = QR_W;
	f.height = QR_H;
	f.format = VIDEO_FORMAT_BGRA;
	f.data[0] = img;
	f.linesize[0] = QR_W * 4;
	f.timestamp = os_gettime_ns();
	f.full_range = true;
	os_atomic_set_long(&hc->show_qr, 1);
	obs_source_output_video(hc->feed, &f);
	bfree(img);
}

static void start_pairing(struct hc_source *hc)
{
	hc_random(hc->pair_id, sizeof(hc->pair_id));
	hc_random(hc->pair_secret, sizeof(hc->pair_secret));
	hc->pair_created_ns = os_gettime_ns();
	hc->pairing_active = true;
	show_pairing_qr(hc);
	const uint8_t *f = hc_global_identity.fingerprint;
	obs_log(LOG_INFO,
		"Párosításra vár: olvasd be a QR-kódot a Horton Cam apppal (5 percig érvényes). "
		"Gépazonosító: %02x%02x %02x%02x",
		f[0], f[1], f[2], f[3]);
}

static void end_pairing(struct hc_source *hc)
{
	SecureZeroMemory(hc->pair_secret, sizeof(hc->pair_secret));
	bool was_showing = hc->pairing_active;
	hc->pairing_active = false;
	os_atomic_set_long(&hc->show_qr, 0);
	if (was_showing && hc->feed)
		obs_source_output_video(hc->feed, NULL); /* a régi (már érvénytelen) QR-kód ne maradjon a képen */
}

/* A sikeres párosítás eredményét a forrás beállításaiba írjuk (frissítés kiváltása nélkül). */
static void save_pairing(struct hc_source *hc, const uint8_t fp[32], const char *name)
{
	char fp_hex[65], id_hex[17];
	to_hex(fp, 32, fp_hex);
	to_hex(fp, 8, id_hex);

	struct settings_task *t = bzalloc(sizeof(*t));
	t->kind = SET_PAIRING;
	snprintf(t->fp_hex, sizeof(t->fp_hex), "%s", fp_hex);
	snprintf(t->id_hex, sizeof(t->id_hex), "%s", id_hex);
	snprintf(t->name, sizeof(t->name), "%s", name);
	queue_settings(hc, t);

	pthread_mutex_lock(&hc->mutex);
	hc->settings.paired = true;
	memcpy(hc->settings.fp, fp, 32);
	snprintf(hc->settings.id_hex, sizeof(hc->settings.id_hex), "%s", id_hex);
	snprintf(hc->settings.name, sizeof(hc->settings.name), "%s", name);
	pthread_mutex_unlock(&hc->mutex);
}

static bool try_pair(struct hc_source *hc, const char *ip, uint16_t port)
{
	struct hc_conn c;
	if (!hc_conn_open(&c, &hc_global_identity, ip, port, NULL, &hc->stop))
		return false;

	bool ok = false;
	uint8_t proof[32], expect[32];
	if (hmac_sha256(hc->pair_secret, 16, "HCAM-PAIR-PC-v1", hc->pair_id, hc_global_identity.fingerprint,
			c.peer_fp, proof) &&
	    hc_conn_send_frame(&c, HC_MSG_PAIR_PROOF, 0, proof, 32)) {
		uint8_t type, flags;
		uint32_t len;
		int w = 0;
		for (int waited = 0; waited < 10000 && w == 0 && !hc->stop; waited += 200)
			w = hc_conn_wait(&c, 200); /* megszakítható várakozás (OBS bezárása, beállítás módosítása) */
		if (w == 1 && read_message(hc, &c, &type, &flags, &len) &&
		    type == HC_MSG_PAIR_OK && len >= 32 && len <= 32 + 512 &&
		    hmac_sha256(hc->pair_secret, 16, "HCAM-PAIR-PHONE-v1", hc->pair_id, c.peer_fp,
				hc_global_identity.fingerprint, expect) &&
		    ct_equal(expect, hc->rx, 32)) {
			char name[64] = "Android";
			obs_data_t *d = parse_json(hc->rx + 32, len - 32);
			if (d) {
				const char *n = obs_data_get_string(d, "name");
				if (n && *n)
					clean_str(name, sizeof(name), n);
				obs_data_release(d);
			}
			save_pairing(hc, c.peer_fp, name);
			obs_log(LOG_INFO, "Sikeres párosítás: %s", name);
			ok = true;
		} else {
			obs_log(LOG_WARNING, "Párosítás sikertelen: a telefon válasza nem hiteles");
		}
	}
	SecureZeroMemory(proof, sizeof(proof));
	hc_conn_close(&c);
	return ok;
}

/* ------------------------------------------------------------------ képirány és hővédelem */

static bool valid_mode(long long m)
{
	return m == VIEW_AUTO || m == 0 || m == 90 || m == 180 || m == 270;
}

static bool valid_cam_id(const char *s)
{
	if (!s || !*s || strlen(s) >= 16)
		return false;
	for (; *s; s++)
		if (*s < '0' || *s > '9')
			return false;
	return true;
}

static void send_view(struct hc_conn *c, const struct hc_view *v)
{
	obs_data_t *d = obs_data_create();
	obs_data_t *view = obs_data_create();
	obs_data_set_int(view, "mode", v->mode);
	obs_data_set_bool(view, "flipH", v->flip_h);
	obs_data_set_bool(view, "flipV", v->flip_v);
	obs_data_set_bool(view, "light", v->light);
	obs_data_set_int(view, "lightLevel", v->light_level);
	obs_data_set_obj(d, "view", view);
	if (v->camera[0])
		obs_data_set_string(d, "camera", v->camera);
	send_json(c, HC_MSG_CONTROL, d);
	obs_data_release(view);
	obs_data_release(d);
}

/* A telefon jelentette a képirányt: ezt rajzoljuk, és az OBS beállításait is ehhez igazítjuk. */
static void apply_phone_view(struct hc_source *hc, obs_data_t *view)
{
	long long mode = obs_data_get_int(view, "mode");
	long long rot = obs_data_get_int(view, "rot");
	if (!valid_mode(mode) || !(rot == 0 || rot == 90 || rot == 180 || rot == 270))
		return;
	struct hc_view v;
	memset(&v, 0, sizeof(v)); /* memcmp miatt a kitöltő bájtok is nullák legyenek */
	v.mode = (int)mode;
	v.flip_h = obs_data_get_bool(view, "flipH");
	v.flip_v = obs_data_get_bool(view, "flipV");
	const char *cam = obs_data_get_string(view, "camera");
	if (valid_cam_id(cam))
		snprintf(v.camera, sizeof(v.camera), "%s", cam);
	v.light = obs_data_get_bool(view, "light");
	long long lvl = obs_data_get_int(view, "lightLevel");
	long long lmax = obs_data_get_int(view, "lightMax");
	if (lmax < 1 || lmax > 100)
		lmax = 1;
	v.light_level = (lvl >= 1 && lvl <= lmax) ? (int)lvl : 0;
	const char *kind = obs_data_get_string(view, "lightKind");
	os_atomic_set_long(&hc->r_rot, (long)rot);
	os_atomic_set_long(&hc->r_flip_h, v.flip_h);
	os_atomic_set_long(&hc->r_flip_v, v.flip_v);

	pthread_mutex_lock(&hc->mutex);
	hc->light_max = (int)lmax;
	snprintf(hc->light_kind, sizeof(hc->light_kind), "%s",
		 (strcmp(kind, "led") == 0 || strcmp(kind, "screen") == 0) ? kind : "none");
	bool sync = !hc->view_dirty && memcmp(&v, &hc->cfg_view, sizeof(v)) != 0;
	if (sync)
		hc->cfg_view = v;
	pthread_mutex_unlock(&hc->mutex);
	if (sync) {
		struct settings_task *t = bzalloc(sizeof(*t));
		t->kind = SET_VIEW;
		t->view = v;
		queue_settings(hc, t);
		obs_log(LOG_INFO, "Beállítás a telefonról: kamera %s, képirány %s, forgatás %lld°, tükrözés %s/%s",
			v.camera[0] ? v.camera : "?", v.mode == VIEW_AUTO ? "automatikus" : "kézi", rot,
			v.flip_h ? "igen" : "nem", v.flip_v ? "igen" : "nem");
		obs_log(LOG_INFO, "Fény: %s (%s)", v.light ? "BE" : "KI",
			(strcmp(kind, "led") == 0 || strcmp(kind, "screen") == 0) ? kind : "nincs");
	}
}

static const char *thermal_step_text(int step)
{
	switch (step) {
	case 0:
		return obs_module_text("HortonCam.Thermal0");
	case 1:
		return obs_module_text("HortonCam.Thermal1");
	case 2:
		return obs_module_text("HortonCam.Thermal2");
	default:
		return obs_module_text("HortonCam.Thermal3");
	}
}

static void apply_thermal(struct hc_source *hc, obs_data_t *d)
{
	if (!obs_data_has_user_value(d, "thermalStep"))
		return;
	int step = (int)obs_data_get_int(d, "thermalStep");
	if (step < 0 || step > 3)
		return;
	if (step != hc->thermal_step) {
		if (step > 0)
			obs_log(LOG_WARNING, "HŐVÉDELEM – %s: %s", hc->settings.name, thermal_step_text(step));
		else
			obs_log(LOG_INFO, "Hővédelem vége – %s: %s", hc->settings.name, thermal_step_text(step));
		if (step >= 3)
			obs_source_output_video(hc->feed, NULL); /* ne egy befagyott kép menjen adásba */
		hc->thermal_step = step;
	}
	pthread_mutex_lock(&hc->mutex);
	if (obs_data_has_user_value(d, "thermal"))
		snprintf(hc->thermal_text, sizeof(hc->thermal_text), "%s %lld – %s",
			 obs_module_text("HortonCam.ThermalState"), obs_data_get_int(d, "thermal"),
			 thermal_step_text(step));
	pthread_mutex_unlock(&hc->mutex);
}

/* ------------------------------------------------------------------ üzenetkezelés (párosított kapcsolat) */

static bool handle_message(struct hc_source *hc, struct hc_conn *c, uint8_t type, uint8_t flags, const uint8_t *p,
			   uint32_t len)
{
	switch (type) {
	case HC_MSG_HELLO:
	case HC_MSG_CONFIG_ACK:
	case HC_MSG_STATUS:
	case HC_MSG_BYE: {
		obs_data_t *d = parse_json(p, len);
		if (!d) {
			obs_log(LOG_WARNING, "Hibás JSON üzenet (típus 0x%02x)", type);
			return true;
		}
		if (type == HC_MSG_HELLO) {
			char pname[64], papp[48];
			clean_str(pname, sizeof(pname), obs_data_get_string(d, "name"));
			clean_str(papp, sizeof(papp), obs_data_get_string(d, "app"));
			obs_log(LOG_INFO, "Telefon: %s (app %s, protokoll %lld)", pname, papp, obs_data_get_int(d, "pv"));
			obs_data_array_t *arr = obs_data_get_array(d, "cameras");
			if (arr) {
				struct hc_cam cams[MAX_CAMS];
				int n = 0;
				size_t cnt = obs_data_array_count(arr);
				for (size_t i = 0; i < cnt && n < MAX_CAMS; i++) {
					obs_data_t *it = obs_data_array_item(arr, i);
					const char *id = obs_data_get_string(it, "id");
					const char *label = obs_data_get_string(it, "label");
					if (valid_cam_id(id)) {
						memset(&cams[n], 0, sizeof(cams[n]));
						snprintf(cams[n].id, sizeof(cams[n].id), "%s", id);
						char clabel[80];
						clean_str(clabel, sizeof(clabel), (label && *label) ? label : "Kamera");
						snprintf(cams[n].label, sizeof(cams[n].label), "%s (%s)", clabel, id);
						const char *lk = obs_data_get_string(it, "light");
						long long tm = obs_data_get_int(it, "torchMax");
						obs_log(LOG_INFO, "  kamera %s: %s%s", id, cams[n].label,
							strcmp(lk, "led") == 0
								? (tm > 1 ? " – LED, fényereje állítható"
									  : " – LED, csak be/ki (fényereje nem állítható)")
							: strcmp(lk, "screen") == 0 ? " – képernyő-fény"
										    : "");
						n++;
					}
					obs_data_release(it);
				}
				obs_data_array_release(arr);
				pthread_mutex_lock(&hc->mutex);
				memcpy(hc->cams, cams, sizeof(struct hc_cam) * (size_t)n);
				hc->cam_count = n;
				pthread_mutex_unlock(&hc->mutex);
			}
		} else if (type == HC_MSG_CONFIG_ACK) {
			if (!obs_data_get_bool(d, "ok")) {
				char err[128];
				clean_str(err, sizeof(err), obs_data_get_string(d, "error"));
				obs_log(LOG_ERROR, "A telefon nem tudta elindítani a kamerát: %s", err);
			} else {
				bool hevc = strcmp(obs_data_get_string(d, "codec"), "h265") == 0;
				char enc[64];
				clean_str(enc, sizeof(enc), obs_data_get_string(d, "encoder"));
				long long aw = obs_data_get_int(d, "width"), ah = obs_data_get_int(d, "height");
				obs_log(LOG_INFO, "Közvetítés: %lldx%lld %lld FPS %s %lld Mbps (enkóder: %s)", aw, ah,
					obs_data_get_int(d, "fps"), hevc ? "H.265" : "H.264",
					obs_data_get_int(d, "bitrate") / 1000000, enc);
				/* Új dekóder: a hővédelem miatt a felbontás is változhat. */
				hc_decoder_destroy(hc->dec);
				hc->dec = hc_decoder_create(hevc);
				/* A telefon által bejelentett méretnél nagyobb képkockát nem fogadunk el. */
				if (aw > 0 && ah > 0 && aw <= 7680 && ah <= 4320)
					hc_decoder_set_limit(hc->dec, (int)aw, (int)ah);
				hc->got_keyframe = false;
			}
		} else if (type == HC_MSG_STATUS) {
			obs_data_t *view = obs_data_get_obj(d, "view");
			if (view) {
				apply_phone_view(hc, view);
				obs_data_release(view);
			}
			apply_thermal(hc, d);
			uint64_t now = os_gettime_ns();
			if (obs_data_has_user_value(d, "fps") && now - hc->last_stats_ns >= 10000000000ULL) {
				obs_log(LOG_INFO,
					"Állapot: telefon %lld FPS, %lld kbps, eldobott %lld, akku %lld%%%s, %.1f °C, "
					"hőállapot %lld | OBS: dekódolt %llu, RTT %.1f ms",
					obs_data_get_int(d, "fps"), obs_data_get_int(d, "kbps"),
					obs_data_get_int(d, "dropped"), obs_data_get_int(d, "battery"),
					obs_data_get_bool(d, "charging") ? " (töltés)" : "",
					obs_data_get_double(d, "tempC"), obs_data_get_int(d, "thermal"),
					(unsigned long long)hc->frames_decoded, hc->rtt_ms);
				hc->last_stats_ns = now;
			}
		} else {
			char msg[128], code[32];
			clean_str(msg, sizeof(msg), obs_data_get_string(d, "message"));
			clean_str(code, sizeof(code), obs_data_get_string(d, "code"));
			obs_log(LOG_WARNING, "A telefon bontotta a kapcsolatot: %s (%s)", msg, code);
			obs_data_release(d);
			return false;
		}
		obs_data_release(d);
		return true;
	}

	case HC_MSG_VIDEO_CONFIG:
		if (len > HC_MAX_CODEC_CONFIG)
			return false;
		bfree(hc->codec_config);
		hc->codec_config = bmemdup(p, len);
		hc->codec_config_size = len;
		return true;

	case HC_MSG_VIDEO_FRAME: {
		if (len < 8 || !hc->dec)
			return true;
		int64_t pts = (int64_t)be64(p);
		const uint8_t *data = p + 8;
		size_t size = len - 8;
		bool key = (flags & HC_FLAG_KEYFRAME) != 0;

		if (!hc->got_keyframe) {
			if (!key)
				return true;
			hc->got_keyframe = true;
		}
		size_t extra = (key && hc->codec_config) ? hc->codec_config_size : 0;
		if (!ensure_cap(&hc->pkt, &hc->pkt_cap, extra + size + 64))
			return false;
		if (extra)
			memcpy(hc->pkt, hc->codec_config, extra);
		memcpy(hc->pkt + extra, data, size);
		memset(hc->pkt + extra + size, 0, 64); /* FFmpeg kitöltés */
		if (!hc_decoder_decode(hc->dec, hc->pkt, extra + size, pts, hc->feed, &hc->frames_decoded)) {
			obs_log(LOG_WARNING, "Dekódolási hiba, kulcskockát kérek");
			hc->got_keyframe = false;
			request_keyframe(c);
		}
		return true;
	}

	case HC_MSG_PONG:
		if (len == 8) {
			uint64_t sent = be64(p), now = os_gettime_ns();
			if (now > sent)
				hc->rtt_ms = (double)(now - sent) / 1e6;
		}
		return true;

	default:
		return true; /* ismeretlen típus: előre kompatibilitás */
	}
}

/* 1 = volt kapcsolat, 0 = nem sikerült kapcsolódni, -1 = a címen nem a párosított telefon van */
static int run_session(struct hc_source *hc, const struct hc_settings *st, const char *ip, uint16_t port)
{
	struct hc_conn c;
	if (!hc_conn_open(&c, &hc_global_identity, ip, port, st->fp, &hc->stop))
		return c.pin_failed ? -1 : 0;
	obs_log(LOG_INFO, "Titkosított kapcsolat: %s (%s:%u)", st->name, ip, port);

	obs_data_t *hello = obs_data_create();
	obs_data_set_int(hello, "pv", HC_PROTOCOL_VERSION);
	char app[64];
	snprintf(app, sizeof(app), "horton-cam-obs %s", PLUGIN_VERSION);
	obs_data_set_string(hello, "app", app);
	send_json(&c, HC_MSG_HELLO, hello);
	obs_data_release(hello);
	send_config(&c, st);

	uint64_t last_rx = os_gettime_ns(), last_ping = 0;
	while (!hc->stop) {
		uint64_t now = os_gettime_ns();
		if (now - last_ping >= HC_PING_INTERVAL_NS) {
			uint8_t ts[8];
			for (int i = 0; i < 8; i++)
				ts[i] = (uint8_t)(now >> (56 - 8 * i));
			if (!hc_conn_send_frame(&c, HC_MSG_PING, 0, ts, 8))
				break;
			last_ping = now;
		}
		struct hc_view pv;
		pthread_mutex_lock(&hc->mutex);
		bool push = hc->view_dirty;
		pv = hc->cfg_view;
		hc->view_dirty = false;
		pthread_mutex_unlock(&hc->mutex);
		if (push) {
			send_view(&c, &pv);
			obs_log(LOG_INFO, "Beállítás az OBS-ből: kamera %s, képirány %d, tükrözés %s/%s, fény %s",
				pv.camera[0] ? pv.camera : "-", pv.mode, pv.flip_h ? "igen" : "nem",
				pv.flip_v ? "igen" : "nem", pv.light ? "BE" : "KI");
		}
		if (now - last_rx > HC_IDLE_TIMEOUT_NS) {
			obs_log(LOG_WARNING, "Nincs adat 15 mp óta, újracsatlakozás");
			break;
		}
		int w = hc_conn_wait(&c, 200);
		if (w < 0)
			break;
		if (w == 0)
			continue;
		uint8_t type, flags;
		uint32_t len;
		if (!read_message(hc, &c, &type, &flags, &len))
			break;
		last_rx = os_gettime_ns();
		if (!handle_message(hc, &c, type, flags, hc->rx, len))
			break;
	}

	if (hc->stop) {
		static const char bye[] = "{\"code\":\"closing\",\"message\":\"OBS leállította a forrást\"}";
		hc_conn_send_frame(&c, HC_MSG_BYE, 0, bye, (uint32_t)(sizeof(bye) - 1));
	}
	hc_conn_close(&c);
	hc->got_keyframe = false;
	hc->thermal_step = 0;
	pthread_mutex_lock(&hc->mutex);
	hc->thermal_text[0] = '\0';
	pthread_mutex_unlock(&hc->mutex);
	obs_log(LOG_INFO, "Kapcsolat lezárva: %s", st->name);
	return 1;
}

/* ------------------------------------------------------------------ kapcsolat szál */

static void wait_ms(struct hc_source *hc, int ms)
{
	for (int w = 0; w < ms && !hc->stop; w += 100)
		os_sleep_ms(100);
}

#define MAX_HITS 4

static void *connection_thread(void *param)
{
	struct hc_source *hc = param;
	os_set_thread_name("horton-cam-net");
	int backoff_ms = 1000;

	while (!hc->stop) {
		struct hc_settings st;
		pthread_mutex_lock(&hc->mutex);
		st = hc->settings;
		pthread_mutex_unlock(&hc->mutex);

		if (!hc_global_identity.loaded) {
			wait_ms(hc, 2000);
			continue;
		}

		if (!st.paired) {
			/* ---- párosítás: QR-kód csak kérésre, 5 percig */
			if (hc->pairing_active && os_gettime_ns() - hc->pair_created_ns > PAIRING_TTL_NS) {
				end_pairing(hc);
				obs_source_output_video(hc->feed, NULL);
				obs_log(LOG_INFO, "A párosítási QR-kód lejárt. Új kód: forrás tulajdonságai → Párosítás indítása");
			}
			if (!hc->pairing_active) {
				if (!hc->pair_request) {
					wait_ms(hc, 500);
					continue;
				}
				hc->pair_request = false;
				start_pairing(hc);
			}
			char hex[17];
			to_hex(hc->pair_id, 8, hex);
			struct hc_mdns_hit hits[MAX_HITS];
			int n = 0;
			if (st.manual_valid) {
				snprintf(hits[0].ip, sizeof(hits[0].ip), "%s", st.manual_ip);
				hits[0].port = st.manual_port;
				n = 1;
			} else {
				n = hc_mdns_find_all("pr", hex, hits, MAX_HITS);
			}
			bool paired = false;
			for (int i = 0; i < n && !paired && !hc->stop; i++)
				paired = try_pair(hc, hits[i].ip, hits[i].port);
			if (paired) {
				end_pairing(hc);
				obs_source_output_video(hc->feed, NULL); /* QR eltüntetése */
				backoff_ms = 1000;
				continue;
			}
			if (!n)
				hc_mdns_refresh();
			wait_ms(hc, 1000);
			continue;
		}

		/* ---- párosított telefon keresése (napi azonosító: tegnap/ma/holnap, óraeltérés ellen) */
		struct hc_mdns_hit hits[MAX_HITS * 3];
		int n = 0;
		if (st.manual_valid) {
			snprintf(hits[0].ip, sizeof(hits[0].ip), "%s", st.manual_ip);
			hits[0].port = st.manual_port;
			n = 1;
		} else {
			for (int d = 0; d <= 2 && n < MAX_HITS * 3; d++) {
				char tag[17];
				day_tag(st.fp, hc_global_identity.fingerprint, d == 0 ? 0 : (d == 1 ? -1 : 1), tag);
				n += hc_mdns_find_all("t", tag, hits + n, MAX_HITS * 3 - n);
			}
		}
		bool connected = false;
		for (int i = 0; i < n && !connected && !hc->stop; i++) {
			uint64_t start = os_gettime_ns();
			int r = run_session(hc, &st, hits[i].ip, hits[i].port);
			if (r < 0 && !st.manual_valid)
				hc_mdns_forget(hits[i].ip, hits[i].port); /* hamis hirdetés: ne próbáljuk újra */
			if (r > 0) {
				connected = true;
				if (os_gettime_ns() - start > 10000000000ULL)
					backoff_ms = 1000;
			}
		}
		if (!n)
			hc_mdns_refresh();
		wait_ms(hc, backoff_ms);
		backoff_ms = backoff_ms >= 8000 ? 10000 : backoff_ms * 2;
	}
	end_pairing(hc);
	return NULL;
}

static void stop_thread(struct hc_source *hc)
{
	if (!hc->thread_active)
		return;
	hc->stop = true;
	pthread_join(hc->thread, NULL);
	hc->thread_active = false;
	hc->stop = false;
}

static void start_thread(struct hc_source *hc)
{
	hc->stop = false;
	if (pthread_create(&hc->thread, NULL, connection_thread, hc) == 0)
		hc->thread_active = true;
}

/* ------------------------------------------------------------------ OBS-forrás */

static const char *hc_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("HortonCam.Name");
}

static void read_settings(struct hc_settings *st, obs_data_t *s)
{
	memset(st, 0, sizeof(*st));

	st->paired = from_hex(obs_data_get_string(s, S_PAIRED_FP), st->fp, 32);
	if (st->paired) {
		to_hex(st->fp, 8, st->id_hex);
		snprintf(st->name, sizeof(st->name), "%s", obs_data_get_string(s, S_PAIRED_NAME));
	}
	const char *manual = obs_data_get_string(s, S_MANUAL_ADDR);
	st->manual_valid = manual && *manual &&
			   hc_parse_address(manual, st->manual_ip, sizeof(st->manual_ip), &st->manual_port);

	int w = 0, h = 0; /* "max": a kamera legnagyobb mérete */
	const char *res = obs_data_get_string(s, S_RESOLUTION);
	if (strcmp(res, "max") != 0 &&
	    (sscanf(res, "%dx%d", &w, &h) != 2 || w < 320 || h < 240 || w > 7680 || h > 4320)) {
		w = 0;
		h = 0;
	}
	st->width = w;
	st->height = h;
	st->fps = (int)obs_data_get_int(s, S_FPS);
	if (st->fps < 1 || st->fps > 60)
		st->fps = 30;
	snprintf(st->codec, sizeof(st->codec), "%s",
		 strcmp(obs_data_get_string(s, S_CODEC), "h264") == 0 ? "h264" : "h265");
	st->bitrate_mbps = (int)obs_data_get_int(s, S_BITRATE);
	if (st->bitrate_mbps < 1 || st->bitrate_mbps > 100)
		st->bitrate_mbps = 20;
}

static void read_view(struct hc_view *v, obs_data_t *s)
{
	long long m = obs_data_get_int(s, S_ROTATION);
	v->mode = valid_mode(m) ? (int)m : VIEW_AUTO;
	v->flip_h = obs_data_get_bool(s, S_FLIP_H);
	v->flip_v = obs_data_get_bool(s, S_FLIP_V);
	const char *cam = obs_data_get_string(s, S_CAMERA);
	if (valid_cam_id(cam))
		snprintf(v->camera, sizeof(v->camera), "%s", cam);
	v->light = obs_data_get_bool(s, S_LIGHT);
	long long lvl = obs_data_get_int(s, S_LIGHT_LEVEL);
	v->light_level = (lvl >= 1 && lvl <= 100) ? (int)lvl : 0;
}

static void hc_update(void *data, obs_data_t *settings)
{
	struct hc_source *hc = data;
	struct hc_settings st;
	read_settings(&st, settings);
	/* A forrás mérete a jelenetben: „Maximum”-nál mindig 4K, így kameraváltáskor sem ugrik. */
	os_atomic_set_long(&hc->out_w, st.width ? st.width : 3840);
	os_atomic_set_long(&hc->out_h, st.height ? st.height : 2160);

	struct hc_view v;
	memset(&v, 0, sizeof(v));
	read_view(&v, settings);
	pthread_mutex_lock(&hc->mutex);
	if (!hc->view_init) {
		/* Első betöltés: a telefon fogja megmondani a tényleges irányt. */
		hc->cfg_view = v;
		hc->view_init = true;
		if (v.mode != VIEW_AUTO) {
			os_atomic_set_long(&hc->r_rot, v.mode);
			os_atomic_set_long(&hc->r_flip_h, v.flip_h);
			os_atomic_set_long(&hc->r_flip_v, v.flip_v);
		}
	} else if (memcmp(&v, &hc->cfg_view, sizeof(v)) != 0) {
		/* A felhasználó az OBS-ben állította át: elküldjük a telefonnak. */
		hc->cfg_view = v;
		hc->view_dirty = true;
	}
	pthread_mutex_unlock(&hc->mutex);

	pthread_mutex_lock(&hc->mutex);
	bool same = hc->thread_active && memcmp(&hc->settings, &st, sizeof(st)) == 0;
	pthread_mutex_unlock(&hc->mutex);
	if (same)
		return;

	stop_thread(hc);
	pthread_mutex_lock(&hc->mutex);
	hc->settings = st;
	pthread_mutex_unlock(&hc->mutex);
	start_thread(hc);
}

static void *hc_create(obs_data_t *settings, obs_source_t *source)
{
	struct hc_source *hc = bzalloc(sizeof(*hc));
	hc->source = source;
	pthread_mutex_init(&hc->mutex, NULL);
	/* Csak a frissen hozzáadott forrásnál jelenjen meg magától a QR-kód (mentett, párosítatlan forrásnál gombbal). */
	hc->pair_request = !obs_data_has_user_value(settings, S_PAIRED_FP) && !obs_data_get_bool(settings, "hc_created");
	obs_data_set_bool(settings, "hc_created", true);
	hc->feed = obs_source_create_private("horton_cam_feed", "horton-cam-feed", NULL);
	if (hc->feed)
		obs_source_set_async_unbuffered(hc->feed, true);
	hc_update(hc, settings);
	return hc;
}

static void hc_destroy(void *data)
{
	struct hc_source *hc = data;
	stop_thread(hc);
	obs_source_release(hc->feed);
	hc_decoder_destroy(hc->dec);
	bfree(hc->rx);
	bfree(hc->pkt);
	bfree(hc->codec_config);
	pthread_mutex_destroy(&hc->mutex);
	bfree(hc);
}

static void hc_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, S_MANUAL_ADDR, "");
	obs_data_set_default_string(settings, S_CAMERA, "");
	obs_data_set_default_string(settings, S_RESOLUTION, "max");
	obs_data_set_default_int(settings, S_FPS, 30);
	obs_data_set_default_string(settings, S_CODEC, "h265");
	obs_data_set_default_int(settings, S_BITRATE, 20);
	obs_data_set_default_int(settings, S_ROTATION, VIEW_AUTO);
	obs_data_set_default_bool(settings, S_FLIP_H, false);
	obs_data_set_default_bool(settings, S_FLIP_V, false);
	obs_data_set_default_bool(settings, S_LIGHT, false);
	obs_data_set_default_int(settings, S_LIGHT_LEVEL, 0);
}

static bool unpair_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct hc_source *hc = data;
	hc->pair_request = true;
	obs_data_t *s = obs_source_get_settings(hc->source);
	obs_data_set_string(s, S_PAIRED_FP, "");
	obs_data_set_string(s, S_PAIRED_ID, "");
	obs_data_set_string(s, S_PAIRED_NAME, "");
	obs_source_update(hc->source, s);
	obs_data_release(s);
	obs_log(LOG_INFO, "Párosítás törölve – új QR-kód a forrás képén (5 percig)");
	return true;
}

static bool pair_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct hc_source *hc = data;
	hc->pair_request = true;
	obs_log(LOG_INFO, "Párosítás indítása – QR-kód a forrás képén (5 percig)");
	return false;
}

static obs_properties_t *hc_properties(void *data)
{
	struct hc_source *hc = data;
	obs_properties_t *props = obs_properties_create();

	struct dstr status = {0};
	bool paired = false;
	if (hc) {
		pthread_mutex_lock(&hc->mutex);
		paired = hc->settings.paired;
		if (paired)
			dstr_printf(&status, "%s %s", obs_module_text("HortonCam.PairedWith"), hc->settings.name);
		pthread_mutex_unlock(&hc->mutex);
	}
	if (!paired) {
		/* A telefon párosításkor ezt az azonosítót mutatja: így ellenőrizhető, hogy a saját gépünk QR-kódját olvasta be. */
		const uint8_t *f = hc_global_identity.fingerprint;
		dstr_printf(&status, "%s %s %02x%02x %02x%02x", obs_module_text("HortonCam.NotPaired"),
			    obs_module_text("HortonCam.PcId"), f[0], f[1], f[2], f[3]);
	}
	obs_property_t *info = obs_properties_add_text(props, "pair_status", status.array, OBS_TEXT_INFO);
	UNUSED_PARAMETER(info);
	dstr_free(&status);
	if (paired)
		obs_properties_add_button2(props, "unpair", obs_module_text("HortonCam.Unpair"), unpair_clicked, hc);
	else if (hc)
		obs_properties_add_button2(props, "pair", obs_module_text("HortonCam.StartPairing"), pair_clicked, hc);
	if (hc) {
		char th[128];
		pthread_mutex_lock(&hc->mutex);
		snprintf(th, sizeof(th), "%s", hc->thermal_text);
		pthread_mutex_unlock(&hc->mutex);
		if (th[0])
			obs_properties_add_text(props, "thermal_status", th, OBS_TEXT_INFO);
	}

	obs_property_t *rot = obs_properties_add_list(props, S_ROTATION, obs_module_text("HortonCam.Rotation"),
						      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(rot, obs_module_text("HortonCam.RotationAuto"), VIEW_AUTO);
	obs_property_list_add_int(rot, "0°", 0);
	obs_property_list_add_int(rot, "90°", 90);
	obs_property_list_add_int(rot, "180°", 180);
	obs_property_list_add_int(rot, "270°", 270);
	obs_properties_add_bool(props, S_FLIP_H, obs_module_text("HortonCam.FlipH"));
	obs_properties_add_bool(props, S_FLIP_V, obs_module_text("HortonCam.FlipV"));

	int lmax = 1;
	char lkind[16] = "";
	if (hc) {
		pthread_mutex_lock(&hc->mutex);
		lmax = hc->light_max;
		snprintf(lkind, sizeof(lkind), "%s", hc->light_kind);
		pthread_mutex_unlock(&hc->mutex);
	}
	const char *lkey = strcmp(lkind, "led") == 0      ? "HortonCam.LightLed"
			   : strcmp(lkind, "screen") == 0 ? "HortonCam.LightScreen"
			   : strcmp(lkind, "none") == 0   ? "HortonCam.LightNone"
							  : "HortonCam.Light";
	obs_properties_add_bool(props, S_LIGHT, obs_module_text(lkey));
	if (strcmp(lkind, "led") == 0 && lmax > 1)
		obs_properties_add_int_slider(props, S_LIGHT_LEVEL, obs_module_text("HortonCam.LightLevel"), 1, lmax, 1);

	obs_property_t *camp = obs_properties_add_list(props, S_CAMERA, obs_module_text("HortonCam.Camera"),
						       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	int ncam = 0;
	if (hc) {
		pthread_mutex_lock(&hc->mutex);
		for (int i = 0; i < hc->cam_count; i++)
			obs_property_list_add_string(camp, hc->cams[i].label, hc->cams[i].id);
		ncam = hc->cam_count;
		pthread_mutex_unlock(&hc->mutex);
	}
	if (!ncam)
		obs_property_list_add_string(camp, obs_module_text("HortonCam.CameraUnknown"), "");

	obs_property_t *res = obs_properties_add_list(props, S_RESOLUTION, obs_module_text("HortonCam.Resolution"),
						      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(res, obs_module_text("HortonCam.ResolutionMax"), "max");
	obs_property_list_add_string(res, "3840x2160 (4K)", "3840x2160");
	obs_property_list_add_string(res, "2560x1440", "2560x1440");
	obs_property_list_add_string(res, "1920x1080 (Full HD)", "1920x1080");
	obs_property_list_add_string(res, "1280x720", "1280x720");

	obs_property_t *fps = obs_properties_add_list(props, S_FPS, obs_module_text("HortonCam.FPS"),
						      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(fps, "30", 30);
	obs_property_list_add_int(fps, "24", 24);
	obs_property_list_add_int(fps, "60", 60);

	obs_property_t *codec = obs_properties_add_list(props, S_CODEC, obs_module_text("HortonCam.Codec"),
							OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(codec, "H.265 (HEVC)", "h265");
	obs_property_list_add_string(codec, "H.264 (AVC)", "h264");

	obs_properties_add_int_slider(props, S_BITRATE, obs_module_text("HortonCam.Bitrate"), 2, 50, 1);
	obs_properties_add_text(props, S_MANUAL_ADDR, obs_module_text("HortonCam.ManualAddress"), OBS_TEXT_DEFAULT);
	return props;
}

/* ------------------------------------------------------------------ kirajzolás (GPU: forgatás, tükrözés, méretezés) */

static void current_view(struct hc_source *hc, long *rot, bool *fh, bool *fv)
{
	if (os_atomic_load_long(&hc->show_qr)) {
		*rot = 0; /* a QR-kódot mindig egyenesen mutatjuk */
		*fh = *fv = false;
		return;
	}
	*rot = os_atomic_load_long(&hc->r_rot);
	*fh = os_atomic_load_long(&hc->r_flip_h) != 0;
	*fv = os_atomic_load_long(&hc->r_flip_v) != 0;
}

static uint32_t hc_get_width(void *data)
{
	struct hc_source *hc = data;
	long rot;
	bool fh, fv;
	current_view(hc, &rot, &fh, &fv);
	return (uint32_t)((rot % 180) ? os_atomic_load_long(&hc->out_h) : os_atomic_load_long(&hc->out_w));
}

static uint32_t hc_get_height(void *data)
{
	struct hc_source *hc = data;
	long rot;
	bool fh, fv;
	current_view(hc, &rot, &fh, &fv);
	return (uint32_t)((rot % 180) ? os_atomic_load_long(&hc->out_w) : os_atomic_load_long(&hc->out_h));
}

/* A belső kép a beállított méretbe illesztve (pl. hővédelmi 1080p is 4K helyet tölt ki), forgatva, tükrözve. */
static void hc_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct hc_source *hc = data;
	if (!hc->feed)
		return;
	uint32_t cw = obs_source_get_width(hc->feed), ch = obs_source_get_height(hc->feed);
	if (!cw || !ch)
		return;
	long rot;
	bool fh, fv;
	current_view(hc, &rot, &fh, &fv);
	float W = (float)hc_get_width(hc), H = (float)hc_get_height(hc);
	float rw = (float)((rot % 180) ? ch : cw), rh = (float)((rot % 180) ? cw : ch);
	float scale = fminf(W / rw, H / rh);

	/* A műveletek fordított sorrendben hatnak: középre tolás → méretezés → forgatás → tükrözés → kimenet közepe. */
	gs_matrix_push();
	gs_matrix_translate3f(W * 0.5f, H * 0.5f, 0.0f);
	if (fh || fv)
		gs_matrix_scale3f(fh ? -1.0f : 1.0f, fv ? -1.0f : 1.0f, 1.0f);
	if (rot)
		gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, RAD((float)rot)); /* pozitív szög = óramutató szerint */
	gs_matrix_scale3f(scale, scale, 1.0f);
	gs_matrix_translate3f(-(float)cw * 0.5f, -(float)ch * 0.5f, 0.0f);
	obs_source_video_render(hc->feed);
	gs_matrix_pop();
}

static void hc_enum_active(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct hc_source *hc = data;
	if (hc->feed)
		cb(hc->source, hc->feed, param);
}

/* ---- belső forrás: csak a dekódolt képet tárolja, a listában nem jelenik meg */

static const char *feed_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "Horton Cam feed";
}

static void *feed_create(obs_data_t *settings, obs_source_t *source)
{
	UNUSED_PARAMETER(settings);
	return source;
}

static void feed_destroy(void *data)
{
	UNUSED_PARAMETER(data);
}

struct obs_source_info hc_feed_info = {
	.id = "horton_cam_feed",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_DO_NOT_DUPLICATE,
	.get_name = feed_get_name,
	.create = feed_create,
	.destroy = feed_destroy,
};

struct obs_source_info hc_source_info = {
	.id = "horton_cam_source",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB | OBS_SOURCE_DO_NOT_DUPLICATE,
	.get_width = hc_get_width,
	.get_height = hc_get_height,
	.video_render = hc_video_render,
	.enum_active_sources = hc_enum_active,
	.get_name = hc_get_name,
	.create = hc_create,
	.destroy = hc_destroy,
	.update = hc_update,
	.get_defaults = hc_defaults,
	.get_properties = hc_properties,
	.icon_type = OBS_ICON_TYPE_CAMERA,
};
