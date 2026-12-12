/*
Horton Cam – Android telefonok kamerája OBS-forrásként
Copyright (C) 2026 horton100-project

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "hc-net.h"
#include "hc-identity.h"
#include "hc-mdns.h"
#include "hc-threading.h"
#include <obs-module.h>
#include <psa/crypto.h>
#include <plugin-support.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

extern struct obs_source_info hc_source_info;
extern struct obs_source_info hc_feed_info;

/* A gép TLS-identitása, minden Horton Cam forrás ezt használja. */
struct hc_identity hc_global_identity;

bool obs_module_load(void)
{
	/* Elsőként: az mbedTLS szálbiztos működése (több telefon = több egyidejű TLS-kapcsolat). */
	hc_threading_init();
	if (!hc_net_init()) {
		obs_log(LOG_ERROR, "Winsock indítása sikertelen");
		hc_threading_free();
		return false;
	}
	if (!hc_identity_init(&hc_global_identity))
		obs_log(LOG_ERROR, "Titkosítási azonosító nélkül a Horton Cam nem tud kapcsolódni");
	hc_mdns_start();
	obs_register_source(&hc_feed_info);
	obs_register_source(&hc_source_info);
	obs_log(LOG_INFO, "plugin loaded successfully (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	hc_mdns_stop();
	hc_identity_free(&hc_global_identity);
	mbedtls_psa_crypto_free();
	hc_threading_free();
	hc_net_shutdown();
	obs_log(LOG_INFO, "plugin unloaded");
}
