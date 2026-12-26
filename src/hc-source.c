/*
 * Horton Cam – OBS-forrás: beállítások, kirajzolás (forgatás, tükrözés), párosító QR-kód képe
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A kapcsolat, a párosítás és a dekódolás a magkönyvtárban van (core/, hc-client.h);
 * itt csak az OBS-hez kötődő rész maradt.
 */
#include "hc-client.h"
#include "hc-net.h"
#include "hc-qr.h"
#include "hc-util.h"

#include <obs-module.h>
#include <plugin-support.h>
#include <util/bmem.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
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
#define S_EV "image_ev"
#define S_AE_LOCK "image_ae_lock"
#define S_AWB_LOCK "image_awb_lock"
#define S_FOCUS_LOCK "image_focus_lock"
#define S_STAB "image_stab"

/* A telefon (késve érkező) jelentése ennyi ideig nem írja felül a felhasználó friss állítását. */
#define IMAGE_HOLD_NS (2500000000ULL)

#define QR_W 1280
#define QR_H 720

extern struct hc_identity hc_global_identity;

struct hc_source {
	obs_source_t *source;
	obs_source_t *feed; /* belső, aszinkron forrás: ide megy a dekódolt kép, mi forgatva rajzoljuk ki */
	hc_client *client;
	volatile long show_qr;
	volatile long out_w;
	volatile long out_h;

	/* Párosító QR-kód. A titkot tartalmazza, ezért közvetítés/felvétel/virtuális kamera alatt nem
	 * látszik a képen (ne kerüljön adásba); leállás után újra megjelenik. qr_mx védi. */
	pthread_mutex_t qr_mx;
	uint8_t *qr_img;
	bool qr_visible;
	bool qr_hidden_logged;
	float qr_check_t;

	/* Készenlét: ha a forrás sehol nem látszik (elrejtve, másik jelenet), a telefon pihen, és átadható
	 * egy másik programnak (pl. a Horton Cam Desktopnak). Csak a grafikus szál (video_tick) használja. */
	float hidden_t;
	bool idle;

	/* Képbeállítások (telefon-app 0.6+): a telefon a gazda. img_mx védi. */
	pthread_mutex_t img_mx;
	struct hc_image img_phone;     /* amit a telefon utoljára jelentett (vagy amit épp elküldtünk) */
	struct hc_image_caps img_caps; /* a kiválasztott kamera képességei */
	bool img_have;
	uint64_t img_hold_until;
	float img_check_t;

	/* Hang: a telefon időbélyegét az OBS órájához kötjük (csak a hálózati szál használja). */
	int64_t audio_base_ns;
	bool mixers_checked; /* csak a grafikus szál használja */
};

/* ---- Beállítások írása az OBS felületi szálán (a hálózati szál nem nyúlhat a forrás obs_data-jához). */

enum settings_kind { SET_PAIRING, SET_VIEW, SET_IMAGE };

