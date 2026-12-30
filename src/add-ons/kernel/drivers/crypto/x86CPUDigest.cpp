/*
 * Intel/AMD Hardware SHA-NI (Accelerated Digest)
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "x86CPUDigest.h"
#include "BCryptoCPU.h"
#include "BCryptoCore.h"
#include <crypto/BCryptoDefs.h>
#include "BCryptoAlgorithm.h"
#include <string.h>
#include <immintrin.h>
#include <arch/x86/arch_cpu.h> //
#include <arch/x86/arch_cpuasm.h>
#include <debug.h>
#include <malloc.h>
static void debug_xmm(const char* label, __m128i reg) {
    uint32_t val[4];
    _mm_storeu_si128((__m128i*)val, reg);
    //printf("DEBUG %s: [%08x %08x %08x %08x]\n", label, val[0], val[1], val[2], val[3]);
    dprintf("SHA-NI DEBUG %s: [%08x %08x %08x %08x]\n", 
            label, val[0], val[1], val[2], val[3]);
}

#if defined(__x86_64__) || defined(__i386__)

#pragma GCC target("sha,sse4.1,ssse3")

// Maschera per invertire l'endianness dei 4 dword in un registro XMM
//static const __m128i MASK_ENDIAN = _mm_set_epi8(
//    12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3
//);
// Definiamo la maschera come array di costanti immediate
/*alignas(16) const uint8_t mask_bytes[16] = {
    3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12
};
__m128i MASK_ENDIAN = _mm_load_si128((const __m128i*)mask_bytes);*/

