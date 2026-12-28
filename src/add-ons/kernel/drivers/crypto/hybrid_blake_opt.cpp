/*
 * Hybrid SIMD/AVX implementation for BLAKE2s and BLAKE2b
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * Optimized for Haiku Kernel. MIT License.
 */
#include "soft_blake.h"
#include "hybrid_blake_opt.h"
//#include "BCryptoCPU.h"
#include "BCryptoCore.h"
#include <smmintrin.h> // SSE4.1
#include <immintrin.h> // AVX2
#include <string.h>
#include <ByteOrder.h>
#include <debug.h>
#include <KernelExport.h>

//static bool sUseAVX2 = false;
//void hybrid_set_use_avx2(bool enable) {
//    sUseAVX2 = enable;
//}

// --- TABELLA SIGMA (Permutazioni) ---
static const uint8 sigma[12][16] = {
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
    { 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 },
    {  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 },
    {  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 },
    {  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 },
    { 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 },
    { 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 },
    {  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 },
    { 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13,  0 },
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 }, // Per B (12 round)
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 }  // Per B (12 round)
};

// --- LOGICA BLAKE2s (32-bit, SSE4.1) ---
#define ROT_S(v, n) ( \
    (n == 16) ? _mm_shuffle_epi8(v, _mm_set_epi8(13,12,15,14, 9,8,11,10, 5,4,7,6, 1,0,3,2)) : \
    (n == 8)  ? _mm_shuffle_epi8(v, _mm_set_epi8(12,15,14,13, 8,11,10,9, 4,7,6,5, 0,3,2,1)) : \
    _mm_or_si128(_mm_srli_epi32(v, n), _mm_slli_epi32(v, 32 - n)) \
)

#define G_S(v0, v1, v2, v3, m0, m1) \
    v0 = _mm_add_epi32(_mm_add_epi32(v0, v1), m0); \
    v3 = _mm_xor_si128(v3, v0); v3 = ROT_S(v3, 16); \
    v2 = _mm_add_epi32(v2, v3); \
    v1 = _mm_xor_si128(v1, v2); v1 = ROT_S(v1, 12); \
    v0 = _mm_add_epi32(_mm_add_epi32(v0, v1), m1); \
    v3 = _mm_xor_si128(v3, v0); v3 = ROT_S(v3, 8); \
    v2 = _mm_add_epi32(v2, v3); \
    v1 = _mm_xor_si128(v1, v2); v1 = ROT_S(v1, 7);

__attribute__((target("sse4.1")))
static void blake2s_compress_sse(SoftBlake2sContext* ctx, const uint8 block[64]) {

    const uint32* m = (const uint32*)block;
    __m128i v0 = _mm_loadu_si128((__m128i*)&ctx->h[0]);
    __m128i v1 = _mm_loadu_si128((__m128i*)&ctx->h[4]);
    __m128i v2 = _mm_setr_epi32(0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A);
    __m128i v3 = _mm_setr_epi32(0x510E527F ^ ctx->t[0], 0x9B05688C ^ ctx->t[1], 
                                0x1F83D9AB ^ ctx->f[0], // Se f[0] è 0xFFFFFFFF, lo XOR inverte tutto correttamente
                                0x5BE0CD19 ^ ctx->f[1]);

    for(int r=0; r<10; r++) {
        // Round parte 1: Colonne
        __m128i m0 = _mm_setr_epi32(m[sigma[r][0]], m[sigma[r][2]], m[sigma[r][4]], m[sigma[r][6]]);
        __m128i m1 = _mm_setr_epi32(m[sigma[r][1]], m[sigma[r][3]], m[sigma[r][5]], m[sigma[r][7]]);
        G_S(v0, v1, v2, v3, m0, m1);
        
        // Diagonali
        v1 = _mm_shuffle_epi32(v1, _MM_SHUFFLE(0,3,2,1));
        v2 = _mm_shuffle_epi32(v2, _MM_SHUFFLE(1,0,3,2));
        v3 = _mm_shuffle_epi32(v3, _MM_SHUFFLE(2,1,0,3));
        
        __m128i m2 = _mm_setr_epi32(m[sigma[r][8]], m[sigma[r][10]], m[sigma[r][12]], m[sigma[r][14]]);
        __m128i m3 = _mm_setr_epi32(m[sigma[r][9]], m[sigma[r][11]], m[sigma[r][13]], m[sigma[r][15]]);
        G_S(v0, v1, v2, v3, m2, m3);
        
        v1 = _mm_shuffle_epi32(v1, _MM_SHUFFLE(2,1,0,3));
        v2 = _mm_shuffle_epi32(v2, _MM_SHUFFLE(1,0,3,2));
        v3 = _mm_shuffle_epi32(v3, _MM_SHUFFLE(0,3,2,1));
    }

    __m128i h0 = _mm_loadu_si128((__m128i*)&ctx->h[0]);
    __m128i h1 = _mm_loadu_si128((__m128i*)&ctx->h[4]);
    _mm_storeu_si128((__m128i*)&ctx->h[0], _mm_xor_si128(h0, _mm_xor_si128(v0, v2)));
    _mm_storeu_si128((__m128i*)&ctx->h[4], _mm_xor_si128(h1, _mm_xor_si128(v1, v3)));
    // soft_blake2s_compress(ctx, block); for test purposes
}

