/*
 * Hardware-accelerated AES using Intel/AMD AES-NI instructions
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "AESNI.h"
#include "SoftCryptoPriv.h"
#include "BCryptoCore.h"
#include <crypto/BCryptoDefs.h>
#include <string.h>
#include <SupportDefs.h>
#include "BCryptoAlgorithm.h"
#include "SoftCryptoEngines.h"

#if defined(__x86_64__) || defined(__i386__)
#include "BCryptoCPU.h"
#include <arch/x86/arch_cpu.h>
#include <wmmintrin.h>
#include <tmmintrin.h>
#include <immintrin.h>
#include <malloc.h>
#include <debug.h>

#pragma GCC target("aes,sse4.1,pclmul")

/* --- Funzioni di Supporto --- */

static void
secure_memzero(void* p, size_t s)
{
    if (p == NULL) return;
    volatile uint8* cp = (volatile uint8*)p;
    while (s--) *cp++ = 0;
}
//static ghash_multiply_func sGCMHashFunc = NULL;
static bool ghash_accel=false;

static inline void
aesni_increment_gcm_ctr(uint8 counter[16])
{
    // GCM incrementa solo gli ultimi 4 byte (32-bit) in Big Endian
    for (int i = 15; i >= 12; i--) {
        if (++counter[i] != 0)
            break;
    }
}

/* --- Key Expansion --- */
static void
aesni_expand_key_128(AESNIContext& ctx, const uint8* key)
{
    __m128i k = _mm_loadu_si128((const __m128i*)key);
    ctx.encRoundKeys[0] = k;

    auto expand = [&](__m128i current, int rcon) {
        __m128i t = _mm_aeskeygenassist_si128(current, rcon);
        t = _mm_shuffle_epi32(t, 0xff);
        current = _mm_xor_si128(current, _mm_slli_si128(current, 4));
        current = _mm_xor_si128(current, _mm_slli_si128(current, 4));
        current = _mm_xor_si128(current, _mm_slli_si128(current, 4));
        return _mm_xor_si128(current, t);
    };

    ctx.encRoundKeys[1] = k = expand(k, 0x01);
    ctx.encRoundKeys[2] = k = expand(k, 0x02);
    ctx.encRoundKeys[3] = k = expand(k, 0x04);
    ctx.encRoundKeys[4] = k = expand(k, 0x08);
    ctx.encRoundKeys[5] = k = expand(k, 0x10);
    ctx.encRoundKeys[6] = k = expand(k, 0x20);
    ctx.encRoundKeys[7] = k = expand(k, 0x40);
    ctx.encRoundKeys[8] = k = expand(k, 0x80);
    ctx.encRoundKeys[9] = k = expand(k, 0x1b);
    ctx.encRoundKeys[10] = k = expand(k, 0x36);
    ctx.rounds = 10;
}
static inline void
aesni_192_assist(__m128i* t1, __m128i* t2, __m128i t3)
{
    t3 = _mm_shuffle_epi32(t3, 0x55);
    *t1 = _mm_xor_si128(*t1, _mm_slli_si128(*t1, 4));
    *t1 = _mm_xor_si128(*t1, _mm_slli_si128(*t1, 4));
    *t1 = _mm_xor_si128(*t1, _mm_slli_si128(*t1, 4));
    *t1 = _mm_xor_si128(*t1, t3);

    __m128i tmp = _mm_shuffle_epi32(*t1, 0xff);
    *t2 = _mm_xor_si128(*t2, _mm_slli_si128(*t2, 4));
    *t2 = _mm_xor_si128(*t2, tmp);
}

static void
aesni_expand_key_192(AESNIContext& ctx, const uint8* key)
{
    __m128i t1, t2, t3;
    ctx.rounds = 12;

    t1 = _mm_loadu_si128((const __m128i*)key);
    t2 = _mm_loadl_epi64((const __m128i*)(key + 16));

    ctx.encRoundKeys[0] = t1;

    // RCON 0x01
    t3 = _mm_aeskeygenassist_si128(t2, 0x01);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[1] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(t2), _mm_castsi128_pd(t1)));
    ctx.encRoundKeys[2] = _mm_shuffle_epi32(t1, 0x44);
    ctx.encRoundKeys[2] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(ctx.encRoundKeys[2]), _mm_castsi128_pd(t2)));

    // RCON 0x02
    t3 = _mm_aeskeygenassist_si128(t2, 0x02);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[3] = t1;
    ctx.encRoundKeys[4] = t2;

    // RCON 0x04
    t3 = _mm_aeskeygenassist_si128(t2, 0x04);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[4] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(t2), _mm_castsi128_pd(t1)));
    ctx.encRoundKeys[5] = _mm_shuffle_epi32(t1, 0x44);
    ctx.encRoundKeys[5] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(ctx.encRoundKeys[5]), _mm_castsi128_pd(t2)));

    // RCON 0x08
    t3 = _mm_aeskeygenassist_si128(t2, 0x08);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[6] = t1;
    ctx.encRoundKeys[7] = t2;

    // RCON 0x10
    t3 = _mm_aeskeygenassist_si128(t2, 0x10);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[7] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(t2), _mm_castsi128_pd(t1)));
    ctx.encRoundKeys[8] = _mm_shuffle_epi32(t1, 0x44);
    ctx.encRoundKeys[8] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(ctx.encRoundKeys[8]), _mm_castsi128_pd(t2)));

    // RCON 0x20
    t3 = _mm_aeskeygenassist_si128(t2, 0x20);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[9] = t1;
    ctx.encRoundKeys[10] = t2;

    // RCON 0x40
    t3 = _mm_aeskeygenassist_si128(t2, 0x40);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[10] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(t2), _mm_castsi128_pd(t1)));
    ctx.encRoundKeys[11] = _mm_shuffle_epi32(t1, 0x44);
    ctx.encRoundKeys[11] = _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(ctx.encRoundKeys[11]), _mm_castsi128_pd(t2)));

    // RCON 0x80
    t3 = _mm_aeskeygenassist_si128(t2, 0x80);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[12] = t1;
}

static inline __m128i 
aesni_256_assist(__m128i t1, __m128i t2) {
    __m128i t3;
    t2 = _mm_shuffle_epi32(t2, 0xff);
    t3 = _mm_slli_si128(t1, 0x04);
    t1 = _mm_xor_si128(t1, t3);
    t3 = _mm_slli_si128(t3, 0x04);
    t1 = _mm_xor_si128(t1, t3);
    t3 = _mm_slli_si128(t3, 0x04);
    t1 = _mm_xor_si128(t1, t3);
    t1 = _mm_xor_si128(t1, t2);
    return t1;
}

static inline __m128i
aesni_256_assist_middle(__m128i t1, __m128i t3) {
    __m128i t2 = _mm_aeskeygenassist_si128(t3, 0x00);
    t2 = _mm_shuffle_epi32(t2, 0xaa);
    __m128i t4 = _mm_slli_si128(t1, 0x04);
    t1 = _mm_xor_si128(t1, t4);
    t4 = _mm_slli_si128(t4, 0x04);
    t1 = _mm_xor_si128(t1, t4);
    t4 = _mm_slli_si128(t4, 0x04);
    t1 = _mm_xor_si128(t1, t4);
    t1 = _mm_xor_si128(t1, t2);
    return t1;
}

