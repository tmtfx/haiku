#include <stdio.h>
#include <string.h>
#include <crypto/BCrypto.h>

int main() {
    printf("BCrypto AES-GCM Test - Single char\n");

    BCrypto crypto;
    
    // Configurazione GCM
    crypto.SetAlgorithm(B_CRYPTO_AES);
    crypto.SetMode(B_CRYPTO_MODE_GCM);
    // GCM non usa padding classico (PKCS7), lo gestisce internamente
    crypto.SetPadding(false, B_CRYPTO_PADDING_NONE);

    if (crypto.InitCheck() != B_OK) {
        printf("Errore: Device /dev/crypto non trovato!\n");
        return 1;
    }
    char engineName[64] = "Sconosciuto";
    crypto.GetEngineName(B_CRYPTO_AES, B_CRYPTO_MODE_GCM,  engineName, sizeof(engineName));
    printf("Motore crittografico: %s\n", engineName);
    // 1. Dati di test
    uint8 key[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8 iv[12]  = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    
    const char* plaintext = "A";
    size_t dataLen = strlen(plaintext);
    
    uint8 ciphertext[64] = {0};
    uint8 tag[16] = {0};
    uint8 decrypted[64] = {0};

    printf("--- TEST GCM ---\n");
    printf("Input: %s\n", plaintext);

    // 2. CIFRATURA (Usa l'overload con outTag)
    // ssize_t Encrypt(uint8* key, size_t keyLen, uint8* iv, size_t ivLen, const void* in, size_t inLen, void* out, void* outTag)
    ssize_t encResult = crypto.Encrypt(key, 16, iv, 12, plaintext, dataLen, ciphertext, tag);

    if (encResult < 0) {
        printf("Errore in Encrypt: %s\n", strerror(encResult));
        return 1;
    }
    
    printf("Ciphertext (hex): ");
    for(int i = 0; i < dataLen; i++) {
        printf("%02x", ciphertext[i]);
    }
    printf("\n");

    printf("Cifratura completata. Tag: ");
    for(int i=0; i<16; i++) printf("%02x", tag[i]);
    printf("\n");

    // Oracolo indipendente (calcolato una volta con OpenSSL per questa
    // combinazione fissa chiave/IV/testo): un round-trip da solo non
    // basterebbe a scoprire un bug "simmetrico" presente sia in cifratura
    // che decifratura (es. GHASH con endianness sbagliata ma coerente).
    const char* expectedTagHex = "198d7743e9de65cbc1bbc4cff5a5bd76";
    char tagHex[33];
    for (int i = 0; i < 16; i++) sprintf(tagHex + i * 2, "%02x", tag[i]);
    tagHex[32] = '\0';
    bool tagOk = strcmp(tagHex, expectedTagHex) == 0;
    printf("Tag atteso (OpenSSL):     %s\n", expectedTagHex);
    printf("Tag ottenuto:             %s -> %s\n", tagHex, tagOk ? "OK" : "FALLITO");

    // 3. DECIFRATURA (Usa l'overload con inTag)
    // ssize_t Decrypt(uint8* key, size_t keyLen, uint8* iv, size_t ivLen, const void* in, size_t inLen, void* out, const void* inTag)
    // Prima questo blocco era commentato: il test verificava solo che la
    // cifratura non fallisse, senza mai controllare il round-trip.
    // Ripristiniamo l'IV (perché il driver lo modifica durante il processo)
    uint8 ivDecrypt[12];
    memcpy(ivDecrypt, iv, 12);

    ssize_t decResult = crypto.Decrypt(key, 16, ivDecrypt, 12, ciphertext, dataLen, decrypted, tag);

    bool roundTripOk = false;
    if (decResult < 0) {
        if (decResult == B_BAD_DATA) {
            printf("FALLITO: Tag non valido (Integrità compromessa)!\n");
        	printf("Decifratura ottenuta: %s\n", decrypted);
        } else {
            printf("Errore in Decrypt: %ld\n", decResult);
        }
    } else {
        decrypted[decResult] = '\0'; // Nul-terminate
        printf("Decifratura riuscita: %s\n", decrypted);

        if (strcmp(plaintext, (char*)decrypted) == 0) {
            printf("SUCCESS: Il testo corrisponde!\n");
            roundTripOk = true;
        } else {
            printf("FALLITO: Il testo decifrato NON corrisponde all'originale!\n");
        }
    }

    return (tagOk && roundTripOk) ? 0 : 1;
}
