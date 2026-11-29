#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Exercise b2l_torch_model.h: the S2MPB02 flash block's setup, levels, clocks and pins."""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / 'xnu-overlay/iokit/Kernel/arm'

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_torch_model.h"
int main(void){
 /* Only the flash block's four registers are ever written. */
 for (unsigned r = 0; r < 256; r++) assert(b2l_torch_writable((uint8_t)r) == (r >= 0x12 && r <= 0x15));
 assert(!b2l_torch_writable(B2L_TORCH_REG_ID));

 /* Android's setup on the S10: LV off, pins in charge, torch nibbles, CTRL2[3:0] = 4; the flash nibbles kept. */
 struct b2l_torch_regs now = { 0xC8 | 0x31, 0xA7, 0x5C, 0x6E };
 struct b2l_torch_regs s = b2l_torch_setup(now, 3);
 assert(s.ctrl1 == 0x31 && s.ctrl2 == 0xA4 && s.cur1 == 0x53 && s.time1 == 0x6F);
 struct b2l_torch_regs z = b2l_torch_setup((struct b2l_torch_regs){ 0, 0, 0, 0 }, 3);
 assert(z.ctrl1 == 0 && z.ctrl2 == 0x04 && z.cur1 == 0x03 && z.time1 == 0x0F);
 /* setup is idempotent: a second run writes nothing new */
 struct b2l_torch_regs t = b2l_torch_setup(s, 3);
 assert(t.ctrl1 == s.ctrl1 && t.ctrl2 == s.ctrl2 && t.cur1 == s.cur1 && t.time1 == s.time1);

 /* Levels: 0 off, rounded up, at least 1, never above the maximum or the cap. */
 assert(b2l_torch_code(0, 3) == 0);
 assert(b2l_torch_code(1, 3) == 1 && b2l_torch_code(250, 3) == 1 && b2l_torch_code(334, 3) == 2);
 assert(b2l_torch_code(1000, 3) == 3 && b2l_torch_code(5000, 3) == 3);
 assert(b2l_torch_code(1000, 0) == B2L_TORCH_CODE_DEFAULT);
 assert(b2l_torch_code(1000, 12) == B2L_TORCH_CODE_CAP && b2l_torch_code(1000, 10) == 10);
 for (uint32_t p = 1; p <= 1000; p++)
  for (uint32_t m = 1; m <= 12; m++) {
   uint8_t c = b2l_torch_code(p, m);
   assert(c >= 1 && c <= B2L_TORCH_CODE_CAP && c <= m);
  }
 assert(b2l_torch_milliamps(B2L_TORCH_CODE_DEFAULT) == 60 && b2l_torch_milliamps(B2L_TORCH_CODE_CAP) == 200);

 /* Clocks: gates forced on, Q-channel on, the input clock from OSCCLK through the divider. */
 assert(b2l_torch_gate_on(0) == 0x300000 && b2l_torch_gate_is_on(0x300000));
 assert(!b2l_torch_gate_is_on(0x100000) && !b2l_torch_gate_is_on(0) && b2l_torch_gate_is_on(1u << 28));
 assert(b2l_torch_qch_on(0x4) == 0x7);
 assert(b2l_torch_ipclk(0x00, 0x0) == 26000000 && b2l_torch_ipclk(0x00, 0x1) == 13000000);
 assert(b2l_torch_ipclk(0x10, 0x0) == 0);
 assert(b2l_torch_ipclk(0x80, 0x10003) == 6500000);

 /* Pins: DAT then CON, one pin's nibble only. */
 assert(b2l_torch_dat(0x00, 4, true) == 0x10 && b2l_torch_dat(0xFF, 6, false) == 0xBF);
 assert(b2l_torch_con_output(0xFFFFFFFF, 4) == 0xFFF1FFFF && b2l_torch_con_output(0, 6) == 0x01000000);
 assert(b2l_torch_bus_pins_ok(0x1122) && !b2l_torch_bus_pins_ok(0x12) && b2l_torch_bus_pins(0xAB00FF) == 0xAB0022);

 /* The S10's addresses, as its device tree and Samsung's tables give them. */
 assert(B2L_TORCH_HSI2C_PA == 0x10920000ull && B2L_TORCH_CHIP == 0x59);
 assert(B2L_TORCH_SYSREG1_PA + B2L_TORCH_USI10_OFF == 0x10821038ull);
 assert(B2L_TORCH_GPIO0_PA + B2L_TORCH_GPG2 == 0x104300C0ull && B2L_TORCH_GPIO1_PA + B2L_TORCH_GPG3 == 0x108300C0ull);
 assert(B2L_TORCH_PIN == 4 && B2L_TORCH_FLASH_PIN == 6);
 puts("Torch model: flash block allowlist, Android's S10 setup, levels, clocks and pins passed");
 return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='b2l-torch-') as temp:
    source = pathlib.Path(temp) / 'torch.c'
    binary = pathlib.Path(temp) / 'torch-test'
    source.write_text(PROGRAM)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(HEADER_DIR), str(source), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