void
aesni_expand_key_256(AESNIContext& ctx, const uint8* key)
{
    __m128i t1, t2, t3;
    
    // Round 0 e 1 (Caricamento chiave originale 32 byte)
    ctx.encRoundKeys[0] = t1 = _mm_loadu_si128((const __m128i*)key);
    ctx.encRoundKeys[1] = t3 = _mm_loadu_si128((const __m128i*)(key + 16));

    // Round 2 e 3
    t2 = _mm_aeskeygenassist_si128(t3, 0x01);
    ctx.encRoundKeys[2] = t1 = aesni_256_assist(t1, t2);
    ctx.encRoundKeys[3] = t3 = aesni_256_assist_middle(t3, t1);

    // Round 4 e 5
    t2 = _mm_aeskeygenassist_si128(t3, 0x02);
    ctx.encRoundKeys[4] = t1 = aesni_256_assist(t1, t2);
    ctx.encRoundKeys[5] = t3 = aesni_256_assist_middle(t3, t1);

    // Round 6 e 7
    t2 = _mm_aeskeygenassist_si128(t3, 0x04);
    ctx.encRoundKeys[6] = t1 = aesni_256_assist(t1, t2);
    ctx.encRoundKeys[7] = t3 = aesni_256_assist_middle(t3, t1);

    // Round 8 e 9
    t2 = _mm_aeskeygenassist_si128(t3, 0x08);
    ctx.encRoundKeys[8] = t1 = aesni_256_assist(t1, t2);
    ctx.encRoundKeys[9] = t3 = aesni_256_assist_middle(t3, t1);

    // Round 10 e 11
    t2 = _mm_aeskeygenassist_si128(t3, 0x10);
    ctx.encRoundKeys[10] = t1 = aesni_256_assist(t1, t2);
    ctx.encRoundKeys[11] = t3 = aesni_256_assist_middle(t3, t1);

    // Round 12 e 13
    t2 = _mm_aeskeygenassist_si128(t3, 0x20);
    ctx.encRoundKeys[12] = t1 = aesni_256_assist(t1, t2);
    ctx.encRoundKeys[13] = t3 = aesni_256_assist_middle(t3, t1);

    // Round 14 (Finale per AES-256)
    t2 = _mm_aeskeygenassist_si128(t3, 0x40);
    ctx.encRoundKeys[14] = t1 = aesni_256_assist(t1, t2);
    
    ctx.rounds = 14;
}

static status_t
aesni_expand_key(AESNIContext& ctx, const uint8* key, size_t keyLength)
{
    if (keyLength == 16)
        aesni_expand_key_128(ctx, key);
    else if (keyLength == 24)
        aesni_expand_key_192(ctx, key);
    else if (keyLength == 32)
        aesni_expand_key_256(ctx, key);
    else
        return B_BAD_VALUE;

    /* build decrypt round keys */
    ctx.decRoundKeys[0] = ctx.encRoundKeys[ctx.rounds];
    for (int i = 1; i < (int)ctx.rounds; i++)
        ctx.decRoundKeys[i] = _mm_aesimc_si128(ctx.encRoundKeys[ctx.rounds - i]);
    ctx.decRoundKeys[ctx.rounds] = ctx.encRoundKeys[0];

    return B_OK;
}

/* --- Core AES Engine --- */
/* ------------------------------------------------------------- */
/* AES-NI CBC processing                                         */
/* ------------------------------------------------------------- */
static status_t
aesni_process_cbc(bool encrypt, AESNIContext* ctx, const uint8* in, uint8* out, size_t length)
{
    if (length % 16 != 0) return B_BAD_VALUE;
    size_t blocks = length / 16;

    __m128i iv = _mm_loadu_si128((const __m128i*)ctx->iv);

    for (size_t i = 0; i < blocks; i++) {
        __m128i block = _mm_loadu_si128((const __m128i*)(in + i * 16));
        
        if (encrypt) {
            block = _mm_xor_si128(block, iv);
            block = _mm_xor_si128(block, ctx->encRoundKeys[0]);
            for (int r = 1; r < (int)ctx->rounds; r++)
                block = _mm_aesenc_si128(block, ctx->encRoundKeys[r]);
            block = _mm_aesenclast_si128(block, ctx->encRoundKeys[ctx->rounds]);
            iv = block;
        } else {
            __m128i tmp = block;
            block = _mm_xor_si128(block, ctx->decRoundKeys[0]);
            for (int r = 1; r < (int)ctx->rounds; r++)
                block = _mm_aesdec_si128(block, ctx->decRoundKeys[r]);
            block = _mm_aesdeclast_si128(block, ctx->decRoundKeys[ctx->rounds]);
            block = _mm_xor_si128(block, iv);
            iv = tmp;
        }
        _mm_storeu_si128((__m128i*)(out + i * 16), block);
    }
    _mm_storeu_si128((__m128i*)ctx->iv, iv);
    return B_OK;
}

static status_t
aesni_process_ecb(bool encrypt,
                  AESNIContext* ctx,
                  const uint8* in,
                  uint8* out,
                  size_t length)
{
    if (length % 16 != 0)
        return B_BAD_VALUE;

    size_t blocks = length / 16;

    for (size_t i = 0; i < blocks; i++) {
        __m128i block = _mm_loadu_si128((const __m128i*)(in + i * 16));

        if (encrypt) {
            block = _mm_xor_si128(block, ctx->encRoundKeys[0]);
            for (int r = 1; r < (int)ctx->rounds; r++)
                block = _mm_aesenc_si128(block, ctx->encRoundKeys[r]);
            block = _mm_aesenclast_si128(block, ctx->encRoundKeys[ctx->rounds]);
        } else {
            block = _mm_xor_si128(block, ctx->decRoundKeys[0]);
            for (int r = 1; r < (int)ctx->rounds; r++)
                block = _mm_aesdec_si128(block, ctx->decRoundKeys[r]);
            block = _mm_aesdeclast_si128(block, ctx->decRoundKeys[ctx->rounds]);
        }

        _mm_storeu_si128((__m128i*)(out + i * 16), block);
    }

    return B_OK;
}


static inline void
aesni_increment_ctr(__m128i& ctr)
{
    // CTR mode (NIST SP800-38A) tratta l'intero blocco di 128 bit come un
    // singolo intero Big Endian: l'incremento deve propagare il riporto da
    // byte[15] verso byte[0], non sommare sulla lane bassa little-endian
    // (_mm_add_epi64 incrementava solo il "nonce", mai il resto del blocco).
    uint8 block[16];
    _mm_storeu_si128((__m128i*)block, ctr);
    for (int i = 15; i >= 0; i--) {
        if (++block[i] != 0)
            break;
    }
    ctr = _mm_loadu_si128((const __m128i*)block);
}


static status_t
aesni_process_ctr(AESNIContext* ctx,
                  const uint8* in,
                  uint8* out,
                  size_t length)
{
    __m128i ctr = _mm_loadu_si128((const __m128i*)ctx->iv);

    for (size_t offset = 0; offset < length; offset += 16) {
        __m128i stream = ctr;

        stream = _mm_xor_si128(stream, ctx->encRoundKeys[0]);
        for (int r = 1; r < (int)ctx->rounds; r++)
            stream = _mm_aesenc_si128(stream, ctx->encRoundKeys[r]);
        stream = _mm_aesenclast_si128(stream, ctx->encRoundKeys[ctx->rounds]);

        __m128i data = _mm_loadu_si128((const __m128i*)(in + offset));
        data = _mm_xor_si128(data, stream);

        _mm_storeu_si128((__m128i*)(out + offset), data);

        aesni_increment_ctr(ctr);
    }

    _mm_storeu_si128((__m128i*)ctx->iv, ctr);
    return B_OK;
}

static inline void
aesni_encrypt_block_xmm(const AESNIContext* ctx, const uint8* in, uint8* out)
{
    //auto log_reg = [](const char* label, __m128i reg) {
    //    alignas(16) uint64_t v[2];
    //    _mm_storeu_si128((__m128i*)v, reg);
    //    dprintf("[AES_BLOCK]: %-15s | High: %016lx | Low: %016lx\n", label, v[1], v[0]);
    //};

    // 1. Caricamento
    __m128i block = _mm_loadu_si128((const __m128i*)in);
    //log_reg("Input Load", block);

    // 2. Round 0 (XOR con la prima chiave)
    block = _mm_xor_si128(block, ctx->encRoundKeys[0]);
    //log_reg("Post-Round0", block);

    // 3. Rounds intermedi
    for (int i = 1; i < ctx->rounds; i++) {
        block = _mm_aesenc_si128(block, ctx->encRoundKeys[i]);
        // Stampiamo solo il primo round intermedio per non intasare il buffer
        //if (i == 1) log_reg("Post-Round1", block);
    }

    // 4. Round finale
    block = _mm_aesenclast_si128(block, ctx->encRoundKeys[ctx->rounds]);
    //log_reg("Output Final", block);

    _mm_storeu_si128((__m128i*)out, block);
}

/* Update CTR: cifra un chunk (max 16 byte) e incrementa il contatore */
//static void
//aesni_ctr_process_chunk(AESNIContext* ctx, uint8 counter[16], const uint8* src, uint8* dst, size_t len)
//{
//    alignas(16) uint8 keystream[16];
//    aesni_encrypt_block_xmm(ctx, counter, keystream);
//    for (size_t i = 0; i < len; i++) {
//        dst[i] = src[i] ^ keystream[i];
//    }
//    aesni_increment_gcm_ctr(counter);
//}

