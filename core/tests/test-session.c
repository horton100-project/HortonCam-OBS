/*
 * Horton Cam mag – teljes folyamat egy „ál-telefonnal” (127.0.0.1, valódi TLS 1.3):
 *  1. párosítás QR-kódból (HMAC mindkét irányban, a telefon ellenőrzi a gép ujjlenyomatát),
 *  2. párosított kapcsolat: HELLO/CONFIG, kameralista, képirány, fény, hővédelem, beállítás küldése, BYE,
 *  3. idegen telefon a címen: a gép a kézfogás közben elutasítja (ujjlenyomat-rögzítés),
 *  4. túl nagy üzenet: a gép bontja a kapcsolatot.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-test.h"
#include "hc-client.h"
#include "hc-identity.h"
#include "hc-net.h"
#include "hc-pair.h"
#include "hc-platform.h"
#include "hc-proto.h"
#include "hc-threading.h"
#include "hc-util.h"
#include "../src/hc-mdns-table.h"

#include <arpa/inet.h>
#include <jansson.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <netinet/in.h>
#include <poll.h>
#include <psa/crypto.h>
#include <sys/socket.h>
#include <unistd.h>

/* ------------------------------------------------------------------ naplógyűjtés */

static hc_mutex log_mx;
static char log_buf[65536];
static size_t log_len;

static void capture_log(int level, const char *msg)
{
	(void)level;
	hc_mutex_lock(&log_mx);
	size_t n = strlen(msg);
	if (log_len + n + 2 < sizeof(log_buf)) {
		memcpy(log_buf + log_len, msg, n);
		log_len += n;
		log_buf[log_len++] = '\n';
		log_buf[log_len] = 0;
	}
	hc_mutex_unlock(&log_mx);
	if (getenv("HC_TEST_VERBOSE"))
		fprintf(stderr, "  [log] %s\n", msg);
}

static bool log_has(const char *s)
{
	hc_mutex_lock(&log_mx);
	bool r = strstr(log_buf, s) != NULL;
	hc_mutex_unlock(&log_mx);
	return r;
}

static bool wait_log(const char *s, int ms)
{
	for (int w = 0; w < ms; w += 20) {
		if (log_has(s))
			return true;
		hc_sleep_ms(20);
	}
	return false;
}

/* ------------------------------------------------------------------ ál-telefon (TLS-szerver) */

struct phone {
	struct hc_identity id;
	int lsock;
	uint16_t port;
};

struct ptls {
	int sock;
	mbedtls_ssl_context ssl;
	mbedtls_ssl_config conf;
	uint8_t peer_fp[32];
};

static int p_send(void *ctx, const unsigned char *b, size_t n)
{
	int r = (int)send(*(int *)ctx, b, n, MSG_NOSIGNAL);
	return r < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;
}

static int p_recv(void *ctx, unsigned char *b, size_t n)
{
	struct pollfd p = {*(int *)ctx, POLLIN, 0};
	if (poll(&p, 1, 5000) <= 0)
		return MBEDTLS_ERR_SSL_TIMEOUT;
	int r = (int)recv(*(int *)ctx, b, n, 0);
	if (r == 0)
		return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
	return r < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;
}

static int p_rng(void *ctx, unsigned char *out, size_t len)
{
	(void)ctx;
	return hc_random(out, len) ? 0 : -1;
}

static int p_verify(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
	(void)ctx;
	(void)crt;
	(void)depth;
	*flags = 0; /* a valódi app is ujjlenyomattal ellenőriz (lent) */
	return 0;
}

static bool phone_init(struct phone *ph, const char *dir)
{
	if (!hc_identity_init(&ph->id, dir, "Horton Cam Teszt Telefon"))
		return false;
	ph->lsock = socket(AF_INET, SOCK_STREAM, 0);
	int one = 1;
	setsockopt(ph->lsock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in sa = {0};
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(ph->lsock, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ph->lsock, 4) != 0)
		return false;
	socklen_t sl = sizeof(sa);
	getsockname(ph->lsock, (struct sockaddr *)&sa, &sl);
	ph->port = ntohs(sa.sin_port);
	return true;
}

/* Az előző tesztből a várakozási sorban maradt kapcsolatok eldobása. */
static void phone_drain(struct phone *ph)
{
	for (;;) {
		struct pollfd p = {ph->lsock, POLLIN, 0};
		if (poll(&p, 1, 0) <= 0)
			return;
		int s = accept(ph->lsock, NULL, NULL);
		if (s < 0)
			return;
		close(s);
	}
}

