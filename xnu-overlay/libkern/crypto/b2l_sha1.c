/* SPDX-License-Identifier: BSD-2-Clause
 * SHA-1 for the kernel's legacy callers. This port has no corecrypto kext, so
 * g_crypto_funcs stays NULL, and SHA1Init read through it: a kernel data abort.
 * Boots 112 and 113 stopped there, about a second after en0's link came up:
 * configd starts IPv6 (SIOCLL_CGASTART), and bsd/netinet6/in6_cga.c makes the
 * link-local address from SHA-1. (Cause first found by malthiscode/ios-b1lte,
 * builds 0199 to 0202; this code is this port's own.)
 *
 * The context is XNU's, used as its corecrypto adapter does: c is the count of
 * bytes, m the unfinished block, h the state as host-order words.
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <libkern/libkern.h>
#include "b2l_sha1.h"
/* b2l_sha1_compress (FIPS 180-4), checked by tests/test_wifi_crypto.py; by path, as osfmk does not export it. */
#include "../../osfmk/arm64/b2l_wifi_crypto.h"

_Static_assert(sizeof(((SHA1_CTX *)0)->h) == 20, "legacy SHA-1 state ABI");
_Static_assert(sizeof(((SHA1_CTX *)0)->m) == 64, "legacy SHA-1 block ABI");

void
b2l_sha1_legacy_init(SHA1_CTX *ctx)
{
	static const uint32_t start[5] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u };

	memset(ctx, 0, sizeof(*ctx));
	memcpy(ctx->h.b32, start, sizeof(start));
}

void
b2l_sha1_legacy_update(SHA1_CTX *ctx, const void *data, size_t size)
{
	const uint8_t *from = data;
	size_t used = (size_t)(ctx->c.b64[0] % 64);

	ctx->c.b64[0] += size;
	while (size != 0) {
		size_t take = 64 - used;
		if (take > size) {
			take = size;
		}
		memcpy(ctx->m.b8 + used, from, take);
		used += take;
		from += take;
		size -= take;
		if (used == 64) {
			b2l_sha1_compress(ctx->h.b32, ctx->m.b8);
			used = 0;
		}
	}
}

void
b2l_sha1_legacy_final(void *digest, SHA1_CTX *ctx)
{
	static const uint8_t pad[64] = { 0x80 };
	const uint64_t bytes = ctx->c.b64[0], bits = bytes * 8;
	const size_t used = (size_t)(bytes % 64);
	uint8_t length[8], *out = digest;

	for (unsigned i = 0; i < 8; i++) {
		length[i] = (uint8_t)(bits >> (56 - 8 * i));
	}
	b2l_sha1_legacy_update(ctx, pad, used < 56 ? 56 - used : 120 - used);
	b2l_sha1_legacy_update(ctx, length, sizeof(length));
	for (unsigned i = 0; i < 20; i++) {
		out[i] = (uint8_t)(ctx->h.b32[i / 4] >> (24 - 8 * (i % 4)));
	}
}
#endif