static const uint32 K256[64] alignas(16) = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};
static void
_sha256_transform_core(__m128i& st0, __m128i& st1, const uint8* data)
{
	__m128i MASK_ENDIAN = _mm_set_epi8(
        12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3
    );
    __m128i msg0, msg1, msg2, msg3, tmp;
    __m128i old_st0 = st0;
    __m128i old_st1 = st1;

    // 1. Caricamento e inversione Endian
    msg0 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(data + 0)),  MASK_ENDIAN);
    msg1 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(data + 16)), MASK_ENDIAN);
    msg2 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(data + 32)), MASK_ENDIAN);
    msg3 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(data + 48)), MASK_ENDIAN);

    // BUG STORICO (corretto qui): la versione precedente chiamava
    // sha256msg1() su ciascun msgN un "gruppo di round" troppo presto
    // rispetto alla sequenza canonica Intel (es. msg0 = sha256msg1(msg0,msg1)
    // subito dopo i round 0-3, invece che dopo i round 4-7). Il valore
    // calcolato da sha256msg1 in sé non cambia cosa fa, ma un msgN già
    // aggiornato finiva per essere lettura come "grezzo" da msgN successivi
    // ancora da processare (es. msg3 = sha256msg1(msg3, msg0) ai round 12-15
    // leggeva un msg0 già parzialmente aggiornato invece che grezzo),
    // producendo un message schedule sbagliato e quindi un digest
    // sistematicamente errato pur con il layout di stato ABEF/CDGH corretto.
    // Questa sequenza è stata riscritta seguendo esattamente lo stesso
    // ordine del sample pubblico Intel (sha256-ni) e verificata con i
    // vettori FIPS 180-4 (vuoto, "abc", vettore a due blocchi, un milione
    // di 'a') su hardware SHA-NI reale.
    __m128i walign;

    // Round 0-3 (nessun aggiornamento msgN: tutti i registri sono ancora grezzi)
    tmp = _mm_add_epi32(msg0, _mm_loadu_si128((const __m128i*)&K256[0]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);

    // Round 4-7
    tmp = _mm_add_epi32(msg1, _mm_loadu_si128((const __m128i*)&K256[4]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg0 = _mm_sha256msg1_epu32(msg0, msg1);

    // Round 8-11
    tmp = _mm_add_epi32(msg2, _mm_loadu_si128((const __m128i*)&K256[8]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg1 = _mm_sha256msg1_epu32(msg1, msg2);

    // Round 12-15
    tmp = _mm_add_epi32(msg3, _mm_loadu_si128((const __m128i*)&K256[12]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg3, msg2, 4);
    msg0 = _mm_add_epi32(msg0, walign);
    msg0 = _mm_sha256msg2_epu32(msg0, msg3);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg2 = _mm_sha256msg1_epu32(msg2, msg3);

    // Round 16-19
    tmp = _mm_add_epi32(msg0, _mm_loadu_si128((const __m128i*)&K256[16]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg0, msg3, 4);
    msg1 = _mm_add_epi32(msg1, walign);
    msg1 = _mm_sha256msg2_epu32(msg1, msg0);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg3 = _mm_sha256msg1_epu32(msg3, msg0);

    // Round 20-23
    tmp = _mm_add_epi32(msg1, _mm_loadu_si128((const __m128i*)&K256[20]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg1, msg0, 4);
    msg2 = _mm_add_epi32(msg2, walign);
    msg2 = _mm_sha256msg2_epu32(msg2, msg1);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg0 = _mm_sha256msg1_epu32(msg0, msg1);

    // Round 24-27
    tmp = _mm_add_epi32(msg2, _mm_loadu_si128((const __m128i*)&K256[24]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg2, msg1, 4);
    msg3 = _mm_add_epi32(msg3, walign);
    msg3 = _mm_sha256msg2_epu32(msg3, msg2);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg1 = _mm_sha256msg1_epu32(msg1, msg2);

    // Round 28-31
    tmp = _mm_add_epi32(msg3, _mm_loadu_si128((const __m128i*)&K256[28]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg3, msg2, 4);
    msg0 = _mm_add_epi32(msg0, walign);
    msg0 = _mm_sha256msg2_epu32(msg0, msg3);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg2 = _mm_sha256msg1_epu32(msg2, msg3);

    // Round 32-35
    tmp = _mm_add_epi32(msg0, _mm_loadu_si128((const __m128i*)&K256[32]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg0, msg3, 4);
    msg1 = _mm_add_epi32(msg1, walign);
    msg1 = _mm_sha256msg2_epu32(msg1, msg0);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg3 = _mm_sha256msg1_epu32(msg3, msg0);

    // Round 36-39
    tmp = _mm_add_epi32(msg1, _mm_loadu_si128((const __m128i*)&K256[36]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg1, msg0, 4);
    msg2 = _mm_add_epi32(msg2, walign);
    msg2 = _mm_sha256msg2_epu32(msg2, msg1);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg0 = _mm_sha256msg1_epu32(msg0, msg1);

    // Round 40-43
    tmp = _mm_add_epi32(msg2, _mm_loadu_si128((const __m128i*)&K256[40]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg2, msg1, 4);
    msg3 = _mm_add_epi32(msg3, walign);
    msg3 = _mm_sha256msg2_epu32(msg3, msg2);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg1 = _mm_sha256msg1_epu32(msg1, msg2);

    // Round 44-47
    tmp = _mm_add_epi32(msg3, _mm_loadu_si128((const __m128i*)&K256[44]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg3, msg2, 4);
    msg0 = _mm_add_epi32(msg0, walign);
    msg0 = _mm_sha256msg2_epu32(msg0, msg3);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg2 = _mm_sha256msg1_epu32(msg2, msg3);

    // Round 48-51
    tmp = _mm_add_epi32(msg0, _mm_loadu_si128((const __m128i*)&K256[48]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg0, msg3, 4);
    msg1 = _mm_add_epi32(msg1, walign);
    msg1 = _mm_sha256msg2_epu32(msg1, msg0);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    msg3 = _mm_sha256msg1_epu32(msg3, msg0);

    // Round 52-55
    tmp = _mm_add_epi32(msg1, _mm_loadu_si128((const __m128i*)&K256[52]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg1, msg0, 4);
    msg2 = _mm_add_epi32(msg2, walign);
    msg2 = _mm_sha256msg2_epu32(msg2, msg1);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);
    // (nessun sha256msg1 qui: da questo punto in poi non serve più nessun msgN grezzo)

    // Round 56-59
    tmp = _mm_add_epi32(msg2, _mm_loadu_si128((const __m128i*)&K256[56]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    walign = _mm_alignr_epi8(msg2, msg1, 4);
    msg3 = _mm_add_epi32(msg3, walign);
    msg3 = _mm_sha256msg2_epu32(msg3, msg2);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);

    // Round 60-63 (ultimo gruppo: nessun message schedule residuo da calcolare)
    tmp = _mm_add_epi32(msg3, _mm_loadu_si128((const __m128i*)&K256[60]));
    st1 = _mm_sha256rnds2_epu32(st1, st0, tmp);
    tmp = _mm_shuffle_epi32(tmp, 0x0E);
    st0 = _mm_sha256rnds2_epu32(st0, st1, tmp);

    st0 = _mm_add_epi32(st0, old_st0);
    st1 = _mm_add_epi32(st1, old_st1);
}

static void
extract_digest(__m128i st0, __m128i st1, uint8* out)
{
    uint32* out32 = (uint32*)out;
    // SHA256RNDS2 impone il packing ABEF/CDGH: st0 contiene {A,B,E,F} negli
    // elementi {3,2,1,0}, st1 contiene {C,D,G,H} negli elementi {3,2,1,0}.
    // L'ordine di output H0..H7 = A,B,C,D,E,F,G,H va quindi ricomposto
    // pescando da st0/st1 nell'ordine giusto (non è un semplice st0=ABCD,
    // st1=EFGH piatto).
    out32[0] = __builtin_bswap32(_mm_extract_epi32(st0, 3)); // A
    out32[1] = __builtin_bswap32(_mm_extract_epi32(st0, 2)); // B
    out32[2] = __builtin_bswap32(_mm_extract_epi32(st1, 3)); // C
    out32[3] = __builtin_bswap32(_mm_extract_epi32(st1, 2)); // D
    out32[4] = __builtin_bswap32(_mm_extract_epi32(st0, 1)); // E
    out32[5] = __builtin_bswap32(_mm_extract_epi32(st0, 0)); // F
    out32[6] = __builtin_bswap32(_mm_extract_epi32(st1, 1)); // G
    out32[7] = __builtin_bswap32(_mm_extract_epi32(st1, 0)); // H
}

// Logica di Update corretta per residui (Cruciale per streaming e one-shot iov)
static void
_update(x86_sha256_context* ctx, const uint8* data, size_t len)
{
    if (len == 0) return;
    ctx->total_len += len;

    if (ctx->buffer_len > 0) {
        size_t fill = 64 - ctx->buffer_len;
        if (len >= fill) {
            memcpy(ctx->buffer + ctx->buffer_len, data, fill);
            _sha256_transform_core(ctx->state0, ctx->state1, ctx->buffer);
            ctx->buffer_len = 0;
            len -= fill;
            data += fill;
        }
    }

    while (len >= 64) {
        _sha256_transform_core(ctx->state0, ctx->state1, data);
        len -= 64;
        data += 64;
    }

    if (len > 0) {
        memcpy(ctx->buffer + ctx->buffer_len, data, len);
        ctx->buffer_len += len;
    }
}

// --- API IMPLEMENTATION ---

status_t x86_sha256_init_bridge(void** ctx_out, size_t* size) {
    *size = sizeof(x86_sha256_context);
    *ctx_out = memalign(64, *size);
    if (!*ctx_out) return B_NO_MEMORY;

    x86_sha256_context* ctx = (x86_sha256_context*)*ctx_out;
    memset(ctx, 0, sizeof(x86_sha256_context));
    ctx->fpu_guard = BCRYPTO_FPU_CANARY;
    ctx->canary = BCRYPTO_FPU_CANARY;

    // SHA256RNDS2 richiede lo stato impacchettato come ABEF/CDGH (interleaving
    // fisso fra i due registri), non come ABCD/EFGH piatto: questo era il bug
    // che rendeva l'hash sistematicamente sbagliato fin dal primo blocco.
    // st0 = {A,B,E,F} negli elementi {3,2,1,0}, st1 = {C,D,G,H} negli
    // elementi {3,2,1,0} -- vedi anche extract_digest, che deve leggere con
    // la stessa convenzione.
    ctx->state0 = _mm_set_epi32(0x6a09e667, 0xbb67ae85, 0x510e527f, 0x9b05688c); // A,B,E,F
    ctx->state1 = _mm_set_epi32(0x3c6ef372, 0xa54ff53a, 0x1f83d9ab, 0x5be0cd19); // C,D,G,H
    return B_OK;
}

status_t x86_sha256_update_bridge(void* ctx_void, const iovec* vecs, size_t count) {
    x86_sha256_context* ctx = (x86_sha256_context*)ctx_void;
    cpu_status cpu_state = disable_interrupts();
    if (!bcrypto_save_regs(&ctx->fpu_save)) {
        restore_interrupts(cpu_state);
        dprintf("SHA-NI: impossibile salvare i registri FPU\n");
        return B_NO_MEMORY;
    }
    for (size_t i = 0; i < count; i++)
        _update(ctx, (const uint8*)vecs[i].iov_base, vecs[i].iov_len);
    bcrypto_restore_regs(&ctx->fpu_save);
    restore_interrupts(cpu_state);
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: x86_sha256_context overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
    return B_OK;
}

status_t x86_sha256_final_bridge(void* ctx_void, uint8* out) {
    x86_sha256_context* ctx = (x86_sha256_context*)ctx_void;
    cpu_status cpu_state = disable_interrupts();
    if (!bcrypto_save_regs(&ctx->fpu_save)) {
        restore_interrupts(cpu_state);
        dprintf("SHA-NI: impossibile salvare i registri FPU\n");
        return B_NO_MEMORY;
    }

    // Verifica difensiva: ctx->buffer_len deve strutturalmente essere <=63
    // (buffer[64], mai pieno del tutto per costruzione in _update). Se per
    // qualunque motivo arrivasse corrotto, la memcpy sotto con questa
    // lunghezza sfonderebbe pad[128] e tutto lo stack del kernel dietro --
    // osservato realmente (PANIC: page fault al limite dello stack). Meglio
    // fallire con un errore che far crashare l'intero sistema.
    if (ctx->buffer_len > 63) {
        dprintf("SHA-NI: ctx->buffer_len corrotto (%zu, 0x%zx) a ctx=%p, total_len=%" B_PRIu64 " -- abort invece di sfondare lo stack\n",
            ctx->buffer_len, ctx->buffer_len, ctx, ctx->total_len);
        bcrypto_restore_regs(&ctx->fpu_save);
        restore_interrupts(cpu_state);
        free(ctx);
        return B_ERROR;
    }

    alignas(16) uint8 pad[128];
    uint64 total_bits = ctx->total_len * 8;

    size_t last_len = ctx->buffer_len;
    memcpy(pad, ctx->buffer, last_len);
    pad[last_len++] = 0x80;

    size_t pad_size = (last_len <= 56) ? 64 : 128;
    memset(pad + last_len, 0, pad_size - last_len);
    
    uint64 be_bits = __builtin_bswap64(total_bits);
    memcpy(pad + pad_size - 8, &be_bits, 8);

    _sha256_transform_core(ctx->state0, ctx->state1, pad);
    if (pad_size == 128)
        _sha256_transform_core(ctx->state0, ctx->state1, pad + 64);

    extract_digest(ctx->state0, ctx->state1, out);

    bcrypto_restore_regs(&ctx->fpu_save);
    restore_interrupts(cpu_state);
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: x86_sha256_context overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
    free(ctx);
    return B_OK;
}


status_t x86_sha256_process(BCryptoRequest* request) {
    // _final_bridge() scrive 32 byte in destination[0] senza ulteriori
    // controlli (non riceve una lunghezza: vedi la sua firma, condivisa
    // con HashFinal di tutti gli altri motori). Qui invece la lunghezza
    // reale del buffer del chiamante è disponibile -- verifichiamola prima
    // di procedere, o una destinazione più piccola del dovuto farebbe
    // scrivere oltre i suoi bordi in memoria adiacente.
    if (request->destination[0].iov_len < 32)
        return B_BAD_VALUE;

    void* ctx;
    size_t size;
    status_t status = x86_sha256_init_bridge(&ctx, &size);
    if (status != B_OK)
        return status;
    x86_sha256_update_bridge(ctx, request->source, request->vectorCount);
    return x86_sha256_final_bridge(ctx, (uint8*)request->destination[0].iov_base);
}

/* ================= SHA-1 via Intel SHA Extensions ================= */
// Implementazione Intel SHA Extensions per SHA-1 (SHA1RNDS4/SHA1NEXTE/
// SHA1MSG1/SHA1MSG2), dal whitepaper pubblico "Intel SHA Extensions"
// (sha1_update_intel) -- verificata in isolamento in userspace contro i
// vettori FIPS 180-4 (vuoto, "abc", vettore a due blocchi, un milione di
// 'a') prima di essere portata qui, proprio perche' la versione SHA-256
// aveva gia' avuto due bug indipendenti nel message schedule in questo
// stesso file. A differenza di SHA256RNDS2, qui lo stato e' tenuto nel
// formato piatto standard A,B,C,D,E: il repacking avviene internamente ad
// ogni chiamata (gestisce comodamente anche piu' blocchi di fila in una
// sola chiamata, senza dover ri-impacchettare i registri fra un blocco e
// l'altro).
static void
_sha1_transform_core(uint32 state[5], const uint8* data, size_t numBlocks)
{
    __m128i abcd, abcd_save, e0, e0_save, e1;
    __m128i msg0, msg1, msg2, msg3;
    const __m128i shuf_mask = _mm_set_epi64x(0x0001020304050607ULL, 0x08090a0b0c0d0e0fULL);

    abcd = _mm_loadu_si128((const __m128i*)state);
    e0 = _mm_set_epi32((int)state[4], 0, 0, 0);
    abcd = _mm_shuffle_epi32(abcd, 0x1B);

    while (numBlocks--) {
        abcd_save = abcd;
        e0_save = e0;

        msg0 = _mm_loadu_si128((const __m128i*)(data + 0));
        msg0 = _mm_shuffle_epi8(msg0, shuf_mask);
        e0 = _mm_add_epi32(e0, msg0);
        e1 = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);

        msg1 = _mm_loadu_si128((const __m128i*)(data + 16));
        msg1 = _mm_shuffle_epi8(msg1, shuf_mask);
        e1 = _mm_sha1nexte_epu32(e1, msg1);
        e0 = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 0);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);

        msg2 = _mm_loadu_si128((const __m128i*)(data + 32));
        msg2 = _mm_shuffle_epi8(msg2, shuf_mask);
        e0 = _mm_sha1nexte_epu32(e0, msg2);
        e1 = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        msg3 = _mm_loadu_si128((const __m128i*)(data + 48));
        msg3 = _mm_shuffle_epi8(msg3, shuf_mask);
        e1 = _mm_sha1nexte_epu32(e1, msg3);
        e0 = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 0);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0 = _mm_sha1nexte_epu32(e0, msg0);
        e1 = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1 = _mm_sha1nexte_epu32(e1, msg1);
        e0 = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 1);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0 = _mm_sha1nexte_epu32(e0, msg2);
        e1 = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 1);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        e1 = _mm_sha1nexte_epu32(e1, msg3);
        e0 = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 1);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0 = _mm_sha1nexte_epu32(e0, msg0);
        e1 = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 1);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1 = _mm_sha1nexte_epu32(e1, msg1);
        e0 = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 1);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0 = _mm_sha1nexte_epu32(e0, msg2);
        e1 = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 2);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        e1 = _mm_sha1nexte_epu32(e1, msg3);
        e0 = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 2);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0 = _mm_sha1nexte_epu32(e0, msg0);
        e1 = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 2);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1 = _mm_sha1nexte_epu32(e1, msg1);
        e0 = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 2);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0 = _mm_sha1nexte_epu32(e0, msg2);
        e1 = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 2);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);

        e1 = _mm_sha1nexte_epu32(e1, msg3);
        e0 = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 3);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        e0 = _mm_sha1nexte_epu32(e0, msg0);
        e1 = abcd;
        msg1 = _mm_sha1msg2_epu32(msg1, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 3);
        msg3 = _mm_sha1msg1_epu32(msg3, msg0);
        msg2 = _mm_xor_si128(msg2, msg0);

        e1 = _mm_sha1nexte_epu32(e1, msg1);
        e0 = abcd;
        msg2 = _mm_sha1msg2_epu32(msg2, msg1);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 3);
        msg3 = _mm_xor_si128(msg3, msg1);

        e0 = _mm_sha1nexte_epu32(e0, msg2);
        e1 = abcd;
        msg3 = _mm_sha1msg2_epu32(msg3, msg2);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 3);

        e1 = _mm_sha1nexte_epu32(e1, msg3);
        e0 = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 3);

        e0 = _mm_sha1nexte_epu32(e0, e0_save);
        abcd = _mm_add_epi32(abcd, abcd_save);

        data += 64;
    }

    abcd = _mm_shuffle_epi32(abcd, 0x1B);
    _mm_storeu_si128((__m128i*)state, abcd);
    state[4] = (uint32)_mm_extract_epi32(e0, 3);
}

