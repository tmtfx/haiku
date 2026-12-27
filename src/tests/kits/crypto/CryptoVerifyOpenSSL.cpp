/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * Verifica cifratura/decifratura di BCrypto contro OpenSSL come oracolo
 * indipendente (libreria reale, collegata via EVP -- non vettori a memoria),
 * per ogni combinazione algoritmo/modalita'/motore che il driver supporta:
 * AES ECB/CBC/CTR/GCM in Software e AES-NI (128/192/256 bit), ChaCha20 in
 * Software. Non esiste una variante "Hybrid" per i cifrari a blocco (a
 * differenza dei digest SHA/BLAKE2): per AES l'accelerazione hardware *e'*
 * AES-NI stesso, non c'e' una via di mezzo SIMD-ma-non-AES-NI significativa
 * da implementare.
 *
 * Un test isolato per combinazione algoritmo/modalita'/motore (stesso motivo
 * di ExtensiveTest.cpp: evitare di mescolare motori diversi nello stesso
 * processo finche' la causa della corruzione dell'heap del kernel non e'
 * isolata con certezza). Ogni test itera internamente su piu' dimensioni di
 * chiave e di dati (inclusi i casi limite: vuoto, un byte, esattamente un
 * blocco, un blocco+1, molti blocchi).
 */
#include <stdio.h>
#include <string.h>
#include <crypto/BCrypto.h>
#include <crypto/BCryptoDefs.h>
#include <openssl/evp.h>

static int gTotal = 0;
static int gPassed = 0;

static void report(const char* label, bool ok) {
    gTotal++;
    if (ok) gPassed++;
    printf("  [%s] %s\n", ok ? "OK  " : "FAIL", label);
}

// Riempimento deterministico ma non banale (non tutto zero/uguale), per non
// mascherare bug che si manifestano solo con dati "veri" -- stessa lezione
// imparata con il bug #2 di BLAKE3 in questa sessione.
static void fill_pattern(uint8* buf, size_t len, uint32 seed) {
    for (size_t i = 0; i < len; i++)
        buf[i] = (uint8)(((i * 2654435761u) >> 7) + seed + i * 31);
}

/* ===================== Oracolo OpenSSL (EVP) ===================== */

static bool
openssl_crypt(const EVP_CIPHER* cipher, bool encrypt,
    const uint8* key, const uint8* iv, const uint8* in, size_t inLen, uint8* out)
{
    if (!cipher) return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    bool ok = EVP_CipherInit_ex(ctx, cipher, NULL, key, iv, encrypt ? 1 : 0) == 1;
    if (ok) EVP_CIPHER_CTX_set_padding(ctx, 0);
    int len = 0;
    if (ok && inLen > 0)
        ok = EVP_CipherUpdate(ctx, out, &len, in, (int)inLen) == 1;
    int finalLen = 0;
    if (ok)
        ok = EVP_CipherFinal_ex(ctx, out + len, &finalLen) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

// encrypt: tag e' output. decrypt: tag e' input (verificato internamente,
// EVP_CipherFinal_ex fallisce se non combacia).
static bool
openssl_gcm(bool encrypt, const EVP_CIPHER* cipher,
    const uint8* key, const uint8* iv, size_t ivLen,
    const uint8* aad, size_t aadLen,
    const uint8* in, size_t inLen, uint8* out, uint8* tag)
{
    if (!cipher) return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    bool ok = EVP_CipherInit_ex(ctx, cipher, NULL, NULL, NULL, encrypt ? 1 : 0) == 1;
    if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)ivLen, NULL) == 1;
    if (ok) ok = EVP_CipherInit_ex(ctx, NULL, NULL, key, iv, encrypt ? 1 : 0) == 1;

    int len = 0;
    if (ok && aadLen > 0)
        ok = EVP_CipherUpdate(ctx, NULL, &len, aad, (int)aadLen) == 1;

    if (ok && !encrypt)
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, (void*)tag) == 1;

    if (ok && inLen > 0)
        ok = EVP_CipherUpdate(ctx, out, &len, in, (int)inLen) == 1;

    int finalLen = 0;
    bool finalOk = ok && EVP_CipherFinal_ex(ctx, out + len, &finalLen) == 1;

    if (ok && encrypt)
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag);

    EVP_CIPHER_CTX_free(ctx);
    return encrypt ? ok : finalOk;
}

