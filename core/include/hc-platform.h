/*
 * Horton Cam mag – platformréteg (Windows / POSIX)
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Minden operációsrendszer-függő szolgáltatás itt van: idő, szálak, zárak, véletlenszám,
 * kulcsvédelem, fájlok, naplózás. A mag többi része csak ezt használja.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- naplózás (a szintek az OBS-éivel azonosak) */
#define HC_LOG_ERROR 100
#define HC_LOG_WARNING 200
#define HC_LOG_INFO 300
#define HC_LOG_DEBUG 400

typedef void (*hc_log_fn)(int level, const char *msg);
/* A gazdaprogram (OBS-plugin, Desktop app) adja meg; NULL esetén stderr. */
void hc_set_log(hc_log_fn fn);
#if defined(__MINGW32__)
void hc_log(int level, const char *fmt, ...) __attribute__((format(gnu_printf, 2, 3)));
#elif defined(__GNUC__) || defined(__clang__)
void hc_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#else
void hc_log(int level, const char *fmt, ...);
#endif

/* ---- idő */
uint64_t hc_time_ns(void); /* monoton óra */
void hc_sleep_ms(uint32_t ms);
bool hc_gmtime(time_t t, struct tm *out);

/* ---- atomikus egész */
long hc_atomic_load(volatile long *p);
void hc_atomic_set(volatile long *p, long v);
long hc_atomic_inc(volatile long *p); /* az új értéket adja */
long hc_atomic_dec(volatile long *p);
bool hc_atomic_cas(volatile long *p, long expected, long desired);

/* ---- zár (nem rekurzív) */
#ifdef _WIN32
typedef struct hc_mutex {
	void *srw; /* SRWLOCK: egy mutatónyi */
} hc_mutex;
#define HC_MUTEX_INIT {0} /* statikus kezdőérték (SRWLOCK_INIT) */
#else
#include <pthread.h>
typedef struct hc_mutex {
	pthread_mutex_t m;
} hc_mutex;
#define HC_MUTEX_INIT {PTHREAD_MUTEX_INITIALIZER}
#endif

void hc_mutex_init(hc_mutex *m);
void hc_mutex_destroy(hc_mutex *m);
void hc_mutex_lock(hc_mutex *m);
void hc_mutex_unlock(hc_mutex *m);

/* ---- szál */
typedef struct hc_thread {
#ifdef _WIN32
	void *handle;
#else
	pthread_t handle;
#endif
	bool valid;
} hc_thread;

typedef void *(*hc_thread_fn)(void *arg);
bool hc_thread_create(hc_thread *t, hc_thread_fn fn, void *arg);
void hc_thread_join(hc_thread *t);
void hc_thread_set_name(const char *name);

/* ---- biztonság */
bool hc_random(uint8_t *out, size_t len); /* kriptográfiai véletlen */
void hc_secure_zero(void *p, size_t len);

/*
 * Titkos adat (a gép kulcsa) védelme a lemezen.
 *  Windows: DPAPI – csak ugyanaz a Windows-felhasználó tudja visszafejteni.
 *  POSIX:   (egyelőre) változatlan tartalom, a fájl csak a tulajdonosnak olvasható (0600).
 * A kimenetet hc_free_secret()-tel kell felszabadítani.
 */
bool hc_protect(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len);
bool hc_unprotect(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len);
void hc_free_secret(uint8_t *p, size_t len);

/* ---- fájlok (UTF-8 elérési utak) */
/* Beolvasás lezáró nullával (a puffer len+1 bájt); max_len-nél nagyobb fájl hiba. free()-vel szabadítandó. */
bool hc_file_read(const char *path, size_t max_len, uint8_t **data, size_t *len);
/* Írás ideiglenes fájlba, majd csere (félbeszakadáskor sem sérül a régi). private_file: csak a tulajdonosnak. */
bool hc_file_write_atomic(const char *path, const uint8_t *data, size_t len, bool private_file);
bool hc_file_exists(const char *path);
bool hc_file_rename(const char *from, const char *to);
bool hc_mkdirs(const char *dir);

/* ---- egyéb */
void hc_computer_name(char *out, size_t size);

#ifdef __cplusplus
}
#endif
