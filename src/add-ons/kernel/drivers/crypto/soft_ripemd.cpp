/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * Verificato in isolamento in userspace contro i vettori di test ufficiali
 * RIPEMD-160 prima di essere portato qui -- vedi CRYPTO_AUDIT.md. Algoritmo
 * a due linee di compressione parallele (left/right) con permutazioni e
 * rotazioni diverse per ciascuna, combinate a fine blocco: le tabelle qui
 * sotto sono quelle della specifica ufficiale.
 */
#include "soft_ripemd.h"
#include <string.h>

#define ROTL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static const int kRL[5][16] = {
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    {  7,  4, 13,  1, 10,  6, 15,  3, 12,  0,  9,  5,  2, 14, 11,  8 },
    {  3, 10, 14,  4,  9, 15,  8,  1,  2,  7,  0,  6, 13, 11,  5, 12 },
    {  1,  9, 11, 10,  0,  8, 12,  4, 13,  3,  7, 15, 14,  5,  6,  2 },
    {  4,  0,  5,  9,  7, 12,  2, 10, 14,  1,  3,  8, 11,  6, 15, 13 }
};
static const int kRR[5][16] = {
    {  5, 14,  7,  0,  9,  2, 11,  4, 13,  6, 15,  8,  1, 10,  3, 12 },
    {  6, 11,  3,  7,  0, 13,  5, 10, 14, 15,  8, 12,  4,  9,  1,  2 },
    { 15,  5,  1,  3,  7, 14,  6,  9, 11,  8, 12,  2, 10,  0,  4, 13 },
    {  8,  6,  4,  1,  3, 11, 15,  0,  5, 12,  2, 13,  9,  7, 10, 14 },
    { 12, 15, 10,  4,  1,  5,  8,  7,  6,  2, 13, 14,  0,  3,  9, 11 }
};
static const int kSL[5][16] = {
    { 11, 14, 15, 12,  5,  8,  7,  9, 11, 13, 14, 15,  6,  7,  9,  8 },
    {  7,  6,  8, 13, 11,  9,  7, 15,  7, 12, 15,  9, 11,  7, 13, 12 },
    { 11, 13,  6,  7, 14,  9, 13, 15, 14,  8, 13,  6,  5, 12,  7,  5 },
    { 11, 12, 14, 15, 14, 15,  9,  8,  9, 14,  5,  6,  8,  6,  5, 12 },
    {  9, 15,  5, 11,  6,  8, 13, 12,  5, 12, 13, 14, 11,  8,  5,  6 }
};
static const int kSR[5][16] = {
    {  8,  9,  9, 11, 13, 15, 15,  5,  7,  7,  8, 11, 14, 14, 12,  6 },
    {  9, 13, 15,  7, 12,  8,  9, 11,  7,  7, 12,  7,  6, 15, 13, 11 },
    {  9,  7, 15, 11,  8,  6,  6, 14, 12, 13,  5, 14, 13, 13,  7,  5 },
    { 15,  5,  8, 11, 14, 14,  6, 14,  6,  9, 12,  9, 12,  5, 15,  8 },
    {  8,  5, 12,  9, 12,  5, 14,  6,  8, 13,  6,  5, 15, 13, 11, 11 }
};
static const uint32 kKL[5] = { 0x00000000u, 0x5A827999u, 0x6ED9EBA1u, 0x8F1BBCDCu, 0xA953FD4Eu };
static const uint32 kKR[5] = { 0x50A28BE6u, 0x5C4DD124u, 0x6D703EF3u, 0x7A6D76E9u, 0x00000000u };

static inline uint32 f1(uint32 x, uint32 y, uint32 z) { return x ^ y ^ z; }
static inline uint32 f2(uint32 x, uint32 y, uint32 z) { return (x & y) | (~x & z); }
static inline uint32 f3(uint32 x, uint32 y, uint32 z) { return (x | ~y) ^ z; }
static inline uint32 f4(uint32 x, uint32 y, uint32 z) { return (x & z) | (y & ~z); }
static inline uint32 f5(uint32 x, uint32 y, uint32 z) { return x ^ (y | ~z); }
typedef uint32 (*RmdFunc)(uint32, uint32, uint32);
static const RmdFunc kFL[5] = { f1, f2, f3, f4, f5 };
static const RmdFunc kFR[5] = { f5, f4, f3, f2, f1 };

static void
ripemd160_transform(uint32 h[5], const uint8 block[64])
{
    uint32 X[16];
    for (int i = 0; i < 16; i++) {
        X[i] = (uint32)block[i*4] | ((uint32)block[i*4+1] << 8)
             | ((uint32)block[i*4+2] << 16) | ((uint32)block[i*4+3] << 24);
    }

    uint32 AL = h[0], BL = h[1], CL = h[2], DL = h[3], EL = h[4];
    uint32 AR = h[0], BR = h[1], CR = h[2], DR = h[3], ER = h[4];

    for (int round = 0; round < 5; round++) {
        for (int i = 0; i < 16; i++) {
            uint32 T = ROTL32(AL + kFL[round](BL, CL, DL) + X[kRL[round][i]] + kKL[round], kSL[round][i]) + EL;
            AL = EL; EL = DL; DL = ROTL32(CL, 10); CL = BL; BL = T;
        }
        for (int i = 0; i < 16; i++) {
            uint32 T = ROTL32(AR + kFR[round](BR, CR, DR) + X[kRR[round][i]] + kKR[round], kSR[round][i]) + ER;
            AR = ER; ER = DR; DR = ROTL32(CR, 10); CR = BR; BR = T;
        }
    }

    uint32 T = h[1] + CL + DR;
    h[1] = h[2] + DL + ER;
    h[2] = h[3] + EL + AR;
    h[3] = h[4] + AL + BR;
    h[4] = h[0] + BL + CR;
    h[0] = T;
}

void soft_ripemd160_init(SoftRipemd160Context* ctx)
{
    memset(ctx, 0, sizeof(SoftRipemd160Context));
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xEFCDAB89;
    ctx->state[2] = 0x98BADCFE;
    ctx->state[3] = 0x10325476;
    ctx->state[4] = 0xC3D2E1F0;
}

void soft_ripemd160_update(SoftRipemd160Context* ctx, const uint8* in, size_t len)
{
    ctx->count += (uint64)len * 8;
    while (len > 0) {
        size_t left = 64 - ctx->buflen;
        size_t fill = (len > left) ? left : len;
        memcpy(ctx->buffer + ctx->buflen, in, fill);
        ctx->buflen += fill;
        in += fill;
        len -= fill;
        if (ctx->buflen == 64) {
            ripemd160_transform(ctx->state, ctx->buffer);
            ctx->buflen = 0;
        }
    }
}

void soft_ripemd160_finalize(SoftRipemd160Context* ctx, uint8 out[20])
{
    uint64 bitcount = ctx->count;
    uint8 pad = 0x80;
    soft_ripemd160_update(ctx, &pad, 1);
    uint8 zero = 0;
    while (ctx->buflen != 56)
        soft_ripemd160_update(ctx, &zero, 1);
    uint8 lenBytes[8];
    for (int i = 0; i < 8; i++)
        lenBytes[i] = (uint8)(bitcount >> (i * 8)); // little-endian
    soft_ripemd160_update(ctx, lenBytes, 8);

    for (int i = 0; i < 5; i++) {
        out[i*4]   = (uint8)(ctx->state[i]);
        out[i*4+1] = (uint8)(ctx->state[i] >> 8);
        out[i*4+2] = (uint8)(ctx->state[i] >> 16);
        out[i*4+3] = (uint8)(ctx->state[i] >> 24);
    }
}