struct settings_task {
	obs_weak_source_t *weak;
	enum settings_kind kind;
	char fp_hex[65];
	char id_hex[17];
	char name[64];
	struct hc_view view;
	struct hc_image image;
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
		} else if (t->kind == SET_IMAGE) {
			obs_data_set_double(s, S_EV, t->image.ev10 / 10.0);
			obs_data_set_bool(s, S_AE_LOCK, t->image.ae_lock);
			obs_data_set_bool(s, S_AWB_LOCK, t->image.awb_lock);
			obs_data_set_bool(s, S_FOCUS_LOCK, t->image.focus_lock);
			obs_data_set_bool(s, S_STAB, t->image.stabilization);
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
		/* Egy nyitott tulajdonságablak frissüljön, különben a régi értékeit visszaküldhetné a telefonnak. */
		obs_source_update_properties(src);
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

/* ------------------------------------------------------------------ a mag visszahívásai (a hálózati szálon) */

static void cb_frame(void *ctx, const struct hc_frame *f)
{
	struct hc_source *hc = ctx;
	if (!hc->feed)
		return;
	struct obs_source_frame out = {0};
	out.width = f->width;
	out.height = f->height;
	out.timestamp = os_gettime_ns();
	for (int i = 0; i < 3 && f->data[i]; i++) {
		out.data[i] = (uint8_t *)f->data[i];
		out.linesize[i] = f->linesize[i];
	}
	out.format = f->format == HC_PIX_NV12 ? VIDEO_FORMAT_NV12 : VIDEO_FORMAT_I420;
	enum video_colorspace cs = f->bt601 ? VIDEO_CS_601 : VIDEO_CS_709;
	enum video_range_type range = f->full_range ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
	video_format_get_parameters_for_format(cs, range, out.format, out.color_matrix, out.color_range_min,
					       out.color_range_max);
	out.full_range = f->full_range;
	obs_source_output_video(hc->feed, &out);
}

/* A telefon hangja (ha a telefonon be van kapcsolva). Az időbélyeget a telefon egyenletes órájából számoljuk, az OBS
 * órájához kötve; ha nagyon elcsúszna (pl. szünet után), újra igazítjuk. */
static void cb_audio(void *ctx, const struct hc_audio *a)
{
	struct hc_source *hc = ctx;
	if (a->channels < 1 || a->channels > 2 || !a->frames)
		return;
	int64_t now = (int64_t)os_gettime_ns();
	int64_t ts = hc->audio_base_ns + a->pts_us * 1000;
	if (!hc->audio_base_ns || ts - now > 200000000LL || now - ts > 200000000LL) {
		hc->audio_base_ns = now - a->pts_us * 1000;
		ts = now;
	}
	struct obs_source_audio out = {0};
	for (uint32_t c = 0; c < a->channels; c++)
		out.data[c] = (const uint8_t *)a->data[c];
	out.frames = a->frames;
	out.speakers = a->channels == 2 ? SPEAKERS_STEREO : SPEAKERS_MONO;
	out.format = AUDIO_FORMAT_FLOAT_PLANAR;
	out.samples_per_sec = a->rate;
	out.timestamp = (uint64_t)ts;
	obs_source_output_audio(hc->source, &out);
}

static bool output_active_cb(void *param, obs_output_t *output)
{
	bool *any = param;
	if (obs_output_active(output)) {
		*any = true;
		return false;
	}
	return true;
}

/* Fut-e közvetítés, felvétel, visszajátszás-puffer vagy virtuális kamera? */
static bool any_output_active(void)
{
	bool any = false;
	obs_enum_outputs(output_active_cb, &any);
	return any;
}

static void qr_free_locked(struct hc_source *hc)
{
	if (hc->qr_img) {
		memset(hc->qr_img, 0, (size_t)QR_W * QR_H * 4);
		bfree(hc->qr_img);
		hc->qr_img = NULL;
	}
}

/* A QR-kód megjelenítése vagy elrejtése aszerint, hogy fut-e kimenet. qr_mx alatt hívandó. */
static void qr_refresh_locked(struct hc_source *hc, bool force)
{
	if (!hc->qr_img || !hc->feed)
		return;
	bool visible = !any_output_active();
	if (visible == hc->qr_visible && !force)
		return;
	hc->qr_visible = visible;
	if (visible) {
		struct obs_source_frame f = {0};
		f.width = QR_W;
		f.height = QR_H;
		f.format = VIDEO_FORMAT_BGRA;
		f.data[0] = hc->qr_img;
		f.linesize[0] = QR_W * 4;
		f.timestamp = os_gettime_ns();
		f.full_range = true;
		obs_source_output_video(hc->feed, &f);
		hc->qr_hidden_logged = false;
	} else {
		obs_source_output_video(hc->feed, NULL);
		if (!hc->qr_hidden_logged) {
			obs_log(LOG_WARNING, "Közvetítés/felvétel/virtuális kamera fut: a párosító QR-kód rejtve marad, "
					     "amíg le nem áll (a QR-kódban lévő titok ne kerüljön adásba)");
			hc->qr_hidden_logged = true;
		}
	}
}

static void cb_qr_show(void *ctx, const char *url)
{
	struct hc_source *hc = ctx;
	uint8_t *img = hc_qr_render(url, QR_W, QR_H);
	if (!img)
		return;
	os_atomic_set_long(&hc->show_qr, 1);
	pthread_mutex_lock(&hc->qr_mx);
	qr_free_locked(hc);
	hc->qr_img = img;
	qr_refresh_locked(hc, true);
	pthread_mutex_unlock(&hc->qr_mx);
}

static void cb_qr_hide(void *ctx, bool was_showing)
{
	struct hc_source *hc = ctx;
	os_atomic_set_long(&hc->show_qr, 0);
	pthread_mutex_lock(&hc->qr_mx);
	qr_free_locked(hc);
	hc->qr_visible = false;
	if (was_showing && hc->feed)
		obs_source_output_video(hc->feed, NULL); /* a régi (már érvénytelen) QR-kód ne maradjon a képen */
	pthread_mutex_unlock(&hc->qr_mx);
}

/* Félmásodpercenként: ha közben elindult/leállt egy kimenet, a QR-kódot elrejtjük/visszatesszük. */
#define HC_HIDE_IDLE_SEC 3.0f /* ennyi ideig nem látszó forrás: a telefon pihen (jelenetváltáskor ne kapcsolgasson) */

static void hc_video_tick(void *data, float seconds)
{
	struct hc_source *hc = data;
	if (!hc->mixers_checked) {
		/* A 0.5 előtt mentett forrásnak nem volt hangja, ezért az OBS egy hangsávhoz sem rendelte hozzá
		 * („Nem hozzárendelt”). Egyszer az 1. sávra tesszük; utána a felhasználó választása marad. */
		hc->mixers_checked = true;
		obs_data_t *s = obs_source_get_settings(hc->source);
		if (!obs_data_get_bool(s, "hc_audio_init")) {
			if (obs_source_get_audio_mixers(hc->source) == 0)
				obs_source_set_audio_mixers(hc->source, 1);
			obs_data_set_bool(s, "hc_audio_init", true);
		}
		obs_data_release(s);
	}
	if (hc->client) {
		if (obs_source_showing(hc->source)) {
			hc->hidden_t = 0.0f;
			if (hc->idle) {
				hc->idle = false;
				hc_client_set_idle(hc->client, false);
			}
		} else if (!hc->idle) {
			hc->hidden_t += seconds;
			if (hc->hidden_t >= HC_HIDE_IDLE_SEC) {
				hc->idle = true;
				hc_client_set_idle(hc->client, true);
			}
		}
	}
	/* Képbeállítások: a telefon jelentését a forrás beállításaiba írjuk (fél másodpercenként nézzük). */
	hc->img_check_t += seconds;
	if (hc->client && hc->img_check_t >= 0.5f) {
		hc->img_check_t = 0.0f;
		struct hc_image im;
		struct hc_image_caps cp;
		hc_client_get_image(hc->client, &im, &cp);
		pthread_mutex_lock(&hc->img_mx);
		bool caps_changed = memcmp(&cp, &hc->img_caps, sizeof(cp)) != 0;
		bool held = os_gettime_ns() < hc->img_hold_until;
		bool val_changed = cp.known && !held && (!hc->img_have || memcmp(&im, &hc->img_phone, sizeof(im)) != 0);
		hc->img_caps = cp;
		if (val_changed) {
			hc->img_phone = im;
			hc->img_have = true;
		}
		if (!cp.known)
			hc->img_have = false;
		pthread_mutex_unlock(&hc->img_mx);
		if (val_changed || caps_changed) {
			/* Új érték a telefonról, vagy csak a képességek változtak (pl. kameraváltás): a beállítások és
			 * a nyitott tulajdonságablak is frissüljön. */
			struct settings_task *t = bzalloc(sizeof(*t));
			t->kind = SET_IMAGE;
			pthread_mutex_lock(&hc->img_mx);
			t->image = hc->img_phone;
			pthread_mutex_unlock(&hc->img_mx);
			queue_settings(hc, t);
		}
	}
	if (!os_atomic_load_long(&hc->show_qr))
		return;
	hc->qr_check_t += seconds;
	if (hc->qr_check_t < 0.5f)
		return;
	hc->qr_check_t = 0.0f;
	pthread_mutex_lock(&hc->qr_mx);
	qr_refresh_locked(hc, false);
	pthread_mutex_unlock(&hc->qr_mx);
}

static void cb_clear(void *ctx)
{
	struct hc_source *hc = ctx;
	if (hc->feed)
		obs_source_output_video(hc->feed, NULL);
}

/* A sikeres párosítás eredményét a forrás beállításaiba írjuk (frissítés kiváltása nélkül). */
static void cb_paired(void *ctx, const uint8_t fp[32], const char *name)
{
	struct hc_source *hc = ctx;
	struct settings_task *t = bzalloc(sizeof(*t));
	t->kind = SET_PAIRING;
	hc_to_hex(fp, 32, t->fp_hex);
	hc_to_hex(fp, 8, t->id_hex);
	snprintf(t->name, sizeof(t->name), "%s", name);
	queue_settings(hc, t);
}

static void cb_view_from_phone(void *ctx, const struct hc_view *v)
{
	struct hc_source *hc = ctx;
	struct settings_task *t = bzalloc(sizeof(*t));
	t->kind = SET_VIEW;
	t->view = *v;
	queue_settings(hc, t);
}

static const char *cb_text(void *ctx, const char *key)
{
	UNUSED_PARAMETER(ctx);
	return obs_module_text(key);
}

/* ------------------------------------------------------------------ OBS-forrás */

static const char *hc_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("HortonCam.Name");
}