/* --- GCM Logic --- */
static void
ghash_update_internal(uint8 tag_acc[16], const uint8 h_key[16], const uint8* data, size_t len)
{
    size_t pos = 0;
    while (pos < len) {
        size_t chunk = (len - pos < 16) ? len - pos : 16;
        uint8 partial[16] = {0};
        memcpy(partial, data + pos, chunk);

        for (int j = 0; j < 16; j++)
            tag_acc[j] ^= partial[j];

        // Qui usiamo la TUA soft_ghash_multiply che funziona!
        //sGCMHashFunc(tag_acc, h_key);
        soft_ghash_multiply(tag_acc, h_key);
        
        pos += chunk;
    }
}
static void
aesni_ctr_update_xmm(AESNIContext* ctx, uint8 counter[16], const uint8* src, uint8* dst, size_t len)
{
    size_t pos = 0;
    while (pos < len) {
        __m128i ctr_block = _mm_loadu_si128((const __m128i*)counter);
        
        // Cifratura del contatore
        ctr_block = _mm_xor_si128(ctr_block, ctx->encRoundKeys[0]);
        for (int i = 1; i < ctx->rounds; i++)
            ctr_block = _mm_aesenc_si128(ctr_block, ctx->encRoundKeys[i]);
        ctr_block = _mm_aesenclast_si128(ctr_block, ctx->encRoundKeys[ctx->rounds]);

        // XOR con i dati
        size_t chunk = (len - pos < 16) ? len - pos : 16;
        uint8 tmpIn[16] = {0};
        uint8 tmpOut[16];
        memcpy(tmpIn, src + pos, chunk);
        
        __m128i res = _mm_xor_si128(_mm_loadu_si128((__m128i*)tmpIn), ctr_block);
        _mm_storeu_si128((__m128i*)tmpOut, res);
        memcpy(dst + pos, tmpOut, chunk);

        // Incremento contatore (GCM standard: ultimi 4 byte BE)
        for (int j = 15; j >= 12; j--) {
            if (++counter[j] != 0) break;
        }
        pos += chunk;
    }
}
// helpers gcm accelerato ///
// Inverte i bit di ogni byte in un registro XMM
static inline __m128i mm_bit_reverse(__m128i in) {
    const __m128i mask_l = _mm_set1_epi8(0x0f);
    const __m128i rev_tab = _mm_set_epi8(
        0x0, 0x8, 0x4, 0xc, 0x2, 0xa, 0x6, 0xe,
        0x1, 0x9, 0x5, 0xd, 0x3, 0xb, 0x7, 0xf);
    
    __m128i low = _mm_shuffle_epi8(rev_tab, _mm_and_si128(in, mask_l));
    __m128i high = _mm_shuffle_epi8(rev_tab, _mm_and_si128(_mm_srli_epi16(in, 4), mask_l));
    
    return _mm_or_si128(_mm_slli_epi16(low, 4), _mm_srli_epi16(high, 4));
}