static const EVP_CIPHER*
aes_cipher_for(BCryptoMode mode, size_t keyLen)
{
    switch (mode) {
        case B_CRYPTO_MODE_ECB:
            if (keyLen == 16) return EVP_aes_128_ecb();
            if (keyLen == 24) return EVP_aes_192_ecb();
            if (keyLen == 32) return EVP_aes_256_ecb();
            break;
        case B_CRYPTO_MODE_CBC:
            if (keyLen == 16) return EVP_aes_128_cbc();
            if (keyLen == 24) return EVP_aes_192_cbc();
            if (keyLen == 32) return EVP_aes_256_cbc();
            break;
        case B_CRYPTO_MODE_CTR:
            if (keyLen == 16) return EVP_aes_128_ctr();
            if (keyLen == 24) return EVP_aes_192_ctr();
            if (keyLen == 32) return EVP_aes_256_ctr();
            break;
        default:
            break;
    }
    return NULL;
}

static const EVP_CIPHER*
aes_gcm_cipher_for(size_t keyLen)
{
    if (keyLen == 16) return EVP_aes_128_gcm();
    if (keyLen == 24) return EVP_aes_192_gcm();
    if (keyLen == 32) return EVP_aes_256_gcm();
    return NULL;
}

/* ===================== Wrapper BCrypto ===================== */

static bool
bcrypto_crypt(BCryptoMode mode, const char* engine, bool encrypt,
    uint8* key, size_t keyLen, const uint8* iv, size_t ivLen,
    const uint8* in, size_t inLen, uint8* out)
{
    BCrypto::SetForcedEngine(engine);
    BCrypto crypto;
    crypto.SetAlgorithm(B_CRYPTO_AES);
    crypto.SetMode(mode);
    crypto.SetPadding(false, B_CRYPTO_PADDING_NONE);
    if (crypto.InitCheck() != B_OK) {
        BCrypto::SetForcedEngine(NULL);
        return false;
    }
    uint8 ivCopy[16];
    memcpy(ivCopy, iv, ivLen);
    ssize_t r = encrypt
        ? crypto.Encrypt(key, keyLen, ivCopy, ivLen, in, inLen, out, inLen)
        : crypto.Decrypt(key, keyLen, ivCopy, ivLen, in, inLen, out, inLen);
    BCrypto::SetForcedEngine(NULL);
    return r == (ssize_t)inLen;
}

static bool
bcrypto_gcm(const char* engine, bool encrypt,
    uint8* key, size_t keyLen, const uint8* iv, size_t ivLen,
    const uint8* aad, size_t aadLen,
    const uint8* in, size_t inLen, uint8* out, uint8* tag)
{
    BCrypto::SetForcedEngine(engine);
    BCrypto crypto;
    crypto.SetAlgorithm(B_CRYPTO_AES);
    crypto.SetMode(B_CRYPTO_MODE_GCM);
    crypto.SetPadding(false, B_CRYPTO_PADDING_NONE);
    if (crypto.InitCheck() != B_OK) {
        BCrypto::SetForcedEngine(NULL);
        return false;
    }
    uint8 ivCopy[12];
    memcpy(ivCopy, iv, ivLen);
    ssize_t r = encrypt
        ? crypto.Encrypt(key, keyLen, ivCopy, ivLen, in, inLen, out, tag, aad, aadLen)
        : crypto.Decrypt(key, keyLen, ivCopy, ivLen, in, inLen, out, tag, aad, aadLen);
    BCrypto::SetForcedEngine(NULL);
    return r == (ssize_t)inLen;
}

static bool
bcrypto_chacha20(const char* engine, bool encrypt,
    uint8* key, const uint8* iv, const uint8* in, size_t inLen, uint8* out)
{
    BCrypto::SetForcedEngine(engine);
    BCrypto crypto;
    crypto.SetAlgorithm(B_CRYPTO_CHACHA20);
    crypto.SetMode(B_CRYPTO_MODE_ANY);
    crypto.SetPadding(false);
    if (crypto.InitCheck() != B_OK) {
        BCrypto::SetForcedEngine(NULL);
        return false;
    }
    uint8 ivCopy[16];
    memcpy(ivCopy, iv, 16);
    ssize_t r = encrypt
        ? crypto.Encrypt(key, 32, ivCopy, 16, in, inLen, out, inLen)
        : crypto.Decrypt(key, 32, ivCopy, 16, in, inLen, out, inLen);
    BCrypto::SetForcedEngine(NULL);
    return r == (ssize_t)inLen;
}