static void
_sha1_update(x86_sha1_context* ctx, const uint8* data, size_t len)
{
    if (len == 0) return;
    ctx->total_len += len;

    if (ctx->buffer_len > 0) {
        size_t fill = 64 - ctx->buffer_len;
        if (len >= fill) {
            memcpy(ctx->buffer + ctx->buffer_len, data, fill);
            _sha1_transform_core(ctx->state, ctx->buffer, 1);
            ctx->buffer_len = 0;
            len -= fill;
            data += fill;
        }
    }

    if (len >= 64) {
        size_t numBlocks = len / 64;
        _sha1_transform_core(ctx->state, data, numBlocks);
        data += numBlocks * 64;
        len -= numBlocks * 64;
    }

    if (len > 0) {
        memcpy(ctx->buffer + ctx->buffer_len, data, len);
        ctx->buffer_len += len;
    }
}

status_t x86_sha1_init_bridge(void** ctx_out, size_t* size) {
    *size = sizeof(x86_sha1_context);
    *ctx_out = memalign(64, *size);
    if (!*ctx_out) return B_NO_MEMORY;

    x86_sha1_context* ctx = (x86_sha1_context*)*ctx_out;
    memset(ctx, 0, sizeof(x86_sha1_context));
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xEFCDAB89;
    ctx->state[2] = 0x98BADCFE;
    ctx->state[3] = 0x10325476;
    ctx->state[4] = 0xC3D2E1F0;
    ctx->fpu_guard = BCRYPTO_FPU_CANARY;
    ctx->canary = BCRYPTO_FPU_CANARY;
    return B_OK;
}