/* Kapcsolat fogadása + TLS 1.3 kézfogás (kölcsönös: a gép tanúsítványát kérjük). 0 = siker. */
static int phone_accept(struct phone *ph, struct ptls *t, int timeout_ms)
{
	memset(t, 0, sizeof(*t));
	t->sock = -1;
	mbedtls_ssl_init(&t->ssl);
	mbedtls_ssl_config_init(&t->conf);
	struct pollfd p = {ph->lsock, POLLIN, 0};
	if (poll(&p, 1, timeout_ms) <= 0)
		return -100;
	t->sock = accept(ph->lsock, NULL, NULL);
	if (t->sock < 0)
		return -101;
	mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
				    MBEDTLS_SSL_PRESET_DEFAULT);
	mbedtls_ssl_conf_min_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_3);
	mbedtls_ssl_conf_max_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_3);
	mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_verify(&t->conf, p_verify, NULL);
	/* nincs CA: önaláírt tanúsítványok, a hitelesítés ujjlenyomattal történik (p_verify + ellenőrzés lent) */
	mbedtls_ssl_conf_ca_chain(&t->conf, &ph->id.cert, NULL);
	mbedtls_ssl_conf_rng(&t->conf, p_rng, NULL);
	mbedtls_ssl_conf_own_cert(&t->conf, &ph->id.cert, &ph->id.key);
	mbedtls_ssl_setup(&t->ssl, &t->conf);
	mbedtls_ssl_set_bio(&t->ssl, &t->sock, p_send, p_recv, NULL);
	int r;
	while ((r = mbedtls_ssl_handshake(&t->ssl)) != 0) {
		if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE)
			return r;
	}
	const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&t->ssl);
	if (!peer)
		return -102;
	mbedtls_sha256(peer->raw.p, peer->raw.len, t->peer_fp, 0);
	return 0;
}

static void ptls_close(struct ptls *t)
{
	mbedtls_ssl_close_notify(&t->ssl);
	mbedtls_ssl_free(&t->ssl);
	mbedtls_ssl_config_free(&t->conf);
	if (t->sock >= 0)
		close(t->sock);
	t->sock = -1;
}

static bool p_read_all(struct ptls *t, uint8_t *b, size_t n)
{
	size_t got = 0;
	while (got < n) {
		int r = mbedtls_ssl_read(&t->ssl, b + got, n - got);
		if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
			continue;
		if (r <= 0)
			return false;
		got += (size_t)r;
	}
	return true;
}

static bool p_write_all(struct ptls *t, const uint8_t *b, size_t n)
{
	size_t sent = 0;
	while (sent < n) {
		int r = mbedtls_ssl_write(&t->ssl, b + sent, n - sent);
		if (r == MBEDTLS_ERR_SSL_WANT_WRITE)
			continue;
		if (r <= 0)
			return false;
		sent += (size_t)r;
	}
	return true;
}

static bool p_send_frame(struct ptls *t, uint8_t type, const void *pl, uint32_t len)
{
	uint8_t h[8] = {type, 0, 0, 0, (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
	return p_write_all(t, h, 8) && (len == 0 || p_write_all(t, pl, len));
}

static bool p_send_json(struct ptls *t, uint8_t type, const char *json)
{
	return p_send_frame(t, type, json, (uint32_t)strlen(json));
}

/* A következő, adott típusú üzenet (a PING-eket átugorja). buf: legalább 65537 bájt. */
static bool p_read_type(struct ptls *t, uint8_t want, uint8_t *buf, uint32_t *len)
{
	for (int i = 0; i < 50; i++) {
		uint8_t h[8];
		if (!p_read_all(t, h, 8))
			return false;
		uint32_t n = ((uint32_t)h[4] << 24) | ((uint32_t)h[5] << 16) | ((uint32_t)h[6] << 8) | h[7];
		if (n > 65536 || !p_read_all(t, buf, n))
			return false;
		buf[n] = 0;
		if (h[0] == want) {
			*len = n;
			return true;
		}
	}
	return false;
}

/* ------------------------------------------------------------------ a gazdaprogram (mint az OBS-plugin) */

struct host {
	hc_mutex mx;
	char url[HC_PAIR_URL_MAX];
	int qr_shown, qr_hidden, clears;
	bool paired;
	uint8_t paired_fp[32];
	char paired_name[64];
	int views;
	struct hc_view last_view;
};

static void h_qr_show(void *ctx, const char *url)
{
	struct host *h = ctx;
	hc_mutex_lock(&h->mx);
	snprintf(h->url, sizeof(h->url), "%s", url);
	h->qr_shown++;
	hc_mutex_unlock(&h->mx);
}

static void h_qr_hide(void *ctx, bool was)
{
	struct host *h = ctx;
	hc_mutex_lock(&h->mx);
	if (was)
		h->qr_hidden++;
	hc_mutex_unlock(&h->mx);
}

static void h_clear(void *ctx)
{
	struct host *h = ctx;
	hc_mutex_lock(&h->mx);
	h->clears++;
	hc_mutex_unlock(&h->mx);
}

static void h_paired(void *ctx, const uint8_t fp[32], const char *name)
{
	struct host *h = ctx;
	hc_mutex_lock(&h->mx);
	h->paired = true;
	memcpy(h->paired_fp, fp, 32);
	snprintf(h->paired_name, sizeof(h->paired_name), "%s", name);
	hc_mutex_unlock(&h->mx);
}

static void h_view(void *ctx, const struct hc_view *v)
{
	struct host *h = ctx;
	hc_mutex_lock(&h->mx);
	h->views++;
	h->last_view = *v;
	hc_mutex_unlock(&h->mx);
}

static hc_client *make_client(struct hc_identity *pc, struct host *h, bool pair_request)
{
	struct hc_client_callbacks cb = {.ctx = h,
					 .qr_show = h_qr_show,
					 .qr_hide = h_qr_hide,
					 .clear = h_clear,
					 .paired = h_paired,
					 .view_from_phone = h_view};
	return hc_client_create(pc, "horton-cam-test 1", &cb, pair_request);
}

static void base_settings(struct hc_client_settings *st, uint16_t port)
{
	memset(st, 0, sizeof(*st));
	st->manual_valid = true;
	snprintf(st->manual_ip, sizeof(st->manual_ip), "127.0.0.1");
	st->manual_port = port;
	st->fps = 30;
	st->bitrate_mbps = 20;
	snprintf(st->codec, sizeof(st->codec), "h265");
}

/* base64url → bájtok (a QR-kódból a teszt-telefon így olvassa ki a titkot) */
static size_t b64url_dec(const char *s, size_t n, uint8_t *out)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	uint32_t acc = 0;
	int bits = 0;
	size_t o = 0;
	for (size_t i = 0; i < n; i++) {
		const char *p = strchr(t, s[i]);
		if (!p || !s[i])
			break;
		acc = (acc << 6) | (uint32_t)(p - t);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[o++] = (uint8_t)(acc >> bits);
		}
	}
	return o;
}