// --- BLAKE2b AVX2 ---


static const uint64 blake2b_iv[8] = {
	0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
	0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
	0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
	0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
};

__attribute__((target("avx2")))
static void blake2b_compress_avx2(SoftBlake2bContext* ctx, const uint8 block[128]) {
    const uint64* m = (const uint64*)block;

    // 1. Inizializzazione Stato (4 righe da 4 elementi uint64)
    __m256i v0 = _mm256_loadu_si256((__m256i*)&ctx->h[0]); // h0..h3
    __m256i v1 = _mm256_loadu_si256((__m256i*)&ctx->h[4]); // h4..h7
    __m256i v2 = _mm256_setr_epi64x(blake2b_iv[0], blake2b_iv[1], blake2b_iv[2], blake2b_iv[3]);
    __m256i v3 = _mm256_setr_epi64x(blake2b_iv[4] ^ ctx->t[0], blake2b_iv[5] ^ ctx->t[1], 
                                    blake2b_iv[6] ^ ctx->f[0], blake2b_iv[7] ^ ctx->f[1]);

    for (int r = 0; r < 12; r++) {
        // --- COLONNE ---
        __m256i m0 = _mm256_setr_epi64x(m[sigma[r][0]], m[sigma[r][2]], m[sigma[r][4]], m[sigma[r][6]]);
        __m256i m1 = _mm256_setr_epi64x(m[sigma[r][1]], m[sigma[r][3]], m[sigma[r][5]], m[sigma[r][7]]);
        
        // G_AVX2 (v0, v1, v2, v3, m0, m1)
        v0 = _mm256_add_epi64(_mm256_add_epi64(v0, v1), m0);
        v3 = _mm256_xor_si256(v3, v0);
        v3 = _mm256_or_si256(_mm256_srli_epi64(v3, 32), _mm256_slli_epi64(v3, 32)); // ROR 32
        v2 = _mm256_add_epi64(v2, v3);
        v1 = _mm256_xor_si256(v1, v2);
        v1 = _mm256_or_si256(_mm256_srli_epi64(v1, 24), _mm256_slli_epi64(v1, 40)); // ROR 24
        
        v0 = _mm256_add_epi64(_mm256_add_epi64(v0, v1), m1);
        v3 = _mm256_xor_si256(v3, v0);
        v3 = _mm256_or_si256(_mm256_srli_epi64(v3, 16), _mm256_slli_epi64(v3, 48)); // ROR 16
        v2 = _mm256_add_epi64(v2, v3);
        v1 = _mm256_xor_si256(v1, v2);
        v1 = _mm256_or_si256(_mm256_srli_epi64(v1, 63), _mm256_slli_epi64(v1, 1));  // ROR 63

        // --- DIAGONALIZZAZIONE (Shuffling delle righe) ---
        v1 = _mm256_permute4x64_epi64(v1, 0x39); // Ruota di 1 (01 11 10 00)
        v2 = _mm256_permute4x64_epi64(v2, 0x4E); // Ruota di 2 (01 00 11 10)
        v3 = _mm256_permute4x64_epi64(v3, 0x93); // Ruota di 3 (10 01 00 11)

        // --- DIAGONALI ---
        __m256i m2 = _mm256_setr_epi64x(m[sigma[r][8]],  m[sigma[r][10]], m[sigma[r][12]], m[sigma[r][14]]);
        __m256i m3 = _mm256_setr_epi64x(m[sigma[r][9]],  m[sigma[r][11]], m[sigma[r][13]], m[sigma[r][15]]);

        v0 = _mm256_add_epi64(_mm256_add_epi64(v0, v1), m2);
        v3 = _mm256_xor_si256(v3, v0);
        v3 = _mm256_or_si256(_mm256_srli_epi64(v3, 32), _mm256_slli_epi64(v3, 32));
        v2 = _mm256_add_epi64(v2, v3);
        v1 = _mm256_xor_si256(v1, v2);
        v1 = _mm256_or_si256(_mm256_srli_epi64(v1, 24), _mm256_slli_epi64(v1, 40));
        
        v0 = _mm256_add_epi64(_mm256_add_epi64(v0, v1), m3);
        v3 = _mm256_xor_si256(v3, v0);
        v3 = _mm256_or_si256(_mm256_srli_epi64(v3, 16), _mm256_slli_epi64(v3, 48));
        v2 = _mm256_add_epi64(v2, v3);
        v1 = _mm256_xor_si256(v1, v2);
        v1 = _mm256_or_si256(_mm256_srli_epi64(v1, 63), _mm256_slli_epi64(v1, 1));

        // --- UN-DIAGONALIZZAZIONE ---
        v1 = _mm256_permute4x64_epi64(v1, 0x93); 
        v2 = _mm256_permute4x64_epi64(v2, 0x4E);
        v3 = _mm256_permute4x64_epi64(v3, 0x39);
    }

    // FINALIZZAZIONE
    __m256i h0 = _mm256_loadu_si256((__m256i*)&ctx->h[0]);
    __m256i h1 = _mm256_loadu_si256((__m256i*)&ctx->h[4]);
    
    // h = h ^ v_riga0 ^ v_riga2
    _mm256_storeu_si256((__m256i*)&ctx->h[0], _mm256_xor_si256(h0, _mm256_xor_si256(v0, v2)));
    // h = h ^ v_riga1 ^ v_riga3
    _mm256_storeu_si256((__m256i*)&ctx->h[4], _mm256_xor_si256(h1, _mm256_xor_si256(v1, v3)));
}



