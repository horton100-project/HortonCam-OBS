/*
 * Horton Cam mag – Windows platformréteg
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-platform.h"

#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ idő */

uint64_t hc_time_ns(void)
{
	static LARGE_INTEGER freq;
	if (!freq.QuadPart)
		QueryPerformanceFrequency(&freq);
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	/* Túlcsordulás nélkül: egész másodpercek + maradék. */
	uint64_t sec = (uint64_t)now.QuadPart / (uint64_t)freq.QuadPart;
	uint64_t rem = (uint64_t)now.QuadPart % (uint64_t)freq.QuadPart;
	return sec * 1000000000ULL + rem * 1000000000ULL / (uint64_t)freq.QuadPart;
}

void hc_sleep_ms(uint32_t ms)
{
	Sleep(ms);
}

bool hc_gmtime(time_t t, struct tm *out)
{
	return gmtime_s(out, &t) == 0;
}

/* ------------------------------------------------------------------ atomikus */

long hc_atomic_load(volatile long *p)
{
	return InterlockedOr(p, 0);
}

void hc_atomic_set(volatile long *p, long v)
{
	InterlockedExchange(p, v);
}

long hc_atomic_inc(volatile long *p)
{
	return InterlockedIncrement(p);
}

long hc_atomic_dec(volatile long *p)
{
	return InterlockedDecrement(p);
}

bool hc_atomic_cas(volatile long *p, long expected, long desired)
{
	return InterlockedCompareExchange(p, desired, expected) == expected;
}

/* ------------------------------------------------------------------ zár */

void hc_mutex_init(hc_mutex *m)
{
	InitializeSRWLock((PSRWLOCK)&m->srw);
}

void hc_mutex_destroy(hc_mutex *m)
{
	(void)m; /* az SRWLOCK-ot nem kell felszabadítani */
}

void hc_mutex_lock(hc_mutex *m)
{
	AcquireSRWLockExclusive((PSRWLOCK)&m->srw);
}

void hc_mutex_unlock(hc_mutex *m)
{
	ReleaseSRWLockExclusive((PSRWLOCK)&m->srw);
}

/* ------------------------------------------------------------------ szál */

struct thread_start {
	hc_thread_fn fn;
	void *arg;
};

static unsigned __stdcall thread_entry(void *p)
{
	struct thread_start s = *(struct thread_start *)p;
	free(p);
	s.fn(s.arg);
	return 0;
}

bool hc_thread_create(hc_thread *t, hc_thread_fn fn, void *arg)
{
	t->valid = false;
	struct thread_start *s = malloc(sizeof(*s));
	if (!s)
		return false;
	s->fn = fn;
	s->arg = arg;
	uintptr_t h = _beginthreadex(NULL, 0, thread_entry, s, 0, NULL);
	if (!h) {
		free(s);
		return false;
	}
	t->handle = (void *)h;
	t->valid = true;
	return true;
}

void hc_thread_join(hc_thread *t)
{
	if (!t->valid)
		return;
	WaitForSingleObject((HANDLE)t->handle, INFINITE);
	CloseHandle((HANDLE)t->handle);
	t->valid = false;
}

typedef HRESULT(WINAPI *set_desc_fn)(HANDLE, PCWSTR);

void hc_thread_set_name(const char *name)
{
	/* SetThreadDescription: Windows 10 1607-től; régebbin csendben kimarad. */
	HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
	if (!k32)
		return;
	set_desc_fn fn = (set_desc_fn)(void *)GetProcAddress(k32, "SetThreadDescription");
	if (!fn)
		return;
	wchar_t wname[64];
	if (MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 64) > 0)
		fn(GetCurrentThread(), wname);
}

/* ------------------------------------------------------------------ biztonság */