static size_t url_param(const char *url, const char *key, uint8_t *out)
{
	char k[8];
	snprintf(k, sizeof(k), "%s=", key);
	const char *p = strstr(url, k);
	if (!p)
		return 0;
	p += strlen(k);
	size_t n = strcspn(p, "&");
	return b64url_dec(p, n, out);
}

/* ------------------------------------------------------------------ 1. párosítás */

static void scenario_pairing(struct hc_identity *pc, struct phone *ph, struct host *h)
{
	hc_client *c = make_client(pc, h, true);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	struct hc_view v;
	memset(&v, 0, sizeof(v));
	v.mode = HC_VIEW_AUTO;
	hc_client_set_view(c, &v);
	hc_client_update(c, &st);

	struct ptls t;
	int ar = phone_accept(ph, &t, 5000);
	if (ar)
		fprintf(stderr, "phone_accept: -0x%04x\n", (unsigned)-ar);
	CHECK(ar == 0);
	/* a QR-kód már látszik, és benne a gép valódi ujjlenyomata */
	hc_mutex_lock(&h->mx);
	char url[HC_PAIR_URL_MAX];
	snprintf(url, sizeof(url), "%s", h->url);
	hc_mutex_unlock(&h->mx);
	CHECK(h->qr_shown == 1);
	CHECK(strncmp(url, "hcam://pair?v=1&id=", 19) == 0);
	uint8_t id[16], sec[32], qr_pc[40];
	CHECK(url_param(url, "id", id) == 8);
	CHECK(url_param(url, "s", sec) == 16);
	CHECK(url_param(url, "pc", qr_pc) == 32 && memcmp(qr_pc, pc->fingerprint, 32) == 0);
	/* a TLS-ben bemutatott tanúsítvány is a gépé */
	CHECK(memcmp(t.peer_fp, pc->fingerprint, 32) == 0);

	static uint8_t buf[65537];
	uint32_t len = 0;
	CHECK(p_read_type(&t, HC_MSG_PAIR_PROOF, buf, &len) && len == 32);
	uint8_t expect[32];
	CHECK(hc_pair_proof(sec, HC_PAIR_LABEL_PC, id, pc->fingerprint, ph->id.fingerprint, expect));
	CHECK(memcmp(expect, buf, 32) == 0);

	uint8_t ok[32 + 64];
	CHECK(hc_pair_proof(sec, HC_PAIR_LABEL_PHONE, id, ph->id.fingerprint, pc->fingerprint, ok));
	const char *js = "{\"name\":\"Teszt\\ntelefon\"}";
	memcpy(ok + 32, js, strlen(js));
	CHECK(p_send_frame(&t, HC_MSG_PAIR_OK, ok, (uint32_t)(32 + strlen(js))));
	CHECK(wait_log("Sikeres párosítás: Teszt?telefon", 5000));
	ptls_close(&t);

	hc_mutex_lock(&h->mx);
	CHECK(h->paired && memcmp(h->paired_fp, ph->id.fingerprint, 32) == 0);
	CHECK_STR(h->paired_name, "Teszt?telefon"); /* vezérlőkarakter kiszűrve */
	CHECK(h->qr_hidden == 1 && h->clears >= 1);
	hc_mutex_unlock(&h->mx);
	struct hc_client_info info;
	hc_client_get_info(c, &info);
	CHECK(info.paired);
	hc_client_destroy(c);
}

/* Hamis telefon: rossz HMAC-kal válaszol – a gép nem fogadhatja el. */
static void scenario_pairing_bad_proof(struct hc_identity *pc, struct phone *ph, struct host *h)
{
	memset(h, 0, sizeof(*h));
	hc_mutex_init(&h->mx);
	phone_drain(ph);
	hc_client *c = make_client(pc, h, true);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	hc_client_update(c, &st);
	struct ptls t;
	/* Amíg a telefonon nyitva a jóváhagyó ablak, a telefon válasz nélkül zár: ez várakozás, nem hiba,
	 * és csak egyszer kerül a naplóba. */
	for (int i = 0; i < 3; i++) {
		CHECK(phone_accept(ph, &t, 5000) == 0);
		ptls_close(&t);
	}
	CHECK(wait_log("Várakozás a telefon jóváhagyására", 5000));
	CHECK(!log_has("nem hiteles"));
	CHECK(phone_accept(ph, &t, 5000) == 0);
	static uint8_t buf[65537];
	uint32_t len = 0;
	CHECK(p_read_type(&t, HC_MSG_PAIR_PROOF, buf, &len));
	uint8_t bad[32] = {1, 2, 3};
	CHECK(p_send_frame(&t, HC_MSG_PAIR_OK, bad, 32));
	CHECK(wait_log("Párosítás sikertelen: a telefon válasza nem hiteles", 5000));
	ptls_close(&t);
	hc_client_destroy(c);
	CHECK(!h->paired);
	hc_mutex_lock(&log_mx);
	int waits = 0;
	for (const char *q = log_buf; (q = strstr(q, "Várakozás a telefon jóváhagyására")) != NULL; q++)
		waits++;
	hc_mutex_unlock(&log_mx);
	CHECK(waits == 1);
}