#define G_SSE41(va, vb, vc, vd, m_low, m_high) \
    do { \
        va = _mm_add_epi64(va, vb); \
        va = _mm_add_epi64(va, m_low); \
        vd = _mm_xor_si128(vd, va); \
        /* Rotazione 32: shuffle 32-bit (scambia hi/lo di ogni 64-bit) */ \
        vd = _mm_shuffle_epi32(vd, _MM_SHUFFLE(2, 3, 0, 1)); \
        vc = _mm_add_epi64(vc, vd); \
        vb = _mm_xor_si128(vb, vc); \
        /* Rotazione 24: shift 64-bit */ \
        vb = _mm_or_si128(_mm_srli_epi64(vb, 24), _mm_slli_epi64(vb, 40)); \
        va = _mm_add_epi64(va, vb); \
        va = _mm_add_epi64(va, m_high); \
        vd = _mm_xor_si128(vd, va); \
        /* Rotazione 16: shift 64-bit */ \
        vd = _mm_or_si128(_mm_srli_epi64(vd, 16), _mm_slli_epi64(vd, 48)); \
        vc = _mm_add_epi64(vc, vd); \
        vb = _mm_xor_si128(vb, vc); \
        /* Rotazione 63: shift 64-bit */ \
        vb = _mm_or_si128(_mm_srli_epi64(vb, 63), _mm_slli_epi64(vb, 1)); \
    } while (0)
//extern "C" void soft_blake2b_compress(SoftBlake2bContext* ctx, const uint8 block[128]);
// --- BLAKE2b SSE4.1 FALLBACK ---
/* BLAKE2b Compression Function - SSE4.1 Optimized
 * * Questa implementazione parallelizza il calcolo di due funzioni G alla volta,
 * mantenendo l'intero stato (16 parole da 64-bit) all'interno degli 8 registri 
 * XMM (r0-r7). 
 *
 * Layout dei registri (ogni registro XMM tiene due uint64):
 * r0: [v1,  v0]   r1: [v3,  v2]  <- Riga 0
 * r2: [v5,  v4]   r3: [v7,  v6]  <- Riga 1
 * r4: [v9,  v8]   r5: [v11, v10] <- Riga 2
 * r6: [v13, v12]  r7: [v15, v14] <- Riga 3
 */
