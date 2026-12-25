/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * b2sum: calcola il digest BLAKE2 di uno o più file, in streaming (BDataIO),
 * nello stesso stile dell'utility GNU coreutils "b2sum" (una riga per file:
 * "<hash in hex>  <nomefile>"). Utile sia come tool pratico sia come test
 * manuale rapido di BLAKE2b/BLAKE2s su file reali di qualunque dimensione.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OS.h>
#include <File.h>
#include <DataIO.h>
#include <crypto/BCrypto.h>

static void
print_usage(const char* prog)
{
    fprintf(stderr,
        "Uso: %s [opzioni] <file> [file...]\n"
        "Calcola il digest BLAKE2 di uno o più file (streaming).\n\n"
        "Opzioni:\n"
        "  -b          Usa BLAKE2b, 512 bit (default)\n"
        "  -s          Usa BLAKE2s, 256 bit\n"
        "  --engine X  Forza il motore crittografico la cui descrizione contiene X\n"
        "              (es. \"Software\", \"Hybrid\") invece di usare quello di\n"
        "              priorità più alta disponibile sull'hardware corrente\n"
        "  -h, --help  Mostra questo messaggio\n",
        prog);
}

int
main(int argc, char** argv)
{
    BCryptoAlgorithmID algo = B_CRYPTO_BLAKE2B;
    const char* forcedEngine = NULL;
    int firstFileArg = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-b") == 0) {
            algo = B_CRYPTO_BLAKE2B;
        } else if (strcmp(argv[i], "-s") == 0) {
            algo = B_CRYPTO_BLAKE2S;
        } else if (strcmp(argv[i], "--engine") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Errore: --engine richiede un argomento.\n");
                return 1;
            }
            forcedEngine = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "Opzione sconosciuta: %s\n\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        } else {
            firstFileArg = i;
            break;
        }
    }

    if (firstFileArg < 0) {
        print_usage(argv[0]);
        return 1;
    }

    if (forcedEngine != NULL) {
        status_t st = BCrypto::SetForcedEngine(forcedEngine);
        if (st != B_OK) {
            fprintf(stderr, "Attenzione: impossibile forzare il motore \"%s\": %s\n",
                forcedEngine, strerror(st));
        }
    }

    bool anyError = false;

    for (int i = firstFileArg; i < argc; i++) {
        const char* filename = argv[i];

        BFile file(filename, B_READ_ONLY);
        if (file.InitCheck() != B_OK) {
            fprintf(stderr, "%s: impossibile aprire il file: %s\n",
                filename, strerror(file.InitCheck()));
            anyError = true;
            continue;
        }

        BCrypto crypto;
        if (crypto.InitCheck() != B_OK) {
            fprintf(stderr, "%s: /dev/crypto/v1 non disponibile\n", filename);
            anyError = true;
            continue;
        }

        uint8 digest[64];
        memset(digest, 0, sizeof(digest));

        status_t status = crypto.Digest(algo, &file, digest);
        if (status != B_OK) {
            fprintf(stderr, "%s: errore nel calcolo del digest: %s\n",
                filename, strerror(status));
            anyError = true;
            continue;
        }

        size_t hashLen = crypto.GetHashLength(algo);
        for (size_t b = 0; b < hashLen; b++)
            printf("%02x", digest[b]);
        printf("  %s\n", filename);
    }

    if (forcedEngine != NULL)
        BCrypto::SetForcedEngine(NULL);

    return anyError ? 1 : 0;
}