/* ------------------------------------------------------------------ 2. párosított kapcsolat */

static void scenario_session(struct hc_identity *pc, struct phone *ph, struct host *h)
{
	memset(h, 0, sizeof(*h));
	hc_mutex_init(&h->mx);
	phone_drain(ph);
	hc_client *c = make_client(pc, h, false);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	st.paired = true;
	memcpy(st.fp, ph->id.fingerprint, 32);
	snprintf(st.name, sizeof(st.name), "Teszt telefon");
	struct hc_view v;
	memset(&v, 0, sizeof(v));
	v.mode = HC_VIEW_AUTO;
	hc_client_set_view(c, &v);
	hc_client_update(c, &st);

	struct ptls t;
	CHECK(phone_accept(ph, &t, 5000) == 0);
	CHECK(memcmp(t.peer_fp, pc->fingerprint, 32) == 0);
	static uint8_t buf[65537];
	uint32_t len = 0;

	CHECK(p_read_type(&t, HC_MSG_HELLO, buf, &len));
	json_t *j = json_loads((const char *)buf, 0, NULL);
	CHECK(j && json_integer_value(json_object_get(j, "pv")) == 1);
	CHECK(j && strcmp(json_string_value(json_object_get(j, "app")), "horton-cam-test 1") == 0);
	json_decref(j);

	CHECK(p_read_type(&t, HC_MSG_CONFIG, buf, &len));
	j = json_loads((const char *)buf, 0, NULL);
	CHECK(j && json_integer_value(json_object_get(j, "width")) == 0);
	CHECK(j && json_integer_value(json_object_get(j, "fps")) == 30);
	CHECK(j && json_integer_value(json_object_get(j, "bitrate")) == 20000000);
	CHECK(j && strcmp(json_string_value(json_object_get(j, "codec")), "h265") == 0);
	CHECK(j && json_is_false(json_object_get(j, "pause")));
	json_decref(j);

	CHECK(p_send_json(&t, HC_MSG_HELLO,
			  "{\"pv\":1,\"name\":\"Teszt\",\"app\":\"0.1\",\"cameras\":["
			  "{\"id\":\"0\",\"label\":\"H\\u00e1ts\\u00f3\",\"light\":\"led\",\"torchMax\":5},"
			  "{\"id\":\"1x\",\"label\":\"rossz azonosito\"},"
			  "\"nem objektum\","
			  "{\"id\":\"1\",\"label\":\"El\\u00fcls\\u0151\",\"light\":\"screen\"}]}"));
	CHECK(p_send_json(&t, HC_MSG_STATUS,
			  "{\"view\":{\"mode\":-1,\"rot\":90,\"flipH\":true,\"flipV\":false,\"camera\":\"0\","
			  "\"light\":true,\"lightKind\":\"led\",\"lightLevel\":3,\"lightMax\":5},"
			  "\"thermalStep\":2,\"thermal\":3,\"fps\":30,\"tempC\":41.5}"));
	/* torlódás: a telefon sok képkockát dob el – a napló érthetően jelzi, egyszer */
	CHECK(p_send_json(&t, HC_MSG_STATUS, "{\"dropped\":5}"));
	CHECK(p_send_json(&t, HC_MSG_STATUS, "{\"dropped\":120}"));
	CHECK(p_send_json(&t, HC_MSG_STATUS, "{\"dropped\":300}"));
	CHECK(wait_log("Teszt telefon: a telefon nem tudja időben kiküldeni a képet (115 eldobott képkocka", 5000));
	/* hibás és duplikált kulcsos JSON: nem bontja a kapcsolatot, csak jelzi */
	CHECK(p_send_json(&t, HC_MSG_STATUS, "{\"a\":1,\"a\":2}"));
	CHECK(p_send_json(&t, HC_MSG_STATUS, "nem json"));
	CHECK(wait_log("Hibás JSON üzenet (típus 0x31)", 5000));
	CHECK(wait_log("HŐVÉDELEM – Teszt telefon", 5000));

	struct hc_client_info info;
	hc_client_get_info(c, &info);
	CHECK(info.cam_count == 2);
	CHECK_STR(info.cams[0].label, "H\xc3\xa1ts\xc3\xb3 (0)");
	CHECK_STR(info.cams[1].id, "1");
	CHECK_STR(info.light_kind, "led");
	CHECK(info.light_max == 5);
	CHECK_STR(info.thermal_text, "HortonCam.ThermalState 3 – HortonCam.Thermal2");
	long rot;
	bool fh, fv;
	hc_client_render_view(c, &rot, &fh, &fv);
	CHECK(rot == 90 && fh && !fv);
	hc_mutex_lock(&h->mx);
	CHECK(h->views == 1 && h->last_view.mode == HC_VIEW_AUTO && h->last_view.light &&
	      h->last_view.light_level == 3);
	CHECK_STR(h->last_view.camera, "0");
	hc_mutex_unlock(&h->mx);

	/* a gépen átállítják: CONTROL megy a telefonnak */
	struct hc_view nv = h->last_view;
	nv.mode = 180;
	nv.light = false;
	hc_client_set_view(c, &nv);
	CHECK(p_read_type(&t, HC_MSG_CONTROL, buf, &len));
	j = json_loads((const char *)buf, 0, NULL);
	json_t *jv = j ? json_object_get(j, "view") : NULL;
	CHECK(jv && json_integer_value(json_object_get(jv, "mode")) == 180);
	CHECK(jv && json_is_false(json_object_get(jv, "light")));
	CHECK(j && strcmp(json_string_value(json_object_get(j, "camera")), "0") == 0);
	json_decref(j);

	/* hővédelmi szünet: a kép törlődik */
	int clears_before = h->clears;
	CHECK(p_send_json(&t, HC_MSG_STATUS, "{\"thermalStep\":3,\"thermal\":5}"));
	CHECK(wait_log("HŐVÉDELEM – Teszt telefon", 5000));
	for (int w = 0; w < 2000 && h->clears == clears_before; w += 20)
		hc_sleep_ms(20);
	CHECK(h->clears > clears_before);

	CHECK(p_send_json(&t, HC_MSG_BYE, "{\"code\":\"test\",\"message\":\"v\\u00e9ge\"}"));
	CHECK(wait_log("A telefon bontotta a kapcsolatot: vége (test)", 5000));
	CHECK(wait_log("Kapcsolat lezárva: Teszt telefon", 5000));
	ptls_close(&t);
	hc_client_destroy(c);
}

