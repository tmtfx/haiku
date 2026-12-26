/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * Test estesi su tutti i moduli/motori registrati (PadLock escluso, non
 * presente su questo hardware comunque). Usa BCrypto::SetForcedEngine per
 * isolare ogni motore invece di affidarsi a quale vince per priorità.
 * Vettori: FIPS 180-4 (SHA1/224/256/384/512), RFC 7693 (BLAKE2b/2s),
 * NIST SP800-38A F.2.2/F.5.1 (AES-128 CBC/CTR), un vettore AES-128-GCM con
 * AAD generato con OpenSSL (oracolo indipendente, non a memoria) per
 * verificare in particolare il bug AAD già trovato e corretto in SoftCrypto.
 */
#include <stdio.h>
#include <string.h>
#include <string>
#include <crypto/BCrypto.h>

static int gTotal = 0;
static int gPassed = 0;

static void hexToBytes(const char* hex, uint8* out, size_t outLen) {
    for (size_t i = 0; i < outLen; i++) {
        unsigned int byte;
        sscanf(hex + i * 2, "%2x", &byte);
        out[i] = (uint8)byte;
    }
}

static void bytesToHex(const uint8* in, size_t len, char* out) {
    for (size_t i = 0; i < len; i++) sprintf(out + i * 2, "%02x", in[i]);
    out[len * 2] = 0;
}

static void report(const char* label, const char* engine, bool ok) {
    gTotal++;
    if (ok) gPassed++;
    printf("  [%s] %s (motore: %s)\n", ok ? "OK  " : "FAIL", label, engine);
}

// --- DIGEST ---
static void test_digest(BCryptoAlgorithmID algo, const char* algoName,
    const char* engineSubstr, const char* input, const char* expectedHex)
{
    BCrypto::SetForcedEngine(engineSubstr);
    BCrypto crypto;
    if (crypto.InitCheck() != B_OK) {
        report((std::string(algoName) + " init").c_str(), engineSubstr, false);
        BCrypto::SetForcedEngine(NULL);
        return;
    }
    size_t hLen = crypto.GetHashLength(algo);
    uint8 digest[64];
    status_t st = crypto.Digest(algo, input, strlen(input), digest);
    bool ok = false;
    char got[129] = {0};
    if (st == B_OK) {
        bytesToHex(digest, hLen, got);
        ok = strcmp(got, expectedHex) == 0;
    }
    char label[160];
    if (st == B_OK)
        snprintf(label, sizeof(label), "%s(\"%s\") = %s", algoName, input, got);
    else
        snprintf(label, sizeof(label), "%s(\"%s\") ERRORE: st=%d (%s)", algoName, input, (int)st, strerror(st));
    report(label, engineSubstr, ok);
    BCrypto::SetForcedEngine(NULL);
}

// --- AES CBC/CTR (vettori NIST SP800-38A, nessun padding) ---
static void test_aes_blockmode(BCryptoMode mode, const char* modeName, const char* engineSubstr,
    const char* keyHex, const char* ivHex, const char* ptHex, const char* ctHex, size_t dataLen)
{
    BCrypto::SetForcedEngine(engineSubstr);
    BCrypto crypto;
    crypto.SetAlgorithm(B_CRYPTO_AES);
    crypto.SetMode(mode);
    crypto.SetPadding(false, B_CRYPTO_PADDING_NONE);

    if (crypto.InitCheck() != B_OK) {
        report((std::string("AES-") + modeName + " init").c_str(), engineSubstr, false);
        BCrypto::SetForcedEngine(NULL);
        return;
    }

    size_t keyLen = strlen(keyHex) / 2;
    uint8 key[32], iv[16], pt[64], expectedCt[64], out[64];
    hexToBytes(keyHex, key, keyLen);
    hexToBytes(ivHex, iv, 16);
    hexToBytes(ptHex, pt, dataLen);
    hexToBytes(ctHex, expectedCt, dataLen);

    uint8 ivEnc[16];
    memcpy(ivEnc, iv, 16);
    ssize_t encResult = crypto.Encrypt(key, keyLen, ivEnc, 16, pt, dataLen, out, dataLen);
    bool encOk = encResult == (ssize_t)dataLen && memcmp(out, expectedCt, dataLen) == 0;
    char label1[64];
    snprintf(label1, sizeof(label1), "AES-%zu %s cifratura == vettore NIST", keyLen * 8, modeName);
    report(label1, engineSubstr, encOk);

    uint8 ivDec[16], decOut[64];
    memcpy(ivDec, iv, 16);
    ssize_t decResult = crypto.Decrypt(key, keyLen, ivDec, 16, expectedCt, dataLen, decOut, dataLen);
    bool decOk = decResult == (ssize_t)dataLen && memcmp(decOut, pt, dataLen) == 0;
    char label2[64];
    snprintf(label2, sizeof(label2), "AES-%zu %s decifratura == plaintext NIST", keyLen * 8, modeName);
    report(label2, engineSubstr, decOk);

    BCrypto::SetForcedEngine(NULL);
}

