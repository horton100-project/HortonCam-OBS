/*
 * Horton Cam mag – csomagolókulcs a rendszer kulcstárában
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* A 32 bájtos csomagolókulcs a rendszer kulcstárából; create: ha nincs, létrehozza.
 * false: nincs (elérhető) rendszer kulcstár. */
bool hc_keyring_wrap_key(uint8_t key[32], bool create);
