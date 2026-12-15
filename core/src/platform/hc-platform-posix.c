/*
 * Horton Cam mag – POSIX platformréteg (Linux, macOS)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "hc-platform.h"
#include "../hc-keyring.h"
#include "../hc-keywrap.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <stdlib.h> /* arc4random_buf */
#else
#include <sys/random.h>
#endif

/* ------------------------------------------------------------------ idő */

uint64_t hc_time_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

void hc_sleep_ms(uint32_t ms)
{
	struct timespec ts = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
	}
}

bool hc_gmtime(time_t t, struct tm *out)
{
	return gmtime_r(&t, out) != NULL;
}

/* ------------------------------------------------------------------ atomikus */

long hc_atomic_load(volatile long *p)
{
	return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}

void hc_atomic_set(volatile long *p, long v)
{
	__atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}

long hc_atomic_inc(volatile long *p)
{
	return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST);
}

long hc_atomic_dec(volatile long *p)
{
	return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST);
}

bool hc_atomic_cas(volatile long *p, long expected, long desired)
{
	return __atomic_compare_exchange_n(p, &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

/* ------------------------------------------------------------------ zár */

void hc_mutex_init(hc_mutex *m)
{
	pthread_mutex_init(&m->m, NULL);
}

void hc_mutex_destroy(hc_mutex *m)
{
	pthread_mutex_destroy(&m->m);
}

void hc_mutex_lock(hc_mutex *m)
{
	pthread_mutex_lock(&m->m);
}

void hc_mutex_unlock(hc_mutex *m)
{
	pthread_mutex_unlock(&m->m);
}

/* ------------------------------------------------------------------ szál */

bool hc_thread_create(hc_thread *t, hc_thread_fn fn, void *arg)
{
	t->valid = pthread_create(&t->handle, NULL, fn, arg) == 0;
	return t->valid;
}

void hc_thread_join(hc_thread *t)
{
	if (!t->valid)
		return;
	pthread_join(t->handle, NULL);
	t->valid = false;
}

void hc_thread_set_name(const char *name)
{
	char n[16]; /* Linux: legfeljebb 15 karakter */
	snprintf(n, sizeof(n), "%s", name);
#if defined(__APPLE__)
	pthread_setname_np(n);
#elif defined(__linux__)
	pthread_setname_np(pthread_self(), n);
#endif
}

/* ------------------------------------------------------------------ biztonság */

bool hc_random(uint8_t *out, size_t len)
{
#if defined(__APPLE__)
	arc4random_buf(out, len);
	return true;
#else
	size_t got = 0;
	while (got < len) {
		ssize_t r = getrandom(out + got, len - got, 0);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		got += (size_t)r;
	}
	return true;
#endif
}

void hc_secure_zero(void *p, size_t len)
{
	/* A fordító nem optimalizálhatja ki (volatile). */
	volatile unsigned char *v = p;
	while (v && len--)
		*v++ = 0;
}

/*
 * Kulcsvédelem: a rendszer kulcstárában (Linux: Secret Service) lévő csomagolókulccsal AES-256-GCM.
 * Ha nincs kulcstár: a fájl jogosultsága (0600) véd, és ezt egyszer a napló jelzi.
 */
bool hc_protect(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	uint8_t key[HC_WRAP_KEY_LEN];
	if (hc_keyring_wrap_key(key, true)) {
		bool ok = hc_wrap_seal(key, in, len, out, out_len);
		hc_secure_zero(key, sizeof(key));
		if (ok)
			hc_log(HC_LOG_INFO, "A gép kulcsa a rendszer kulcstárával védve");
		return ok;
	}
	hc_log(HC_LOG_WARNING, "Nincs elérhető rendszer kulcstár (GNOME Keyring / KWallet): a gép kulcsát csak a fájl "
			       "jogosultsága védi (csak ez a felhasználó olvashatja)");
	return hc_wrap_plain(in, len, out, out_len);
}

bool hc_unprotect(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	switch (hc_wrap_kind_of(in, len)) {
	case HC_WRAP_SEALED: {
		uint8_t key[HC_WRAP_KEY_LEN];
		if (!hc_keyring_wrap_key(key, false)) {
			hc_log(HC_LOG_WARNING, "A gép kulcsához a rendszer kulcstára kell, de nem érhető el (zárolt?)");
			return false;
		}
		bool ok = hc_wrap_open(key, in, len, out, out_len);
		hc_secure_zero(key, sizeof(key));
		return ok;
	}
	case HC_WRAP_PLAIN:
		return hc_wrap_unplain(in, len, out, out_len);
	default:
		return false;
	}
}

void hc_free_secret(uint8_t *p, size_t len)
{
	if (!p)
		return;
	hc_secure_zero(p, len);
	free(p);
}

/* ------------------------------------------------------------------ fájlok */

bool hc_file_read(const char *path, size_t max_len, uint8_t **data, size_t *len)
{
	*data = NULL;
	*len = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st;
	bool ok = false;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && (uint64_t)st.st_size <= max_len) {
		size_t n = (size_t)st.st_size;
		uint8_t *buf = malloc(n + 1);
		if (buf) {
			size_t got = 0;
			while (got < n) {
				ssize_t r = read(fd, buf + got, n - got);
				if (r < 0 && errno == EINTR)
					continue;
				if (r <= 0)
					break;
				got += (size_t)r;
			}
			ok = got == n;
			buf[n] = 0;
			if (ok) {
				*data = buf;
				*len = n;
			} else {
				free(buf);
			}
		}
	}
	close(fd);
	return ok;
}

bool hc_file_write_atomic(const char *path, const uint8_t *data, size_t len, bool private_file)
{
	char tmp[1024];
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp))
		return false;
	unlink(tmp);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, private_file ? 0600 : 0644);
	if (fd < 0)
		return false;
	size_t done = 0;
	bool ok = true;
	while (done < len) {
		ssize_t r = write(fd, data + done, len - done);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			ok = false;
			break;
		}
		done += (size_t)r;
	}
	ok = fsync(fd) == 0 && ok;
	ok = close(fd) == 0 && ok;
	if (ok)
		ok = rename(tmp, path) == 0;
	if (!ok)
		unlink(tmp);
	return ok;
}

bool hc_file_exists(const char *path)
{
	return access(path, F_OK) == 0;
}

bool hc_file_rename(const char *from, const char *to)
{
	return rename(from, to) == 0;
}

bool hc_mkdirs(const char *dir)
{
	char buf[1024];
	size_t n = strlen(dir);
	if (n == 0 || n >= sizeof(buf))
		return false;
	memcpy(buf, dir, n + 1);
	for (size_t i = 1; i <= n; i++) {
		if (i == n || buf[i] == '/') {
			char c = buf[i];
			buf[i] = 0;
			mkdir(buf, 0700);
			buf[i] = c;
		}
	}
	struct stat st;
	return stat(buf, &st) == 0 && S_ISDIR(st.st_mode);
}

/* ------------------------------------------------------------------ egyéb */

void hc_computer_name(char *out, size_t size)
{
	if (!size)
		return;
	char host[256] = "";
	if (gethostname(host, sizeof(host) - 1) != 0 || !host[0])
		snprintf(out, size, "%s", "OBS");
	else
		snprintf(out, size, "%s", host);
}
