#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""iOS's Low Energy scans said to the S10's chip (xnu-overlay/iokit/Kernel/arm/b2l_bt_lescan.h), round 149.

The two commands of an iPhone's chip become the standard ones, one for one; the chip's own answer comes back under the
name iOS asked with, a refusal as a refusal; of several receivers' parameters the ones that listen most are kept; the
mask of events lets the extended reports through; everything else passes untouched.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
CORE = ROOT / 'xnu-overlay/iokit/Kernel/arm'
SOURCE = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_bt_lescan.h"

static struct b2l_bt_lescan s;
static uint8_t p[300];
static unsigned len;

static void out(const uint8_t *q, unsigned n) { memset(p, 0xee, sizeof(p)); memcpy(p, q, n); len = b2l_bt_lescan_out(&s, p, n); }
static void in(const uint8_t *q, unsigned n) { memset(p, 0xee, sizeof(p)); memcpy(p, q, n); len = b2l_bt_lescan_in(&s, p, n, 16); }
#define IS(...) do { const uint8_t w[] = { __VA_ARGS__ }; assert(len == sizeof(w) && !memcmp(p, w, len)); } while (0)
#define OUT(...) do { const uint8_t q[] = { __VA_ARGS__ }; out(q, sizeof(q)); } while (0)
#define IN(...) do { const uint8_t q[] = { __VA_ARGS__ }; in(q, sizeof(q)); } while (0)

/* one receiver: 1M PHY, type, interval, window (0.625 ms) */
static void parameters(uint8_t core, uint8_t type, unsigned interval, unsigned window)
{
	OUT(1, 0x37, 0xfe, 12, 1, 0, 1, 1 | 3 << 2, core, type, (uint8_t)interval, (uint8_t)(interval >> 8), (uint8_t)window,
	    (uint8_t)(window >> 8), 0x1e, 0);
}

