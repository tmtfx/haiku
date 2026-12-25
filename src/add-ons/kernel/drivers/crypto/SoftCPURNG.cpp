/*
 * Software Pseudo-Random Number Generator (CSPRNG)
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include "SoftCPURNG.h"
#include "BCryptoCore.h"
#include <crypto/BCryptoDefs.h>
#include "BCryptoAlgorithm.h"
#include "soft_chacha20.h"
#include <lock.h>
#include <string.h>
#include <KernelExport.h>

/*
 * Questo modulo ha la priorità più bassa di tutti i generatori (10): viene
 * selezionato SOLO quando non è disponibile nessun RNG hardware (RDRAND,
 * PadLock), cioè proprio nello scenario in cui NON esiste nel sistema una
 * fonte di entropia hardware affidabile da cui attingere. Nessun algoritmo
 * può creare entropia reale dal nulla: quello che un CSPRNG software può
 * garantire anche con un seed debole è che l'OUTPUT non sia linearmente
 * invertibile (niente ricostruzione dello stato da pochi output, a
 * differenza del generatore precedente) e che abbia "backtracking
 * resistance" (un compromesso dello stato futuro non deve permettere di
 * ricostruire l'output passato).
 *
 * Implementazione: ChaCha20 in modalità contatore come DRBG (lo stesso
 * schema di arc4random/libsodium quando manca un RNG hardware), con
 * ri-keying periodico: ad ogni reseed, la nuova chiave è il XOR fra 32 byte
 * di keystream fresco generato dalla chiave CORRENTE (ratchet, garantisce
 * che compromettere la chiave dopo un reseed non riveli l'output prima del
 * reseed, essendo ChaCha20 una funzione a senso unico in questo uso) e
 * nuova entropia debole raccolta dal sistema (system_time, RDTSC, thread,
 * CPU, indirizzi di stack - cambia nel tempo anche se non è vera entropia).
 */

#define RNG_RESEED_INTERVAL (1 << 20) // 1 MiB fra un reseed e l'altro

static mutex sSoftRNGMutex;
static ChaCha20Context sChaChaCtx;
static bool sInitialized = false;
static uint64 sBytesSinceReseed = 0;

static uint64
splitmix64(uint64& x)
{
	x += 0x9E3779B97F4A7C15ULL;
	uint64 z = x;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	return z ^ (z >> 31);
}

// Raccoglie entropia debole dal sistema (nessuna di queste fonti è sicura da
// sola: system_time/RDTSC sono prevedibili entro una finestra temporale,
// l'indirizzo di stack dipende dal layout del binario/ASLR se presente).
// Serve solo a far variare il seed nel tempo, non a fornire vera casualità.
static void
gather_weak_entropy(uint8 out[32])
{
	uint64 seed = (uint64)system_time();
#if defined(__x86_64__) || defined(__i386__)
	uint32 lo, hi;
	__asm__ __volatile__ ("rdtsc" : "=a"(lo), "=d"(hi));
	seed ^= (((uint64)hi << 32) | lo);
#endif
	uintptr_t stackVar;
	seed ^= (uintptr_t)&stackVar;
	seed ^= (uintptr_t)out;

	if (seed == 0)
		seed = 0x123456789ABCDEF0ULL;

	uint64 x = seed;
	uint64 words[4];
	words[0] = splitmix64(x);
	words[1] = splitmix64(x);
	words[2] = splitmix64(x);
	words[3] = splitmix64(x);
	memcpy(out, words, 32);
}

// Deve essere chiamata con sSoftRNGMutex già acquisito.
static void
soft_rng_reseed()
{
	uint8 newKey[32];
	uint8 weak[32];

	if (sInitialized) {
		// Ratchet: 32 byte di keystream dalla chiave ATTUALE, prima di
		// sovrascriverla. ChaCha20 non è invertibile in questo uso, quindi
		// conoscere la chiave successiva non permette di risalire a questa.
		uint8 zero[32] = { 0 };
		chacha20_process(&sChaChaCtx, zero, newKey, sizeof(newKey));
	} else {
		memset(newKey, 0, sizeof(newKey));
	}

	gather_weak_entropy(weak);
	for (int i = 0; i < 32; i++)
		newKey[i] ^= weak[i];

	uint8 nonce[12] = { 0 };
	chacha20_init(&sChaChaCtx, newKey, nonce, 0);

	bcrypto_secure_memzero(newKey, sizeof(newKey));
	bcrypto_secure_memzero(weak, sizeof(weak));

	sBytesSinceReseed = 0;
	sInitialized = true;
}

static status_t
soft_rng_generate(uint8* buffer, size_t length)
{
	mutex_lock(&sSoftRNGMutex);

	if (!sInitialized)
		soft_rng_reseed();

	static const uint8 kZeroChunk[4096] = { 0 };

	size_t generated = 0;
	while (generated < length) {
		if (sBytesSinceReseed >= RNG_RESEED_INTERVAL)
			soft_rng_reseed();

		size_t remaining = length - generated;
		size_t chunk = remaining < sizeof(kZeroChunk) ? remaining : sizeof(kZeroChunk);
		size_t untilReseed = RNG_RESEED_INTERVAL - sBytesSinceReseed;
		if (chunk > untilReseed)
			chunk = untilReseed;

		// "Cifriamo" zeri: il risultato è il keystream puro, cioè byte
		// pseudocasuali derivati dalla chiave corrente.
		chacha20_process(&sChaChaCtx, kZeroChunk, buffer + generated, chunk);

		generated += chunk;
		sBytesSinceReseed += chunk;
	}

	mutex_unlock(&sSoftRNGMutex);
	return B_OK;
}

static status_t
soft_rng_process(BCryptoRequest* request)
{
	for (size_t i = 0; i < request->vectorCount; i++) {
		status_t st = soft_rng_generate(
			(uint8*)request->destination[i].iov_base,
			request->destination[i].iov_len
		);
		if (st != B_OK)
			return st;
	}
	return B_OK;
}

status_t
BInitSoftCPURNG()
{
	mutex_init(&sSoftRNGMutex, "soft cpu rng lock");
	sInitialized = false;
	sBytesSinceReseed = 0;

	static BCryptoAlgorithm sSoftCPURNG = {
		.algorithm = B_CRYPTO_RNG,
		.mode = B_CRYPTO_MODE_ANY,
		.flags = B_CRYPTO_ALG_SOFTWARE,
		.name      = "RNG (Software, ChaCha20-DRBG)",
		.priority = 10,
		.Process = soft_rng_process
	};

	return BRegisterCryptoAlgorithm(&sSoftCPURNG);
}
