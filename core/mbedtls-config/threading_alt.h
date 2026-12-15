/*
 * Horton Cam – mbedTLS szálkezelés (MBEDTLS_THREADING_ALT) típusa
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#ifdef _WIN32
/* Egy Windows SRWLOCK (egy mutatónyi méret) + érvényességjelző. */
typedef struct mbedtls_threading_mutex_t {
	void *srw;
	int valid;
} mbedtls_threading_mutex_t;
#else
#include <pthread.h>
typedef struct mbedtls_threading_mutex_t {
	pthread_mutex_t mutex;
	int valid;
} mbedtls_threading_mutex_t;
#endif