static inline __m128i GCM_REVERSE(__m128i in) {
    // Inverte solo l'ordine dei byte (0->15, 1->14, etc)
    return _mm_shuffle_epi8(in, _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
}
/* ORIGINALE
static inline __m128i 
internal_ghash_mul_only_xmm(__m128i a, __m128i b) 
{
    __m128i tmp3, tmp4, tmp5, tmp6, tmp7, tmp8;
    __m128i pol = _mm_set_epi64x(0x0000000000000001ULL, 0xc200000000000000ULL);

    // 1. Moltiplicazione Karatsuba (Invariata, è corretta)
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00);
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11);
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    tmp4 = _mm_xor_si128(tmp4, tmp5);
    
    tmp3 = _mm_xor_si128(tmp3, _mm_slli_si128(tmp4, 8));
    tmp6 = _mm_xor_si128(tmp6, _mm_srli_si128(tmp4, 8));

    // 2. Riduzione Barrett (CORRETTA)
    // Primo stadio: sposta i bit bassi verso l'alto usando il polinomio
    tmp7 = _mm_clmulepi64_si128(tmp3, pol, 0x10); 
    tmp3 = _mm_xor_si128(tmp3, _mm_slli_si128(tmp7, 8));
    tmp6 = _mm_xor_si128(tmp6, _mm_srli_si128(tmp7, 8));
    
    // Secondo stadio: moltiplica la parte bassa "ripulita" e XORa con la parte alta
    tmp8 = _mm_clmulepi64_si128(tmp3, pol, 0x00);
    
    // Il risultato finale è solo lo XOR tra la parte alta originale e la riduzione
    return _mm_xor_si128(tmp6, tmp8); 
}*/
/* con maschera pol */
// NOTA la cifratura è corretta è il calcolo del ghash che non funziona, guardando
// i log si nota che il valore cifrato è nel most significative byte e non in fondo
// proseguire con debug
/*
static inline __m128i 
internal_ghash_mul_only_xmm(__m128i a, __m128i b) 
{
    __m128i tmp3, tmp4, tmp5, tmp6;
    __m128i pol = _mm_set_epi64x(0x0000000000000001ULL, 0xc200000000000000ULL);

    auto log128 = [](const char* label, __m128i reg) {
        alignas(16) uint64_t val[2];
        _mm_storeu_si128((__m128i*)val, reg);
        dprintf("GHASH_DEBUG: %-15s: %016lx %016lx\n", label, val[1], val[0]);
    };

    dprintf("--- GHASH MUL START ---\n");
    log128("Input A (acc)", a);
    log128("Input B (H)", b);

    // 1. Moltiplicazione Karatsuba
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00);
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11);
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    
    log128("Prod_Low (tmp3)", tmp3);
    log128("Prod_High(tmp6)", tmp6);

    tmp4 = _mm_xor_si128(tmp4, tmp5);
    __m128i mid_l = _mm_slli_si128(tmp4, 8);
    __m128i mid_h = _mm_srli_si128(tmp4, 8);
    
    tmp3 = _mm_xor_si128(tmp3, mid_l);
    tmp6 = _mm_xor_si128(tmp6, mid_h);
    
    log128("Full_L_After_K", tmp3);
    log128("Full_H_After_K", tmp6);

    // 2. Riduzione Barrett
    __m128i t0, t1;
    
    t0 = _mm_clmulepi64_si128(tmp3, pol, 0x10);
    t1 = _mm_shuffle_epi32(t0, 0x4e); 
    log128("Red_Stage1_t1", t1);

    tmp3 = _mm_xor_si128(tmp3, t1);
    log128("Red_Stage1_tmp3", tmp3);
    
    t0 = _mm_clmulepi64_si128(tmp3, pol, 0x00);
    t1 = _mm_shuffle_epi32(t0, 0x4e);
    log128("Red_Stage2_t1", t1);
    
    __m128i res = _mm_xor_si128(tmp6, t1);
    log128("FINAL_RESULT", res);
    dprintf("--- GHASH MUL END ---\n");

    return res;
}*/
/* again and again
static inline __m128i 
internal_ghash_mul_only_xmm(__m128i a, __m128i b) 
{
    __m128i tmp3, tmp4, tmp5, tmp6, tmp7, tmp8, tmp9;
    
    auto log128 = [](const char* label, __m128i reg) {
        alignas(16) uint64_t val[2];
        _mm_storeu_si128((__m128i*)val, reg);
        dprintf("GHASH_DEBUG: %-15s: %016lx %016lx\n", label, val[1], val[0]);
    };
    dprintf("--- GHASH MUL START ---\n");
    
    log128("Input A (acc)", a);
    log128("Input B (H)", b);

    // 1. Moltiplicazione Karatsuba (rimane simile, ma più ordinata)
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00); // Low
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11); // High
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    log128("Prod_Low (tmp3)", tmp3);
    log128("Prod_High(tmp6)", tmp6);
    
    tmp4 = _mm_xor_si128(tmp4, tmp5);

    tmp5 = _mm_slli_si128(tmp4, 8);
    tmp4 = _mm_srli_si128(tmp4, 8);
    tmp3 = _mm_xor_si128(tmp3, tmp5);
    tmp6 = _mm_xor_si128(tmp6, tmp4);
    
    log128("Full_L_After_K", tmp3);
    log128("Full_H_After_K", tmp6);

    // 2. Riduzione Barrett per GCM (Polinomio 0xE1)
    // Questa parte sostituisce i tuoi shuffle e il vecchio 'pol'
    tmp7 = _mm_srli_epi64(tmp3, 63);
    tmp8 = _mm_srli_epi64(tmp3, 62);
    tmp9 = _mm_srli_epi64(tmp3, 57);

    // XOR dei vari shift per la riduzione
    tmp7 = _mm_xor_si128(_mm_xor_si128(tmp7, tmp8), tmp9);
    
    tmp8 = _mm_slli_si128(tmp7, 8);
    tmp7 = _mm_srli_si128(tmp7, 8);
    tmp3 = _mm_xor_si128(tmp3, tmp8);
    tmp6 = _mm_xor_si128(tmp6, tmp7);
    log128("xor x riduzione tmp3", tmp3);
    log128("xor x riduzione tmp3", tmp6);

    tmp7 = _mm_slli_epi64(tmp3, 1);
    tmp8 = _mm_slli_epi64(tmp3, 2);
    tmp9 = _mm_slli_epi64(tmp3, 7);
    
    tmp3 = _mm_xor_si128(_mm_xor_si128(tmp3, tmp7), _mm_xor_si128(tmp8, tmp9));
    
    __m128i res = _mm_xor_si128(tmp3, tmp6);
    log128("FINAL_RESULT", res);
    dprintf("--- GHASH MUL END ---\n");

    return res;
}*/
/* again and again and again
static inline __m128i 
internal_ghash_mul_only_xmm(__m128i a, __m128i b) 
{
    __m128i tmp3, tmp4, tmp5, tmp6;
    
    auto log128 = [](const char* label, __m128i reg) {
        alignas(16) uint64_t val[2];
        _mm_storeu_si128((__m128i*)val, reg);
        dprintf("GHASH_DEBUG: %-15s: %016lx %016lx\n", label, val[1], val[0]);
    };

    dprintf("--- GHASH MUL START ---\n");
    log128("Input A (acc)", a);
    log128("Input B (H)", b);

    // 1. Moltiplicazione Karatsuba
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00); // Low (L)
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11); // High (H)
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    
    tmp4 = _mm_xor_si128(tmp4, tmp5);
    tmp5 = _mm_slli_si128(tmp4, 8);
    tmp4 = _mm_srli_si128(tmp4, 8);
    
    // Prodotto completo a 256 bit (distribuito in due registri a 128)
    __m128i L = _mm_xor_si128(tmp3, tmp5);
    __m128i H = _mm_xor_si128(tmp6, tmp4);
    
    log128("Full_L_After_K", L);
    log128("Full_H_After_K", H);

    // 2. Riduzione Barrett NIST-compliant per bit riflessi
    // Costante pol: 0xc200000000000000 (polinomio GCM shiftato per PCLMUL)
    __m128i poly = _mm_set_epi64x(0xc200000000000000ULL, 0x0000000000000000ULL); 

    // Primo step: riduciamo la parte bassa (L)
    __m128i t1 = _mm_clmulepi64_si128(L, poly, 0x01);
    __m128i t2 = _mm_shuffle_epi32(t1, 0x4e); // Swap high/low 64-bit
    __m128i L_reduced = _mm_xor_si128(L, t2);

    // Secondo step: calcoliamo il resto finale
    __m128i t3 = _mm_clmulepi64_si128(L_reduced, poly, 0x11);
    __m128i t4 = _mm_shuffle_epi32(t3, 0x4e);
    
    // Risultato = Parte Alta (H) XOR Resti della riduzione
    __m128i res = _mm_xor_si128(_mm_xor_si128(H, t4), L_reduced);

    log128("FINAL_RESULT", res);
    dprintf("--- GHASH MUL END ---\n");

    return res;
}*/
/* ce coions
static inline __m128i 
internal_ghash_mul_only_xmm(__m128i a, __m128i b) 
{
    __m128i tmp3, tmp4, tmp5, tmp6, t0, t1;
    
    auto log_step = [](const char* label, __m128i reg) {
        alignas(16) uint64_t v[2];
        _mm_storeu_si128((__m128i*)v, reg);
        dprintf("GHASH_TRACE: %-15s | High: %016lx | Low: %016lx\n", label, v[1], v[0]);
    };

    dprintf("--- GHASH TRACE START ---\n");
    log_step("Input A (acc)", a);
    log_step("Input B (H)", b);

    // 1. Moltiplicazione Karatsuba
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00);
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11);
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    
    log_step("PCLMUL_00", tmp3);
    log_step("PCLMUL_11", tmp6);
    log_step("PCLMUL_10", tmp4);
    log_step("PCLMUL_01", tmp5);

    tmp4 = _mm_xor_si128(tmp4, tmp5);
    tmp5 = _mm_slli_si128(tmp4, 8);
    tmp4 = _mm_srli_si128(tmp4, 8);
    
    // Prodotto a 256-bit (tmp6:tmp3)
    tmp3 = _mm_xor_si128(tmp3, tmp5);
    tmp6 = _mm_xor_si128(tmp6, tmp4);
    
    //log_step("Prod_Full_Low", tmp3);
    //log_step("Prod_Full_High", tmp6);
    
    // 1. Moltiplicazione Karatsuba (Invariata)
    // ... calcolo di tmp3 (Low) e tmp6 (High) ...

    log_step("Prod_Full_Low_PRE", tmp3);
    log_step("Prod_Full_High_PRE", tmp6);

    // --- SHIFT CORRETTIVO PER GCM ---
    // Spostiamo tutto a sinistra di 1 bit per compensare la riflessione NIST
    __m128i carry = _mm_srli_epi64(tmp3, 63); // Prendi i bit che "escono" dai 64 bit bassi
    __m128i shift_high = _mm_slli_epi64(tmp6, 1); // Shifta i 64 bit alti
    __m128i shift_low = _mm_slli_epi64(tmp3, 1);  // Shifta i 64 bit bassi
    
    // Sposta il bit uscito dal Low (bit 63) nel Low del High (bit 64)
    // Usiamo uno shuffle per spostare il carry dal lato basso al lato alto
    __m128i carry_moved = _mm_slli_si128(carry, 8); 
    
    tmp6 = _mm_or_si128(shift_high, carry_moved);
    tmp3 = shift_low;

    log_step("Prod_Full_Low_POST", tmp3);
    log_step("Prod_Full_High_POST", tmp6);

    // 2. Riduzione Barrett
    __m128i poly = _mm_set_epi64x(0xc200000000000000ULL, 0xc200000000000000ULL);

    //t0 = _mm_clmulepi64_si128(tmp3, poly, 0x01);
    // Step A: Moltiplica la parte bassa del prodotto per il polinomio
    // Usiamo 0x00: Low di tmp3 * Low di poly
    t0 = _mm_clmulepi64_si128(tmp3, poly, 0x00);
    log_step("Red_StepA_Mul", t0);
    
    t1 = _mm_shuffle_epi32(t0, 0x4e);
    log_step("Red_StepA_Shuf", t1);
    
    t0 = _mm_xor_si128(tmp3, t1);
    log_step("Red_StepA_Xor", t0);
    
    //t1 = _mm_clmulepi64_si128(t0, poly, 0x11);
    // Step B: Seconda riduzione per pulire i 64 bit residui
    // Usiamo 0x10: High di t0 * Low di poly
    t1 = _mm_clmulepi64_si128(t0, poly, 0x10);
    log_step("Red_StepB_Mul", t1);
    
    t0 = _mm_shuffle_epi32(t1, 0x4e);
    log_step("Red_StepB_Shuf", t0);
    
    __m128i res = _mm_xor_si128(tmp6, t0);
    log_step("FINAL_RESULT", res);
    dprintf("--- GHASH TRACE END ---\n");

    return res;
}*/
/*
static inline __m128i 
internal_ghash_mul_only_xmm(__m128i a, __m128i b) 
{
	auto log_step = [](const char* label, __m128i reg) {
        alignas(16) uint64_t v[2];
        _mm_storeu_si128((__m128i*)v, reg);
        dprintf("GHASH_TRACE: %-15s | High: %016lx | Low: %016lx\n", label, v[1], v[0]);
    };
    __m128i tmp3, tmp4, tmp5, tmp6, t0, t1;
    __m128i mask = _mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0);//_mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    dprintf("--- GHASH TRACE START ---\n");
    log_step("Input A (acc)", a);
    log_step("Input B (H)", b);
    //a = _mm_shuffle_epi8(a, mask);
    //b = _mm_shuffle_epi8(b, mask);
    //log_step("Input A dopo shuffle (acc)", a);
    //log_step("Input B dopo shuffle (H)", b);
    // Costante di riduzione GCM (0xE1 riflesso)
    // Posizionata nel Low per facilitare i selettori
    //const __m128i poly = _mm_set_epi64x(0xc200000000000000ULL, 0xc200000000000000ULL);
    
    //per intel
    //

    // 1. Moltiplicazione Karatsuba (Prodotto a 256 bit: tmp6:tmp3)
    tmp3 = _mm_clmulepi64_si128(a, b, 0x00);
    //dprintf("DEBUG PCLMUL: tmp3 Low 64bit: %016" PRIx64 "\n", (uint64_t)_mm_extract_epi64(tmp3, 0));
    tmp6 = _mm_clmulepi64_si128(a, b, 0x11);
    tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
    tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
    log_step("PCLMUL_00", tmp3);
    log_step("PCLMUL_11", tmp6);
    log_step("PCLMUL_10", tmp4);
    log_step("PCLMUL_01", tmp5);
    
    tmp4 = _mm_xor_si128(tmp4, tmp5);
    tmp5 = _mm_slli_si128(tmp4, 8);
    tmp4 = _mm_srli_si128(tmp4, 8);
    
    tmp3 = _mm_xor_si128(tmp3, tmp5);
    tmp6 = _mm_xor_si128(tmp6, tmp4);
    
    log_step("Prod_Full_Low", tmp3);
    log_step("Prod_Full_High", tmp6);*/

    /*// 2. Riduzione Barrett (Metodo Intel per Bit-Reflected GCM)
    //const __m128i poly = _mm_set_epi64x(0x0000000000000001, 0xc200000000000000);
    const __m128i poly = _mm_set_epi64x(0xc200000000000000ULL, 0x0000000000000001ULL);
    // Step A: Moltiplica la parte bassa del prodotto per il polinomio
    // Selettore 0x00: Low(tmp3) * Low(poly)
    t0 = _mm_clmulepi64_si128(tmp3, poly, 0x10); 
    // Usiamo 0x10: High(poly) * Low(tmp3)
    //t0 = _mm_clmulepi64_si128(tmp3, poly, 0x10);
    log_step("Red_StepA_Mul", t0);
    t1 = _mm_shuffle_epi32(t0, 0x4e);
    log_step("Red_StepA_Shuf", t1);
    t0 = _mm_xor_si128(tmp3, t1);
    log_step("Red_StepA_Xor", t0);
    
    // Step B: Seconda fase di riduzione
    // Selettore 0x10: High(t0) * Low(poly)
    t0 = _mm_clmulepi64_si128(tmp3, poly, 0x01); 
    log_step("Red_StepB_Mul", t1);
    
    t0 = _mm_shuffle_epi32(t1, 0x4e);
    log_step("Red_StepB_Shuf", t0);
    
    __m128i res = _mm_xor_si128(tmp6, t0);*/
    
    /*
    // 2. Riduzione Barrett (Metodo Intel per Bit-Reflected GCM)
    // La costante poly deve avere 0xc200000000000000 nella parte alta
    const __m128i poly = _mm_set_epi64x(0xc200000000000000ULL, 0x0000000000000001ULL);

    // Step A: Primo stadio di riduzione
    // Moltiplica la parte bassa del prodotto (Low 64-bit di tmp3) per la parte alta del poly
    t0 = _mm_clmulepi64_si128(tmp3, poly, 0x10);  
    log_step("Red_StepA_Mul", t0);

    // Shift di 64 bit (shuffle) per allineare t0 con la parte bassa di tmp3
    t1 = _mm_shuffle_epi32(t0, 0x4e); 
    log_step("Red_StepA_Shuf", t1);

    // XOR per "ripiegare" i bit nel registro t1
    t1 = _mm_xor_si128(tmp3, t1);
    log_step("Red_StepA_Xor", t1);
    
    // Step B: Secondo stadio di riduzione
    // Ora moltiplichiamo la parte ALTA del risultato precedente (t1) per poly
    // 0x01: Low(poly) * High(t1)
    t0 = _mm_clmulepi64_si128(t1, poly, 0x01); 
    log_step("Red_StepB_Mul", t0);
    
    // 0x11: High(poly) * High(t1)
    __m128i t2 = _mm_clmulepi64_si128(t1, poly, 0x11);
    
    // Uniamo i pezzi e facciamo lo XOR finale con la parte alta del prodotto (tmp6)
    // t0 va shiftato per allinearsi
    t0 = _mm_shuffle_epi32(t0, 0x4e);
    log_step("Red_StepB_Shuf", t0);
    
    // Risultato finale: XOR tra prodotto alto, il pezzo ridotto basso (t2) e alto (t0)
    __m128i res = _mm_xor_si128(tmp6, t0);
    res = _mm_xor_si128(res, t2);
    log_step("FINAL_RESULT", res);
    
    //res = _mm_shuffle_epi8(res, mask);
    //log_step("FINAL_RESULT dopo shuffle", res);
    // XOR finale con la parte alta del prodotto originale
    return res;
}*/
static inline __m128i
internal_ghash_mul_only_xmm(__m128i a, __m128i h)
{
    // La costante di riduzione di LibreSSL per PCLMULQDQ riflesso
    // Rappresenta il polinomio x^128 + x^7 + x^2 + x + 1
    const __m128i poly = _mm_set_epi64x(0xc200000000000000ULL, 0x0000000000000001ULL);

    // --- FASE 1: Moltiplicazione Karatsuba (Prodotto a 256 bit) ---
    __m128i tmp3 = _mm_clmulepi64_si128(a, h, 0x00); // Low(A) * Low(H)
    __m128i tmp6 = _mm_clmulepi64_si128(a, h, 0x11); // High(A) * High(H)
    __m128i tmp4 = _mm_clmulepi64_si128(a, h, 0x10); // High(A) * Low(H)
    __m128i tmp5 = _mm_clmulepi64_si128(a, h, 0x01); // Low(A) * High(H)

    tmp4 = _mm_xor_si128(tmp4, tmp5); // Parte centrale
    __m128i tmp4_low = _mm_slli_si128(tmp4, 8);
    __m128i tmp4_high = _mm_srli_si128(tmp4, 8);

    tmp3 = _mm_xor_si128(tmp3, tmp4_low);  // Prodotto 128 bit Basso
    tmp6 = _mm_xor_si128(tmp6, tmp4_high); // Prodotto 128 bit Alto

    // --- FASE 2: Riduzione a cascata (LibreSSL Style) ---
    // Invece di Barrett, facciamo scivolare i bit 64 alla volta
    __m128i d;

    // Primo fold: riduciamo i 64 bit più bassi di tmp3
    d = _mm_clmulepi64_si128(tmp3, poly, 0x01); 
    tmp3 = _mm_xor_si128(tmp3, _mm_shuffle_epi32(d, 0x4e));

    // Secondo fold: riduciamo i successivi 64 bit
    d = _mm_clmulepi64_si128(tmp3, poly, 0x01);
    tmp3 = _mm_xor_si128(tmp3, _mm_shuffle_epi32(d, 0x4e));

    // XOR finale con la parte alta del prodotto
    return _mm_xor_si128(tmp3, tmp6);
}
///////////////////////////////
// Macro temporanea di debug //
///////////////////////////////
#define DPRINTF_XMM(label, reg) do { \
    alignas(16) uint8 _b[16]; \
    _mm_storeu_si128((__m128i*)_b, reg); \
    dprintf("AESNI DEBUG: %s = %02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x\n", \
        label, _b[0], _b[1], _b[2], _b[3], _b[4], _b[5], _b[6], _b[7], \
        _b[8], _b[9], _b[10], _b[11], _b[12], _b[13], _b[14], _b[15]); \
} while(0)