/* ------------------------------------------------------------------ 3. idegen telefon a címen */

static void scenario_wrong_phone(struct hc_identity *pc, struct phone *ph)
{
	struct host h;
	memset(&h, 0, sizeof(h));
	hc_mutex_init(&h.mx);
	phone_drain(ph);
	hc_client *c = make_client(pc, &h, false);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	st.paired = true;
	memset(st.fp, 0xAB, 32); /* egy másik telefon ujjlenyomata */
	snprintf(st.name, sizeof(st.name), "Masik");
	hc_client_update(c, &st);
	struct ptls t;
	int r = phone_accept(ph, &t, 5000);
	CHECK(r != 0); /* a gép megszakítja a kézfogást, mielőtt a saját tanúsítványát elküldené */
	CHECK(wait_log("NEM a párosított telefon jelentkezett", 5000));
	ptls_close(&t);
	hc_client_destroy(c);
}

/* ------------------------------------------------------------------ 4. túl nagy üzenet */

static void scenario_oversize(struct hc_identity *pc, struct phone *ph)
{
	struct host h;
	memset(&h, 0, sizeof(h));
	hc_mutex_init(&h.mx);
	phone_drain(ph);
	hc_client *c = make_client(pc, &h, false);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	st.paired = true;
	memcpy(st.fp, ph->id.fingerprint, 32);
	snprintf(st.name, sizeof(st.name), "Nagy");
	hc_client_update(c, &st);
	struct ptls t;
	CHECK(phone_accept(ph, &t, 5000) == 0);
	/* STATUS fejléc 1 MiB-tal (a korlát 64 KiB) */
	uint8_t hdr[8] = {HC_MSG_STATUS, 0, 0, 0, 0, 0x10, 0, 0};
	CHECK(p_write_all(&t, hdr, 8));
	CHECK(wait_log("Túl nagy üzenet (típus 0x31, 1048576 bájt) – kapcsolat bontva", 5000));
	CHECK(wait_log("Kapcsolat lezárva: Nagy", 5000));
	ptls_close(&t);
	hc_client_destroy(c);
}

/* ------------------------------------------------------------------ 5. két forrás ugyanazzal a telefonnal */

static void scenario_same_phone_twice(struct hc_identity *pc, struct phone *ph)
{
	phone_drain(ph);
	struct host h1, h2;
	memset(&h1, 0, sizeof(h1));
	memset(&h2, 0, sizeof(h2));
	hc_mutex_init(&h1.mx);
	hc_mutex_init(&h2.mx);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	st.paired = true;
	memcpy(st.fp, ph->id.fingerprint, 32);
	snprintf(st.name, sizeof(st.name), "Iker");

	hc_client *a = make_client(pc, &h1, false);
	hc_client_update(a, &st);
	struct ptls t;
	CHECK(phone_accept(ph, &t, 5000) == 0);
	static uint8_t buf[65537];
	uint32_t len = 0;
	CHECK(p_read_type(&t, HC_MSG_HELLO, buf, &len));

	/* második forrás ugyanazzal a telefonnal: nem kapcsolódhat (nem ütheti ki az elsőt) */
	hc_client *b = make_client(pc, &h2, false);
	hc_client_update(b, &st);
	CHECK(wait_log("Iker: ezt a telefont egy másik Horton Cam forrás már használja", 5000));
	struct ptls t2;
	CHECK(phone_accept(ph, &t2, 3000) == -100); /* 3 mp alatt nem jött második kapcsolat */
	struct hc_client_info info;
	hc_client_get_info(b, &info);
	CHECK(info.in_use_elsewhere);
	hc_client_get_info(a, &info);
	CHECK(!info.in_use_elsewhere);

	/* az első forrás megszűnik: a második átveszi */
	ptls_close(&t);
	hc_client_destroy(a);
	CHECK(wait_log("Iker: a telefon felszabadult, ez a forrás veszi át", 6000));
	CHECK(phone_accept(ph, &t2, 15000) == 0);
	CHECK(p_read_type(&t2, HC_MSG_HELLO, buf, &len));
	hc_client_get_info(b, &info);
	CHECK(!info.in_use_elsewhere);
	ptls_close(&t2);
	hc_client_destroy(b);
}

