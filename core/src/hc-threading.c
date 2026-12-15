/*
 * Horton Cam mag – mbedTLS mutexek (Windows: SRWLOCK, POSIX: pthread)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-threading.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif
#include <mbedtls/threading.h>

static void mtx_init(mbedtls_threading_mutex_t *m)
{
	if (!m)
		return;
#ifdef _WIN32
	InitializeSRWLock((PSRWLOCK)&m->srw);
	m->valid = 1;
#else
	m->valid = pthread_mutex_init(&m->mutex, NULL) == 0;
#endif
}

static void mtx_free(mbedtls_threading_mutex_t *m)
{
	if (!m || !m->valid)
		return;
#ifndef _WIN32
	pthread_mutex_destroy(&m->mutex);
#endif
	m->valid = 0; /* az SRWLOCK-ot nem kell felszabadítani */
}

static int mtx_lock(mbedtls_threading_mutex_t *m)
{
	if (!m || !m->valid)
		return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
#ifdef _WIN32
	AcquireSRWLockExclusive((PSRWLOCK)&m->srw);
	return 0;
#else
	return pthread_mutex_lock(&m->mutex) == 0 ? 0 : MBEDTLS_ERR_THREADING_MUTEX_ERROR;
#endif
}

static int mtx_unlock(mbedtls_threading_mutex_t *m)
{
	if (!m || !m->valid)
		return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
#ifdef _WIN32
	ReleaseSRWLockExclusive((PSRWLOCK)&m->srw);
	return 0;
#else
	return pthread_mutex_unlock(&m->mutex) == 0 ? 0 : MBEDTLS_ERR_THREADING_MUTEX_ERROR;
#endif
}

void hc_threading_init(void)
{
	mbedtls_threading_set_alt(mtx_init, mtx_free, mtx_lock, mtx_unlock);
}

void hc_threading_free(void)
{
	mbedtls_threading_free_alt();
}