///////////////////////////////

// ho le palle piene
static status_t
aesni_process_gcm(BCryptoRequest* request)
{
	auto log_reg = [](const char* label, __m128i reg) {
        alignas(16) uint64_t v[2];
        _mm_storeu_si128((__m128i*)v, reg);
        dprintf("GHASH_TRACE: %-15s | High: %016lx | Low: %016lx\n", label, v[1], v[0]);
    };
    AESNIContext* ctx = NULL;
    cpu_status cpu_state;
    status_t st = B_OK;
    bool encrypt = (request->operation == B_CRYPTO_ENCRYPT);
    size_t dataVectorCount;
    size_t total_len = 0;
    
    // Buffer e variabili allineate
    alignas(16) uint8 h_raw[16] = {0};
    alignas(16) uint8 j0[16] = {0};
    alignas(16) uint8 ctr_curr[16] = {0};
    alignas(16) uint8 s0[16] = {0};
    alignas(16) uint8 len_blk[16] = {0};
    uint8 tag_acc[16] = {0};//{0xFF, 0xFF, 0xFF,0xFF, 0xFF, 0xFF,0xFF, 0xFF, 0xFF,0xFF, 0xFF, 0xFF,0xFF, 0xFF, 0xFF, 0xFF};//
    
    // Registri XMM
    __m128i h_ref;
    __m128i acc;
    __m128i b_ref;
    
    // Variabili di loop
    size_t i, pos, j;
    uint8 *src, *dst;
    size_t vector_len, chunk;
    
    dprintf("AESNI: VectorCount = %llu\n", (unsigned long long)request->vectorCount);
    //dprintf("AESNI: Tag Destination Ptr = %p\n", request->destination[request->vectorCount - 1].iov_base);
    
    // AAD
    size_t aad_len = request->aadLength;
    uint8* aad_ptr = (uint8*)request->aad;

    // AESNIContext contiene BCryptoFPUContext come primo campo, che richiede
    // allineamento a 64 byte per XSAVE/XRSTOR (bcrypto_save_regs lo impone
    // rigidamente e fallisce silenziosamente l'operazione se non rispettato).
    ctx = (AESNIContext*)memalign(64, sizeof(AESNIContext));
    if (!ctx) return B_NO_MEMORY;
    memset(ctx, 0, sizeof(AESNIContext));

    cpu_state = disable_interrupts();
    if (!bcrypto_save_regs(&ctx->fpu_save)) {
        restore_interrupts(cpu_state);
        free(ctx);
        return B_ERROR;
    }

    st = aesni_expand_key(*ctx, (const uint8*)request->key, request->keyLength);
    if (st != B_OK) goto cleanup;
    
    aesni_encrypt_block_xmm(ctx, h_raw, h_raw);
    log_reg("H_raw dopo cifratura blocco xmm", _mm_loadu_si128((const __m128i*)h_raw));
    
    if (request->ivLength == 12) {
        memcpy(j0, request->iv, 12);
        j0[15] = 1;
    } else {
        st = B_NOT_SUPPORTED;
        goto cleanup;
    }
    
    aesni_encrypt_block_xmm(ctx, j0, s0);
    
    memcpy(ctr_curr, j0, 16);
    
    aesni_increment_gcm_ctr(ctr_curr);
    
    dataVectorCount = request->vectorCount - 1;

    if (ghash_accel) {
        // --- RAMO ACCELERATO (PCLMULQDQ) ---
        /* questo è equivalente a quello sotto
        // questo funziona con input "" shift come voglio io
        uint64_t parte_alta; // Corrisponde ai primi 8 byte di h_raw (0-7)
        uint64_t parte_bassa; // Corrisponde agli ultimi 8 byte di h_raw (8-15)
        //Carichiamo i dati da h_raw
        memcpy(&parte_alta,  h_raw,     8);
        memcpy(&parte_bassa, h_raw + 8, 8);
        // 1. Facciamo lo shift direttamente sulle variabili uint64_t
        // Qui non serve XMM, usiamo il C puro
        uint64_t s_alta  = parte_alta << 1;
        uint64_t s_bassa = parte_bassa << 1;
        uint64_t carry = parte_bassa >> 63;
        uint64_t finale_alta = s_alta | carry;
        // 4. Uniamo i due pezzi nel registro h_ref
        h_ref = _mm_set_epi64x(s_bassa,finale_alta);
        */
        
        /* QUESTO è vecchio ultimo
        __m128i h_v = _mm_loadu_si128((const __m128i*)h_raw);
        // prima dispongo i byte in modo corretto
        const __m128i bswap_mask = _mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0);//_mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
        h_v = _mm_shuffle_epi8(h_v, bswap_mask);
        log_reg("H_raw dopo byte swap: ",h_v);
        // poi shifto di 1 bit
        //__m128i h_shifted = _mm_srli_epi64(h_v, 1);
        //__m128i scarry = _mm_slli_epi64(_mm_srli_si128(h_v, 8), 63);
        //h_ref = _mm_or_si128(h_shifted, scarry);
        __m128i h_shifted = _mm_srli_epi64(h_v, 1);
        log_reg("H_raw step shift 1 bit ",h_shifted);
        __m128i carry = _mm_srli_si128(h_v, 8);
        log_reg("carry sr h_v, 8 ",carry);
        carry = _mm_slli_epi64(carry, 63);
        log_reg("carry sl carry, 63 ",carry);
        h_ref = _mm_or_si128(h_shifted, carry);
        log_reg("H_raw dopo shif a dx blocco xmm", h_ref); */
        
        // like libreSSL
        // Preparazione H (Chiave GHASH)
        
        const __m128i bswap_mask = _mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0);
        __m128i h_v = _mm_loadu_si128((const __m128i*)h_raw);
        h_v = _mm_shuffle_epi8(h_v, bswap_mask); // Inverti byte

        // Shift a destra di 1 bit (GCM standard per Bit-Reflected)
        __m128i h_shifted = _mm_srli_epi64(h_v, 1);
        __m128i carry = _mm_slli_epi64(_mm_srli_si128(h_v, 8), 63);
        h_ref = _mm_or_si128(h_shifted, carry);
        
        /*h_ref = _mm_loadu_si128((const __m128i*)h_raw);
        log_reg("H_raw SENZA shift (test)", h_ref);*/
        
        acc = _mm_setzero_si128();
        
        // --- LOOP DATI (AAD + PAYLOAD) ---
    // Applichiamo lo shuffle a OGNI blocco in ingresso
        auto process_block = [&](const uint8* data, size_t len) {
            alignas(16) uint8_t tmp[16] = {0};
            memcpy(tmp, data, len);
            __m128i b = _mm_loadu_si128((__m128i*)tmp);
        
            b = _mm_shuffle_epi8(b, bswap_mask); // Fondamentale!
            acc = _mm_xor_si128(acc, b);
            acc = internal_ghash_mul_only_xmm(acc, h_ref);
        };

        // AAD
        if (aad_ptr) {
            for (pos = 0; pos < aad_len; pos += 16)
                process_block(aad_ptr + pos, min_c((size_t)16, aad_len - pos));
        }

        // Payload
        for (i = 0; i < dataVectorCount; i++) {
            src = (uint8*)request->source[i].iov_base;
            dst = (uint8*)request->destination[i].iov_base;
            vector_len = request->source[i].iov_len;

            for (pos = 0; pos < vector_len; pos += 16) {
                size_t chunk = min_c((size_t)16, vector_len - pos);
                alignas(16) uint8 ks[16], tmp_in[16];
                memcpy(tmp_in, src + pos, chunk);

                aesni_encrypt_block_xmm(ctx, ctr_curr, ks);
            
                for (j = 0; j < chunk; j++) dst[pos + j] = tmp_in[j] ^ ks[j];
            
                // Hashiamo il CIPHERTEXT (standard GCM)
                process_block(encrypt ? (dst + pos) : (src + pos), chunk);
            
                aesni_increment_gcm_ctr(ctr_curr);
            }
            total_len += vector_len;
        }

        // --- BLOCCO LUNGHEZZE ---
        alignas(16) uint64_t len_flat[2];
        len_flat[1] = (uint64_t)aad_len * 8;   // AAD in bits
        len_flat[0] = (uint64_t)total_len * 8; // DATA in bits
        // NON fare bswap64 qui, lo farà lo shuffle_epi8 sotto
    
        __m128i len_v = _mm_loadu_si128((__m128i*)len_flat);
        len_v = _mm_shuffle_epi8(len_v, bswap_mask); 
    
        acc = _mm_xor_si128(acc, len_v);
        acc = internal_ghash_mul_only_xmm(acc, h_ref);

        // --- USCITA: Inverti i byte per tornare al formato Big Endian ---
        acc = _mm_shuffle_epi8(acc, bswap_mask);

        // XOR con E(K, J0) per il TAG finale
        aesni_encrypt_block_xmm(ctx, j0, s0);
        __m128i tag_res = _mm_xor_si128(acc, _mm_loadu_si128((__m128i*)s0));

        // Store nel buffer di destinazione
        uint8* tag_out = (uint8*)request->destination[request->vectorCount - 1].iov_base;
        if (tag_out) _mm_storeu_si128((__m128i*)tag_out, tag_res);
        
        /* veccio ultimo 
        dprintf("INIZIO BLOCCO AAD\n");
        
        if (aad_ptr && aad_len > 0) {
            dprintf("AESNI: AAD ptr %p, len %zu\n", aad_ptr, aad_len);
            pos = 0;
            while (pos < aad_len) {
                chunk = (aad_len - pos < 16) ? aad_len - pos : 16;
                alignas(16) uint8 tmp_aad[16] = {0};
                memcpy(tmp_aad, aad_ptr + pos, chunk);

                b_ref = _mm_loadu_si128((__m128i*)tmp_aad);
                acc = _mm_xor_si128(acc, b_ref);
                acc = internal_ghash_mul_only_xmm(acc, h_ref);
                pos += chunk;
            }
        }
        dprintf("FINE BLOCCO AAD\n");
        dprintf("INIZIO BLOCCO DATI\n");
        //const __m128i BSWAP_MASK = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);

        for (size_t i = 0; i < dataVectorCount; i++) {
            uint8* src = (uint8*)request->source[i].iov_base;
            uint8* dst = (uint8*)request->destination[i].iov_base;
            size_t vector_len = request->source[i].iov_len;
            if (vector_len == 0) continue;

            pos = 0;
            while (pos < vector_len) {
                size_t chunk = (vector_len - pos < 16) ? vector_len - pos : 16;
                alignas(16) uint8 tmp_in[16] = {0};
                alignas(16) uint8 ks[16] = {0};
                alignas(16) uint8 block_to_hash[16] = {0};

                memcpy(tmp_in, src + pos, chunk);

                aesni_encrypt_block_xmm(ctx, ctr_curr, ks);
                
                if (encrypt) {
                    for(size_t j = 0; j < chunk; j++) dst[pos + j] = tmp_in[j] ^ ks[j];
                    memcpy(block_to_hash, dst + pos, chunk);
                } else {
                    memcpy(block_to_hash, tmp_in, chunk);
                    for(size_t j = 0; j < chunk; j++) dst[pos + j] = tmp_in[j] ^ ks[j];
                }

                // GHASH
                //acc = _mm_xor_si128(acc, GCM_REVERSE(_mm_loadu_si128((__m128i*)block_to_hash)));
                __m128i data_block = _mm_loadu_si128((__m128i*)block_to_hash);
                log_reg("data block: ", data_block);
                
                // aggiunto questo
                data_block = _mm_shuffle_epi8(data_block, bswap_mask);
                //log_reg("data block after shuffle: ", data_block);
                // ----- 
                acc = _mm_xor_si128(acc, data_block);
                //alignas(16) uint8 acc_dump[16];
                //_mm_storeu_si128((__m128i*)acc_dump, acc);
                //acc = _mm_shuffle_epi8(acc, bswap_mask);
                //log_reg("DEBUG: acc post-xor: ",acc);
                //dprintf("DEBUG: acc post-xor: %02x%02x%02x%02x\n", acc_dump[0], acc_dump[1], acc_dump[2], acc_dump[3]);
                
                acc = internal_ghash_mul_only_xmm(acc, h_ref);
                
                log_reg("DEBUG: acc post-data: ",acc);
                dprintf("dovrebbe essere: a2 16 b1 56 16 02 a0 d6 d2 e3 61 2b b0 e8 ff f1\n");
                //alignas(16) uint8 acc_dump[16];
                //_mm_storeu_si128((__m128i*)acc_dump, acc);
                //dprintf("DEBUG: acc post-data: %02x%02x%02x%02x\n", acc_dump[0], acc_dump[1], acc_dump[2], acc_dump[3]);

                aesni_increment_gcm_ctr(ctr_curr);
                pos += chunk;
            }
            total_len += vector_len;
        }
        dprintf("FINE BLOCCO DATI\n");

        
        //uint64 aad_bits = (uint64)aad_len * 8;
        //uint64 data_bits = (uint64)total_len * 8;
        
        alignas(16) uint64_t len_flat[2];
        //len_flat[1] = (uint64_t)aad_len * 8;
        //len_flat[0] = (uint64_t)total_len * 8;
        len_flat[1] = __builtin_bswap64((uint64_t)aad_len * 8);
        len_flat[0] = __builtin_bswap64((uint64_t)total_len * 8);

        __m128i len_v = _mm_loadu_si128((__m128i*)len_flat);
        acc = _mm_xor_si128(acc, len_v);
        acc = _mm_shuffle_epi8(acc, bswap_mask);
		// fin qui sembra ok 
        
        acc = internal_ghash_mul_only_xmm(acc, h_ref);
        // --- CORREZIONE ENDIANNESS PER IL TAG ---
        // GCM lavora in Big Endian, ma i nostri calcoli PCLMULQDQ 
        // hanno mantenuto i dati riflessi/Little Endian.
        
        acc = _mm_shuffle_epi8(acc, bswap_mask);
        
        alignas(16) uint8_t final_acc_bytes[16];
        _mm_storeu_si128((__m128i*)final_acc_bytes, acc);

        dprintf("AESNI DEBUG: Valore accumulatore GHASH raddrizzato:\n");
        log_reg("Valore: ",acc);
        //dprintf("HAI:    %02x %02x %02x %02x %02x %02x %02x %02x...\n", 
        //    final_acc_bytes[0], final_acc_bytes[1], final_acc_bytes[2], final_acc_bytes[3],
        //    final_acc_bytes[4], final_acc_bytes[5], final_acc_bytes[6], final_acc_bytes[7]);

        dprintf("ATTESO: d7 71 95 1b 8f 7a b0 59 fa 97 4e 20 21 ee 54 10\no invertito\n");

        //DPRINTF_XMM("acc (post-shuffle final)", acc);
        log_reg("acc (post-lengths) ", acc);
        dprintf("AESNI DEBUG: acc (post-lengths) atteso: 606132049e37e937d54907a974246820\n");

        // --- FASE 4: Tag finale ---
        //__m128i final_ghash = GCM_REVERSE(acc);
        alignas(16) uint8 s0_final[16];
        aesni_encrypt_block_xmm(ctx, j0, s0_final);
        log_reg("DEBUG: s0 final (E[K,J0]): ",_mm_loadu_si128((__m128i*)s0_final));
        //dprintf("DEBUG: s0 final (E[K,J0]): %02x%02x%02x%02x\n", s0_final[0], s0_final[1], s0_final[2], s0_final[3]);
        //__m128i tag_res = _mm_xor_si128(final_ghash, _mm_loadu_si128((__m128i*)s0_final));
        __m128i tag_res = _mm_xor_si128(acc, _mm_loadu_si128((__m128i*)s0_final));
        
        //alignas(16) uint8 tag_dump[16];
        //_mm_storeu_si128((__m128i*)tag_dump, tag_res);
        //dprintf("DEBUG: TAG RISULTANTE: %02x%02x%02x%02x...\n", tag_dump[0], tag_dump[1], tag_dump[2], tag_dump[3]);
        log_reg("DEBUG: TAG RISULTANTE: ",tag_res);
        
        uint8* tag_out = (uint8*)request->destination[request->vectorCount - 1].iov_base;
        if (tag_out) {
            _mm_storeu_si128((__m128i*)tag_out, tag_res);
            if (!encrypt) {
                uint8* tag_expected = (uint8*)request->source[request->vectorCount - 1].iov_base;
                if (!bcrypto_consttime_equal(tag_out, tag_expected, 16)) st = B_BAD_DATA;
            }
        }*/
    } else {
        // --- RAMO SOFTWARE (Fallback) ---
        
        if (aad_ptr && aad_len > 0) {
        	//dprintf("AESNI: Rilevato AAD fasullo? len: %zu\n", request->aadLength);
            
            pos = 0;
            while (pos < aad_len) {
                chunk = (aad_len - pos < 16) ? aad_len - pos : 16;
                alignas(16) uint8 tmp_aad[16] = {0};
                memcpy(tmp_aad, aad_ptr + pos, chunk);
                
                ghash_update_internal(tag_acc, h_raw, tmp_aad, 16); // Sempre 16 byte (padding a zero)
                pos += chunk;
            }
        }
        
        for (i = 0; i < dataVectorCount; i++) {
            src = (uint8*)request->source[i].iov_base;
            dst = (uint8*)request->destination[i].iov_base;
            vector_len = request->source[i].iov_len;
            if (vector_len == 0) continue;

            if (encrypt) {
                aesni_ctr_update_xmm(ctx, ctr_curr, src, dst, vector_len);
                ghash_update_internal(tag_acc, h_raw, dst, vector_len);
            } else {
                ghash_update_internal(tag_acc, h_raw, src, vector_len);
                aesni_ctr_update_xmm(ctx, ctr_curr, src, dst, vector_len);
            }
            total_len += vector_len;
        }

        memset(len_blk, 0, 16);
        
        uint64 aad_bits = (uint64)aad_len * 8;
        uint64 data_bits = (uint64)total_len * 8;
        // GCM vuole [AAD_bits (64 bit BE) | DATA_bits (64 bit BE)]
        for (j = 0; j < 8; j++) {
            len_blk[7 - j] = (aad_bits >> (j * 8)) & 0xFF;
            len_blk[15 - j] = (data_bits >> (j * 8)) & 0xFF;
        }
        
        ghash_update_internal(tag_acc, h_raw, len_blk, 16);
        
        aesni_encrypt_block_xmm(ctx, j0, s0);
        for (j = 0; j < 16; j++) tag_acc[j] ^= s0[j];
        // USCITA
        dst = (uint8*)request->destination[dataVectorCount].iov_base;
        if (dst != NULL) {
                memcpy(dst, tag_acc, 16);
        }
        if (!encrypt) {
            src = (uint8*)request->source[dataVectorCount].iov_base;
            if (!bcrypto_consttime_equal(tag_acc, src, 16)) {
                st = B_BAD_DATA;
            }
        }
    }