// --- AES-GCM oneshot con AAD (oracolo OpenSSL) ---
static void test_gcm(const char* engineSubstr)
{
    BCrypto::SetForcedEngine(engineSubstr);
    BCrypto crypto;
    crypto.SetAlgorithm(B_CRYPTO_AES);
    crypto.SetMode(B_CRYPTO_MODE_GCM);
    crypto.SetPadding(false, B_CRYPTO_PADDING_NONE);

    if (crypto.InitCheck() != B_OK) {
        report("GCM init", engineSubstr, false);
        BCrypto::SetForcedEngine(NULL);
        return;
    }

    uint8 key[16];
    hexToBytes("000102030405060708090a0b0c0d0e0f", key, 16);
    uint8 iv[12];
    hexToBytes("000000000000000000000001", iv, 12);
    const char* plaintext = "Haiku BCrypto extensive test - AES-GCM with AAD data.";
    const char* aad = "additional authenticated data for Haiku crypto test";
    size_t ptLen = strlen(plaintext);
    size_t aadLen = strlen(aad);

    uint8 expectedCt[64], expectedTag[16];
    hexToBytes("f2b4c608b8c9886d3c3d34884c856b5ca8d207489e2162f7cab56abe0aff85730cf09b907c4f9ccc281722e5ce1d152a3d775bfbf9", expectedCt, ptLen);
    hexToBytes("786f41b106843d242e533d2f98946a0a", expectedTag, 16);

    uint8 ciphertext[64], tag[16];
    uint8 ivEnc[12];
    memcpy(ivEnc, iv, 12);
    ssize_t encResult = crypto.Encrypt(key, 16, ivEnc, 12, plaintext, ptLen, ciphertext, tag, aad, aadLen);
    bool ctOk = encResult == (ssize_t)ptLen && memcmp(ciphertext, expectedCt, ptLen) == 0;
    bool tagOk = memcmp(tag, expectedTag, 16) == 0;
    report("GCM+AAD cifratura: ciphertext == oracolo OpenSSL", engineSubstr, ctOk);
    report("GCM+AAD cifratura: tag == oracolo OpenSSL", engineSubstr, tagOk);

    uint8 decrypted[64];
    uint8 ivDec[12];
    memcpy(ivDec, iv, 12);
    ssize_t decResult = crypto.Decrypt(key, 16, ivDec, 12, expectedCt, ptLen, decrypted, expectedTag, aad, aadLen);
    bool decOk = decResult == (ssize_t)ptLen && memcmp(decrypted, plaintext, ptLen) == 0;
    report("GCM+AAD decifratura con tag/AAD dell'oracolo", engineSubstr, decOk);

    // Manomissione dell'AAD: deve essere rifiutata (verifica che l'AAD sia
    // davvero parte del calcolo del tag, non solo "accettato e ignorato")
    char badAad[64];
    strcpy(badAad, aad);
    badAad[0] ^= 0x01;
    uint8 ivDec2[12];
    memcpy(ivDec2, iv, 12);
    ssize_t decBadAad = crypto.Decrypt(key, 16, ivDec2, 12, expectedCt, ptLen, decrypted, expectedTag, badAad, aadLen);
    report("GCM+AAD manomesso correttamente rifiutato", engineSubstr, decBadAad == B_BAD_DATA);

    BCrypto::SetForcedEngine(NULL);
}

// --- RNG: controlli statistici minimi, per motore ---
static void test_rng(const char* engineSubstr)
{
    BCrypto::SetForcedEngine(engineSubstr);
    BCrypto crypto;
    if (crypto.InitCheck() != B_OK) {
        report("RNG init", engineSubstr, false);
        BCrypto::SetForcedEngine(NULL);
        return;
    }
    const size_t len = 4096;
    uint8 buf1[len], buf2[len];
    status_t st1 = crypto.GetRandomBytes(buf1, len);
    status_t st2 = crypto.GetRandomBytes(buf2, len);
    bool callOk = st1 == B_OK && st2 == B_OK;
    report("RNG chiamate riuscite", engineSubstr, callOk);
    if (callOk) {
        bool notZero = false;
        for (size_t i = 0; i < len; i++) if (buf1[i] != 0) { notZero = true; break; }
        report("RNG output non tutto zero", engineSubstr, notZero);

        bool different = memcmp(buf1, buf2, len) != 0;
        report("RNG due chiamate producono output diverso", engineSubstr, different);

        size_t counts[256] = {0};
        for (size_t i = 0; i < len; i++) counts[buf1[i]]++;
        double expected = (double)len / 256.0;
        double worst = 0;
        for (int v = 0; v < 256; v++) {
            double ratio = counts[v] / expected;
            if (ratio > worst) worst = ratio;
        }
        report("RNG distribuzione byte ragionevole (<4x media)", engineSubstr, worst <= 4.0);
    }
    BCrypto::SetForcedEngine(NULL);
}