int main(void)
{
	/* boot 157's foreground scan: 30 ms of every 40, active; begun by the chip */
	parameters(1, 1, 64, 48);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 1, 64, 0, 48, 0);
	IN(4, 0x0e, 4, 1, 0x41, 0x20, 0);
	IS(4, 0x0e, 13, 1, 0x37, 0xfe, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	OUT(1, 0x29, 0xfe, 9, 3, 1, 1, 0, 1, 0, 0, 0, 0);
	IS(1, 0x42, 0x20, 6, 1, 1, 0, 0, 0, 0);
	IN(4, 0x0e, 4, 1, 0x42, 0x20, 0);
	IS(4, 0x0e, 13, 1, 0x29, 0xfe, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0);
	assert(s.asked == 1 && s.done == 1 && !s.refused && !s.parameters && !s.enables);
	/* and stopped: nothing asked, nothing begun */
	OUT(1, 0x29, 0xfe, 9, 0, 1, 1, 0, 3, 0, 0, 0, 0);
	IS(1, 0x42, 0x20, 6, 0, 1, 0, 0, 0, 0);
	IN(4, 0x0e, 4, 1, 0x42, 0x20, 0);
	assert(len == 16 && s.asked == 1 && s.done == 1);

	/* two receivers, 30 ms of 300 passive and 20 of 3000: the first listens most, whichever comes last */
	parameters(1, 0, 480, 48);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 0, 480 & 255, 480 >> 8, 48, 0);
	parameters(2, 0, 4800, 32);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 0, 480 & 255, 480 >> 8, 48, 0);
	/* ... a third that asks the devices for more makes the scan active; one that never listens counts for nothing */
	parameters(4, 1, 1545, 48);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 1, 480 & 255, 480 >> 8, 48, 0);
	parameters(8, 0, 64, 0);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 1, 480 & 255, 480 >> 8, 48, 0);
	assert(s.parameters == 4);
	/* their answers: four, each once, in turn; a fifth is iOS's own */
	for (int i = 0; i < 4; i++) { IN(4, 0x0e, 4, 1, 0x41, 0x20, 0); assert(len == 16 && p[4] == 0x37); }
	IN(4, 0x0e, 4, 1, 0x41, 0x20, 0);
	IS(4, 0x0e, 4, 1, 0x41, 0x20, 0);
	/* the enable clears them: the next scan is not the last one's */
	OUT(1, 0x29, 0xfe, 9, 1, 1, 0, 0, 7, 0, 0, 0, 0);
	IS(1, 0x42, 0x20, 6, 1, 0, 0, 0, 0, 0);
	parameters(2, 0, 4800, 32);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 0, 4800 & 255, 4800 >> 8, 32, 0);
	/* only receivers that never listen: the standard's own 10 ms of 10 */
	OUT(1, 0x29, 0xfe, 9, 0, 1, 0, 0, 7, 0, 0, 0, 0);
	parameters(1, 0, 4800, 0);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 0, 16, 0, 16, 0);

	/* refusals, in both forms the chip has: iOS hears them, with the chip's reason */
	memset(&s, 0, sizeof(s));
	parameters(1, 0, 480, 48);
	IN(4, 0x0e, 4, 2, 0x41, 0x20, 0x0c);
	IS(4, 0x0e, 4, 2, 0x37, 0xfe, 0x0c);
	OUT(1, 0x29, 0xfe, 9, 1, 1, 0, 0, 1, 0, 0, 0, 0);
	IN(4, 0x0f, 4, 0x01, 1, 0x42, 0x20);
	IS(4, 0x0e, 4, 1, 0x29, 0xfe, 0x01);
	assert(s.asked == 1 && s.done == 0 && s.refused == 2 && s.why == 1);

	/* two PHYs: the first speaks */
	OUT(1, 0x37, 0xfe, 19, 1, 0, 5, 0, 1, 0, 64, 0, 48, 0, 0, 0, 1, 80, 0, 80, 0, 0, 0);
	IS(1, 0x41, 0x20, 8, 1, 0, 1, 0, 64, 0, 48, 0);
	/* forms that are not known go as they are */
	OUT(1, 0x37, 0xfe, 11, 1, 0, 1, 0, 1, 0, 64, 0, 48, 0, 0);
	assert(len == 15 && p[1] == 0x37);
	OUT(1, 0x29, 0xfe, 4, 1, 1, 0, 0);
	assert(len == 8 && p[1] == 0x29);
	OUT(1, 0x37, 0xfe, 12, 1, 0, 1);        /* not whole */
	assert(len == 7 && p[1] == 0x37);

	/* the mask of LE events: Apple's, with the extended reports; another length is not one */
	OUT(1, 0x01, 0x20, 8, 0xff, 0xaf, 0x01, 0xfe, 0xc7, 0xff, 0xff, 0xff);
	IS(1, 0x01, 0x20, 8, 0xff, 0xbf, 0x01, 0xfe, 0xc7, 0xff, 0xff, 0xff);
	assert(b2l_bt_lescan_mine(0x2001) && b2l_bt_lescan_mine(0xfe29) && b2l_bt_lescan_mine(0xfe37));

	/* everything else passes: another command, a report, data, another command's answer */
	assert(!b2l_bt_lescan_mine(0x2042) && !b2l_bt_lescan_mine(0xfce9));
	OUT(1, 0xe9, 0xfc, 2, 1, 2);
	IS(1, 0xe9, 0xfc, 2, 1, 2);
	IN(4, 0x3e, 5, 0x0d, 1, 0, 0, 0);
	IS(4, 0x3e, 5, 0x0d, 1, 0, 0, 0);
	IN(4, 0x0e, 4, 1, 0x01, 0x20, 0);
	IS(4, 0x0e, 4, 1, 0x01, 0x20, 0);
	/* and without the room for the longer answer nothing is written past the end */
	s.parameters = 1;
	{ const uint8_t q[] = { 4, 0x0e, 4, 1, 0x41, 0x20, 0 }; memcpy(p, q, 7); assert(b2l_bt_lescan_in(&s, p, 7, 15) == 7 && p[4] == 0x41); }
	puts("ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-bt-lescan-') as temporary:
    root = pathlib.Path(temporary)
    source, binary = root / 'lescan.c', root / 'lescan-test'
    source.write_text(SOURCE, encoding='utf-8')
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) +
                   ['-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(CORE), '-fsanitize=address,undefined',
                    str(source), '-o', str(binary)], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    assert run.returncode == 0 and run.stdout.strip() == 'ok', run.stdout + run.stderr

# the driver uses them: at a packet's first byte with the ring held, and on every answer of the chip's
driver = (CORE / 'B2LBluetooth.cpp').read_text(encoding='utf-8')
send = driver[driver.index('/* TX: as much as the FIFO takes now'):]
assert send.index('IOLockLock(bt_lock);') < send.index('if (tx.used == 0 && !bt_tx_ready())') < send.index('bt_tx[bt_tx_tail++ %')
assert 'b2l_bt_lescan_in(&bt_lescan, buf + start, got - start, B2L_LESCAN_ANSWER)' in driver
print('Bluetooth Low Energy scans: translated for the chip, its own answers given back')