__attribute__((target("ssse3,sse4.1")))
static void blake2b_compress_sse(SoftBlake2bContext* ctx, const uint8 block[128]) {

    // 2. Inizializzazione Stato nei registri
    // r0,r1 = v0..v3 | r2,r3 = v4..v7 | r4,r5 = v8..v11 | r6,r7 = v12..v15
    __m128i r0 = _mm_loadu_si128((__m128i*)&ctx->h[0]);
    __m128i r1 = _mm_loadu_si128((__m128i*)&ctx->h[2]);
    __m128i r2 = _mm_loadu_si128((__m128i*)&ctx->h[4]);
    __m128i r3 = _mm_loadu_si128((__m128i*)&ctx->h[6]);
    
    __m128i r4 = _mm_set_epi64x(blake2b_iv[1], blake2b_iv[0]);
    __m128i r5 = _mm_set_epi64x(blake2b_iv[3], blake2b_iv[2]);
    __m128i r6 = _mm_set_epi64x(blake2b_iv[5] ^ ctx->t[1], blake2b_iv[4] ^ ctx->t[0]);
    __m128i r7 = _mm_set_epi64x(blake2b_iv[7] ^ ctx->f[1], blake2b_iv[6] ^ ctx->f[0]);

    // Usiamo un array di puntatori per accedere ai messaggi m0..m7 tramite indici sigma
    // Nota: m_ext serve per simulare l'accesso m[sigma]
    const uint64_t* m = (const uint64_t*)block;

    for (int r = 0; r < 12; r++) {
        // --- STEP 1: COLONNE ---
        // G0 e G1 processati in parallelo su r0, r2, r4, r6
        G_SSE41(r0, r2, r4, r6, 
                _mm_set_epi64x(m[sigma[r][2]], m[sigma[r][0]]), 
                _mm_set_epi64x(m[sigma[r][3]], m[sigma[r][1]]));
        // G2 e G3 processati in parallelo su r1, r3, r5, r7
        G_SSE41(r1, r3, r5, r7, 
                _mm_set_epi64x(m[sigma[r][6]], m[sigma[r][4]]), 
                _mm_set_epi64x(m[sigma[r][7]], m[sigma[r][5]]));

        // --- STEP 2: DIAGONALIZZAZIONE (Rotazione righe nei registri) ---
        // Per calcolare le diagonali, ruotiamo le righe della matrice di stato.
        // Usiamo _mm_alignr_epi8 (SSSE3) per shiftare i dati tra i registri a 128-bit.
        
        // Riga 1: Rotazione sinistra di 1 elemento (64-bit)
        __m128i t0 = r2;
        r2 = _mm_alignr_epi8(r3, r2, 8); // [r3_low, r2_high]
        r3 = _mm_alignr_epi8(t0, r3, 8); // [r2_low, r3_high]

        // Riga 2: Rotazione di 2 elementi (scambio dei registri r4 <-> r5)
        t0 = r4; r4 = r5; r5 = t0;

        // Riga 3: Rotazione destra di 1 elemento (64-bit)
        t0 = r6;
        r6 = _mm_alignr_epi8(r6, r7, 8);
        r7 = _mm_alignr_epi8(r7, t0, 8);

        // --- STEP 3: CALCOLO DIAGONALI ---
        // G4+G5 e G6+G7 in parallelo
        G_SSE41(r0, r2, r4, r6, 
                _mm_set_epi64x(m[sigma[r][10]], m[sigma[r][8]]), 
                _mm_set_epi64x(m[sigma[r][11]], m[sigma[r][9]]));
        G_SSE41(r1, r3, r5, r7, 
                _mm_set_epi64x(m[sigma[r][14]], m[sigma[r][12]]), 
                _mm_set_epi64x(m[sigma[r][15]], m[sigma[r][13]]));

        // --- STEP 4: UN-DIAGONALIZZAZIONE ---
        // Riportiamo i registri all'ordine originale (colonne) per il prossimo round.
        
        // Riga 1: Inverte rotazione sinistra (ruota destra 64-bit)
        t0 = r2;
        r2 = _mm_alignr_epi8(r2, r3, 8);
        r3 = _mm_alignr_epi8(r3, t0, 8);

        // Riga 2: Inverte scambio (scambia di nuovo r4 <-> r5)
        t0 = r4; r4 = r5; r5 = t0;

        // Riga 3: Inverte rotazione destra (ruota sinistra 64-bit)
        t0 = r6;
        r6 = _mm_alignr_epi8(r7, r6, 8);
        r7 = _mm_alignr_epi8(t0, r7, 8);
    }

    // --- FINALIZZAZIONE ---
    // XOR dello stato finale con l'hash originale (h = h ^ v_low ^ v_high)
    __m128i h0 = _mm_loadu_si128((__m128i*)&ctx->h[0]);
    __m128i h1 = _mm_loadu_si128((__m128i*)&ctx->h[2]);
    __m128i h2 = _mm_loadu_si128((__m128i*)&ctx->h[4]);
    __m128i h3 = _mm_loadu_si128((__m128i*)&ctx->h[6]);

    h0 = _mm_xor_si128(h0, _mm_xor_si128(r0, r4));
    h1 = _mm_xor_si128(h1, _mm_xor_si128(r1, r5));
    h2 = _mm_xor_si128(h2, _mm_xor_si128(r2, r6));
    h3 = _mm_xor_si128(h3, _mm_xor_si128(r3, r7));

    // Store finale dei risultati nel contesto
    _mm_storeu_si128((__m128i*)&ctx->h[0], h0);
    _mm_storeu_si128((__m128i*)&ctx->h[2], h1);
    _mm_storeu_si128((__m128i*)&ctx->h[4], h2);
    _mm_storeu_si128((__m128i*)&ctx->h[6], h3);
}

// --- INTERFACCIA PUBBLICA ---

void hybrid_blake2b_init(SoftBlake2bContext* ctx, size_t outLen) {
    soft_blake2b_init(ctx, outLen);
}

// Verifica i due canarini attorno a fpu_save (vedi soft_blake.h/CRYPTO_AUDIT.md).
static inline void
_blake2b_check_canary(SoftBlake2bContext* ctx)
{
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: SoftBlake2bContext overflow (fpu_save?) "
            "fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
}