// NOTA SULLA GRANULARITÀ: dopo aver trovato una corruzione dell'heap del
// kernel innescata eseguendo digest con piu' motori diversi in sequenza
// nello stesso processo (Software -> Hybrid -> SHA-NI, che condividono/
// riusano strutture dati simili), ogni singolo test e' selezionabile per
// nome da riga di comando ed eseguibile in un processo SEPARATO. Lanciare
// "list" per vedere i nomi disponibili, "safe-batch" per il sottoinsieme
// che NON mescola motori digest diversi nello stesso processo (AES/GCM/RNG).

const char* key128 = "2b7e151628aed2a6abf7158809cf4f3c";
const char* ivCbc = "000102030405060708090a0b0c0d0e0f";
const char* ptBlocks = "6bc1bee22e409f96e93d7e117393172a"
                        "ae2d8a571e03ac9c9eb76fac45af8e51"
                        "30c81c46a35ce411e5fbc1191a0a52ef"
                        "f69f2445df4f9b17ad2b417be66c3710";
const char* ctCbc = "7649abac8119b246cee98e9b12e9197d"
                     "5086cb9b507219ee95db113a917678b2"
                     "73bed6b8e3c1743b7116e69e22229516"
                     "3ff1caa1681fac09120eca307586e1a7";
const char* ivCtr = "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff";
const char* ctCtr = "874d6191b620e3261bef6864990db6ce"
                     "9806f66b7970fdff8617187bb9fffdff"
                     "5ae4df3edbd5d35e5b4f09020db03eab"
                     "1e031dda2fbe03d1792170a0f3009cee";