/* ------------------------------------------------------------------ 6. már párosított telefon újrapárosítása másik forrásban */

static void scenario_repair_moves_phone(struct hc_identity *pc, struct phone *ph)
{
	phone_drain(ph);
	struct host ha, hb;
	memset(&ha, 0, sizeof(ha));
	memset(&hb, 0, sizeof(hb));
	hc_mutex_init(&ha.mx);
	hc_mutex_init(&hb.mx);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	st.paired = true;
	memcpy(st.fp, ph->id.fingerprint, 32);
	snprintf(st.name, sizeof(st.name), "Csere");

	/* A forrás közvetít a telefonról */
	hc_client *a = make_client(pc, &ha, false);
	hc_client_update(a, &st);
	struct ptls ta;
	CHECK(phone_accept(ph, &ta, 5000) == 0);
	static uint8_t buf[65537];
	uint32_t len = 0;
	CHECK(p_read_type(&ta, HC_MSG_HELLO, buf, &len));

	/* B forrás: párosítás ugyanazzal a telefonnal */
	hc_client *b = make_client(pc, &hb, true);
	struct hc_client_settings sb;
	base_settings(&sb, ph->port);
	hc_client_update(b, &sb);
	struct ptls tb;
	CHECK(phone_accept(ph, &tb, 5000) == 0);
	CHECK(p_read_type(&tb, HC_MSG_PAIR_PROOF, buf, &len) && len == 32);
	/* régebbi app: párosító válasz helyett közvetítést kezd (HELLO) – ez várakozás, nem „nem hiteles” */
	CHECK(p_send_json(&tb, HC_MSG_HELLO, "{\"pv\":1,\"name\":\"Csere\"}"));
	CHECK(wait_log("Várakozás a telefon jóváhagyására", 5000));
	ptls_close(&tb);

	/* a telefon (javított app) most párosít */
	hc_mutex_lock(&hb.mx);
	char url[HC_PAIR_URL_MAX];
	snprintf(url, sizeof(url), "%s", hb.url);
	hc_mutex_unlock(&hb.mx);
	uint8_t id[16], sec[32];
	CHECK(url_param(url, "id", id) == 8 && url_param(url, "s", sec) == 16);
	CHECK(phone_accept(ph, &tb, 5000) == 0);
	CHECK(p_read_type(&tb, HC_MSG_PAIR_PROOF, buf, &len) && len == 32);
	uint8_t ok[32 + 32];
	CHECK(hc_pair_proof(sec, HC_PAIR_LABEL_PHONE, id, ph->id.fingerprint, pc->fingerprint, ok));
	memcpy(ok + 32, "{\"name\":\"Csere\"}", 16);
	CHECK(p_send_frame(&tb, HC_MSG_PAIR_OK, ok, 48));
	CHECK(wait_log("Sikeres párosítás: Csere", 5000));
	ptls_close(&tb);
	CHECK(!log_has("Párosítás sikertelen: a telefon válasza nem hiteles\nVárakozás"));

	/* a telefon B-hez került: B közvetítésre kapcsolódik; a telefon A régi kapcsolatát bontja */
	struct ptls tb2;
	CHECK(phone_accept(ph, &tb2, 5000) == 0);
	CHECK(p_read_type(&tb2, HC_MSG_HELLO, buf, &len));
	ptls_close(&ta);
	CHECK(wait_log("Csere: ezt a telefont egy másik Horton Cam forrás már használja", 8000));
	struct hc_client_info ia, ib;
	hc_client_get_info(a, &ia);
	hc_client_get_info(b, &ib);
	CHECK(ia.in_use_elsewhere && !ib.in_use_elsewhere && ib.paired);

	/* A foglalt forrást a felhasználó újrapárosítja: a régi „foglalt” állapot nem ragadhat be
	 * (és nem írhatja, hogy „felszabadult”, mert valójában új párosításról van szó). */
	struct hc_client_settings sa;
	base_settings(&sa, 9);
	hc_client_update(a, &sa);
	hc_client_get_info(a, &ia);
	CHECK(!ia.in_use_elsewhere);
	CHECK(!log_has("Csere: a telefon felszabadult"));
	ptls_close(&tb2);
	hc_client_destroy(a);
	hc_client_destroy(b);
}

/* ------------------------------------------------------------------ 7. beállítás-módosítás QR-kód közben */

static void scenario_settings_change_keeps_pairing(struct hc_identity *pc)
{
	struct host h;
	memset(&h, 0, sizeof(h));
	hc_mutex_init(&h.mx);
	hc_client *c = make_client(pc, &h, true);
	struct hc_client_settings st;
	base_settings(&st, 9); /* senki nem figyel ott: csak a QR-kód számít */
	hc_client_update(c, &st);
	for (int w = 0; w < 3000 && h.qr_shown < 1; w += 20)
		hc_sleep_ms(20);
	CHECK(h.qr_shown == 1);
	st.fps = 24; /* a felhasználó a QR-kód közben átállít valamit */
	hc_client_update(c, &st);
	for (int w = 0; w < 3000 && h.qr_shown < 2; w += 20)
		hc_sleep_ms(20);
	CHECK(h.qr_shown == 2); /* a párosítás nem veszett el: új QR-kód jelent meg */
	hc_client_destroy(c);
}