void hybrid_blake2b_update(SoftBlake2bContext* ctx, const uint8* in, size_t inLen) {
    uint32 sCaps = BGetStoredCryptoCapabilities();
    const size_t BLOCK = 128;
    const size_t SLICE_SIZE = 4096; // 32 blocchi da 128 byte per ciclo XSAVE/XRSTOR

    // 1. Residuo nel buffer interno. BLAKE2 (a differenza di SHA) deve
    // SEMPRE tenere l'ultimo blocco pieno non compresso finche' non sa se
    // e' davvero l'ultimo (serve il flag di finalizzazione f[0]) -- per
    // questo comprimiamo solo se c'e' GIA' altro input oltre questo blocco.
    if (ctx->buflen > 0) {
        size_t left = BLOCK - ctx->buflen;
        size_t fill = (inLen > left) ? left : inLen;
        memcpy(ctx->buf + ctx->buflen, in, fill);
        ctx->buflen += fill; in += fill; inLen -= fill;

        if (ctx->buflen == BLOCK && inLen > 0) {
            ctx->t[0] += BLOCK; if (ctx->t[0] < BLOCK) ctx->t[1]++;
            cpu_status cpu_state = disable_interrupts();
            if (bcrypto_save_regs(&ctx->fpu_save)) {
                if (sCaps & B_CRYPTO_HW_AVX2) blake2b_compress_avx2(ctx, ctx->buf);
                else blake2b_compress_sse(ctx, ctx->buf);
                bcrypto_restore_regs(&ctx->fpu_save);
                _blake2b_check_canary(ctx);
            }
            restore_interrupts(cpu_state);
            ctx->buflen = 0;
        }
    }

    // 2. TRASFORMAZIONE MASSIVA (Bulk): un solo ciclo XSAVE/XRSTOR ogni
    // SLICE_SIZE byte, come gia' fatto per SHA-1/256/512 Hybrid. Teniamo
    // sempre da parte almeno l'ultimo blocco (vedi nota sopra).
    while (inLen > BLOCK) {
        size_t fullBlocksAvailable = (inLen - 1) / BLOCK;
        size_t maxBlocksPerSlice = SLICE_SIZE / BLOCK;
        size_t blocksInSlice = (fullBlocksAvailable > maxBlocksPerSlice)
            ? maxBlocksPerSlice : fullBlocksAvailable;
        size_t bytesToProcess = blocksInSlice * BLOCK;

        cpu_status cpu_state = disable_interrupts();
        if (bcrypto_save_regs(&ctx->fpu_save)) {
            for (size_t i = 0; i < blocksInSlice; i++) {
                ctx->t[0] += BLOCK; if (ctx->t[0] < BLOCK) ctx->t[1]++;
                if (sCaps & B_CRYPTO_HW_AVX2)
                    blake2b_compress_avx2(ctx, in + (i * BLOCK));
                else
                    blake2b_compress_sse(ctx, in + (i * BLOCK));
            }
            bcrypto_restore_regs(&ctx->fpu_save);
            _blake2b_check_canary(ctx);
        } else {
            restore_interrupts(cpu_state);
            dprintf("BCRYPTO: BLAKE2b Hybrid, impossibile salvare i registri FPU, blocchi persi");
            return;
        }
        restore_interrupts(cpu_state);

        in += bytesToProcess;
        inLen -= bytesToProcess;
    }

    // 3. Il resto (l'ultimo blocco, pieno o parziale) resta nel buffer per
    // un prossimo update() o per finalize().
    if (inLen > 0) {
        memcpy(ctx->buf, in, inLen);
        ctx->buflen = inLen;
    }
}

void hybrid_blake2b_finalize(SoftBlake2bContext* ctx, uint8* out) {
    uint32 sCaps = BGetStoredCryptoCapabilities();
    ctx->t[0] += ctx->buflen;
    if (ctx->t[0] < ctx->buflen) ctx->t[1]++;
    ctx->f[0] = 0xFFFFFFFFFFFFFFFF;
    memset(ctx->buf + ctx->buflen, 0, 128 - ctx->buflen);
    cpu_status cpu_state = disable_interrupts();
    if (bcrypto_save_regs(&ctx->fpu_save)) {
        if (sCaps & B_CRYPTO_HW_AVX2) blake2b_compress_avx2(ctx, ctx->buf);
        else blake2b_compress_sse(ctx, ctx->buf);
        bcrypto_restore_regs(&ctx->fpu_save);
        _blake2b_check_canary(ctx);
    }
    restore_interrupts(cpu_state);
    uint8* p = out;
    for (size_t i = 0; i < (ctx->outlen / 8); i++) {
        uint64_t v = B_HOST_TO_LENDIAN_INT64(ctx->h[i]);
        memcpy(p, &v, 8);
        p += 8;
    }
    
    // Gestione di eventuali byte rimanenti (se outlen non è multiplo di 8)
    size_t remainder = ctx->outlen % 8;
    if (remainder > 0) {
        uint64_t v = B_HOST_TO_LENDIAN_INT64(ctx->h[ctx->outlen / 8]);
        memcpy(p, &v, remainder);
    }
}

void hybrid_blake2s_init(SoftBlake2sContext* ctx, size_t outLen) { soft_blake2s_init(ctx, outLen); }

// Verifica i due canarini attorno a fpu_save (vedi soft_blake.h/CRYPTO_AUDIT.md).
static inline void
_blake2s_check_canary(SoftBlake2sContext* ctx)
{
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: SoftBlake2sContext overflow (fpu_save?) "
            "fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
}

