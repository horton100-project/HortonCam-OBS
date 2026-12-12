/*
 * Horton Cam – mbedTLS mutexek Windows SRWLOCK-kal
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-threading.h"

#include <windows.h>
#include <mbedtls/threading.h>

static void mtx_init(mbedtls_threading_mutex_t *m)
{
	if (!m)
		return;
	InitializeSRWLock((PSRWLOCK)&m->srw);
	m->valid = 1;
}

static void mtx_free(mbedtls_threading_mutex_t *m)
{
	if (m)
		m->valid = 0; /* az SRWLOCK-ot nem kell felszabadítani */
}

static int mtx_lock(mbedtls_threading_mutex_t *m)
{
	if (!m || !m->valid)
		return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
	AcquireSRWLockExclusive((PSRWLOCK)&m->srw);
	return 0;
}

static int mtx_unlock(mbedtls_threading_mutex_t *m)
{
	if (!m || !m->valid)
		return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
	ReleaseSRWLockExclusive((PSRWLOCK)&m->srw);
	return 0;
}

void hc_threading_init(void)
{
	mbedtls_threading_set_alt(mtx_init, mtx_free, mtx_lock, mtx_unlock);
}

void hc_threading_free(void)
{
	mbedtls_threading_free_alt();
}