/* ------------------------------------------------------------------ 8. a telefon egy TLS-rekord közepén elakad */

static void scenario_stalled_phone(struct hc_identity *pc, struct phone *ph)
{
	phone_drain(ph);
	struct host h;
	memset(&h, 0, sizeof(h));
	hc_mutex_init(&h.mx);
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	st.paired = true;
	memcpy(st.fp, ph->id.fingerprint, 32);
	snprintf(st.name, sizeof(st.name), "Elakad");

	/* a) magától bont 15 mp után */
	hc_client *c = make_client(pc, &h, false);
	hc_client_update(c, &st);
	struct ptls t;
	CHECK(phone_accept(ph, &t, 5000) == 0);
	static uint8_t buf[65537];
	uint32_t len = 0;
	CHECK(p_read_type(&t, HC_MSG_HELLO, buf, &len));
	/* fél TLS-rekord közvetlenül a socketre: fejléc 16 KiB-ról, de csak 100 bájt adat */
	uint8_t partial[105] = {0x17, 0x03, 0x03, 0x40, 0x00};
	CHECK(send(t.sock, partial, sizeof(partial), MSG_NOSIGNAL) == (ssize_t)sizeof(partial));
	uint64_t t0 = hc_time_ns();
	CHECK(wait_log("Kapcsolat lezárva: Elakad", 25000));
	CHECK(log_has("15 mp óta nem érkezett adat egy üzenet közepén"));
	uint64_t dt = (hc_time_ns() - t0) / 1000000ULL;
	CHECK(dt >= 10000 && dt <= 20000);
	close(t.sock);
	t.sock = -1;
	mbedtls_ssl_free(&t.ssl);
	mbedtls_ssl_config_free(&t.conf);
	hc_client_destroy(c);

	/* b) elakadás közben a forrás törlése / OBS bezárása azonnal lefut */
	phone_drain(ph);
	c = make_client(pc, &h, false);
	hc_client_update(c, &st);
	CHECK(phone_accept(ph, &t, 5000) == 0);
	CHECK(p_read_type(&t, HC_MSG_HELLO, buf, &len));
	CHECK(send(t.sock, partial, sizeof(partial), MSG_NOSIGNAL) == (ssize_t)sizeof(partial));
	hc_sleep_ms(1500);
	t0 = hc_time_ns();
	hc_client_destroy(c);
	dt = (hc_time_ns() - t0) / 1000000ULL;
	CHECK(dt < 1500);
	close(t.sock);
	t.sock = -1;
	mbedtls_ssl_free(&t.ssl);
	mbedtls_ssl_config_free(&t.conf);
}

/* ------------------------------------------------------------------ 9. párosítás felderítéssel, utána azonnali kapcsolódás */

static void scenario_connect_right_after_pairing(struct hc_identity *pc, struct phone *ph)
{
	phone_drain(ph);
	hc_mdns_table_clear();
	struct host h;
	memset(&h, 0, sizeof(h));
	hc_mutex_init(&h.mx);
	hc_client *c = make_client(pc, &h, true);
	struct hc_client_settings st;
	memset(&st, 0, sizeof(st)); /* nincs kézi cím: felderítéssel */
	st.fps = 30;
	st.bitrate_mbps = 20;
	snprintf(st.codec, sizeof(st.codec), "h265");
	hc_client_update(c, &st);
	for (int w = 0; w < 3000 && h.qr_shown < 1; w += 20)
		hc_sleep_ms(20);
	hc_mutex_lock(&h.mx);
	char url[HC_PAIR_URL_MAX];
	snprintf(url, sizeof(url), "%s", h.url);
	hc_mutex_unlock(&h.mx);
	uint8_t id[16], sec[32];
	CHECK(url_param(url, "id", id) == 8 && url_param(url, "s", sec) == 16);
	char hex[17];
	hc_to_hex(id, 8, hex);
	/* a telefon párosítási módban hirdeti magát (pr) – napi azonosító (t) NINCS a hirdetésben */
	hc_mdns_table_store("HortonCam-teszt", "127.0.0.1", ph->port, NULL, hex, hc_time_ns());

	struct ptls t;
	static uint8_t buf[65537];
	uint32_t len = 0;
	CHECK(phone_accept(ph, &t, 5000) == 0);
	CHECK(p_read_type(&t, HC_MSG_PAIR_PROOF, buf, &len));
	uint8_t ok[32 + 32];
	CHECK(hc_pair_proof(sec, HC_PAIR_LABEL_PHONE, id, ph->id.fingerprint, pc->fingerprint, ok));
	memcpy(ok + 32, "{\"name\":\"Gyors\"}", 16);
	CHECK(p_send_frame(&t, HC_MSG_PAIR_OK, ok, 48));
	ptls_close(&t);
	hc_mdns_table_clear(); /* a párosítási hirdetés megszűnik; napi azonosító még nem látszik */

	/* a gép azonnal (nem a felderítés következő körében) kapcsolódik a párosított telefonhoz */
	uint64_t t0 = hc_time_ns();
	CHECK(phone_accept(ph, &t, 3000) == 0);
	CHECK(p_read_type(&t, HC_MSG_HELLO, buf, &len));
	CHECK((hc_time_ns() - t0) / 1000000ULL < 3000);
	ptls_close(&t);
	hc_client_destroy(c);
}

