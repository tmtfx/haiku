/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef X86_CPU_DIGEST_H
#define X86_CPU_DIGEST_H

#include "BCryptoCore.h"
#include <immintrin.h>

// Stessa sentinella usata per i contesti SHA software/Hybrid (soft_sha.h) e
// AES-NI (SoftCryptoPriv.h), per rilevare un overflow dell'area XSAVE/FXSAVE
// incorporata (fpu_save) -- vedi CRYPTO_AUDIT.md.
#ifndef BCRYPTO_FPU_CANARY
#define BCRYPTO_FPU_CANARY 0xDEADC0DE
#endif

struct x86_sha256_context {
    // Packing richiesto da SHA256RNDS2: state0 = {A,B,E,F} (elementi 3,2,1,0),
    // state1 = {C,D,G,H} (elementi 3,2,1,0) -- non un semplice ABCD/EFGH piatto.
    // Vedi x86_sha256_init_bridge/extract_digest in x86CPUDigest.cpp.
    alignas(16) __m128i state0;     // ABEF
    alignas(16) __m128i state1;     // CDGH
    alignas(16) BCryptoFPUContext fpu_save;
    uint32  fpu_guard; // subito dopo fpu_save: rileva un overflow di XSAVE/FXSAVE
    uint8   buffer[64];
    size_t  buffer_len;
    uint64  total_len;
    uint32  canary; // fine struct: ulteriore rete di sicurezza
} __attribute__((aligned(16)));

// Contesto per SHA-1 via Intel SHA Extensions (SHA1RNDS4/SHA1NEXTE/
// SHA1MSG1/SHA1MSG2). A differenza di SHA256RNDS2, qui non serve un
// packing speciale: lo stato e' tenuto nel formato piatto standard A,B,C,D,E
// (il repacking in ABCD/E per le istruzioni avviene internamente ad ogni
// chiamata di trasformazione, vedi _sha1_transform_core).
struct x86_sha1_context {
    uint32  state[5];
    alignas(16) BCryptoFPUContext fpu_save;
    uint32  fpu_guard;
    uint8   buffer[64];
    size_t  buffer_len;
    uint64  total_len;
    uint32  canary;
} __attribute__((aligned(16)));

status_t BInitx86CPUDigest();

status_t x86_sha256_process(BCryptoRequest* request);
status_t x86_sha1_process(BCryptoRequest* request);
/*void soft_sha256_init(SoftSHA256Context* ctx);
void soft_sha256_update(SoftSHA256Context* ctx, const uint8* input, size_t len);
void soft_sha256_finalize(SoftSHA256Context* ctx, uint8 digest[32]);
*/
#endif // X86_CPU_DIGEST_H
