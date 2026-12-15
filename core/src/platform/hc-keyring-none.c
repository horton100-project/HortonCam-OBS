/*
 * Horton Cam mag – nincs rendszer kulcstár (macOS Keychain: később)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../hc-keyring.h"

bool hc_keyring_wrap_key(uint8_t key[32], bool create)
{
	(void)key;
	(void)create;
	return false;
}