/* ------------------------------------------------------------------ 10. készenlét (senki nem nézi a képet) */

static bool read_pause_control(struct ptls *t, bool want)
{
	static uint8_t buf[65537];
	uint32_t len = 0;
	if (!p_read_type(t, HC_MSG_CONTROL, buf, &len))
		return false;
	json_t *j = json_loads((const char *)buf, 0, NULL);
	json_t *p = j ? json_object_get(j, "pause") : NULL;
	bool ok = p && json_is_boolean(p) && json_is_true(p) == want;
	json_decref(j);
	return ok;
}

static void scenario_idle(struct hc_identity *pc, struct phone *ph)
{
	struct host h;
	memset(&h, 0, sizeof(h));
	hc_mutex_init(&h.mx);
	phone_drain(ph);
	hc_client *c = make_client(pc, &h, false);
	hc_client_set_idle(c, true); /* indulás készenlétben: már a CONFIG szól */
	struct hc_client_settings st;
	base_settings(&st, ph->port);
	st.paired = true;
	memcpy(st.fp, ph->id.fingerprint, 32);
	snprintf(st.name, sizeof(st.name), "Keszenlet telefon");
	hc_client_update(c, &st);

	struct ptls t;
	CHECK(phone_accept(ph, &t, 5000) == 0);
	static uint8_t buf[65537];
	uint32_t len = 0;
	CHECK(p_read_type(&t, HC_MSG_CONFIG, buf, &len));
	json_t *j = json_loads((const char *)buf, 0, NULL);
	CHECK(j && json_is_true(json_object_get(j, "pause")));
	json_decref(j);
	CHECK(wait_log("Készenlét: a képet most senki nem nézi, a telefon nem közvetít", 3000));
	struct hc_client_info info;
	hc_client_get_info(c, &info);
	CHECK(info.connected);

	/* valaki megnyitja a kamerát: folytatás, majd újra készenlét */
	hc_client_set_idle(c, false);
	CHECK(read_pause_control(&t, false));
	CHECK(wait_log("Készenlét vége: a telefon kamerája indul", 3000));
	hc_client_set_idle(c, true);
	CHECK(read_pause_control(&t, true));
	/* ugyanaz az érték újra: nem megy fölösleges üzenet */
	hc_client_set_idle(c, true);
	hc_client_set_idle(c, false);
	CHECK(read_pause_control(&t, false));

	ptls_close(&t);
	CHECK(wait_log("Kapcsolat lezárva: Keszenlet telefon", 5000));
	hc_client_get_info(c, &info);
	CHECK(!info.connected);
	hc_client_destroy(c);
	hc_mutex_destroy(&h.mx);
}

int main(void)
{
	hc_mutex_init(&log_mx);
	hc_set_log(capture_log);
	hc_threading_init();
	CHECK(hc_net_init());

	char dir_pc[128], dir_ph[128], cmd[300];
	snprintf(dir_pc, sizeof(dir_pc), "/tmp/hc-test-sess-%d/pc", (int)getpid());
	snprintf(dir_ph, sizeof(dir_ph), "/tmp/hc-test-sess-%d/phone", (int)getpid());
	struct hc_identity pc;
	struct phone ph;
	CHECK(hc_identity_init(&pc, dir_pc, "Horton Cam Teszt PC"));
	CHECK(phone_init(&ph, dir_ph));

	struct host h;
	memset(&h, 0, sizeof(h));
	hc_mutex_init(&h.mx);

	printf("1. párosítás...\n");
	scenario_pairing(&pc, &ph, &h);
	printf("1b. párosítás hamis válasszal...\n");
	scenario_pairing_bad_proof(&pc, &ph, &h);
	printf("2. párosított kapcsolat...\n");
	scenario_session(&pc, &ph, &h);
	printf("3. idegen telefon...\n");
	scenario_wrong_phone(&pc, &ph);
	printf("4. túl nagy üzenet...\n");
	scenario_oversize(&pc, &ph);
	printf("5. két forrás ugyanazzal a telefonnal...\n");
	scenario_same_phone_twice(&pc, &ph);
	printf("6. újrapárosítás másik forrásban...\n");
	scenario_repair_moves_phone(&pc, &ph);
	printf("7. beállítás-módosítás párosítás közben...\n");
	scenario_settings_change_keeps_pairing(&pc);
	printf("8. elakadó telefon...\n");
	scenario_stalled_phone(&pc, &ph);
	printf("9. azonnali kapcsolódás párosítás után...\n");
	scenario_connect_right_after_pairing(&pc, &ph);
	printf("10. készenlét...\n");
	scenario_idle(&pc, &ph);

	close(ph.lsock);
	hc_identity_free(&ph.id);
	hc_identity_free(&pc);
	snprintf(cmd, sizeof(cmd), "rm -rf /tmp/hc-test-sess-%d", (int)getpid());
	CHECK(system(cmd) == 0);
	mbedtls_psa_crypto_free();
	hc_threading_free();
	if (hc_test_failures)
		fprintf(stderr, "--- napló ---\n%s\n", log_buf);
	TEST_END();
}
