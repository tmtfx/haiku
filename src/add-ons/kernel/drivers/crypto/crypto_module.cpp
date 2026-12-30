/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#include <module.h>
#include <KernelExport.h>

#include "BCryptoCore.h"
#include "BCryptoAlgorithm.h"
#include "BCryptoEntropy.h"
#include "BCryptoCPU.h"
#include <crypto/BCryptoDefs.h>
#include "PadLockRNG.h"
#include "PadLock.h"
#include "AESNI.h"
#include "x86CPURNG.h"
#include "SoftCPURNG.h"
#include "SoftCrypto.h"
#include "SoftDigest.h"
#include "x86CPUDigest.h"
#include "HybridB2Digest.h"
#include "HybridSHADigest.h"
#include "HybridBlake3Digest.h"

struct crypto_module_info {
	module_info info;
	status_t (*register_algorithm)(BCryptoAlgorithm* algorithm);
	status_t (*unregister_algorithm)(BCryptoAlgorithmID algorithm);
	status_t (*submit_request)(BCryptoRequest* request);
};

extern "C" __attribute__((visibility("default"))) status_t
crypto_std_ops(int op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
		{
			status_t status = crypto_init_core();
            if (status != B_OK)
                return status;
			BInitPadLockRNG();
			BInitx86CPURNG();
			BInitSoftCPURNG();
			//BInitPadLockCrypto();
			BInitAESNICrypto();
			BInitSoftCrypto();
			// BStartEntropyFeeder() NON va chiamata qui: B_MODULE_INIT gira
			// prestissimo nel boot di Haiku (probe dei driver legacy), ben
			// prima che il device manager abbia necessariamente già
			// registrato/inizializzato il nodo "random" (bus_managers/random).
			// get_module(RANDOM_FOR_CONTROLLER_MODULE_NAME) può restituire
			// con successo il modulo anche se il pool Yarrow dietro non è
			// ancora inizializzato (sono percorsi di init indipendenti nel
			// driver random di Haiku), causando un page fault quasi-null
			// dentro yarrow_enqueue_randomness() -- PANIC al boot. Viene
			// avviata invece al primo open() del device, vedi CryptoDevice.cpp.
			//BInitx86CPUDigest(); // disabilitato per isolare SHA-NI (sospetto corruzione)
			BInitSoftDigest();
			BInitHybridB2Digest();
			BInitHybridSHADigest();
			BInitHybridBlake3Digest();
			return B_OK;
		}
		case B_MODULE_UNINIT:
			return B_OK;
	}

	return B_ERROR;
}

static struct crypto_module_info sCryptoModuleInfo = {
    {
        "crypto/v1",
        0,
        crypto_std_ops
    },
    BRegisterCryptoAlgorithm,
    BUnregisterCryptoAlgorithm,
    BSubmitCryptoRequest
};

extern "C" __attribute__((visibility("default"))) module_info* modules[];

module_info* modules[] = {
    (module_info*)&sCryptoModuleInfo,
    NULL
};
