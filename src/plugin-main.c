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
#include "hc-platform.h"
#include "hc-threading.h"
#include <obs-module.h>
#include <util/bmem.h>
#include <psa/crypto.h>
#include <plugin-support.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

/* A bővítménykezelőben megjelenő név és leírás (OBS 32+; nélküle a fájlnév látszik). */
MODULE_EXPORT const char *obs_module_name(void)
{
	return "Horton Cam";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("HortonCam.ModuleDescription");
}

extern struct obs_source_info hc_source_info;
extern struct obs_source_info hc_feed_info;

/* A gép TLS-identitása, minden Horton Cam forrás ezt használja. */
struct hc_identity hc_global_identity;

/* A magkönyvtár naplója az OBS naplójába kerül. */
static void core_log(int level, const char *msg)
{
	obs_log(level, "%s", msg);
}

bool obs_module_load(void)
{
	hc_set_log(core_log);
	/* Elsőként: az mbedTLS szálbiztos működése (több telefon = több egyidejű TLS-kapcsolat). */
	hc_threading_init();
	if (!hc_net_init()) {
		obs_log(LOG_ERROR, "A hálózat indítása sikertelen");
		hc_threading_free();
		return false;
	}
	char *dir = obs_module_config_path("");
	if (!dir || !hc_identity_init(&hc_global_identity, dir, "Horton Cam OBS"))
		obs_log(LOG_ERROR, "Titkosítási azonosító nélkül a Horton Cam nem tud kapcsolódni");
	bfree(dir);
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
	hc_set_log(NULL);
}