void hybrid_blake2s_update(SoftBlake2sContext* ctx, const uint8* in, size_t inLen) {
    const size_t BLOCK = 64;
    const size_t SLICE_SIZE = 4096; // 64 blocchi da 64 byte per ciclo XSAVE/XRSTOR

    // 1. Residuo nel buffer interno (vedi nota in hybrid_blake2b_update sul
    // perche' BLAKE2 deve sempre tenere l'ultimo blocco per finalize()).
    if (ctx->buflen > 0) {
        size_t left = BLOCK - ctx->buflen;
        size_t fill = (inLen > left) ? left : inLen;
        memcpy(ctx->buf + ctx->buflen, in, fill);
        ctx->buflen += fill; in += fill; inLen -= fill;

        if (ctx->buflen == BLOCK && inLen > 0) {
            ctx->t[0] += BLOCK; if (ctx->t[0] < BLOCK) ctx->t[1]++;
            cpu_status cpu_state = disable_interrupts();
            if (bcrypto_save_regs(&ctx->fpu_save)) {
                blake2s_compress_sse(ctx, ctx->buf);
                bcrypto_restore_regs(&ctx->fpu_save);
                _blake2s_check_canary(ctx);
            }
            restore_interrupts(cpu_state);
            ctx->buflen = 0;
        }
    }

    // 2. TRASFORMAZIONE MASSIVA (Bulk)
    while (inLen > BLOCK) {
        size_t fullBlocksAvailable = (inLen - 1) / BLOCK;
        size_t maxBlocksPerSlice = SLICE_SIZE / BLOCK;
        size_t blocksInSlice = (fullBlocksAvailable > maxBlocksPerSlice)
            ? maxBlocksPerSlice : fullBlocksAvailable;
        size_t bytesToProcess = blocksInSlice * BLOCK;

        cpu_status cpu_state = disable_interrupts();
        if (bcrypto_save_regs(&ctx->fpu_save)) {
            for (size_t i = 0; i < blocksInSlice; i++) {
                ctx->t[0] += BLOCK; if (ctx->t[0] < BLOCK) ctx->t[1]++;
                blake2s_compress_sse(ctx, in + (i * BLOCK));
            }
            bcrypto_restore_regs(&ctx->fpu_save);
            _blake2s_check_canary(ctx);
        } else {
            restore_interrupts(cpu_state);
            dprintf("BCRYPTO: BLAKE2s Hybrid, impossibile salvare i registri FPU, blocchi persi");
            return;
        }
        restore_interrupts(cpu_state);

        in += bytesToProcess;
        inLen -= bytesToProcess;
    }

    // 3. Il resto resta nel buffer per un prossimo update() o per finalize().
    if (inLen > 0) {
        memcpy(ctx->buf, in, inLen);
        ctx->buflen = inLen;
    }
}

void hybrid_blake2s_finalize(SoftBlake2sContext* ctx, uint8* out) {
    ctx->t[0] += ctx->buflen;
    if (ctx->t[0] < ctx->buflen) ctx->t[1]++;
    ctx->f[0] = 0xFFFFFFFF;
    memset(ctx->buf + ctx->buflen, 0, 64 - ctx->buflen);
    cpu_status cpu_state = disable_interrupts();
    if (bcrypto_save_regs(&ctx->fpu_save)) {
        blake2s_compress_sse(ctx, ctx->buf);
        bcrypto_restore_regs(&ctx->fpu_save);
        _blake2s_check_canary(ctx);
    }
    restore_interrupts(cpu_state);
    for (int i = 0; i < 8; i++) {
        ((uint32*)out)[i] = B_HOST_TO_LENDIAN_INT32(ctx->h[i]);
    }
}

/* ---------------------------------------------------
 *       BLAKE3 (SSE4.1) -- riusa la logica dell'albero di Merkle
 *       gia' verificata in soft_blake.cpp (stessa tabella di permutazione
 *       e stessa IV, vedi extern in soft_blake.h), vettorizzando solo
 *       la funzione di compressione a blocco da 64 byte. La G di BLAKE3
 *       e' strutturalmente identica a quella di BLAKE2s (stesse quattro
 *       rotazioni 16/12/8/7), quindi riusiamo G_S/ROT_S gia' definite
 *       sopra per BLAKE2s.
 * --------------------------------------------------- */

