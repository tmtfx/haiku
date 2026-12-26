/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * Logica comune per i tool a riga di comando "BCrypto-<algo>sum", nello
 * stile di coreutils (sha256sum, b2sum, ...): una riga per file,
 * "<digest in hex>  <nomefile>". Usa sempre il percorso streaming
 * (Digest(algo, BDataIO*, ...)) perche' questi tool operano su file di
 * dimensione qualunque -- il percorso FullRAM resta a disposizione del
 * programmatore per i casi (tipicamente piccoli) in cui serve.
 */
#ifndef _BCRYPTO_SUM_COMMON_H
#define _BCRYPTO_SUM_COMMON_H

#include <stdio.h>
#include <string.h>
#include <File.h>
#include <crypto/BCrypto.h>

static inline void
bcrypto_sum_print_usage(const char* prog)
{
	fprintf(stderr,
		"Uso: %s [opzioni] <file> [file...]\n"
		"Calcola il digest di uno o piu' file (streaming).\n\n"
		"Opzioni:\n"
		"  --engine X  Forza il motore crittografico la cui descrizione contiene X\n"
		"              (es. \"Software\", \"Hybrid\", \"SHA-NI\") invece di usare\n"
		"              quello di priorita' piu' alta disponibile sull'hardware\n"
		"              corrente\n"
		"  -h, --help  Mostra questo messaggio\n",
		prog);
}

// Implementazione condivisa da ogni BCrypto-<algo>sum.cpp: analizza gli
// argomenti, calcola il digest in streaming per ciascun file ed emette una
// riga per file nel formato "<hex>  <nomefile>". Ritorna il codice di
// uscita del processo (0 se tutti i file sono stati letti e hashati con
// successo, 1 altrimenti).
static inline int
bcrypto_sum_main(int argc, char** argv, BCryptoAlgorithmID algo)
{
	const char* forcedEngine = NULL;
	int firstFileArg = -1;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--engine") == 0) {
			if (i + 1 >= argc) {
				fprintf(stderr, "Errore: --engine richiede un argomento.\n");
				return 1;
			}
			forcedEngine = argv[++i];
		} else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			bcrypto_sum_print_usage(argv[0]);
			return 0;
		} else if (argv[i][0] == '-' && argv[i][1] != '\0') {
			fprintf(stderr, "Opzione sconosciuta: %s\n\n", argv[i]);
			bcrypto_sum_print_usage(argv[0]);
			return 1;
		} else {
			firstFileArg = i;
			break;
		}
	}

	if (firstFileArg < 0) {
		bcrypto_sum_print_usage(argv[0]);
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

#endif // _BCRYPTO_SUM_COMMON_H
