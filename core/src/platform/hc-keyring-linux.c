/*
 * Horton Cam mag – a gép kulcsának csomagolókulcsa a rendszer kulcstárában (Linux: Secret Service)
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * GNOME Keyring / KWallet a Secret Service felületen. A libsecret-et futás közben töltjük be (dlopen),
 * így a plugin ott is működik, ahol nincs (szerver, minimális telepítés) – akkor védett fájl marad.
 *
 * A libsecret nyilvános, stabil ABI-ját használjuk (SecretSchema és a *_sync függvények), a fejléce nélkül,
 * hogy a fordításhoz se kelljen a GLib/libsecret fejlesztői csomag.
 */
#include "../hc-keyring.h"
#include "hc-platform.h"
#include "hc-util.h"

#include <dlfcn.h>
#include <string.h>

/* --- a libsecret 0.18+ ABI-ja (secret-schema.h) */
typedef struct {
	const char *name;
	int type; /* SECRET_SCHEMA_ATTRIBUTE_STRING = 0 */
} hc_secret_attr;

typedef struct {
	const char *name;
	int flags; /* SECRET_SCHEMA_NONE = 0 */
	hc_secret_attr attributes[32];
	int reserved;
	void *reserved1, *reserved2, *reserved3, *reserved4, *reserved5, *reserved6, *reserved7;
} hc_secret_schema;

typedef char *(*lookup_fn)(const hc_secret_schema *, void *cancellable, void **error, ...);
typedef int (*store_fn)(const hc_secret_schema *, const char *collection, const char *label, const char *password,
			void *cancellable, void **error, ...);
typedef void (*free_fn)(char *);

static const hc_secret_schema schema = {
	.name = "hu.horton100.cam.IdentityKey",
	.flags = 0,
	.attributes = {{"purpose", 0}, {NULL, 0}},
};

static bool load(lookup_fn *lookup, store_fn *store, free_fn *pfree)
{
	static void *lib;
	if (!lib)
		lib = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
	if (!lib)
		return false;
	*lookup = (lookup_fn)dlsym(lib, "secret_password_lookup_sync");
	*store = (store_fn)dlsym(lib, "secret_password_store_sync");
	*pfree = (free_fn)dlsym(lib, "secret_password_free");
	return *lookup && *store && *pfree;
}

static bool fetch(lookup_fn lookup, free_fn pfree, uint8_t key[32])
{
	char *hex = lookup(&schema, NULL, NULL, "purpose", "identity-wrap", NULL);
	if (!hex)
		return false;
	bool ok = hc_from_hex(hex, key, 32);
	hc_secure_zero(hex, strlen(hex));
	pfree(hex);
	return ok;
}

bool hc_keyring_wrap_key(uint8_t key[32], bool create)
{
	lookup_fn lookup;
	store_fn store;
	free_fn pfree;
	if (!load(&lookup, &store, &pfree))
		return false;
	if (fetch(lookup, pfree, key))
		return true;
	if (!create)
		return false;
	uint8_t fresh[32];
	char hex[65];
	if (!hc_random(fresh, sizeof(fresh)))
		return false;
	hc_to_hex(fresh, 32, hex);
	int stored = store(&schema, NULL, "Horton Cam – a gép kulcsának védelme", hex, NULL, NULL, "purpose",
			   "identity-wrap", NULL);
	hc_secure_zero(hex, sizeof(hex));
	hc_secure_zero(fresh, sizeof(fresh));
	/* Visszaolvasva ellenőrizzük, hogy tényleg eltárolta-e (pl. zárolt vagy hiányzó kulcstár). */
	return stored && fetch(lookup, pfree, key);
}