/* ===================== Casi di test ===================== */

static void
test_block_mode(BCryptoMode mode, const char* modeName, const char* engine,
    size_t keyLen, size_t dataLen)
{
    uint8 key[32], iv[16], pt[1024], ctOssl[1024], ctBc[1024], decBc[1024];
    fill_pattern(key, keyLen, 0xA5 + (uint32)(keyLen + dataLen));
    fill_pattern(iv, 16, 0x3C + (uint32)keyLen);
    fill_pattern(pt, dataLen, 0x7E + (uint32)dataLen);

    const EVP_CIPHER* cipher = aes_cipher_for(mode, keyLen);

    uint8 ivOssl[16];
    memcpy(ivOssl, iv, 16);
    bool osslOk = openssl_crypt(cipher, true, key, ivOssl, pt, dataLen, ctOssl);

    bool bcOk = bcrypto_crypt(mode, engine, true, key, keyLen, iv, 16, pt, dataLen, ctBc);

    char label[160];
    snprintf(label, sizeof(label),
        "AES-%zu %s cifratura (%zu byte) == OpenSSL (motore: %s)",
        keyLen * 8, modeName, dataLen, engine);
    report(label, osslOk && bcOk && (dataLen == 0 || memcmp(ctOssl, ctBc, dataLen) == 0));

    bool decOk = bcrypto_crypt(mode, engine, false, key, keyLen, iv, 16, ctOssl, dataLen, decBc);
    snprintf(label, sizeof(label),
        "AES-%zu %s decifratura (%zu byte) di ciphertext OpenSSL (motore: %s)",
        keyLen * 8, modeName, dataLen, engine);
    report(label, decOk && (dataLen == 0 || memcmp(decBc, pt, dataLen) == 0));
}

static void
test_gcm_mode(const char* engine, size_t keyLen, size_t ptLen, size_t aadLen)
{
    uint8 key[32], iv[12], pt[1024], aad[256];
    fill_pattern(key, keyLen, 0x11 + (uint32)(keyLen + ptLen + aadLen));
    fill_pattern(iv, 12, 0x22 + (uint32)keyLen);
    fill_pattern(pt, ptLen, 0x33 + (uint32)ptLen);
    fill_pattern(aad, aadLen, 0x44 + (uint32)aadLen);

    const EVP_CIPHER* cipher = aes_gcm_cipher_for(keyLen);

    uint8 ctOssl[1024], tagOssl[16];
    uint8 ivOssl[12];
    memcpy(ivOssl, iv, 12);
    bool osslOk = openssl_gcm(true, cipher, key, ivOssl, 12, aad, aadLen, pt, ptLen, ctOssl, tagOssl);

    uint8 ctBc[1024], tagBc[16];
    bool bcOk = bcrypto_gcm(engine, true, key, keyLen, iv, 12, aad, aadLen, pt, ptLen, ctBc, tagBc);

    char label[180];
    snprintf(label, sizeof(label),
        "AES-%zu GCM cifratura (pt=%zu aad=%zu) ciphertext == OpenSSL (motore: %s)",
        keyLen * 8, ptLen, aadLen, engine);
    report(label, osslOk && bcOk && (ptLen == 0 || memcmp(ctOssl, ctBc, ptLen) == 0));

    snprintf(label, sizeof(label),
        "AES-%zu GCM cifratura (pt=%zu aad=%zu) tag == OpenSSL (motore: %s)",
        keyLen * 8, ptLen, aadLen, engine);
    report(label, osslOk && bcOk && memcmp(tagOssl, tagBc, 16) == 0);

    uint8 decBc[1024];
    bool decOk = bcrypto_gcm(engine, false, key, keyLen, iv, 12, aad, aadLen, ctOssl, ptLen, decBc, tagOssl);
    snprintf(label, sizeof(label),
        "AES-%zu GCM decifratura (pt=%zu aad=%zu) con tag OpenSSL (motore: %s)",
        keyLen * 8, ptLen, aadLen, engine);
    report(label, decOk && (ptLen == 0 || memcmp(decBc, pt, ptLen) == 0));

    // Manomissione del tag: la decifratura deve essere rifiutata.
    uint8 badTag[16];
    memcpy(badTag, tagOssl, 16);
    badTag[0] ^= 0x01;
    ssize_t tamperResult;
    {
        BCrypto::SetForcedEngine(engine);
        BCrypto crypto;
        crypto.SetAlgorithm(B_CRYPTO_AES);
        crypto.SetMode(B_CRYPTO_MODE_GCM);
        crypto.SetPadding(false, B_CRYPTO_PADDING_NONE);
        uint8 ivCopy[12];
        memcpy(ivCopy, iv, 12);
        tamperResult = crypto.Decrypt(key, keyLen, ivCopy, 12, ctOssl, ptLen, decBc, badTag, aad, aadLen);
        BCrypto::SetForcedEngine(NULL);
    }
    snprintf(label, sizeof(label),
        "AES-%zu GCM tag manomesso correttamente rifiutato (motore: %s)",
        keyLen * 8, engine);
    report(label, tamperResult == B_BAD_DATA);
}