static void read_settings(struct hc_client_settings *st, obs_data_t *s)
{
	memset(st, 0, sizeof(*st));

	st->paired = hc_from_hex(obs_data_get_string(s, S_PAIRED_FP), st->fp, 32);
	if (st->paired) {
		hc_to_hex(st->fp, 8, st->id_hex);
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
	/* A telefon hangját mindig kérjük; a telefonon dönti el a felhasználó, hogy küldje-e (alapból nem). */
	st->audio = true;
}

static void read_view(struct hc_view *v, obs_data_t *s)
{
	memset(v, 0, sizeof(*v));
	long long m = obs_data_get_int(s, S_ROTATION);
	v->mode = hc_view_mode_valid(m) ? (int)m : HC_VIEW_AUTO;
	v->flip_h = obs_data_get_bool(s, S_FLIP_H);
	v->flip_v = obs_data_get_bool(s, S_FLIP_V);
	const char *cam = obs_data_get_string(s, S_CAMERA);
	if (hc_cam_id_valid(cam))
		snprintf(v->camera, sizeof(v->camera), "%s", cam);
	v->light = obs_data_get_bool(s, S_LIGHT);
	long long lvl = obs_data_get_int(s, S_LIGHT_LEVEL);
	v->light_level = (lvl >= 1 && lvl <= 100) ? (int)lvl : 0;
}

static void hc_update(void *data, obs_data_t *settings)
{
	struct hc_source *hc = data;
	if (!hc->client)
		return;
	struct hc_client_settings st;
	read_settings(&st, settings);
	/* A forrás mérete a jelenetben: „Maximum”-nál mindig 4K, így kameraváltáskor sem ugrik. */
	os_atomic_set_long(&hc->out_w, st.width ? st.width : 3840);
	os_atomic_set_long(&hc->out_h, st.height ? st.height : 2160);

	struct hc_view v;
	read_view(&v, settings);
	hc_client_set_view(hc->client, &v);
	hc_client_update(hc->client, &st);

	/* Képbeállítás: csak ha a telefon már jelentett (ő a gazda), és a felhasználó valóban mást állított be. */
	struct hc_image im;
	memset(&im, 0, sizeof(im));
	double ev = obs_data_get_double(settings, S_EV);
	im.ev10 = (int)lround(ev * 10.0);
	if (im.ev10 < -40)
		im.ev10 = -40;
	if (im.ev10 > 40)
		im.ev10 = 40;
	im.ae_lock = obs_data_get_bool(settings, S_AE_LOCK);
	im.awb_lock = obs_data_get_bool(settings, S_AWB_LOCK);
	im.focus_lock = obs_data_get_bool(settings, S_FOCUS_LOCK);
	im.stabilization = obs_data_get_bool(settings, S_STAB);
	pthread_mutex_lock(&hc->img_mx);
	bool send = hc->img_have && memcmp(&im, &hc->img_phone, sizeof(im)) != 0;
	/* a nem támogatott beállításokat nem írjuk felül (rejtett mezők régi értéke) */
	if (send) {
		if (!hc->img_caps.ae_lock)
			im.ae_lock = hc->img_phone.ae_lock;
		if (!hc->img_caps.awb_lock)
			im.awb_lock = hc->img_phone.awb_lock;
		if (!hc->img_caps.focus_lock)
			im.focus_lock = hc->img_phone.focus_lock;
		if (!hc->img_caps.stabilization)
			im.stabilization = hc->img_phone.stabilization;
		send = memcmp(&im, &hc->img_phone, sizeof(im)) != 0;
	}
	if (send) {
		hc->img_phone = im;
		hc->img_hold_until = os_gettime_ns() + IMAGE_HOLD_NS;
	}
	pthread_mutex_unlock(&hc->img_mx);
	if (send)
		hc_client_set_image(hc->client, &im);
}

static void *hc_create(obs_data_t *settings, obs_source_t *source)
{
	struct hc_source *hc = bzalloc(sizeof(*hc));
	hc->source = source;
	pthread_mutex_init(&hc->qr_mx, NULL);
	pthread_mutex_init(&hc->img_mx, NULL);
	/* Csak a frissen hozzáadott forrásnál jelenjen meg magától a QR-kód (mentett, párosítatlan forrásnál gombbal). */
	bool pair_request = !obs_data_has_user_value(settings, S_PAIRED_FP) && !obs_data_get_bool(settings, "hc_created");
	obs_data_set_bool(settings, "hc_created", true);
	hc->feed = obs_source_create_private("horton_cam_feed", "horton-cam-feed", NULL);
	if (hc->feed)
		obs_source_set_async_unbuffered(hc->feed, true);

	struct hc_client_callbacks cb = {
		.ctx = hc,
		.frame = cb_frame,
		.qr_show = cb_qr_show,
		.qr_hide = cb_qr_hide,
		.clear = cb_clear,
		.paired = cb_paired,
		.view_from_phone = cb_view_from_phone,
		.text = cb_text,
		.audio = cb_audio,
	};
	char app[64];
	snprintf(app, sizeof(app), "horton-cam-obs %s", PLUGIN_VERSION);
	hc->client = hc_client_create(&hc_global_identity, app, &cb, pair_request);
	if (!hc->client)
		obs_log(LOG_ERROR, "A forrás nem hozható létre (kevés memória?)");
	hc_update(hc, settings);
	return hc;
}

static void hc_destroy(void *data)
{
	struct hc_source *hc = data;
	hc_client_destroy(hc->client); /* megvárja a hálózati szálat: utána már nincs visszahívás */
	obs_source_release(hc->feed);
	pthread_mutex_lock(&hc->qr_mx);
	qr_free_locked(hc);
	pthread_mutex_unlock(&hc->qr_mx);
	pthread_mutex_destroy(&hc->qr_mx);
	pthread_mutex_destroy(&hc->img_mx);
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
	obs_data_set_default_int(settings, S_ROTATION, HC_VIEW_AUTO);
	obs_data_set_default_bool(settings, S_FLIP_H, false);
	obs_data_set_default_bool(settings, S_FLIP_V, false);
	obs_data_set_default_bool(settings, S_LIGHT, false);
	obs_data_set_default_int(settings, S_LIGHT_LEVEL, 0);
	obs_data_set_default_double(settings, S_EV, 0.0);
	obs_data_set_default_bool(settings, S_AE_LOCK, false);
	obs_data_set_default_bool(settings, S_AWB_LOCK, false);
	obs_data_set_default_bool(settings, S_FOCUS_LOCK, false);
	obs_data_set_default_bool(settings, S_STAB, false);
}

static bool unpair_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct hc_source *hc = data;
	if (hc->client)
		hc_client_request_pairing(hc->client);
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
	if (hc->client)
		hc_client_request_pairing(hc->client);
	obs_log(LOG_INFO, "Párosítás indítása – QR-kód a forrás képén (5 percig)");
	return false;
}