status_t x86_sha1_update_bridge(void* ctx_void, const iovec* vecs, size_t count) {
    x86_sha1_context* ctx = (x86_sha1_context*)ctx_void;
    cpu_status cpu_state = disable_interrupts();
    if (!bcrypto_save_regs(&ctx->fpu_save)) {
        restore_interrupts(cpu_state);
        dprintf("SHA-NI: impossibile salvare i registri FPU (SHA1)\n");
        return B_NO_MEMORY;
    }
    for (size_t i = 0; i < count; i++)
        _sha1_update(ctx, (const uint8*)vecs[i].iov_base, vecs[i].iov_len);
    bcrypto_restore_regs(&ctx->fpu_save);
    restore_interrupts(cpu_state);
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: x86_sha1_context overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
    return B_OK;
}

status_t x86_sha1_final_bridge(void* ctx_void, uint8* out) {
    x86_sha1_context* ctx = (x86_sha1_context*)ctx_void;
    cpu_status cpu_state = disable_interrupts();
    if (!bcrypto_save_regs(&ctx->fpu_save)) {
        restore_interrupts(cpu_state);
        dprintf("SHA-NI: impossibile salvare i registri FPU (SHA1)\n");
        return B_NO_MEMORY;
    }

    // Stessa verifica difensiva di x86_sha256_final_bridge (vedi commento
    // li' per il KDL reale che l'ha motivata): ctx->buffer_len deve essere
    // <=63 per costruzione, altrimenti la memcpy sotto sfonderebbe lo stack.
    if (ctx->buffer_len > 63) {
        dprintf("SHA-NI: ctx->buffer_len corrotto (%zu, 0x%zx) a ctx=%p, total_len=%" B_PRIu64 " -- abort invece di sfondare lo stack\n",
            ctx->buffer_len, ctx->buffer_len, ctx, ctx->total_len);
        bcrypto_restore_regs(&ctx->fpu_save);
        restore_interrupts(cpu_state);
        free(ctx);
        return B_ERROR;
    }

    alignas(16) uint8 pad[128];
    uint64 total_bits = ctx->total_len * 8;

    size_t last_len = ctx->buffer_len;
    memcpy(pad, ctx->buffer, last_len);
    pad[last_len++] = 0x80;

    size_t pad_size = (last_len <= 56) ? 64 : 128;
    memset(pad + last_len, 0, pad_size - last_len);

    uint64 be_bits = __builtin_bswap64(total_bits);
    memcpy(pad + pad_size - 8, &be_bits, 8);

    _sha1_transform_core(ctx->state, pad, pad_size / 64);

    for (int i = 0; i < 5; i++) {
        uint32 be = __builtin_bswap32(ctx->state[i]);
        memcpy(out + i * 4, &be, 4);
    }

    bcrypto_restore_regs(&ctx->fpu_save);
    restore_interrupts(cpu_state);
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: x86_sha1_context overflow (fpu_save?) fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
    free(ctx);
    return B_OK;
}

