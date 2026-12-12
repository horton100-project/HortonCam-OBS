/*
 * Horton Cam – mbedTLS szálbiztonság
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

/* A modul betöltésekor, minden más mbedTLS hívás ELŐTT. */
void hc_threading_init(void);
/* A modul eltávolításakor, minden más mbedTLS hívás UTÁN. */
void hc_threading_free(void);