__attribute__((target("sse4.1")))
static void
hybrid_blake3_compress_sse(const uint32 cv[8], const uint8 block[64],
    uint32 t, uint32 flags, uint32 block_len, uint32 out[16])
{
    const uint32* m = (const uint32*)block;

    __m128i v0 = _mm_loadu_si128((const __m128i*)&cv[0]);
    __m128i v1 = _mm_loadu_si128((const __m128i*)&cv[4]);
    __m128i v2 = _mm_setr_epi32((int32)blake2s_iv[0], (int32)blake2s_iv[1],
        (int32)blake2s_iv[2], (int32)blake2s_iv[3]);
    // A differenza di BLAKE2s, qui t/block_len/flags entrano "nudi" (senza
    // XOR con l'IV) -- vedi soft_blake3_compress in soft_blake.cpp.
    __m128i v3 = _mm_setr_epi32((int32)t, 0, (int32)block_len, (int32)flags);

    for (int r = 0; r < 7; r++) { // BLAKE3 fa solo 7 round (BLAKE2s ne fa 10)
        const uint8* sched = blake3_msg_schedule[r];

        __m128i m0 = _mm_setr_epi32(m[sched[0]], m[sched[2]], m[sched[4]], m[sched[6]]);
        __m128i m1 = _mm_setr_epi32(m[sched[1]], m[sched[3]], m[sched[5]], m[sched[7]]);
        G_S(v0, v1, v2, v3, m0, m1);

        v1 = _mm_shuffle_epi32(v1, _MM_SHUFFLE(0, 3, 2, 1));
        v2 = _mm_shuffle_epi32(v2, _MM_SHUFFLE(1, 0, 3, 2));
        v3 = _mm_shuffle_epi32(v3, _MM_SHUFFLE(2, 1, 0, 3));

        __m128i m2 = _mm_setr_epi32(m[sched[8]], m[sched[10]], m[sched[12]], m[sched[14]]);
        __m128i m3 = _mm_setr_epi32(m[sched[9]], m[sched[11]], m[sched[13]], m[sched[15]]);
        G_S(v0, v1, v2, v3, m2, m3);

        v1 = _mm_shuffle_epi32(v1, _MM_SHUFFLE(2, 1, 0, 3));
        v2 = _mm_shuffle_epi32(v2, _MM_SHUFFLE(1, 0, 3, 2));
        v3 = _mm_shuffle_epi32(v3, _MM_SHUFFLE(0, 3, 2, 1));
    }

    // out[i] = v[i] ^ v[i+8]; out[i+8] = v[i+8] ^ cv[i] -- cv e' il
    // parametro originale (mai mutato sopra), va ricaricato.
    _mm_storeu_si128((__m128i*)&out[0], _mm_xor_si128(v0, v2));
    _mm_storeu_si128((__m128i*)&out[4], _mm_xor_si128(v1, v3));
    _mm_storeu_si128((__m128i*)&out[8],
        _mm_xor_si128(v2, _mm_loadu_si128((const __m128i*)&cv[0])));
    _mm_storeu_si128((__m128i*)&out[12],
        _mm_xor_si128(v3, _mm_loadu_si128((const __m128i*)&cv[4])));
}

// Porta 1:1 la logica di blake3_compress_chunk (soft_blake.cpp), chiamando
// pero' la compressione SSE4.1 al posto di quella scalare.
static void
hybrid_blake3_compress_chunk(const uint32 cv_in[8], const uint8* chunk,
    size_t chunk_len, uint32 chunk_counter, uint32 flags, uint32 out_cv[8])
{
    uint32 cv[8];
    memcpy(cv, cv_in, 32);
    uint32 chunk_flags = flags | BLAKE3_CHUNK_START;
    size_t bytes_left = chunk_len;
    const uint8* p = chunk;

    while (bytes_left > 64) {
        uint32 out16[16];
        hybrid_blake3_compress_sse(cv, p, chunk_counter, chunk_flags, 64, out16);
        memcpy(cv, out16, 32);
        chunk_flags = flags;
        bytes_left -= 64;
        p += 64;
    }

    uint32 final_flags = chunk_flags | BLAKE3_CHUNK_END;
    uint32 out16[16];
    uint8 last_block[64];
    memset(last_block, 0, 64);
    memcpy(last_block, p, bytes_left);
    hybrid_blake3_compress_sse(cv, last_block, chunk_counter, final_flags,
        (uint32)bytes_left, out16);
    memcpy(out_cv, out16, 32);
}

// Porta 1:1 blake3_push_stack (soft_blake.cpp).
static void
hybrid_blake3_push_stack(SoftBlake3Context* ctx, uint32 cv[8])
{
    uint32 i = 0;
    while (i < 32 && (ctx->stack_depth & (1u << i))) {
        uint32 parent_out[16];
        uint8 block[64];
        memcpy(block, ctx->stack[i], 32);
        memcpy(block + 32, cv, 32);
        hybrid_blake3_compress_sse(blake2s_iv, block, 0, BLAKE3_PARENT, 64, parent_out);
        memcpy(cv, parent_out, 32);
        i++;
    }
    if (i < 32) {
        memcpy(ctx->stack[i], cv, 32);
        ctx->stack_depth++;
    }
}

// Verifica i due canarini attorno a fpu_save (vedi soft_blake.h/CRYPTO_AUDIT.md).
static inline void
_blake3_check_canary(SoftBlake3Context* ctx)
{
    if (ctx->fpu_guard != BCRYPTO_FPU_CANARY || ctx->canary != BCRYPTO_FPU_CANARY) {
        panic("BCRYPTO: SoftBlake3Context overflow (fpu_save?) "
            "fpu_guard=0x%08x canary=0x%08x ctx=%p",
            ctx->fpu_guard, ctx->canary, ctx);
    }
}

void hybrid_blake3_init(SoftBlake3Context* ctx) {
    // Stessa inizializzazione IV/flag/canarini del motore Software -- non
    // c'e' nulla di SIMD-specifico da fare qui.
    soft_blake3_init(ctx);
}

