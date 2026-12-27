/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef _B_CRYPTO_ENGINE_SETTINGS_H_
#define _B_CRYPTO_ENGINE_SETTINGS_H_

#include <driver_settings.h>

// Toggle usato dal keystore_server, dalla preflet KeyStore e dall'Installer
// per scegliere a runtime il motore di cifratura AES-CBC/KDF SHA-256, senza
// dover ricompilare: /boot/home/config/settings/kernel/drivers/keystore.settings
// (stessa convenzione/API usata dai driver grafici per i loro .settings).
// Nessun file, "use_openssl" assente o "use_openssl false" -> BCrypto
// (il default per build IS_PIRATI_BUILD). Solo "use_openssl true" forza
// OpenSSL, per chi vuole bypassare BCrypto senza ricompilare.
static inline bool
bcrypto_runtime_use_openssl()
{
	bool useOpenSSL = false;
	void* handle = load_driver_settings("keystore.settings");
	if (handle != NULL) {
		useOpenSSL = get_driver_boolean_parameter(handle, "use_openssl",
			false, false);
		unload_driver_settings(handle);
	}
	return useOpenSSL;
}

#endif // _B_CRYPTO_ENGINE_SETTINGS_H_
