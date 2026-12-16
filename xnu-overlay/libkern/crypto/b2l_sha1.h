/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_SHA1_H
#define B2L_SHA1_H
#include <libkern/crypto/sha1.h>
/* The legacy SHA-1 calls while corecrypto has registered nothing (libkern/crypto/b2l_sha1.c). */
void b2l_sha1_legacy_init(SHA1_CTX *ctx);
void b2l_sha1_legacy_update(SHA1_CTX *ctx, const void *data, size_t size);
void b2l_sha1_legacy_final(void *digest, SHA1_CTX *ctx);
#endif
