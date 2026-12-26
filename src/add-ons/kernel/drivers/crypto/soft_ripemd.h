/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * RIPEMD-160, implementazione software pura. Presente per completezza/
 * compatibilita' con sistemi legacy (non rotto come MD4/MD5, ma comunque
 * obsoleto rispetto a SHA-256/BLAKE2). Nessuna accelerazione hardware
 * esiste su CPU x86, quindi nessuna controparte Hybrid: solo software.
 */
#ifndef _SOFT_RIPEMD_H_
#define _SOFT_RIPEMD_H_

#include <SupportDefs.h>

struct SoftRipemd160Context {
    uint32 state[5];
    uint64 count; // in bit
    uint8  buffer[64];
    size_t buflen;
};

void soft_ripemd160_init(SoftRipemd160Context* ctx);
void soft_ripemd160_update(SoftRipemd160Context* ctx, const uint8* in, size_t len);
void soft_ripemd160_finalize(SoftRipemd160Context* ctx, uint8 out[20]);

#endif // _SOFT_RIPEMD_H_
