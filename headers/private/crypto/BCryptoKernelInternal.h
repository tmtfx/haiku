/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef _B_CRYPTO_KERNEL_INTERNAL_H_
#define _B_CRYPTO_KERNEL_INTERNAL_H_

#include <OS.h>
#include <SupportDefs.h>
#include <iovec.h>
#include <crypto/BCryptoDefs.h>
#include <arch/x86/arch_cpu.h>

#define B_MAX_XSAVE_SIZE 5120

struct BCryptoFPUContext {
    uint8 state[B_MAX_XSAVE_SIZE] __attribute__((aligned(64))); //servono 2560 ma per test mettimo pagina intera
} __attribute__((aligned(64)));


struct BCryptoRequest {
    BCryptoOperation		operation;
    BCryptoAlgorithmID		algorithm;
    BCryptoMode				mode;
    uint32					flags; 
    const void*				key;
    size_t					keyLength;
    void*					iv;
    size_t					ivLength;
    const iovec*			source;
    iovec*					destination;
    size_t					vectorCount;
    const uint8*            aad;
    size_t                  aadLength;
    status_t				(*completionCallback)(BCryptoRequest*, status_t);
    void*					userCookie;
};

struct crypto_session {
	BCryptoOperation    op;
    BCryptoAlgorithmID  algorithm;
    void*               algorithm_state; // Puntatore al contesto specifico (es: SHA256_CTX)
    BCryptoMode         mode;
    size_t              state_size;
    bool                is_active;       // True se Init è stata chiamata
};

// x86_check_feature(..., FEATURE_7_EBX) risulta sempre falso su alcuni
// hardware reali anche per bit effettivamente supportati (stessa causa
// radice gia' documentata per SHA-NI/AVX2 in BCryptoCPU.cpp: la cache
// per-CPU del kernel per la foglia 7 non e' affidabile in questo fork).
// Se usato qui per decidere se eseguire stac/clac, il risultato e' che
// stac non viene MAI eseguita su hardware con SMAP realmente attivo:
// il codice crede di aver esposto la memoria utente, ma l'accesso diretto
// nel driver (es. aesni_process_gcm) va comunque in PANIC: SMAP violation.
// Leggiamo quindi la foglia 7 noi stessi con un cpuid diretto (cache
// locale per evitare di ripeterlo ad ogni richiesta crypto).
static inline bool
bcrypto_has_smap()
{
    static int cached = -1;
    if (cached < 0) {
        uint32 eax, ebx, ecx, edx;
        __asm__ volatile ("cpuid"
            : "=a" (eax), "=b" (ebx), "=c" (ecx), "=d" (edx)
            : "a" (7), "c" (0));
        cached = (ebx & IA32_FEATURE_SMAP) ? 1 : 0;
    }
    return cached != 0;
}

struct UserAccessExposer {
    UserAccessExposer() {
    	if (bcrypto_has_smap())
            __asm__ __volatile__ ("stac" : : : "cc");
    }
    ~UserAccessExposer() {
    	if (bcrypto_has_smap())
            __asm__ __volatile__ ("clac" : : : "cc");
    }
};


// Prototipi delle funzioni di salvataggio/ripristino
extern "C" {
    bool bcrypto_save_regs(BCryptoFPUContext* ctx);
    void bcrypto_restore_regs(BCryptoFPUContext* ctx);
}
#endif // _B_CRYPTO_KERNEL_INTERNAL_H_