cleanup:
    bcrypto_restore_regs(&ctx->fpu_save);
    restore_interrupts(cpu_state);
    secure_memzero(ctx, sizeof(AESNIContext));
    free(ctx);
    return st;
}


/* --- Dispatcher Principale --- */

static status_t
aesni_process(BCryptoRequest* request)
{
	AESNIContext* ctx = NULL;
    status_t st = B_OK;
    bool encrypt;
    
    //alignas(16) AESNIContext ctx{};
    //AESNIContext* ctx = (AESNIContext*)malloc_etc(sizeof(AESNIContext), 16, 0);
    // AESNIContext contiene BCryptoFPUContext come primo campo, che richiede
    // allineamento a 64 byte per XSAVE/XRSTOR (bcrypto_save_regs lo impone
    // rigidamente e fallisce silenziosamente l'operazione se non rispettato).
    ctx = (AESNIContext*)memalign(64, sizeof(AESNIContext));
    if (ctx == NULL)
        return B_NO_MEMORY;

    // Pulizia iniziale (fondamentale!)
    memset(ctx, 0, sizeof(AESNIContext));

    /* ---- validate algorithm ---- */
    if (request->ivLength > 0) {
        if (request->ivLength != 16) {
            st = B_BAD_VALUE;
            goto out;
        }
            //return B_BAD_VALUE;
        memcpy(ctx->iv, request->iv, 16);
    }
    
    /* ---- key expansion ---- */
    {
    	cpu_status cpu_state = disable_interrupts();
        //bcrypto_save_regs(&ctx->fpu_save);
        if (!bcrypto_save_regs(&ctx->fpu_save)) {
        	restore_interrupts(cpu_state);
        	dprintf("AESNI: Cannot save fpu regs");
        	return B_NO_MEMORY;
        }
    	st = aesni_expand_key(*ctx, (const uint8*)request->key, request->keyLength);
    	bcrypto_restore_regs(&ctx->fpu_save);
        restore_interrupts(cpu_state);
    }
    if (st != B_OK)
        goto out;

    encrypt = (request->operation == B_CRYPTO_ENCRYPT);
    //fpu_state_t fpu_save;

    for (size_t i = 0; i < request->vectorCount; i++) {
        const uint8* srcBase = (const uint8*)request->source[i].iov_base;
        uint8* dstBase = (uint8*)request->destination[i].iov_base;
        size_t remaining = request->source[i].iov_len;
    
        while (remaining > 0) {
            // Elaboriamo al massimo 32KB per volta prima di ridare respiro alla CPU
            size_t chunkSize = min_c(remaining, (size_t)32 * 1024);
            
            cpu_status cpu_state = disable_interrupts();
            //bcrypto_save_regs(&ctx->fpu_save);
            if (!bcrypto_save_regs(&ctx->fpu_save)) {
            	restore_interrupts(cpu_state);
            	dprintf("AESNI: Cannot save fpu regs");
            	return B_NO_MEMORY;
            }
    
            if (request->mode == B_CRYPTO_MODE_ECB) {
                st = aesni_process_ecb(encrypt, ctx, srcBase, dstBase, chunkSize);
            } else if (request->mode == B_CRYPTO_MODE_CBC) {
                st = aesni_process_cbc(encrypt, ctx, srcBase, dstBase, chunkSize);
            } else if (request->mode == B_CRYPTO_MODE_CTR) {
                st = aesni_process_ctr(ctx, srcBase, dstBase, chunkSize);
            } else {
                st = B_NOT_SUPPORTED;
            }
            
            bcrypto_restore_regs(&ctx->fpu_save);
            restore_interrupts(cpu_state);
    
            if (st != B_OK) goto out;
    
            remaining -= chunkSize;
            srcBase += chunkSize;
            dstBase += chunkSize;
        }
    }

    if (request->mode != B_CRYPTO_MODE_ECB && request->iv != NULL)
        memcpy(request->iv, ctx->iv, 16);

out:
    //secure_memzero(&ctx, sizeof(ctx));
    if (ctx != NULL) {
        secure_memzero(ctx, sizeof(AESNIContext)); // Azzera la struttura vera
        free(ctx);
    }
    return st;
}

