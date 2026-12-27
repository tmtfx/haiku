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

// Diagnostica SMAP: legge EFLAGS.AC (bit 18, maschera 0x40000) dal core
// corrente. Serve a verificare SE/QUANDO l'AC flag impostato da stac() (in
// UserAccessExposer, nel chiamante) e' ancora attivo nel punto in cui
// aesni_process_gcm tocca per la prima volta memoria utente vera (l'AAD).
static inline uint64
bcrypto_debug_read_ac()
{
    uint64 flags;
    __asm__ __volatile__ ("pushfq; popq %0" : "=r" (flags));
    return flags & 0x40000;
}

// Lo stac() fatto dal chiamante (UserAccessExposer in BCryptoCore.cpp,
// prima di chiamare algo->Process()) non sopravvive in modo affidabile fino
// a qui: tra l'ingresso di aesni_process_gcm e il punto in cui le
// interruzioni vengono disabilitate, il codice fa ancora dprintf()/memalign()
// che possono contendere un lock e prelazionare il thread -- e il
// context-switch di Haiku non preserva EFLAGS.AC. Verificato empiricamente:
// AC risultava 0x0 in modo intermittente proprio li' (vedi dprintf di
// debug piu' sotto), causando "PANIC: SMAP violation" sulla lettura
// dell'AAD. Fix: ri-armare stac QUI, subito dopo che le interruzioni sono
// disabilitate (quindi dopo l'ultima operazione potenzialmente bloccante,
// disable_interrupts()+bcrypto_save_regs() sono gia' avvenuti) e prima di
// qualunque accesso a memoria utente -- da questo punto fino a clac()
// nessun reschedule puo' avvenire (IF=0), quindi AC resta garantito attivo.
static inline void
bcrypto_stac_if_smap()
{
    if (bcrypto_has_smap())
        __asm__ __volatile__ ("stac" : : : "cc");
}

static inline void
bcrypto_clac_if_smap()
{
    if (bcrypto_has_smap())
        __asm__ __volatile__ ("clac" : : : "cc");
}
//static ghash_multiply_func sGCMHashFunc = NULL;
static bool ghash_accel=false;