void hybrid_blake3_update(SoftBlake3Context* ctx, const uint8* in, size_t inlen) {
    while (inlen > 0) {
        if (ctx->buflen == BLAKE3_CHUNK_SIZE) {
            uint32 chunk_cv[8];
            cpu_status cpu_state = disable_interrupts();
            if (bcrypto_save_regs(&ctx->fpu_save)) {
                // Un solo ciclo XSAVE/XRSTOR per l'intero chunk (fino a 16
                // compressioni da 64 byte) PIU' l'eventuale merge nello
                // stack di Merkle -- stessa logica di batching gia' usata
                // per BLAKE2b/2s Hybrid (vedi SLICE_SIZE sopra).
                hybrid_blake3_compress_chunk(ctx->h, ctx->buf, BLAKE3_CHUNK_SIZE,
                    ctx->t[0], ctx->flags, chunk_cv);
                hybrid_blake3_push_stack(ctx, chunk_cv);
                bcrypto_restore_regs(&ctx->fpu_save);
                _blake3_check_canary(ctx);
            } else {
                restore_interrupts(cpu_state);
                dprintf("BCRYPTO: BLAKE3 Hybrid, impossibile salvare i registri FPU, chunk perso");
                return;
            }
            restore_interrupts(cpu_state);
            ctx->t[0]++;
            ctx->buflen = 0;
        }

        size_t want = BLAKE3_CHUNK_SIZE - ctx->buflen;
        size_t take = (inlen < want) ? inlen : want;
        memcpy(ctx->buf + ctx->buflen, in, take);
        ctx->buflen += take;
        in += take;
        inlen -= take;
    }
}

void hybrid_blake3_finalize(SoftBlake3Context* ctx, uint8* out, size_t outlen) {
    uint32 current_cv[8];
    uint32 out16[16];
    bool isRoot = (ctx->stack_depth == 0);

    cpu_status cpu_state = disable_interrupts();
    if (!bcrypto_save_regs(&ctx->fpu_save)) {
        restore_interrupts(cpu_state);
        dprintf("BCRYPTO: BLAKE3 Hybrid, impossibile salvare i registri FPU in finalize");
        memset(out, 0, outlen);
        return;
    }

    // Stessa logica di soft_blake3_finalize (vedi commenti li' per il
    // perche' dei bug #1/#3 originali): comprimiamo l'ultimo chunk a
    // blocchi da 64 byte, poi risaliamo l'albero di Merkle scorrendo tutti
    // i bit settati di stack_depth dal piu' basso al piu' alto.
    {
        const uint8* p = ctx->buf;
        size_t bytes_left = ctx->buflen;
        uint32 cv[8];
        memcpy(cv, ctx->h, 32);
        uint32 chunk_flags = ctx->flags | BLAKE3_CHUNK_START;

        while (bytes_left > 64) {
            hybrid_blake3_compress_sse(cv, p, ctx->t[0], chunk_flags, 64, out16);
            memcpy(cv, out16, 32);
            chunk_flags = ctx->flags;
            bytes_left -= 64;
            p += 64;
        }

        uint32 final_flags = chunk_flags | BLAKE3_CHUNK_END;
        if (isRoot) final_flags |= BLAKE3_ROOT;

        uint8 last_block[64];
        memset(last_block, 0, 64);
        memcpy(last_block, p, bytes_left);
        hybrid_blake3_compress_sse(cv, last_block, ctx->t[0], final_flags,
            (uint32)bytes_left, out16);
    }

    if (!isRoot) {
        memcpy(current_cv, out16, 32);

        uint32 highestSetBit = 0;
        for (uint32 j = 0; j < 32; j++) {
            if (ctx->stack_depth & (1u << j)) highestSetBit = j;
        }
        for (uint32 i = 0; i < 32; i++) {
            if (!(ctx->stack_depth & (1u << i))) continue;
            uint8 block[64];
            memcpy(block, ctx->stack[i], 32);
            memcpy(block + 32, current_cv, 32);

            uint32 parent_flags = BLAKE3_PARENT;
            bool isLastMerge = (i == highestSetBit);
            if (isLastMerge) parent_flags |= BLAKE3_ROOT;

            if (isLastMerge) {
                hybrid_blake3_compress_sse(blake2s_iv, block, 0, parent_flags, 64, out16);
            } else {
                uint32 temp_out[16];
                hybrid_blake3_compress_sse(blake2s_iv, block, 0, parent_flags, 64, temp_out);
                memcpy(current_cv, temp_out, 32);
            }
        }
        ctx->stack_depth = 0;
    }

    bcrypto_restore_regs(&ctx->fpu_save);
    _blake3_check_canary(ctx);
    restore_interrupts(cpu_state);

    size_t words_to_copy = outlen / 4;
    for (size_t i = 0; i < words_to_copy; i++) {
        out[i * 4 + 0] = (uint8)(out16[i] >> 0);
        out[i * 4 + 1] = (uint8)(out16[i] >> 8);
        out[i * 4 + 2] = (uint8)(out16[i] >> 16);
        out[i * 4 + 3] = (uint8)(out16[i] >> 24);
    }
}
