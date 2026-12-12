/*
 * Horton Cam – saját mbedTLS beállítás (a gyári alapbeállítás kiegészítése)
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A TLS 1.3 a PSA kulcstárat használja, amit több kapcsolat (több telefon) egyszerre ér el:
 * szálbiztos működés kell. Windows-on saját mutex-megvalósítással (SRWLOCK, hc-threading.c).
 */
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_ALT
