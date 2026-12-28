/*
 * BLAKE3 Hybrid (SSE4.1) Digest for Haiku kernel crypto
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "HybridBlake3Digest.h"
#include "soft_blake.h"
#include "hybrid_blake_opt.h"
#include "BCryptoAlgorithm.h"
#include "BCryptoCore.h"
#include "BCryptoCPU.h"
#include <crypto/BCryptoDefs.h>
#include <string.h>
#include <stdlib.h>
#include <malloc.h>

// Helper interno per il processo one-shot
static status_t
hybrid_blake3_process(BCryptoRequest* request)
{
    if (request == NULL || !request->source || !request->destination)
        return B_BAD_VALUE;

    size_t destLen = request->destination[0].iov_len;
    if (destLen < 32)
        return B_BAD_VALUE;

    // memalign(64, ...): fpu_save richiede allineamento a 64 byte per
    // XSAVE/XRSTOR (bcrypto_save_regs lo impone rigidamente).
    SoftBlake3Context* ctx = (SoftBlake3Context*)memalign(64, sizeof(SoftBlake3Context));
    if (ctx == NULL)
        return B_NO_MEMORY;

    uint8 digest[32];
    hybrid_blake3_init(ctx);
    for (size_t i = 0; i < request->vectorCount; i++) {
        if (request->source[i].iov_base && request->source[i].iov_len > 0)
            hybrid_blake3_update(ctx, (const uint8*)request->source[i].iov_base,
                request->source[i].iov_len);
    }
    hybrid_blake3_finalize(ctx, digest, 32);
    memcpy(request->destination[0].iov_base, digest, 32);

    memset(ctx, 0, sizeof(SoftBlake3Context));
    free(ctx);

    if (request->completionCallback)
        request->completionCallback(request, B_OK);

    return B_OK;
}

/* ---------------------------------------------------------------- */
/* Bridges for Multi-part Hash (Init/Update/Final)                  */
/* ---------------------------------------------------------------- */

static status_t
hybrid_blake3_init_bridge(void** context, size_t* contextSize)
{
    if (context == NULL || contextSize == NULL) return B_BAD_VALUE;
    *contextSize = sizeof(SoftBlake3Context);
    *context = memalign(64, *contextSize);
    if (*context == NULL) return B_NO_MEMORY;

    hybrid_blake3_init((SoftBlake3Context*)*context);
    return B_OK;
}

static status_t
hybrid_blake3_update_bridge(void* context, const iovec* vecs, size_t count)
{
    if (context == NULL) return B_BAD_VALUE;
    SoftBlake3Context* ctx = (SoftBlake3Context*)context;
    for (size_t i = 0; i < count; i++) {
        if (vecs[i].iov_base && vecs[i].iov_len > 0)
            hybrid_blake3_update(ctx, (const uint8*)vecs[i].iov_base, vecs[i].iov_len);
    }
    return B_OK;
}

static status_t
hybrid_blake3_final_bridge(void* context, uint8* outDigest)
{
    if (context == NULL || outDigest == NULL) return B_BAD_VALUE;
    SoftBlake3Context* ctx = (SoftBlake3Context*)context;
    hybrid_blake3_finalize(ctx, outDigest, 32);
    memset(ctx, 0, sizeof(SoftBlake3Context));
    // La free(context) verra' eseguita dal chiamante (BCryptoCore), come
    // per le altre bridge Hybrid/Software.
    return B_OK;
}

/* ---------------------------------------------------------------- */
/* Registration                                                     */
/* ---------------------------------------------------------------- */
static BCryptoAlgorithm sBlake3SSE;

status_t
BInitHybridBlake3Digest()
{
#if defined(__x86_64__) || defined(__i386__)
    uint32 caps = BGetStoredCryptoCapabilities();
    if (!(caps & B_CRYPTO_HW_SSE41))
        return B_NOT_SUPPORTED;

    sBlake3SSE = {
        .algorithm = B_CRYPTO_BLAKE3,
        .flags     = B_CRYPTO_ALG_SOFTWARE,
        .name      = "BLAKE3 (Hybrid/SSE4.1)",
        .priority  = 25,
        .Process   = hybrid_blake3_process,
        .HashInit  = hybrid_blake3_init_bridge,
        .HashUpdate = hybrid_blake3_update_bridge,
        .HashFinal = hybrid_blake3_final_bridge
    };
    BRegisterCryptoAlgorithm(&sBlake3SSE);

    return B_OK;
#else
    return B_NOT_SUPPORTED;
#endif
}