// Solo cifratura GCM, nessuna chiamata a Decrypt -- usata per isolare se un
// crash (es. SMAP) capita in cifratura, decifratura, o entrambe.
static void
test_gcm_encrypt_only(const char* engine, size_t keyLen, size_t ptLen, size_t aadLen)
{
    uint8 key[32], iv[12], pt[1024], aad[256];
    fill_pattern(key, keyLen, 0x11 + (uint32)(keyLen + ptLen + aadLen));
    fill_pattern(iv, 12, 0x22 + (uint32)keyLen);
    fill_pattern(pt, ptLen, 0x33 + (uint32)ptLen);
    fill_pattern(aad, aadLen, 0x44 + (uint32)aadLen);

    const EVP_CIPHER* cipher = aes_gcm_cipher_for(keyLen);

    uint8 ctOssl[1024], tagOssl[16];
    uint8 ivOssl[12];
    memcpy(ivOssl, iv, 12);
    bool osslOk = openssl_gcm(true, cipher, key, ivOssl, 12, aad, aadLen, pt, ptLen, ctOssl, tagOssl);

    uint8 ctBc[1024], tagBc[16];
    bool bcOk = bcrypto_gcm(engine, true, key, keyLen, iv, 12, aad, aadLen, pt, ptLen, ctBc, tagBc);

    char label[180];
    snprintf(label, sizeof(label),
        "AES-%zu GCM cifratura (pt=%zu aad=%zu) ciphertext == OpenSSL (motore: %s)",
        keyLen * 8, ptLen, aadLen, engine);
    report(label, osslOk && bcOk && (ptLen == 0 || memcmp(ctOssl, ctBc, ptLen) == 0));

    snprintf(label, sizeof(label),
        "AES-%zu GCM cifratura (pt=%zu aad=%zu) tag == OpenSSL (motore: %s)",
        keyLen * 8, ptLen, aadLen, engine);
    report(label, osslOk && bcOk && memcmp(tagOssl, tagBc, 16) == 0);
}

static void
test_chacha20_case(const char* engine, size_t dataLen)
{
    uint8 key[32], iv[16], pt[1024], ctOssl[1024], ctBc[1024], decBc[1024];
    fill_pattern(key, 32, 0x55 + (uint32)dataLen);
    fill_pattern(iv, 16, 0x66 + (uint32)dataLen);
    fill_pattern(pt, dataLen, 0x77 + (uint32)dataLen);

    uint8 ivOssl[16];
    memcpy(ivOssl, iv, 16);
    bool osslOk = openssl_crypt(EVP_chacha20(), true, key, ivOssl, pt, dataLen, ctOssl);

    bool bcOk = bcrypto_chacha20(engine, true, key, iv, pt, dataLen, ctBc);

    char label[160];
    snprintf(label, sizeof(label), "ChaCha20 cifratura (%zu byte) == OpenSSL (motore: %s)", dataLen, engine);
    report(label, osslOk && bcOk && (dataLen == 0 || memcmp(ctOssl, ctBc, dataLen) == 0));

    bool decOk = bcrypto_chacha20(engine, false, key, iv, ctOssl, dataLen, decBc);
    snprintf(label, sizeof(label), "ChaCha20 decifratura (%zu byte) di ciphertext OpenSSL (motore: %s)", dataLen, engine);
    report(label, decOk && (dataLen == 0 || memcmp(decBc, pt, dataLen) == 0));
}

/* ===================== Dispatcher ===================== */

static const size_t kAesKeyLens[] = { 16, 24, 32 };
static const size_t kBlockLens[] = { 16, 32, 160 }; // multipli di 16 (no padding)
static const size_t kStreamLens[] = { 0, 1, 15, 16, 17, 100, 1000 };
static const size_t kAadLens[] = { 0, 1, 20, 100 };

