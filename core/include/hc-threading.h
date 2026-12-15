/*
 * Horton Cam mag – mbedTLS szálbiztonság
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* A program/modul indulásakor, minden más mbedTLS hívás ELŐTT. */
void hc_threading_init(void);
/* Leálláskor, minden más mbedTLS hívás UTÁN. */
void hc_threading_free(void);

#ifdef __cplusplus
}
#endif