// --- BISEZIONE SMAP in aesni_process_gcm ---
// Cambiare questo valore e ricompilare/riavviare per isolare il punto che
// causa "PANIC: SMAP violation". Ogni checkpoint N esce con B_ERROR PRIMA
// di eseguire il blocco N-esimo "a rischio" (accesso a memoria utente via
// request->...). Se con sGcmBisectExit = N il KDL NON compare piu', il
// colpevole e' nel blocco N (cioe' tra il checkpoint N e N+1). Se compare
// ancora, il colpevole e' PRIMA o AL checkpoint N.
//   1 = prima di qualsiasi lavoro (memalign ctx)
//   2 = prima di disable_interrupts()/bcrypto_save_regs()
//   3 = prima di aesni_expand_key() (prima lettura di request->key)
//   4 = prima della cifratura di H (nessuna memoria utente coinvolta)
//   5 = prima della lettura di request->iv (memcpy in j0)
//   6 = prima della cifratura di S0 (nessuna memoria utente nuova)
//   7 = prima di toccare l'AAD (request->aad) ed entrare nel branch
//   8 = prima del loop sul payload (request->source[i]/destination[i])
//   9 = prima della scrittura del tag su request->destination[...]
//  10 = prima della verifica del tag letto da request->source[...] (decrypt)
static const int sGcmBisectExit = 0; // bisezione disattivata: fix applicato, test completo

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
    // Salviamo subito il registro "basso" (W4,W5) cosi' com'e': dopo la
    // prima aesni_192_assist() verra' mutato in place, e i suoi 64 bit alti
    // diventano spazzatura (non corrispondono a nessuna parola di chiave
    // valida -- derivazione verificata a mano contro FIPS-197). Il bug
    // originale leggeva quegli alti 64 bit DOPO la mutazione invece che
    // PRIMA, producendo round-key 1/4/7/10 sbagliate (da cui AES-192 rotto
    // sia in cifratura che decifratura, con AES-128/256 invece corretti).
    ctx.encRoundKeys[1] = t2;

    // RCON 0x01
    t3 = _mm_aeskeygenassist_si128(t2, 0x01);
    aesni_192_assist(&t1, &t2, t3);
    // shuffle_pd(..., 0) legge SOLO i 64 bit bassi di entrambi gli
    // operandi (a[63:0], b[63:0]) -- mai gli alti, quindi la spazzatura
    // in t2[127:64] non viene mai letta.
    ctx.encRoundKeys[1] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(ctx.encRoundKeys[1]), _mm_castsi128_pd(t1), 0));
    ctx.encRoundKeys[2] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(t1), _mm_castsi128_pd(t2), 1));

    // RCON 0x02
    t3 = _mm_aeskeygenassist_si128(t2, 0x02);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[3] = t1;
    ctx.encRoundKeys[4] = t2;

    // RCON 0x04
    t3 = _mm_aeskeygenassist_si128(t2, 0x04);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[4] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(ctx.encRoundKeys[4]), _mm_castsi128_pd(t1), 0));
    ctx.encRoundKeys[5] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(t1), _mm_castsi128_pd(t2), 1));

    // RCON 0x08
    t3 = _mm_aeskeygenassist_si128(t2, 0x08);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[6] = t1;
    ctx.encRoundKeys[7] = t2;

    // RCON 0x10
    t3 = _mm_aeskeygenassist_si128(t2, 0x10);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[7] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(ctx.encRoundKeys[7]), _mm_castsi128_pd(t1), 0));
    ctx.encRoundKeys[8] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(t1), _mm_castsi128_pd(t2), 1));

    // RCON 0x20
    t3 = _mm_aeskeygenassist_si128(t2, 0x20);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[9] = t1;
    ctx.encRoundKeys[10] = t2;

    // RCON 0x40
    t3 = _mm_aeskeygenassist_si128(t2, 0x40);
    aesni_192_assist(&t1, &t2, t3);
    ctx.encRoundKeys[10] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(ctx.encRoundKeys[10]), _mm_castsi128_pd(t1), 0));
    ctx.encRoundKeys[11] = _mm_castpd_si128(_mm_shuffle_pd(
        _mm_castsi128_pd(t1), _mm_castsi128_pd(t2), 1));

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
// Inverte l'ordine dei bit DENTRO ogni byte di un registro XMM (l'ordine dei
// byte resta invariato). Usata per convertire tra la convenzione GCM/NIST
// (bit 0 = MSB del byte 0, assegnato al coefficiente di grado PIU' BASSO del
// polinomio) e la convenzione "naturale" di PCLMULQDQ (bit 0 dell'intero a
// 128 bit = coefficiente di grado 0). Verificato contro un'implementazione
// GHASH software bit-a-bit indipendente e contro un vettore AES-GCM reale
// (vedi BInitAESNICrypto/aesni_process_gcm). Questa funzione aveva DUE bug
// quando non era ancora usata da nessuno: (1) la tabella rev_tab calcolava
// il complemento a 4 bit invece dell'inversione dei bit, (2) la fase finale
// shiftava "high" a destra invece di lasciarlo nella posizione gia' corretta.
static inline __m128i mm_bit_reverse(__m128i in) {
    const __m128i mask_l = _mm_set1_epi8(0x0f);
    // table[k] = reverse_nibble(k).
    const __m128i rev_tab = _mm_set_epi8(
        0xf, 0x7, 0xb, 0x3, 0xd, 0x5, 0x9, 0x1,
        0xe, 0x6, 0xa, 0x2, 0xc, 0x4, 0x8, 0x0);

    __m128i low = _mm_shuffle_epi8(rev_tab, _mm_and_si128(in, mask_l));
    __m128i high = _mm_shuffle_epi8(rev_tab, _mm_and_si128(_mm_srli_epi16(in, 4), mask_l));

    // "low" = reverse_nibble(nibble_basso) va nella posizione ALTA del byte
    // (<<4). "high" = reverse_nibble(nibble_alto) e' gia' nella posizione
    // BASSA corretta (uscita diretta di pshufb, 0-15): non va shiftato.
    return _mm_or_si128(_mm_slli_epi16(low, 4), high);
}

