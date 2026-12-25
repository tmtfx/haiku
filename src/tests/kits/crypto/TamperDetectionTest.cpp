/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * Verifica che la decifratura GCM rifiuti correttamente dati manomessi.
 * Prima di questo file esisteva una fixture pronta per questo scopo
 * (sabotaged.enc, ~5.2MB) ma nessun test la usava: la chiave/IV originali
 * con cui è stata creata non sono noti, quindi questo test ne costruisce
 * uno nuovo e autosufficiente invece di indovinarli.
 */
#include <stdio.h>
#include <string.h>
#include <crypto/BCrypto.h>

static bool
test_case(const char* label, uint8* key, size_t keyLen, uint8* iv, size_t ivLen,
          const void* plaintext, size_t len, bool corruptCiphertext, bool corruptTag)
{
    BCrypto crypto;
    crypto.SetAlgorithm(B_CRYPTO_AES);
    crypto.SetMode(B_CRYPTO_MODE_GCM);
    crypto.SetPadding(false, B_CRYPTO_PADDING_NONE);

    if (crypto.InitCheck() != B_OK) {
        printf("[%s] Errore: /dev/crypto non trovato!\n", label);
        return false;
    }

    uint8 ciphertext[256];
    uint8 tag[16];
    uint8 decrypted[256];

    ssize_t encResult = crypto.Encrypt(key, keyLen, iv, ivLen, plaintext, len, ciphertext, tag);
    if (encResult < 0) {
        printf("[%s] Errore in Encrypt: %s\n", label, strerror((status_t)encResult));
        return false;
    }

    if (corruptCiphertext)
        ciphertext[0] ^= 0x01; // flip di un singolo bit nel testo cifrato
    if (corruptTag)
        tag[0] ^= 0x01; // flip di un singolo bit nel tag

    uint8 ivDecrypt[16];
    memcpy(ivDecrypt, iv, ivLen);
    ssize_t decResult = crypto.Decrypt(key, keyLen, ivDecrypt, ivLen, ciphertext, len, decrypted, tag);

    bool tampered = corruptCiphertext || corruptTag;
    bool rejected = (decResult == B_BAD_DATA);
    bool accepted = (decResult >= 0);

    if (tampered) {
        // Con dati manomessi, la decifratura DEVE fallire con B_BAD_DATA.
        // Se invece "riesce" (anche producendo dati sbagliati) la
        // manomissione non viene rilevata: fallimento di sicurezza.
        if (rejected) {
            printf("[%s] OK: dati manomessi correttamente rifiutati (B_BAD_DATA).\n", label);
            return true;
        }
        printf("[%s] FALLITO: dati manomessi NON rifiutati (risultato=%zd)!\n", label, decResult);
        return false;
    } else {
        // Caso di controllo (nessuna manomissione): deve avere successo e
        // produrre il plaintext originale, altrimenti i casi "manomessi"
        // sopra sarebbero stati rigettati per un motivo sbagliato (bug
        // generico di decifratura, non vera tamper-detection).
        if (accepted && (size_t)decResult == len && memcmp(decrypted, plaintext, len) == 0) {
            printf("[%s] OK: round-trip senza manomissioni riuscito (caso di controllo).\n", label);
            return true;
        }
        printf("[%s] FALLITO: il caso di controllo (senza manomissioni) non ha funzionato!\n", label);
        return false;
    }
}

int main()
{
    printf("=== Tamper Detection Test (AES-GCM) ===\n\n");

    uint8 key[32];
    for (int i = 0; i < 32; i++) key[i] = (uint8)(i + 1);
    uint8 iv[12];
    for (int i = 0; i < 12; i++) iv[i] = (uint8)(0xA0 + i);
    const char* plaintext = "Tamper detection test message for AES-GCM.";
    size_t len = strlen(plaintext);

    bool allOk = true;
    allOk &= test_case("Controllo (nessuna manomissione)", key, 32, iv, 12,
        plaintext, len, false, false);
    allOk &= test_case("Ciphertext manomesso", key, 32, iv, 12,
        plaintext, len, true, false);
    allOk &= test_case("Tag manomesso", key, 32, iv, 12,
        plaintext, len, false, true);
    allOk &= test_case("Ciphertext e tag manomessi", key, 32, iv, 12,
        plaintext, len, true, true);

    printf("\n%s\n", allOk ? "TUTTI I TEST PASSATI" : "ALMENO UN TEST FALLITO");
    return allOk ? 0 : 1;
}
