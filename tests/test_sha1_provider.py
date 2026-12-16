#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The kernel's SHA-1 for the legacy calls (libkern/crypto/b2l_sha1.c) against Python's hashlib, in pieces of every
size that meets a block or padding edge, and in the shapes bsd/netinet6/in6_cga.c uses."""
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
PRE = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ARM64_BOARD_CONFIG_B2L 1
/* The layout of libkern/crypto/sha1.h's SHA1_CTX. */
typedef struct {
    union { uint8_t b8[20]; uint32_t b32[5]; } h;
    union { uint8_t b8[8]; uint32_t b32[2]; uint64_t b64[1]; } c;
    union { uint8_t b8[64]; uint32_t b32[16]; } m;
    uint8_t count;
} SHA1_CTX;
void b2l_sha1_legacy_init(SHA1_CTX *ctx);
void b2l_sha1_legacy_update(SHA1_CTX *ctx, const void *data, size_t size);
void b2l_sha1_legacy_final(void *digest, SHA1_CTX *ctx);
'''
POST = r'''
static unsigned checks;
static void check(const uint8_t *data, size_t n, const uint8_t want[20])
{
    const size_t pieces[] = { 1, 8, 16, 55, 56, 63, 64, 65, 127, 4096 };
    for (unsigned k = 0; k < sizeof(pieces) / sizeof(pieces[0]); k++) {
        struct { uint8_t before[8]; SHA1_CTX ctx; uint8_t after[8]; } box;
        uint8_t got[24];
        memset(&box, 0xa5, sizeof(box));
        memset(got, 0x5a, sizeof(got));
        b2l_sha1_legacy_init(&box.ctx);
        b2l_sha1_legacy_update(&box.ctx, data, 0);
        for (size_t i = 0; i < n;) {
            size_t take = n - i < pieces[k] ? n - i : pieces[k];
            b2l_sha1_legacy_update(&box.ctx, data + i, take);
            i += take;
            assert(box.ctx.c.b64[0] == i);          /* bytes, as XNU's corecrypto adapter keeps them */
        }
        b2l_sha1_legacy_final(got, &box.ctx);
        assert(!memcmp(got, want, 20));
        for (unsigned i = 20; i < 24; i++) assert(got[i] == 0x5a);
        for (unsigned i = 0; i < 8; i++) assert(box.before[i] == 0xa5 && box.after[i] == 0xa5);
        checks++;
    }
}
int main(void)
{
%s
    printf("Kernel SHA-1 (IPv6 link-local addresses, MPTCP, code signatures): %%u runs match hashlib\n", checks);
    return 0;
}
'''


def main():
    source = (ROOT / 'xnu-overlay/libkern/crypto/b2l_sha1.c').read_text()
    crypto = (ROOT / 'xnu-overlay/osfmk/arm64/b2l_wifi_crypto.h').read_text()
    source = source.replace('#include "../../osfmk/arm64/b2l_wifi_crypto.h"', crypto)
    source = '\n'.join(line for line in source.splitlines() if not line.startswith('#include'))
    patch = (ROOT / 'patches/0073-b2l-network-null-tables.patch').read_text()
    for call in ('b2l_sha1_legacy_init(ctx)', 'b2l_sha1_legacy_update(ctx, data, len)', 'b2l_sha1_legacy_final(digest, ctx)'):
        if '+\tif (!g_crypto_funcs) { ' + call + '; return; }' not in patch:
            raise SystemExit('patch 0073 does not send the kernel to ' + call)
    messages = [b'', b'abc', b'abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq']
    messages += [bytes((i * 31 + 7) & 255 for i in range(n)) for n in (1, 25, 55, 56, 57, 63, 64, 65, 119, 120, 128, 1025)]
    cases = []
    for message in messages:
        data = ','.join(map(str, message)) or '0'
        want = ','.join(map(str, hashlib.sha1(message).digest()))
        cases.append('    { static const uint8_t in[] = {%s}, want[20] = {%s}; check(in, %d, want); }' % (data, want, len(message)))
    with tempfile.TemporaryDirectory(prefix='b2l-sha1-') as temporary:
        path, binary = Path(temporary) / 'test.c', Path(temporary) / 'test'
        path.write_text(PRE + source + POST % '\n'.join(cases))
        subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + ['-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                       '-fsanitize=address,undefined', str(path), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