bool hc_random(uint8_t *out, size_t len)
{
	if (len > 0xFFFFFFFFu)
		return false;
	return BCRYPT_SUCCESS(BCryptGenRandom(NULL, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

void hc_secure_zero(void *p, size_t len)
{
	if (p && len)
		SecureZeroMemory(p, len);
}

static bool blob_out(DATA_BLOB *b, uint8_t **out, size_t *out_len)
{
	*out = malloc(b->cbData ? b->cbData : 1);
	if (!*out) {
		SecureZeroMemory(b->pbData, b->cbData);
		LocalFree(b->pbData);
		return false;
	}
	memcpy(*out, b->pbData, b->cbData);
	*out_len = b->cbData;
	SecureZeroMemory(b->pbData, b->cbData);
	LocalFree(b->pbData);
	return true;
}

bool hc_protect(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	if (len > 0x7FFFFFFF)
		return false;
	DATA_BLOB src = {(DWORD)len, (BYTE *)in};
	DATA_BLOB enc = {0};
	if (!CryptProtectData(&src, L"Horton Cam identity", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &enc))
		return false;
	return blob_out(&enc, out, out_len);
}

bool hc_unprotect(const uint8_t *in, size_t len, uint8_t **out, size_t *out_len)
{
	if (len > 0x7FFFFFFF)
		return false;
	DATA_BLOB src = {(DWORD)len, (BYTE *)in};
	DATA_BLOB plain = {0};
	if (!CryptUnprotectData(&src, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain))
		return false;
	return blob_out(&plain, out, out_len);
}

void hc_free_secret(uint8_t *p, size_t len)
{
	if (!p)
		return;
	SecureZeroMemory(p, len);
	free(p);
}

/* ------------------------------------------------------------------ fájlok */

/* UTF-8 → UTF-16; a hívó free()-vel szabadítja. */
static wchar_t *widen(const char *s)
{
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
	if (n <= 0)
		return NULL;
	wchar_t *w = malloc((size_t)n * sizeof(wchar_t));
	if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) <= 0) {
		free(w);
		w = NULL;
	}
	return w;
}

static FILE *open_utf8(const char *path, const wchar_t *mode)
{
	wchar_t *w = widen(path);
	if (!w)
		return NULL;
	FILE *f = _wfopen(w, mode);
	free(w);
	return f;
}

bool hc_file_read(const char *path, size_t max_len, uint8_t **data, size_t *len)
{
	*data = NULL;
	*len = 0;
	FILE *f = open_utf8(path, L"rb");
	if (!f)
		return false;
	bool ok = false;
	if (_fseeki64(f, 0, SEEK_END) == 0) {
		__int64 n = _ftelli64(f);
		if (n > 0 && (uint64_t)n <= max_len && _fseeki64(f, 0, SEEK_SET) == 0) {
			uint8_t *buf = malloc((size_t)n + 1);
			if (buf) {
				ok = fread(buf, 1, (size_t)n, f) == (size_t)n;
				buf[n] = 0;
				if (ok) {
					*data = buf;
					*len = (size_t)n;
				} else {
					free(buf);
				}
			}
		}
	}
	fclose(f);
	return ok;
}

bool hc_file_write_atomic(const char *path, const uint8_t *data, size_t len, bool private_file)
{
	(void)private_file; /* Windows: a felhasználói profil mappája eleve csak az övé */
	char tmp[1024];
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp))
		return false;
	FILE *f = open_utf8(tmp, L"wb");
	if (!f)
		return false;
	bool ok = fwrite(data, 1, len, f) == len;
	ok = fflush(f) == 0 && ok;
	ok = fclose(f) == 0 && ok;
	if (ok)
		ok = hc_file_rename(tmp, path);
	return ok;
}

bool hc_file_exists(const char *path)
{
	wchar_t *w = widen(path);
	if (!w)
		return false;
	DWORD a = GetFileAttributesW(w);
	free(w);
	return a != INVALID_FILE_ATTRIBUTES;
}

bool hc_file_rename(const char *from, const char *to)
{
	wchar_t *wf = widen(from), *wt = widen(to);
	bool ok = wf && wt && MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
	free(wf);
	free(wt);
	return ok;
}

bool hc_mkdirs(const char *dir)
{
	wchar_t *w = widen(dir);
	if (!w)
		return false;
	size_t n = wcslen(w);
	/* Minden szintet létrehozunk (a meglévő nem hiba). */
	for (size_t i = 1; i <= n; i++) {
		if (i == n || w[i] == L'/' || w[i] == L'\\') {
			wchar_t c = w[i];
			w[i] = 0;
			if (i > 2 || (i == 2 && w[1] != L':')) /* a meghajtó betűjelét kihagyjuk */
				CreateDirectoryW(w, NULL);
			w[i] = c;
		}
	}
	DWORD a = GetFileAttributesW(w);
	free(w);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* ------------------------------------------------------------------ egyéb */

void hc_computer_name(char *out, size_t size)
{
	if (!size)
		return;
	char host[MAX_COMPUTERNAME_LENGTH + 1] = "";
	DWORD n = sizeof(host);
	if (!GetComputerNameA(host, &n) || !host[0])
		snprintf(out, size, "%s", "OBS");
	else
		snprintf(out, size, "%s", host);
}