static void run(const char* name) {
    if (!strcmp(name, "digest-sha256-software"))
        test_digest(B_CRYPTO_SHA256, "SHA256", "Software", "abc",
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    else if (!strcmp(name, "digest-sha256-hybrid"))
        test_digest(B_CRYPTO_SHA256, "SHA256", "Hybrid", "abc",
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    else if (!strcmp(name, "digest-sha256-shani"))
        test_digest(B_CRYPTO_SHA256, "SHA256", "SHA-NI", "abc",
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    else if (!strcmp(name, "digest-sha1-hybrid"))
        // Vettore verificato con "printf 'abc' | openssl dgst -sha1 -r"
        // (il valore precedente, a memoria, mancava l'ultimo carattere esadecimale).
        test_digest(B_CRYPTO_SHA1, "SHA1", "Hybrid", "abc",
            "a9993e364706816aba3e25717850c26c9cd0d89d");
    else if (!strcmp(name, "digest-sha1-shani"))
        test_digest(B_CRYPTO_SHA1, "SHA1", "SHA-NI", "abc",
            "a9993e364706816aba3e25717850c26c9cd0d89d");
    else if (!strcmp(name, "digest-sha224-hybrid"))
        // Vettore verificato con "printf 'abc' | openssl dgst -sha224 -r".
        test_digest(B_CRYPTO_SHA224, "SHA224", "Hybrid", "abc",
            "23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7");
    else if (!strcmp(name, "digest-sha384-hybrid"))
        test_digest(B_CRYPTO_SHA384, "SHA384", "Hybrid", "abc",
            "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7");
    else if (!strcmp(name, "digest-sha512-hybrid"))
        // Vettore verificato con "printf 'abc' | openssl dgst -sha512 -r".
        test_digest(B_CRYPTO_SHA512, "SHA512", "Hybrid", "abc",
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    else if (!strcmp(name, "digest-blake2b-software"))
        test_digest(B_CRYPTO_BLAKE2B, "BLAKE2b", "Software", "abc",
            "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");
    else if (!strcmp(name, "digest-blake2b-hybrid"))
        test_digest(B_CRYPTO_BLAKE2B, "BLAKE2b", "Hybrid", "abc",
            "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");
    else if (!strcmp(name, "digest-blake2s-software"))
        test_digest(B_CRYPTO_BLAKE2S, "BLAKE2s", "Software", "abc",
            "508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982");
    else if (!strcmp(name, "digest-blake2s-hybrid"))
        test_digest(B_CRYPTO_BLAKE2S, "BLAKE2s", "Hybrid", "abc",
            "508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982");
    else if (!strcmp(name, "digest-md4-software"))
        // Vettore verificato con "printf 'abc' | openssl dgst -md4 -r".
        test_digest(B_CRYPTO_MD4, "MD4", "Software", "abc",
            "a448017aaf21d8525fc10ae87aa6729d");
    else if (!strcmp(name, "digest-md5-software"))
        // Vettore verificato con "printf 'abc' | openssl dgst -md5 -r".
        test_digest(B_CRYPTO_MD5, "MD5", "Software", "abc",
            "900150983cd24fb0d6963f7d28e17f72");
    else if (!strcmp(name, "digest-ripemd160-software"))
        // Vettore verificato con "printf 'abc' | openssl dgst -ripemd160 -r".
        test_digest(B_CRYPTO_RIPEMD160, "RIPEMD160", "Software", "abc",
            "8eb208f7e05d987a9b044a8e98c6b087f15a0bfc");
    else if (!strcmp(name, "digest-blake3-software"))
        // Vettore ufficiale BLAKE3 per "abc", verificato con @noble/hashes
        // (libreria JS indipendente) -- vedi CRYPTO_AUDIT.md per la storia
        // dei tre bug trovati e corretti in questo motore.
        test_digest(B_CRYPTO_BLAKE3, "BLAKE3", "Software", "abc",
            "6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85");
    else if (!strcmp(name, "aes-cbc-software"))
        test_aes_blockmode(B_CRYPTO_MODE_CBC, "CBC", "Software", key128, ivCbc, ptBlocks, ctCbc, 64);
    else if (!strcmp(name, "aes-cbc-aesni"))
        test_aes_blockmode(B_CRYPTO_MODE_CBC, "CBC", "AES-NI", key128, ivCbc, ptBlocks, ctCbc, 64);
    else if (!strcmp(name, "aes-ctr-software"))
        test_aes_blockmode(B_CRYPTO_MODE_CTR, "CTR", "Software", key128, ivCtr, ptBlocks, ctCtr, 64);
    else if (!strcmp(name, "aes-ctr-aesni"))
        test_aes_blockmode(B_CRYPTO_MODE_CTR, "CTR", "AES-NI", key128, ivCtr, ptBlocks, ctCtr, 64);
    else if (!strcmp(name, "gcm-software"))
        test_gcm("Software");
    else if (!strcmp(name, "gcm-aesni"))
        test_gcm("AES-NI");
    else if (!strcmp(name, "rng-hardware"))
        test_rng("Hardware");
    else if (!strcmp(name, "rng-software"))
        test_rng("Software");
    else
        printf("Test sconosciuto: %s\n", name);
}

static const char* kAllTests[] = {
    "digest-sha256-software", "digest-sha256-hybrid", "digest-sha256-shani",
    "digest-sha1-hybrid", "digest-sha1-shani",
    "digest-sha224-hybrid", "digest-sha384-hybrid", "digest-sha512-hybrid",
    "digest-blake2b-software", "digest-blake2b-hybrid",
    "digest-blake2s-software", "digest-blake2s-hybrid",
    "digest-md4-software", "digest-md5-software", "digest-ripemd160-software",
    "digest-blake3-software",
    "aes-cbc-software", "aes-cbc-aesni", "aes-ctr-software", "aes-ctr-aesni",
    "gcm-software", "gcm-aesni",
    "rng-hardware", "rng-software",
};
static const char* kSafeBatch[] = {
    // Nessuno di questi mescola nello stesso processo motori digest diversi
    // che condividono/riusano lo stesso tipo di struttura dati.
    "aes-cbc-software", "aes-cbc-aesni", "aes-ctr-software", "aes-ctr-aesni",
    "gcm-software", "gcm-aesni",
    "rng-hardware", "rng-software",
};

int main(int argc, char** argv)
{
    if (argc < 2) {
        printf("Uso: %s <nome-test | list | safe-batch | all-in-one-process>\n", argv[0]);
        printf("\"list\" per l'elenco dei test singoli.\n");
        printf("\"safe-batch\" esegue in un solo processo i test che non mescolano motori digest diversi.\n");
        printf("\"all-in-one-process\" esegue TUTTO in un solo processo (il pattern che ha causato il crash originale -- da evitare finche' il bug non e' risolto).\n");
        return 1;
    }

    if (!strcmp(argv[1], "list")) {
        for (const char* n : kAllTests) printf("%s\n", n);
        return 0;
    }

    printf("=== Test BCrypto: %s ===\n\n", argv[1]);

    if (!strcmp(argv[1], "safe-batch")) {
        for (const char* n : kSafeBatch) run(n);
    } else if (!strcmp(argv[1], "all-in-one-process")) {
        for (const char* n : kAllTests) run(n);
    } else {
        run(argv[1]);
    }

    printf("\n=== RISULTATO: %d/%d test passati ===\n", gPassed, gTotal);
    return (gPassed == gTotal) ? 0 : 1;
}