status_t x86_sha1_process(BCryptoRequest* request) {
    // Stessa verifica di x86_sha256_process: _final_bridge() scrive 20
    // byte senza conoscere la dimensione reale del buffer del chiamante.
    if (request->destination[0].iov_len < 20)
        return B_BAD_VALUE;

    void* ctx;
    size_t size;
    status_t status = x86_sha1_init_bridge(&ctx, &size);
    if (status != B_OK)
        return status;
    x86_sha1_update_bridge(ctx, request->source, request->vectorCount);
    return x86_sha1_final_bridge(ctx, (uint8*)request->destination[0].iov_base);
}

status_t BInitx86CPUDigest() {
    if (!(BGetStoredCryptoCapabilities() & B_CRYPTO_HW_SHA_NI))
        return B_UNSUPPORTED;

    static BCryptoAlgorithm sSHA1_HW = {
        .algorithm = B_CRYPTO_SHA1,
        .mode      = B_CRYPTO_MODE_ANY,
        .flags     = B_CRYPTO_ALG_HW_ACCEL,
        .name      = "SHA1 (SHA-NI)",
        .priority  = 95,
        .Process   = x86_sha1_process,
        .HashInit   = x86_sha1_init_bridge,
        .HashUpdate = x86_sha1_update_bridge,
        .HashFinal  = x86_sha1_final_bridge
    };
    status_t sha1Status = BRegisterCryptoAlgorithm(&sSHA1_HW);
    if (sha1Status != B_OK)
        return sha1Status;

    static BCryptoAlgorithm sSHA256_HW = {
        .algorithm = B_CRYPTO_SHA256,
        .mode      = B_CRYPTO_MODE_ANY,
        .flags     = B_CRYPTO_ALG_HW_ACCEL,
        .name      = "SHA256 (SHA-NI)",
        .priority  = 95,
        .Process   = x86_sha256_process,
        .HashInit   = x86_sha256_init_bridge,
        .HashUpdate = x86_sha256_update_bridge,
        .HashFinal  = x86_sha256_final_bridge
    };

    return BRegisterCryptoAlgorithm(&sSHA256_HW);
}
#else
status_t BInitx86CPUDigest() { return B_NOT_SUPPORTED; }
#endif