static void
run(const char* name)
{
    BCryptoMode mode = B_CRYPTO_MODE_ANY;
    const char* modeName = NULL;
    const char* engine = NULL;

    if (!strcmp(name, "verify-aes-ecb-software")) { mode = B_CRYPTO_MODE_ECB; modeName = "ECB"; engine = "Software"; }
    else if (!strcmp(name, "verify-aes-ecb-aesni")) { mode = B_CRYPTO_MODE_ECB; modeName = "ECB"; engine = "AES-NI"; }
    else if (!strcmp(name, "verify-aes-cbc-software")) { mode = B_CRYPTO_MODE_CBC; modeName = "CBC"; engine = "Software"; }
    else if (!strcmp(name, "verify-aes-cbc-aesni")) { mode = B_CRYPTO_MODE_CBC; modeName = "CBC"; engine = "AES-NI"; }
    else if (!strcmp(name, "verify-aes-ctr-software")) { mode = B_CRYPTO_MODE_CTR; modeName = "CTR"; engine = "Software"; }
    else if (!strcmp(name, "verify-aes-ctr-aesni")) { mode = B_CRYPTO_MODE_CTR; modeName = "CTR"; engine = "AES-NI"; }
    else if (!strcmp(name, "verify-aes-gcm-software")) { engine = "Software"; }
    else if (!strcmp(name, "verify-aes-gcm-aesni")) { engine = "AES-NI"; }
    else if (!strcmp(name, "verify-aes-gcm-aesni-encrypt-only")) { engine = "AES-NI"; }
    else if (!strcmp(name, "verify-chacha20-software")) { engine = "Software"; }
    else {
        printf("Test sconosciuto: %s\n", name);
        return;
    }

    if (!strcmp(name, "verify-aes-gcm-aesni-encrypt-only")) {
        for (size_t keyLen : kAesKeyLens) {
            for (size_t ptLen : kStreamLens) {
                for (size_t aadLen : kAadLens)
                    test_gcm_encrypt_only(engine, keyLen, ptLen, aadLen);
            }
        }
        return;
    }

    if (!strcmp(name, "verify-chacha20-software")) {
        for (size_t len : kStreamLens)
            test_chacha20_case(engine, len);
        return;
    }

    if (!strncmp(name, "verify-aes-gcm", 14)) {
        for (size_t keyLen : kAesKeyLens) {
            for (size_t ptLen : kStreamLens) {
                for (size_t aadLen : kAadLens)
                    test_gcm_mode(engine, keyLen, ptLen, aadLen);
            }
        }
        return;
    }

    // ECB/CBC/CTR
    bool blockAligned = (mode == B_CRYPTO_MODE_ECB || mode == B_CRYPTO_MODE_CBC);
    for (size_t keyLen : kAesKeyLens) {
        if (blockAligned) {
            for (size_t len : kBlockLens)
                test_block_mode(mode, modeName, engine, keyLen, len);
        } else {
            for (size_t len : kStreamLens)
                test_block_mode(mode, modeName, engine, keyLen, len);
        }
    }
}

static const char* kAllTests[] = {
    "verify-aes-ecb-software", "verify-aes-ecb-aesni",
    "verify-aes-cbc-software", "verify-aes-cbc-aesni",
    "verify-aes-ctr-software", "verify-aes-ctr-aesni",
    "verify-aes-gcm-software", "verify-aes-gcm-aesni",
    "verify-chacha20-software",
};

int main(int argc, char** argv)
{
    if (argc < 2) {
        printf("Uso: %s <nome-test | list | all-in-one-process>\n", argv[0]);
        printf("\"list\" per l'elenco dei test singoli.\n");
        printf("\"all-in-one-process\" esegue tutto in un solo processo (usare con cautela: vedi\n");
        printf("CRYPTO_AUDIT.md sulla corruzione dell'heap non ancora isolata con certezza).\n");
        return 1;
    }

    if (!strcmp(argv[1], "list")) {
        for (const char* n : kAllTests) printf("%s\n", n);
        return 0;
    }

    printf("=== Verifica OpenSSL: %s ===\n\n", argv[1]);

    if (!strcmp(argv[1], "all-in-one-process")) {
        for (const char* n : kAllTests) run(n);
    } else {
        run(argv[1]);
    }

    printf("\n=== RISULTATO: %d/%d test passati ===\n", gPassed, gTotal);
    return (gPassed == gTotal) ? 0 : 1;
}
