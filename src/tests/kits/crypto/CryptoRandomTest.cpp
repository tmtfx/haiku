/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <OS.h>
#include <crypto/BCrypto.h>
#include <crypto/BCryptoDefs.h>

void print_hex(const char* title, uint8* buf, size_t len) {
    printf("%s: ", title);
    for (size_t i = 0; i < len; i++) {
        printf("%02x ", buf[i]);
    }
    printf("\n");
}

// Controlli statistici minimi e automatici: prima questo file era solo un
// dump esadecimale da ispezionare a occhio, senza nessuna verifica che
// potesse far fallire il test in modo automatico. Questi NON sono test
// crittografici rigorosi (serve un suite tipo NIST SP800-22 per quello),
// ma catturano i casi degeneri più ovvi (sempre zero, byte ripetuti,
// output identico tra due chiamate consecutive -- generatore "bloccato").
bool check_not_constant(const uint8* buf, size_t len) {
    for (size_t i = 1; i < len; i++) {
        if (buf[i] != buf[0])
            return true;
    }
    printf("  [FAIL] Tutti i %zu byte sono identici (0x%02x)!\n", len, buf[0]);
    return false;
}

bool check_byte_distribution(const uint8* buf, size_t len) {
    if (len < 2048) {
        printf("  [SKIP] Buffer troppo piccolo (%zu byte) per un controllo di distribuzione significativo.\n", len);
        return true;
    }
    size_t counts[256] = { 0 };
    for (size_t i = 0; i < len; i++)
        counts[buf[i]]++;

    double expected = (double)len / 256.0;
    size_t worstValue = 0;
    double worstRatio = 0.0;
    for (int v = 0; v < 256; v++) {
        double ratio = counts[v] / expected;
        if (ratio > worstRatio) {
            worstRatio = ratio;
            worstValue = v;
        }
    }
    // Con dati davvero casuali, su migliaia di campioni nessun singolo byte
    // dovrebbe comparire con frequenza più di ~4x la media attesa.
    bool ok = worstRatio <= 4.0;
    printf("  Byte più frequente: 0x%02x, %.2fx la media attesa (%s)\n",
        (int)worstValue, worstRatio, ok ? "OK" : "FAIL");
    return ok;
}

bool check_max_run_length(const uint8* buf, size_t len) {
    size_t maxRun = 1, curRun = 1;
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == buf[i - 1]) {
            curRun++;
            if (curRun > maxRun) maxRun = curRun;
        } else {
            curRun = 1;
        }
    }
    // Una sequenza di 16+ byte identici consecutivi è astronomicamente
    // improbabile su dati casuali reali (anche su buffer piccoli) ed è un
    // sintomo tipico di generatore bloccato/azzerato.
    bool ok = maxRun < 16;
    printf("  Sequenza massima di byte ripetuti consecutivi: %zu (%s)\n",
        maxRun, ok ? "OK" : "FAIL");
    return ok;
}

bool check_differs_from(const uint8* a, const uint8* b, size_t len) {
    bool same = (len > 0) && (memcmp(a, b, len) == 0);
    if (same)
        printf("  [FAIL] Due chiamate consecutive hanno prodotto lo STESSO output!\n");
    else
        printf("  Due chiamate consecutive producono output diversi (OK)\n");
    return !same;
}

int main() {
    printf("--- BCrypto Framework Test: Random Generator ---\n\n");
    bool allOk = true;

    // --- TEST 1: Call via IOCTL ---
    printf("[Test 1] Directly opening /dev/crypto/v1...\n");
    int fd = open("/dev/crypto/v1", O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "ERROR: could not open /dev/crypto/v1: %s\n", strerror(errno));
        allOk = false;
    } else {
        printf("Device correctly opened (fd: %d).\n", fd);
        printf("DEBUG: Using B_CRYPTO_IOCTL_GET_RANDOM = %d\n", B_CRYPTO_IOCTL_GET_RANDOM);

        BCryptoRandomRequest req;
        uint8 buffer[16];
        memset(buffer, 0, sizeof(buffer));

        req.buffer = buffer;
        req.length = sizeof(buffer);
        req.result = B_ERROR;

        if (ioctl(fd, B_CRYPTO_IOCTL_GET_RANDOM, &req) < 0) {
            fprintf(stderr, "ERROR: ioctl failed: %s\n", strerror(errno));
            allOk = false;
        } else {
            if (req.result == B_OK) {
                print_hex("Data generated (IOCTL)", buffer, sizeof(buffer));
                allOk &= check_not_constant(buffer, sizeof(buffer));
            } else {
                printf("Driver returned error: 0x%lx\n", req.result);
                allOk = false;
            }
        }
        close(fd);
    }

    printf("\n------------------------------------------------\n\n");

    // --- TEST 2: Call via BCrypto Kit ---
    printf("[Test 2] Using BCrypto class (API Kit)...\n");
    BCrypto crypto;
    status_t initSt = crypto.InitCheck();

    if (initSt != B_OK) {
        fprintf(stderr, "ERROR: BCrypto::InitCheck() failed: %s\n", strerror(initSt));
        allOk = false;
    } else {
        // Buffer più grande dei precedenti: i controlli di distribuzione
        // byte e lunghezza massima di sequenze ripetute hanno bisogno di
        // un campione abbastanza grande per essere significativi.
        const size_t kSampleSize = 8192;
        uint8* kitBuffer = (uint8*)malloc(kSampleSize);
        uint8* kitBuffer2 = (uint8*)malloc(kSampleSize);

        status_t st = crypto.GetRandomBytes(kitBuffer, kSampleSize);
        status_t st2 = (st == B_OK) ? crypto.GetRandomBytes(kitBuffer2, kSampleSize) : st;

        if (st == B_OK && st2 == B_OK) {
            print_hex("Data generated (KIT, primi 32 byte)", kitBuffer, 32);
            printf("[Test 2] Controlli statistici su %zu byte:\n", kSampleSize);
            allOk &= check_not_constant(kitBuffer, kSampleSize);
            allOk &= check_byte_distribution(kitBuffer, kSampleSize);
            allOk &= check_max_run_length(kitBuffer, kSampleSize);
            allOk &= check_differs_from(kitBuffer, kitBuffer2, kSampleSize);
            printf("[ %s ] Generation through Kit completed.\n", allOk ? "OK" : "FAIL");
        } else {
            status_t failedSt = (st != B_OK) ? st : st2;
            fprintf(stderr, "ERROR: GetRandomBytes() failed: 0x%lx (%s)\n", failedSt, strerror(failedSt));
            allOk = false;
        }

        free(kitBuffer);
        free(kitBuffer2);
    }

    return allOk ? 0 : 1;
}
