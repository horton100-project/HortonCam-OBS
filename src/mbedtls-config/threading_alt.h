/*
 * Horton Cam – mbedTLS szálkezelés (MBEDTLS_THREADING_ALT) típusa
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

/* Egy Windows SRWLOCK (egy mutatónyi méret) + érvényességjelző. */
typedef struct mbedtls_threading_mutex_t {
	void *srw;
	int valid;
} mbedtls_threading_mutex_t;