static BCryptoAlgorithm sAESNI;
static BCryptoAlgorithm sAESNI_GCM;

status_t
BInitAESNICrypto()
{
	uint32 caps = BGetStoredCryptoCapabilities();
    if (!(caps & B_CRYPTO_HW_AES_NI))
        return B_UNSUPPORTED;
        
    // NOTA: questa riga faceva "ghash_accel = caps & B_CRYPTO_GHASH_PCLMULQDQ;",
    // il che riattivava DAVVERO il ramo PCLMULQDQ su qualunque CPU che lo
    // supporti (commento sottostante ormai superato dal codice, non lo
    // teneva più disattivato come diceva). Verificato su hardware reale: con
    // ghash_accel=true il tag calcolato in cifratura non combacia con
    // l'oracolo OpenSSL (manca il passo di riduzione nel campo di Galois
    // dopo lo shift di H), e PEGGIO la verifica del tag in decifratura esiste
    // nel codice ma e' dentro un blocco morto (commentato) nel ramo
    // accelerato -- la decifratura "riesce" sempre, anche con dati manomessi.
    // Il ramo software (sotto, GHASH scalare) e' verificato corretto,
    // controllo del tag incluso: lo usiamo sempre finche' quello accelerato
    // non viene riscritto e riverificato.
    ghash_accel = false;
    const char* gcm_name = ghash_accel ? "AES-GCM (AES-NI/PCLMULQDQ)" : "AES-GCM (AES-NI/GHASH software)";
    
    /*
    if (ghash_accel) {
    	// tentativo di creare una funzione 
    	// ghash accelerata compatibile con 
    	// quella software
        sGCMHashFunc = aesni_ghash_multiply;
    } else {
        sGCMHashFunc = soft_ghash_multiply;
    }*/

    sAESNI = {
        .algorithm = B_CRYPTO_AES,                               // ID Algoritmo
        .mode = (BCryptoMode)(B_CRYPTO_MODE_CBC | B_CRYPTO_MODE_ECB | B_CRYPTO_MODE_CTR), // Modi supportati
        .flags = B_CRYPTO_ALG_HW_ACCEL,                      // Flags
        .name      = "AES CBC-ECB-CTR (Intel AES-NI)",
        .priority = 90,                                         // Priorità (Alta perché hardware)
        .Process = aesni_process                               // Callback
    };

    status_t status =  BRegisterCryptoAlgorithm(&sAESNI);
    if (status != B_OK)
        return status;
    
    sAESNI_GCM = {
        .algorithm = B_CRYPTO_AES,
        .mode = B_CRYPTO_MODE_GCM,
        .flags = B_CRYPTO_ALG_HW_ACCEL,
        //.name = "AES-GCM (Hardware Accelerated)",
        .priority = ghash_accel ? 95 : 90,
        .Process = aesni_process_gcm
    };
    strlcpy(sAESNI_GCM.name, gcm_name, sizeof(sAESNI_GCM.name));
    return BRegisterCryptoAlgorithm(&sAESNI_GCM);
}
#else
status_t BInitAESNICrypto() { return B_NOT_SUPPORTED; }
#endif
