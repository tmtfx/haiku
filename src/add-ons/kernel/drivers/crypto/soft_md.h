/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 *
 * MD4 (RFC 1320) e MD5 (RFC 1321), implementazione software pura.
 * Entrambi crittograficamente rotti (collisioni pratiche note dal 2004/1995)
 * -- presenti solo per completezza/compatibilita' con sistemi legacy, non
 * per nuovi usi crittografici. Nessuna accelerazione hardware esiste per
 * questi algoritmi su CPU x86 (a differenza di AES-NI/SHA-NI), quindi non
 * hanno controparte Hybrid: solo software, scalare.
 */
#ifndef _SOFT_MD_H_
#define _SOFT_MD_H_

#include <SupportDefs.h>

struct SoftMD4Context {
    uint32 state[4];
    uint64 count; // in bit
    uint8  buffer[64];
    size_t buflen;
};

struct SoftMD5Context {
    uint32 state[4];
    uint64 count; // in bit
    uint8  buffer[64];
    size_t buflen;
};

void soft_md4_init(SoftMD4Context* ctx);
void soft_md4_update(SoftMD4Context* ctx, const uint8* in, size_t len);
void soft_md4_finalize(SoftMD4Context* ctx, uint8 out[16]);

void soft_md5_init(SoftMD5Context* ctx);
void soft_md5_update(SoftMD5Context* ctx, const uint8* in, size_t len);
void soft_md5_finalize(SoftMD5Context* ctx, uint8 out[16]);

#endif // _SOFT_MD_H_
