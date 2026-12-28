#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Brightness arithmetic: every level iOS can ask for stays inside the panel's normal range and goes one way."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
MODEL = ROOT / 'xnu-overlay/iokit/Kernel/arm/b2l_backlight_model.h'

TEST = r'''
#include <assert.h>
#include <string.h>
int main(void)
{
	uint32_t last = b2l_aor_for_nits(0);
	assert(last == 3017 && b2l_aor_for_nits(65536) == 3017);
	for (uint64_t n = 0; n <= 2200ull << 16; n += 997) {
		const uint32_t aor = b2l_aor_for_nits((uint32_t)n);
		assert(b2l_aor_allowed(aor) && aor <= last);
		last = aor;
	}
	assert(last == 20 && b2l_aor_for_nits(1060u << 16) == 20 && b2l_aor_for_nits(UINT32_MAX) == 20);
	assert(!b2l_aor_allowed(0x13) && !b2l_aor_allowed(0xbca) && !b2l_aor_allowed(0) && !b2l_aor_allowed(0xffff));

	/* a fade from anywhere to anywhere ends, never leaves the range and never passes its target */
	for (uint32_t from = B2L_AOR_BRIGHTEST; from <= B2L_AOR_DARKEST; from += 41) {
		for (uint32_t to = B2L_AOR_BRIGHTEST; to <= B2L_AOR_DARKEST; to += 37) {
			uint32_t now = from;
			unsigned steps = 0;
			while (now != to) {
				const uint32_t next = b2l_aor_fade(now, to);
				assert(b2l_aor_allowed(next) && next != now && (now > to ? next >= to && next < now : next <= to && next > now));
				now = next;
				assert(++steps < 40);
			}
		}
	}
	assert(b2l_aor_fade(500, 500) == 500);

	/* the slider's table: 1 to 2175 nits, always rising (CoreBrightness looks values up in it both ways) */
	assert(b2l_bl_slider_nits(0) == 65536 && b2l_bl_slider_nits(100) == 2175u << 16 && b2l_bl_slider_nits(250) == 2175u << 16);
	for (uint32_t p = 1; p < B2L_BL_TABLE_STEPS; p++) {
		assert(b2l_bl_slider_nits(p) > b2l_bl_slider_nits(p - 1));
	}

	/* the current limit: read back whole or not at all */
	uint8_t said[B2L_ACL_BYTES];
	memcpy(said, b2l_acl_control + 1, sizeof(said));
	assert(b2l_acl_control[0] == 0xb4 && b2l_acl_reads_back(said, B2L_ACL_BYTES));
	assert(!b2l_acl_reads_back(said, B2L_ACL_BYTES - 1) && !b2l_acl_reads_back(said, 0));
	for (unsigned i = 0; i < B2L_ACL_BYTES; i++) {
		said[i] ^= 1;
		assert(!b2l_acl_reads_back(said, B2L_ACL_BYTES));
		said[i] ^= 1;
	}

	/* what the light sensor's hub is told: Samsung's own numbers at the two ends, always darker with more dark lines */
	uint32_t brightness, dark, brightest = 0, darkest = 0;
	b2l_panel_told(0x14, &brightness, &dark);
	assert(brightness == 25500 && dark == 65);
	b2l_panel_told(0x476, &brightest, &dark); assert(dark == 3727);
	b2l_panel_told(0x602, &brightest, &dark); assert(dark == 5020);
	b2l_panel_told(0xbc9, &brightest, &dark);
	assert(dark == 9847 && brightest >= 2800 && brightest <= 3600);         /* 6.5 of 420 nits: between its steps for 6 and 7 */
	b2l_panel_told(0, &brightest, &darkest); assert(brightest == 25500 && darkest == 65);
	brightest = UINT32_MAX; darkest = 0;
	for (uint32_t aor = B2L_AOR_BRIGHTEST; aor <= B2L_AOR_DARKEST; aor++) {
		b2l_panel_told(aor, &brightness, &dark);
		assert(brightness <= brightest && dark >= darkest && brightness <= 25500 && dark <= 10000);
		brightest = brightness; darkest = dark;
	}
	/* the panel's count: its command, its settings, six areas inside the glass, the last on the light sensor */
	assert(sizeof(b2l_panel_count) == 61 && b2l_panel_count[0] == 0xe1 && b2l_panel_count[1] == 5 && b2l_panel_count[12] == 0x3f);
	for (unsigned i = 0; i < 6; i++) {
		const uint8_t *a = b2l_panel_count + 13 + 8 * i;
		assert((a[0] << 8 | a[1]) < (a[4] << 8 | a[5]) && (a[2] << 8 | a[3]) < (a[6] << 8 | a[7]) && (a[4] << 8 | a[5]) < 1440 && (a[6] << 8 | a[7]) < 3040);
	}
	return 0;
}
'''

with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    source = work / 'backlight.c'
    source.write_text(MODEL.read_text() + TEST)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(source), '-o', str(work / 'backlight')], check=True)
    subprocess.run([str(work / 'backlight')], check=True)

# the current limit: only on a panel at a normal level, looked at once, sent again after a wake, and its argument
code = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LBacklight.h').read_text(encoding='utf-8')
frame = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp').read_text(encoding='utf-8')
assert 'fPanelLimit = limit != 0 && b2l_aor_allowed(start) && currentLimit(true);' in code
assert 'PE_parse_boot_argn("b2l_panel_acl", &limit' in code
assert 'const bool limit = !fPanelLimit || currentLimit(false);' in frame
print('brightness to AOR, fades, the slider table and the current limit: PASS')
