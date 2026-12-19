#!/usr/bin/env python3
"""bluetoothd's platform read from the code after a MobileGestalt question (userspace/b2l_bt_site.h).

The instructions are made here with their ARM64 encodings; no byte of bluetoothd is in this test.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_bt_site.h"
#define CBZ_W0   0x34000140u               /* cbz w0, +0x28 */
#define CBNZ_W0  0x35000140u
#define TBZ_W0   0x36000140u               /* tbz w0, #0, +0x28 */
#define CBZ_W1   0x34000141u
#define MOV_W0(v) (0x52800000u | ((uint32_t)(v) << 5))
#define MOV_W1(v) (0x52800001u | ((uint32_t)(v) << 5))
#define MOVN_W1  0x12800001u
#define BL       0x94001234u
#define B        0x14000010u
#define MOV_X19  0xaa0003f3u               /* mov x19, x0 */
#define NOP      0xd503201fu
static uint32_t code[32];
static uint32_t run(const uint32_t *in, unsigned n) {
 for (unsigned i = 0; i < 32; i++) code[i] = NOP;
 memcpy(code, in, n * sizeof(uint32_t));
 return b2l_site_platform(code);
}
#define RUN(...) run((const uint32_t[]){ __VA_ARGS__ }, sizeof((const uint32_t[]){ __VA_ARGS__ }) / 4)
int main(void) {
 /* the shape ios-b1lte describes for 23G90 and 24B119 */
 assert(RUN(CBZ_W0, MOV_W0(0x6d0), BL, MOV_X19, MOV_W1(0x16), BL) == 0x16);
 assert(RUN(CBZ_W0, MOV_W0(0x6d0), BL, MOV_W1(0x13), BL) == 0x13);
 assert(RUN(TBZ_W0, MOV_W0(0x6d0), BL, MOV_X19, NOP, NOP, MOV_W1(0x19), BL) == 0x19);
 /* a larger or smaller object in another build, and instructions in between */
 assert(RUN(CBZ_W0, NOP, NOP, MOV_W0(0x7a8), NOP, BL, MOV_X19, MOV_W1(0x18), BL) == 0x18);
 /* not that shape: left to MobileGestalt */
 assert(RUN(CBNZ_W0, MOV_W0(0x6d0), BL, MOV_W1(0x16), BL) == 0);        /* the branch the other way */
 assert(RUN(CBZ_W1, MOV_W0(0x6d0), BL, MOV_W1(0x16), BL) == 0);         /* not the answer's register */
 assert(RUN(NOP, MOV_W0(0x6d0), BL, MOV_W1(0x16), BL) == 0);            /* the answer not tested */
 assert(RUN(CBZ_W0, BL, MOV_W0(0x6d0), BL, MOV_W1(0x16), BL) == 0);     /* a call before the size */
 assert(RUN(CBZ_W0, B, MOV_W0(0x6d0), BL, MOV_W1(0x16), BL) == 0);      /* a jump before the size */
 assert(RUN(CBZ_W0, MOV_W0(0x10), BL, MOV_W1(0x16), BL) == 0);          /* too small for the object */
 assert(RUN(CBZ_W0, MOV_W0(0x4000), BL, MOV_W1(0x16), BL) == 0);        /* too large */
 assert(RUN(CBZ_W0, MOV_W0(0x6d0), BL, BL, MOV_W1(0x16), BL) == 0);     /* a second call before the id */
 assert(RUN(CBZ_W0, MOV_W0(0x6d0), BL, B, MOV_W1(0x16), BL) == 0);      /* a jump before the id */
 assert(RUN(CBZ_W0, MOV_W0(0x6d0), BL, MOVN_W1, BL) == 0);              /* not a plain small constant */
 assert(RUN(CBZ_W0, MOV_W0(0x6d0)) == 0);                               /* no call at all in reach */
 assert(RUN(CBZ_W0) == 0);
 /* nothing past the 24th instruction after the call is read */
 uint32_t far[32]; for (unsigned i = 0; i < 32; i++) far[i] = NOP;
 far[0] = CBZ_W0; far[1] = MOV_W0(0x6d0); far[2] = BL; far[24] = MOV_W1(0x16);
 assert(run(far, 32) == 0);
 far[24] = NOP; far[23] = MOV_W1(0x16);
 assert(run(far, 32) == 0x16);
 puts("bluetooth site tests passed");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "userspace"),
                    str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())
