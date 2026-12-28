/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef _SOFT_BLAKE_H
#define _SOFT_BLAKE_H

#include <SupportDefs.h>
#include <crypto/BCryptoKernelInternal.h>

/* Dimensioni massime dei digest */
#define BLAKE2B_OUTBYTES 64
#define BLAKE2S_OUTBYTES 32
#define BLAKE3_OUTBYTES  32

// Stessa sentinella usata per i contesti SHA (soft_sha.h) e AES-NI
// (SoftCryptoPriv.h), per rilevare un overflow dell'area XSAVE/FXSAVE
// incorporata (fpu_save) -- vedi CRYPTO_AUDIT.md.
#ifndef BCRYPTO_FPU_CANARY
#define BCRYPTO_FPU_CANARY 0xDEADC0DE
#endif

/* Contesto per BLAKE2b (64-bit) */
typedef struct {
    alignas(64) BCryptoFPUContext fpu_save;
    uint32 fpu_guard; // subito dopo fpu_save: rileva un overflow di XSAVE/FXSAVE
    uint64 h[8] __attribute__((aligned(32)));
    uint64 t[2];
    uint64 f[2];
    uint8  buf[128] __attribute__((aligned(32)));
    size_t buflen;
    size_t outlen;

    uint64 v_work[16];
    uint64 m_work[16];
    uint32 canary; // fine struct: ulteriore rete di sicurezza
} SoftBlake2bContext;

/* Contesto per BLAKE2s (32-bit) */
typedef struct {
    alignas(64) BCryptoFPUContext fpu_save;
    uint32 fpu_guard; // subito dopo fpu_save: rileva un overflow di XSAVE/FXSAVE
    uint32 h[8] __attribute__((aligned(16)));
    uint32 t[2];
    uint32 f[2];
    uint8  buf[64] __attribute__((aligned(16)));
    size_t buflen;
    size_t outlen;

    uint32 v_work[16];
    uint32 m_work[16];
    uint32 canary; // fine struct: ulteriore rete di sicurezza
} SoftBlake2sContext;

/* Contesto per BLAKE3 */
//typedef struct {
//    uint32 cv[8];
//    uint64 chunk_counter;
//    uint8  buf[64];
//    uint8  buflen;
//    uint8  blocks_compressed;
//    uint8  flags;
//    /* BLAKE3 richiede uno stack per l'albero di Merkle per file grandi */
//    uint32 stack[8 * 64];
//    size_t stack_len;
//} SoftBlake3Context;

#define BLAKE3_CHUNK_START          (1u << 0)
#define BLAKE3_CHUNK_END            (1u << 1)
#define BLAKE3_PARENT               (1u << 2)
#define BLAKE3_ROOT                 (1u << 3)
#define BLAKE3_CHUNK_SIZE           1024
#define BLAKE3_BLOCK_SIZE           64

// Il contesto deve tracciare lo stato dell'albero
typedef struct {
    // Stessa convenzione di SoftBlake2bContext/SoftBlake2sContext: area
    // XSAVE/FXSAVE per il motore Hybrid (hybrid_blake_opt.cpp) con due
    // canarini attorno per rilevarne un overflow. Il motore Software (non
    // tocca mai fpu_save) resta compatibile: li ignora e basta.
    alignas(64) BCryptoFPUContext fpu_save;
    uint32 fpu_guard;
    uint32 h[8];
    uint32 t[2];        // Counter (numero di blocchi nel chunk corrente)
    uint32 stack[64][8]; // Per conservare gli hash dei nodi genitori
    // uint32, non uint8: stack_depth e' anche il contatore dei chunk
    // completati (1024 byte l'uno) -- un uint8 traboccherebbe per qualunque
    // file oltre ~255 chunk (~255KB), producendo un digest sbagliato su
    // qualunque file di dimensione realistica. Vedi CRYPTO_AUDIT.md.
    uint32 stack_depth;
    uint8  buf[BLAKE3_CHUNK_SIZE];
    size_t buflen;
    uint32 flags;

    // BUFFER DI LAVORO (Sposta il carico dallo stack allo heap)
    uint32 v_work[16];
    uint32 m_work[16];
    uint32 canary;
} SoftBlake3Context;

// Tabella del message schedule di BLAKE3 (vedi CRYPTO_AUDIT.md bug #2):
// condivisa (non duplicata) tra il motore Software (soft_blake.cpp) e
// Hybrid (hybrid_blake_opt.cpp) apposta per non rischiare una seconda
// trascrizione indipendente sbagliata.
extern const uint8 blake3_msg_schedule[7][16];

// IV di BLAKE2s, riusata tal quale da BLAKE3 (v[8..11] fisso nella
// compressione, e come CV iniziale per i nodi PARENT dell'albero di
// Merkle) -- condivisa con hybrid_blake_opt.cpp per lo stesso motivo.
extern const uint32 blake2s_iv[8];


/* Prototipi BLAKE2b */
void soft_blake2b_init(SoftBlake2bContext* ctx, size_t outlen);
void soft_blake2b_update(SoftBlake2bContext* ctx, const uint8* in, size_t inlen);
void soft_blake2b_finalize(SoftBlake2bContext* ctx, uint8* out);

/* Prototipi BLAKE2s */
void soft_blake2s_init(SoftBlake2sContext* ctx, size_t outlen);
void soft_blake2s_update(SoftBlake2sContext* ctx, const uint8* in, size_t inlen);
void soft_blake2s_finalize(SoftBlake2sContext* ctx, uint8* out);

/* Prototipi BLAKE3 */
void soft_blake3_init(SoftBlake3Context* ctx);
void soft_blake3_update(SoftBlake3Context* ctx, const uint8* in, size_t inlen);
void soft_blake3_finalize(SoftBlake3Context* ctx, uint8* out, size_t outlen);

#endif /* _SOFT_BLAKE_H */