static obs_properties_t *hc_properties(void *data)
{
	struct hc_source *hc = data;
	obs_properties_t *props = obs_properties_create();

	struct hc_client_info info;
	memset(&info, 0, sizeof(info));
	bool have = hc && hc->client;
	if (have)
		hc_client_get_info(hc->client, &info);

	struct dstr status = {0};
	if (info.paired) {
		dstr_printf(&status, "%s %s", obs_module_text("HortonCam.PairedWith"), info.name);
	} else {
		/* A telefon párosításkor ezt az azonosítót mutatja: így ellenőrizhető, hogy a saját gépünk QR-kódját olvasta be. */
		const uint8_t *f = hc_global_identity.fingerprint;
		dstr_printf(&status, "%s %s %02x%02x %02x%02x", obs_module_text("HortonCam.NotPaired"),
			    obs_module_text("HortonCam.PcId"), f[0], f[1], f[2], f[3]);
	}
	obs_properties_add_text(props, "pair_status", status.array, OBS_TEXT_INFO);
	dstr_free(&status);
	if (info.paired)
		obs_properties_add_button2(props, "unpair", obs_module_text("HortonCam.Unpair"), unpair_clicked, hc);
	else if (hc)
		obs_properties_add_button2(props, "pair", obs_module_text("HortonCam.StartPairing"), pair_clicked, hc);
	if (info.in_use_elsewhere)
		obs_properties_add_text(props, "in_use_status", obs_module_text("HortonCam.PhoneInUse"), OBS_TEXT_INFO);
	if (info.thermal_text[0])
		obs_properties_add_text(props, "thermal_status", info.thermal_text, OBS_TEXT_INFO);

	obs_property_t *rot = obs_properties_add_list(props, S_ROTATION, obs_module_text("HortonCam.Rotation"),
						      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(rot, obs_module_text("HortonCam.RotationAuto"), HC_VIEW_AUTO);
	obs_property_list_add_int(rot, "0°", 0);
	obs_property_list_add_int(rot, "90°", 90);
	obs_property_list_add_int(rot, "180°", 180);
	obs_property_list_add_int(rot, "270°", 270);
	obs_properties_add_bool(props, S_FLIP_H, obs_module_text("HortonCam.FlipH"));
	obs_properties_add_bool(props, S_FLIP_V, obs_module_text("HortonCam.FlipV"));

	int lmax = have ? info.light_max : 1;
	const char *lkind = info.light_kind;
	const char *lkey = strcmp(lkind, "led") == 0      ? "HortonCam.LightLed"
			   : strcmp(lkind, "screen") == 0 ? "HortonCam.LightScreen"
			   : strcmp(lkind, "none") == 0   ? "HortonCam.LightNone"
							  : "HortonCam.Light";
	obs_properties_add_bool(props, S_LIGHT, obs_module_text(lkey));
	if (strcmp(lkind, "led") == 0 && lmax > 1)
		obs_properties_add_int_slider(props, S_LIGHT_LEVEL, obs_module_text("HortonCam.LightLevel"), 1, lmax, 1);

	/* Képbeállítások: csak amit a telefon kiválasztott kamerája tud (telefon-app 0.6+) */
	struct hc_image_caps cp;
	memset(&cp, 0, sizeof(cp));
	if (have)
		hc_client_get_image(hc->client, NULL, &cp);
	if (cp.known) {
		obs_properties_add_text(props, "image_title", obs_module_text("HortonCam.ImageTitle"), OBS_TEXT_INFO);
		if (cp.ev_step100 > 0 && cp.ev_max10 > cp.ev_min10) {
			obs_property_t *evp = obs_properties_add_float_slider(props, S_EV, obs_module_text("HortonCam.Exposure"),
									     cp.ev_min10 / 10.0, cp.ev_max10 / 10.0,
									     cp.ev_step100 / 100.0);
			obs_property_float_set_suffix(evp, " EV");
		}
		if (cp.ae_lock)
			obs_properties_add_bool(props, S_AE_LOCK, obs_module_text("HortonCam.AeLock"));
		if (cp.awb_lock)
			obs_properties_add_bool(props, S_AWB_LOCK, obs_module_text("HortonCam.AwbLock"));
		if (cp.focus_lock)
			obs_properties_add_bool(props, S_FOCUS_LOCK, obs_module_text("HortonCam.FocusLock"));
		if (cp.stabilization)
			obs_properties_add_bool(props, S_STAB, obs_module_text("HortonCam.Stabilization"));
	} else if (info.connected) {
		obs_properties_add_text(props, "image_old", obs_module_text("HortonCam.ImageOldApp"), OBS_TEXT_INFO);
	}
	obs_properties_add_text(props, "audio_note", obs_module_text("HortonCam.AudioNote"), OBS_TEXT_INFO);

	obs_property_t *camp = obs_properties_add_list(props, S_CAMERA, obs_module_text("HortonCam.Camera"),
						       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (int i = 0; i < info.cam_count; i++)
		obs_property_list_add_string(camp, info.cams[i].label, info.cams[i].id);
	if (!info.cam_count)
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
	if (os_atomic_load_long(&hc->show_qr) || !hc->client) {
		*rot = 0; /* a QR-kódot mindig egyenesen mutatjuk */
		*fh = *fv = false;
		return;
	}
	hc_client_render_view(hc->client, rot, fh, fv);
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
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB |
			OBS_SOURCE_DO_NOT_DUPLICATE,
	.get_width = hc_get_width,
	.get_height = hc_get_height,
	.video_render = hc_video_render,
	.video_tick = hc_video_tick,
	.enum_active_sources = hc_enum_active,
	.get_name = hc_get_name,
	.create = hc_create,
	.destroy = hc_destroy,
	.update = hc_update,
	.get_defaults = hc_defaults,
	.get_properties = hc_properties,
	.icon_type = OBS_ICON_TYPE_CAMERA,
};
