/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef _B_CRYPTO_CORE_H_
#define _B_CRYPTO_CORE_H_

#include <crypto/BCryptoDefs.h>
#include "BCryptoAlgorithm.h"

status_t crypto_init_core();
void     crypto_uninit_core();
#ifndef BCRYPTO_SECURE_MEMZERO
#define BCRYPTO_SECURE_MEMZERO

static inline void
bcrypto_secure_memzero(void* p, size_t s)
{
    if (p == NULL)
        return;
    volatile uint8* cp = (volatile uint8*)p;
    while (s--)
        *cp++ = 0;
    
    // Aggiungiamo il barrier per essere sicuri al 100% 
    // che il compilatore non ottimizzi via il loop
    __asm__ volatile("" : : "r"(p) : "memory");
}

#endif

#ifndef BCRYPTO_CONSTTIME_EQUAL
#define BCRYPTO_CONSTTIME_EQUAL

// Confronto a tempo costante per tag di autenticazione (GCM/Poly1305/ecc.):
// un memcmp normale esce al primo byte diverso, aprendo un timing side-channel
// che un attaccante può usare per falsificare un tag byte a byte. Il tempo di
// esecuzione qui dipende solo da "len", mai dal contenuto confrontato.
static inline bool
bcrypto_consttime_equal(const void* a, const void* b, size_t len)
{
    const volatile uint8* pa = (const volatile uint8*)a;
    const volatile uint8* pb = (const volatile uint8*)b;
    uint8 diff = 0;
    for (size_t i = 0; i < len; i++)
        diff |= (uint8)(pa[i] ^ pb[i]);
    return diff == 0;
}

#endif

uint32   BGetStoredCryptoCapabilities();

status_t BRegisterCryptoAlgorithm(BCryptoAlgorithm* algorithm);
status_t BUnregisterCryptoAlgorithm(BCryptoAlgorithmID algorithm);
status_t BSubmitCryptoRequest(BCryptoRequest* request);
status_t BFillBufferWithRandom(void* buffer, size_t length);
status_t BGetAlgorithmInfo(BCryptoAlgorithmInfo* info);
status_t BCheckAlgorithmAvailability(BCryptoAlgorithmID id);
status_t BSetForcedEngine(const char* nameSubstring);
extern status_t BHashInit(crypto_session* session);
extern status_t BHashUpdate(crypto_session* session, BCryptoUserRequest* request);
extern status_t BHashFinal(crypto_session* session, BCryptoUserRequest* request);
extern status_t BStreamInit(crypto_session* session, BCryptoRequest* req);
extern status_t BStreamUpdate(crypto_session* session, BCryptoRequest* req);
extern status_t BStreamFinal(crypto_session* session, BCryptoRequest* req);
extern status_t BStreamUninit(crypto_session* session);
#endif // _B_CRYPTO_CORE_H_
