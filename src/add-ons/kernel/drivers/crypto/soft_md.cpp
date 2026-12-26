/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * Verificato in isolamento in userspace contro i vettori ufficiali RFC 1320
 * (MD4) e RFC 1321 (MD5), incluse le appendici con i vettori di test
 * standard, prima di essere portato qui -- vedi CRYPTO_AUDIT.md.
 */
#include "soft_md.h"
#include <string.h>

#define ROTL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

/* ================= MD4 (RFC 1320) ================= */

static const int kMd4Round2Order[16] = { 0,4,8,12, 1,5,9,13, 2,6,10,14, 3,7,11,15 };
static const int kMd4Round3Order[16] = { 0,8,4,12, 2,10,6,14, 1,9,5,13, 3,11,7,15 };

static void
md4_transform(uint32 state[4], const uint8 block[64])
{
    uint32 M[16];
    for (int i = 0; i < 16; i++) {
        M[i] = (uint32)block[i*4] | ((uint32)block[i*4+1] << 8)
             | ((uint32)block[i*4+2] << 16) | ((uint32)block[i*4+3] << 24);
    }

    uint32 A = state[0], B = state[1], C = state[2], D = state[3];

    static const int s1[4] = { 3, 7, 11, 19 };
    for (int i = 0; i < 16; i++) {
        uint32 F = (B & C) | (~B & D);
        uint32 t = A + F + M[i];
        A = D; D = C; C = B;
        B = ROTL32(t, s1[i % 4]);
    }

    static const int s2[4] = { 3, 5, 9, 13 };
    for (int i = 0; i < 16; i++) {
        uint32 G = (B & C) | (B & D) | (C & D);
        uint32 t = A + G + M[kMd4Round2Order[i]] + 0x5A827999u;
        A = D; D = C; C = B;
        B = ROTL32(t, s2[i % 4]);
    }

    static const int s3[4] = { 3, 9, 11, 15 };
    for (int i = 0; i < 16; i++) {
        uint32 H = B ^ C ^ D;
        uint32 t = A + H + M[kMd4Round3Order[i]] + 0x6ED9EBA1u;
        A = D; D = C; C = B;
        B = ROTL32(t, s3[i % 4]);
    }

    state[0] += A; state[1] += B; state[2] += C; state[3] += D;
}

void soft_md4_init(SoftMD4Context* ctx)
{
    memset(ctx, 0, sizeof(SoftMD4Context));
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xefcdab89;
    ctx->state[2] = 0x98badcfe;
    ctx->state[3] = 0x10325476;
}

void soft_md4_update(SoftMD4Context* ctx, const uint8* in, size_t len)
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
            md4_transform(ctx->state, ctx->buffer);
            ctx->buflen = 0;
        }
    }
}

void soft_md4_finalize(SoftMD4Context* ctx, uint8 out[16])
{
    uint64 bitcount = ctx->count;
    uint8 pad = 0x80;
    soft_md4_update(ctx, &pad, 1);
    uint8 zero = 0;
    while (ctx->buflen != 56)
        soft_md4_update(ctx, &zero, 1);
    uint8 lenBytes[8];
    for (int i = 0; i < 8; i++)
        lenBytes[i] = (uint8)(bitcount >> (i * 8)); // little-endian
    soft_md4_update(ctx, lenBytes, 8);

    for (int i = 0; i < 4; i++) {
        out[i*4]   = (uint8)(ctx->state[i]);
        out[i*4+1] = (uint8)(ctx->state[i] >> 8);
        out[i*4+2] = (uint8)(ctx->state[i] >> 16);
        out[i*4+3] = (uint8)(ctx->state[i] >> 24);
    }
}

/* ================= MD5 (RFC 1321) ================= */

// floor(2^32 * abs(sin(i+1))), i=0..63 -- RFC 1321 Appendix.
static const uint32 kMd5K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
    0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
    0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
    0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
    0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
    0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
};

static const uint32 kMd5S[64] = {
    7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
    5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
    4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
    6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21
};

static void
md5_transform(uint32 state[4], const uint8 block[64])
{
    uint32 M[16];
    for (int i = 0; i < 16; i++) {
        M[i] = (uint32)block[i*4] | ((uint32)block[i*4+1] << 8)
             | ((uint32)block[i*4+2] << 16) | ((uint32)block[i*4+3] << 24);
    }

    uint32 A = state[0], B = state[1], C = state[2], D = state[3];

    for (int i = 0; i < 64; i++) {
        uint32 F;
        int g;
        if (i < 16) {
            F = (B & C) | (~B & D);
            g = i;
        } else if (i < 32) {
            F = (D & B) | (~D & C);
            g = (5*i + 1) % 16;
        } else if (i < 48) {
            F = B ^ C ^ D;
            g = (3*i + 5) % 16;
        } else {
            F = C ^ (B | ~D);
            g = (7*i) % 16;
        }
        F = F + A + kMd5K[i] + M[g];
        A = D; D = C; C = B;
        B = B + ROTL32(F, kMd5S[i]);
    }

    state[0] += A; state[1] += B; state[2] += C; state[3] += D;
}

void soft_md5_init(SoftMD5Context* ctx)
{
    memset(ctx, 0, sizeof(SoftMD5Context));
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xefcdab89;
    ctx->state[2] = 0x98badcfe;
    ctx->state[3] = 0x10325476;
}

void soft_md5_update(SoftMD5Context* ctx, const uint8* in, size_t len)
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
            md5_transform(ctx->state, ctx->buffer);
            ctx->buflen = 0;
        }
    }
}

void soft_md5_finalize(SoftMD5Context* ctx, uint8 out[16])
{
    uint64 bitcount = ctx->count;
    uint8 pad = 0x80;
    soft_md5_update(ctx, &pad, 1);
    uint8 zero = 0;
    while (ctx->buflen != 56)
        soft_md5_update(ctx, &zero, 1);
    uint8 lenBytes[8];
    for (int i = 0; i < 8; i++)
        lenBytes[i] = (uint8)(bitcount >> (i * 8)); // little-endian
    soft_md5_update(ctx, lenBytes, 8);

    for (int i = 0; i < 4; i++) {
        out[i*4]   = (uint8)(ctx->state[i]);
        out[i*4+1] = (uint8)(ctx->state[i] >> 8);
        out[i*4+2] = (uint8)(ctx->state[i] >> 16);
        out[i*4+3] = (uint8)(ctx->state[i] >> 24);
    }
}