// Moltiplicazione GHASH via PCLMULQDQ nel dominio "naturale" ottenuto con
// mm_bit_reverse (bit 0 dell'intero a 128 bit = coefficiente di grado 0 del
// polinomio -- NON il dominio "riflesso stile OpenSSL/H<<1" usato in alcuni
// tentativi precedenti, che richiede una preparazione di H diversa).
//
// Derivazione: nella convenzione GCM/NIST, il bit k del "bit string" (bit
// (7 - k%8) del byte k/8, lettura MSB-first) e' il coefficiente di x^k. Se
// si carica il blocco normalmente (little-endian, byte0 = byte meno
// significativo) e poi si inverte l'ordine dei bit SOLO dentro ogni byte
// (mm_bit_reverse, byte fermi), si ottiene esattamente un intero a 128 bit
// il cui bit j e' il coefficiente di x^j -- il formato che PCLMULQDQ tratta
// nativamente come moltiplicazione polinomiale senza alcun carry.
//
// Dopo la moltiplicazione Karatsuba (prodotto a 256 bit: tmp6:tmp3, tmp6=
// gradi 128-255) si riduce modulo x^128+x^7+x^2+x+1 sostituendo x^128 con
// R(x)=x^7+x^2+x+1=0x87 (nel dominio naturale, NON 0xc2): tmp6(x)*R(x) ha
// grado <=134, quindi serve un secondo, piccolo ripiegamento per i bit
// 128-134 residui.
//
// Verificato in isolamento in userspace contro un'implementazione GHASH
// software bit-a-bit indipendente (stesso algoritmo di soft_gcm.cpp) e
// contro un vettore AES-128-GCM+AAD reale con tag generato da OpenSSL
// (stesso vettore usato in src/tests/kits/crypto/ExtensiveTest.cpp,
// test "gcm-aesni") -- risultati identici bit per bit in entrambi i casi.
static inline __m128i
internal_ghash_mul_only_xmm(__m128i a, __m128i h)
{
    __m128i tmp3 = _mm_clmulepi64_si128(a, h, 0x00); // Low(a)*Low(h)
    __m128i tmp6 = _mm_clmulepi64_si128(a, h, 0x11); // High(a)*High(h)
    __m128i tmp4 = _mm_xor_si128(_mm_clmulepi64_si128(a, h, 0x10),
                                  _mm_clmulepi64_si128(a, h, 0x01));
    tmp3 = _mm_xor_si128(tmp3, _mm_slli_si128(tmp4, 8));
    tmp6 = _mm_xor_si128(tmp6, _mm_srli_si128(tmp4, 8));

    // Riduzione: contributo = tmp6(x) * R(x), R(x)=0x87 nei 64 bit bassi.
    const __m128i R = _mm_set_epi64x(0, 0x87);
    __m128i p0 = _mm_clmulepi64_si128(tmp6, R, 0x00); // Low64(tmp6)*R
    // bit0 seleziona High/Low del PRIMO operando, bit4 del SECONDO: qui
    // serve High64(tmp6)*Low64(R), cioe' imm8=0x01 (NON 0x10, che
    // selezionerebbe High64(R)=0 e azzererebbe il contributo).
    __m128i p1 = _mm_clmulepi64_si128(tmp6, R, 0x01); // High64(tmp6)*R

    __m128i p1_shifted = _mm_slli_si128(p1, 8);
    __m128i p1_overflow = _mm_srli_si128(p1, 8); // gradi residui 128-134

    __m128i folded = _mm_xor_si128(p0, p1_shifted);
    __m128i p2 = _mm_clmulepi64_si128(p1_overflow, R, 0x00); // secondo fold
    folded = _mm_xor_si128(folded, p2);

    return _mm_xor_si128(folded, tmp3);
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
	//auto log_reg = [](const char* label, __m128i reg) {
    //    alignas(16) uint64_t v[2];
    //    _mm_storeu_si128((__m128i*)v, reg);
    //    dprintf("GHASH_TRACE: %-15s | High: %016lx | Low: %016lx\n", label, v[1], v[0]);
    //};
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

    // Variabili di loop
    size_t i, pos, j;
    uint8 *src, *dst;
    size_t vector_len, chunk;
    
    //dprintf("AESNI: VectorCount = %llu\n", (unsigned long long)request->vectorCount);
    //dprintf("AESNI GCM DEBUG: ingresso funzione, has_smap=%d AC=0x%llx\n",
    //    (int)bcrypto_has_smap(), (unsigned long long)bcrypto_debug_read_ac());
    ////dprintf("AESNI: Tag Destination Ptr = %p\n", request->destination[request->vectorCount - 1].iov_base);
    
    // AAD
    size_t aad_len = request->aadLength;
    uint8* aad_ptr = (uint8*)request->aad;

    // AESNIContext contiene BCryptoFPUContext come primo campo, che richiede
    // allineamento a 64 byte per XSAVE/XRSTOR (bcrypto_save_regs lo impone
    // rigidamente e fallisce silenziosamente l'operazione se non rispettato).
    if (sGcmBisectExit == 1) return B_ERROR; // CP1: prima di qualsiasi lavoro

    ctx = (AESNIContext*)memalign(64, sizeof(AESNIContext));
    if (!ctx) return B_NO_MEMORY;
    memset(ctx, 0, sizeof(AESNIContext));
    ctx->fpu_guard = BCRYPTO_FPU_CANARY;
    ctx->canary = BCRYPTO_FPU_CANARY;

    if (sGcmBisectExit == 2) { // CP2: prima di disable_interrupts/save_regs
        free(ctx);
        return B_ERROR;
    }

    cpu_state = disable_interrupts();
    if (!bcrypto_save_regs(&ctx->fpu_save)) {
        restore_interrupts(cpu_state);
        free(ctx);
        return B_ERROR;
    }

    // Da qui fino a bcrypto_clac_if_smap() in "cleanup:" le interruzioni sono
    // disabilitate (IF=0): nessun reschedule puo' avvenire, quindi AC resta
    // garantito attivo per tutta la durata degli accessi a memoria utente
    // (key/iv sono gia' in buffer kernel a questo punto, ma AAD/payload/tag
    // sotto non lo sono).
    bcrypto_stac_if_smap();

    if (sGcmBisectExit == 3) { st = B_ERROR; goto cleanup; } // CP3: prima di leggere request->key

    st = aesni_expand_key(*ctx, (const uint8*)request->key, request->keyLength);
    if (st != B_OK) goto cleanup;

    if (sGcmBisectExit == 4) { st = B_ERROR; goto cleanup; } // CP4: prima della cifratura di H

    aesni_encrypt_block_xmm(ctx, h_raw, h_raw);
    //log_reg("H_raw dopo cifratura blocco xmm", _mm_loadu_si128((const __m128i*)h_raw));

    if (sGcmBisectExit == 5) { st = B_ERROR; goto cleanup; } // CP5: prima di leggere request->iv

    if (request->ivLength == 12) {
        memcpy(j0, request->iv, 12);
        j0[15] = 1;
    } else {
        st = B_NOT_SUPPORTED;
        goto cleanup;
    }

    if (sGcmBisectExit == 6) { st = B_ERROR; goto cleanup; } // CP6: prima della cifratura di S0

    aesni_encrypt_block_xmm(ctx, j0, s0);

    memcpy(ctr_curr, j0, 16);

    aesni_increment_gcm_ctr(ctr_curr);

    dataVectorCount = request->vectorCount - 1;

    //dprintf("AESNI GCM DEBUG: prima di leggere AAD, has_smap=%d AC=0x%llx aad_ptr=%p aad_len=%zu\n",
    //    (int)bcrypto_has_smap(), (unsigned long long)bcrypto_debug_read_ac(), aad_ptr, aad_len);

    if (sGcmBisectExit == 7) { st = B_ERROR; goto cleanup; } // CP7: prima di toccare request->aad / entrare nel branch (diagnostica gia' stampata sopra)

    if (ghash_accel) {
        // --- RAMO ACCELERATO (PCLMULQDQ) ---
        // H e ogni blocco (AAD/ciphertext/blocco-lunghezze) vengono convertiti
        // al dominio "naturale" di PCLMULQDQ con mm_bit_reverse (vedi
        // definizione sopra per la derivazione), moltiplicati/accumulati con
        // internal_ghash_mul_only_xmm, e il risultato finale riconvertito
        // con la stessa trasformazione (e' un'involuzione).
        h_ref = mm_bit_reverse(_mm_loadu_si128((const __m128i*)h_raw));
        acc = _mm_setzero_si128();

        auto process_block = [&](const uint8* data, size_t len) {
            alignas(16) uint8_t tmp[16] = {0};
            memcpy(tmp, data, len);
            __m128i b = mm_bit_reverse(_mm_loadu_si128((const __m128i*)tmp));
            acc = _mm_xor_si128(acc, b);
            acc = internal_ghash_mul_only_xmm(acc, h_ref);
        };

        // AAD
        if (aad_ptr) {
            for (pos = 0; pos < aad_len; pos += 16)
                process_block(aad_ptr + pos, min_c((size_t)16, aad_len - pos));
        }

        if (sGcmBisectExit == 8) { st = B_ERROR; goto cleanup; } // CP8: prima del loop sul payload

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

        // --- BLOCCO LUNGHEZZE --- [AAD_bits (64 bit BE) | DATA_bits (64 bit BE)]
        alignas(16) uint8 len_blk_accel[16];
        uint64 aad_bits_accel = (uint64)aad_len * 8;
        uint64 data_bits_accel = (uint64)total_len * 8;
        for (j = 0; j < 8; j++) {
            len_blk_accel[j] = (aad_bits_accel >> (56 - j * 8)) & 0xFF;
            len_blk_accel[j + 8] = (data_bits_accel >> (56 - j * 8)) & 0xFF;
        }
        process_block(len_blk_accel, 16);

        // Riconvertiamo l'accumulatore dal dominio "naturale" PCLMULQDQ al
        // dominio normale (byte GCM) PRIMA di XORarlo con S0 (che e' gia' in
        // formato normale) -- mm_bit_reverse e' un'involuzione, la stessa
        // funzione usata per entrare nel dominio serve anche per uscirne.
        // Omesso per errore nella prima stesura: l'harness di verifica
        // isolato faceva questo passo esplicitamente, il codice portato qui
        // no, producendo un tag sbagliato nonostante la matematica GHASH di
        // base fosse corretta (verificato su hardware reale). Vedi
        // CRYPTO_AUDIT.md.
        acc = mm_bit_reverse(acc);

        // --- TAG: XOR con E(K, J0) ---
        aesni_encrypt_block_xmm(ctx, j0, s0);
        __m128i tag_res = _mm_xor_si128(acc, _mm_loadu_si128((__m128i*)s0));

        if (sGcmBisectExit == 9) { st = B_ERROR; goto cleanup; } // CP9: prima della scrittura del tag

        uint8* tag_out = (uint8*)request->destination[request->vectorCount - 1].iov_base;
        if (tag_out) {
            if (encrypt) {
                _mm_storeu_si128((__m128i*)tag_out, tag_res);
            } else {
                alignas(16) uint8 tag_computed[16];
                _mm_storeu_si128((__m128i*)tag_computed, tag_res);

                if (sGcmBisectExit == 10) { st = B_ERROR; goto cleanup; } // CP10: prima della verifica del tag

                uint8* tag_expected = (uint8*)request->source[request->vectorCount - 1].iov_base;
                if (!bcrypto_consttime_equal(tag_computed, tag_expected, 16))
                    st = B_BAD_DATA;
            }
        }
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
        
        if (sGcmBisectExit == 8) { st = B_ERROR; goto cleanup; } // CP8: prima del loop sul payload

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

        if (sGcmBisectExit == 9) { st = B_ERROR; goto cleanup; } // CP9: prima della scrittura del tag

        // USCITA
        dst = (uint8*)request->destination[dataVectorCount].iov_base;
        if (dst != NULL) {
                memcpy(dst, tag_acc, 16);
        }
        if (!encrypt) {
            if (sGcmBisectExit == 10) { st = B_ERROR; goto cleanup; } // CP10: prima della verifica del tag

            src = (uint8*)request->source[dataVectorCount].iov_base;
            if (!bcrypto_consttime_equal(tag_acc, src, 16)) {
                st = B_BAD_DATA;
            }
        }
    }


cleanup:
    bcrypto_clac_if_smap();
    bcrypto_restore_regs(&ctx->fpu_save);
    restore_interrupts(cpu_state);
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: AESNIContext overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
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
    ctx->fpu_guard = BCRYPTO_FPU_CANARY;
    ctx->canary = BCRYPTO_FPU_CANARY;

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
        if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
            panic("BCRYPTO: AESNIContext overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
                ctx->fpu_guard, ctx->canary, ctx);
        }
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
            if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
                panic("BCRYPTO: AESNIContext overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
                    ctx->fpu_guard, ctx->canary, ctx);
            }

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
        if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
            panic("BCRYPTO: AESNIContext overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
                ctx->fpu_guard, ctx->canary, ctx);
        }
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
        
    // Riabilitato: il ramo PCLMULQDQ di aesni_process_gcm e' stato riscritto
    // (mm_bit_reverse corretta, nuova internal_ghash_mul_only_xmm con
    // riduzione completa nel dominio giusto, verifica del tag in
    // decifratura aggiunta) e verificato in isolamento contro GHASH software
    // e un vettore AES-GCM+AAD reale con tag OpenSSL, risultati identici bit
    // per bit. Vedi CRYPTO_AUDIT.md per i dettagli dei bug trovati e corretti.
    ghash_accel = caps & B_CRYPTO_GHASH_PCLMULQDQ;
    const char* gcm_name = ghash_accel ? "AES-GCM (AES-NI/PCLMULQDQ)" : "AES-GCM (AES-NI/GHASH software)";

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
