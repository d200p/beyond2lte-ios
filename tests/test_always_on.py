#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 167: the time on a display that is off. b2l_always_on.h as it is: when a picture is wanted, where it stands, how bright.
B2LAlwaysOn.h as it is, around a made-up panel that knows its own rules: nothing reaches it while pictures go to it, nor before
it is awake; it is lit only with a picture in its memory; whatever happens, it ends dark and asleep, or lit for iOS. Then the
files broken in each way that matters, and the three programs that belong together read for what they say to each other."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'
RULES = (ARM / 'b2l_always_on.h').read_text(encoding='utf-8')
PANEL = (ARM / 'B2LAlwaysOn.h').read_text(encoding='utf-8')
DISPLAY = (ARM / 'B2LFramebuffer.cpp').read_text(encoding='utf-8')
LIGHT = (ARM / 'B2LBacklight.h').read_text(encoding='utf-8')
TALK = (ROOT / 'xnu-overlay/bsd/dev/b2l_home_screen.c').read_text(encoding='utf-8')
BOARD = (ROOT / 'userspace/b2l-always-on.h').read_text(encoding='utf-8')
WHEN = r"""
#include "b2l_always_on.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define S 1000000ull
int main(void)
{
	struct b2l_always_on a; uint64_t w = 9; memset(&a, 0, sizeof(a));
	NEED(!b2l_aon_wants(&a, 5 * S, 100 * S, &w) && w == 0);                 /* the display is on: until it changes */
	b2l_aon_screen(&a, true, 10 * S);
	NEED(!b2l_aon_wants(&a, 10 * S, 119 * S, &w) && w == B2L_AON_AFTER_US); /* its own way to sleep first */
	NEED(!b2l_aon_wants(&a, 10 * S + 500000, 119 * S + 500000, &w) && w == 100000);
	NEED(b2l_aon_wants(&a, 10 * S + 600000, 119 * S + 600000, &w) && a.number == 1 && a.minute == 1);
	b2l_aon_screen(&a, true, 11 * S);                                       /* said twice: nothing new */
	NEED(!b2l_aon_wants(&a, 10 * S + 700000, 119 * S + 700000, &w) && w == 315000);
	NEED(!b2l_aon_wants(&a, 11 * S, 120 * S, &w) && w == B2L_AON_LATE_US);  /* woken on the dot, or a little early */
	NEED(b2l_aon_wants(&a, 11 * S + 15000, 120 * S + 15000, &w) && a.number == 2 && a.minute == 2);
	NEED(!b2l_aon_wants(&a, 12 * S, 121 * S, &w) && w == 59 * S + 15000);
	NEED(b2l_aon_wants(&a, 13 * S, 1000 * S, &w) && a.number == 3);         /* the clock was set: at once */
	NEED(b2l_aon_wants(&a, 14 * S, 500 * S, &w) && a.number == 4);
	b2l_aon_screen(&a, false, 20 * S); NEED(!b2l_aon_wants(&a, 21 * S, 560 * S, &w) && w == 0);
	b2l_aon_screen(&a, true, 22 * S); NEED(b2l_aon_wants(&a, 23 * S, 501 * S, &w) && a.number == 5);       /* the same minute, another dark */
	a.number = UINT32_MAX; NEED(b2l_aon_wants(&a, 90 * S, 561 * S, &w) && a.number == 1);
	/* where it stands: all of the grid, evenly, never the same place twice running */
	static int seen[2 * B2L_AON_MOVES_X + 1][2 * B2L_AON_MOVES_Y + 1]; int places = 0, px = 99, py = 99;
	for (uint64_t m = 29000000; m < 29000000 + 143; m++) {
		int32_t x, y; b2l_aon_moves(m, &x, &y);
		NEED(x >= -B2L_AON_MOVES_X && x <= B2L_AON_MOVES_X && y >= -B2L_AON_MOVES_Y && y <= B2L_AON_MOVES_Y && x != px && y != py);
		places += !seen[x + B2L_AON_MOVES_X][y + B2L_AON_MOVES_Y]++; px = x; py = y;
	}
	NEED(places == 143);
	/* what is believed */
	struct b2l_aon_answer w4 = { 1, 1440, 460, 300 }; const uint64_t whole = sizeof(w4) + 460 * 1440;
	NEED(sizeof(w4) == 16 && sizeof(struct b2l_aon_ask) == 16 && b2l_aon_answer_is_well(&w4, whole, 2904));
	NEED(!b2l_aon_answer_is_well(&w4, whole - 1, 2904) && !b2l_aon_answer_is_well(&w4, whole + 1, 2904) && !b2l_aon_answer_is_well(&w4, whole, 759));
	NEED(b2l_aon_answer_is_well(&w4, whole, 760));
	w4.top = 0xffffff00u; NEED(!b2l_aon_answer_is_well(&w4, whole, 2904)); w4.top = 300; w4.width = 1439; NEED(!b2l_aon_answer_is_well(&w4, whole, 2904));
	w4 = (struct b2l_aon_answer){ 1, 1440, 901, 0 }; NEED(!b2l_aon_answer_is_well(&w4, 16 + 901 * 1440, 2904));
	w4 = (struct b2l_aon_answer){ 0, 1440, 0, 0 }; NEED(!b2l_aon_answer_is_well(&w4, 16, 2904)); w4.number = 7; NEED(b2l_aon_answer_is_well(&w4, 16, 2904));
	/* how bright: iOS takes the display down to 0 on the way off */
	struct b2l_aon_light l = { 0, 0 }; b2l_aon_lit(&l, 155, 100 * S);
	for (int i = 0; i < 40; i++) b2l_aon_lit(&l, 150 - 4 * i > 0 ? 150 - 4 * i : 0, 160 * S + i * 16000);
	NEED(l.nits == 150 && b2l_aon_level(l.nits) == 2); b2l_aon_lit(&l, 600, 161 * S); NEED(b2l_aon_level(l.nits) == 3);
	b2l_aon_lit(&l, 30, 172 * S); NEED(b2l_aon_level(l.nits) == 1); b2l_aon_lit(&l, 5, 190 * S); NEED(b2l_aon_level(l.nits) == 0); b2l_aon_lit(&l, 0, 220 * S); NEED(l.nits == 5);
	NEED(b2l_aon_pixel(0) == 0xff000000u && b2l_aon_pixel(255) == 0xffffffffu && b2l_aon_pixel(0x12) == 0xff121212u);
	puts("when: ok"); return 0;
}
"""
SHOWN = r"""
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include "b2l_always_on.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define ROWS 1000u
#define WIDE 1472u
alignas(64) static uint32_t memory[ROWS][WIDE];         /* what the display controller sends */
static uint32_t panel[ROWS];                            /* the first pixel of each row, as the panel has it */
static uint32_t panel_mid[ROWS];
static bool awake, lit, low, frames, key2; static unsigned out_at, deaf_light, shown_for, sent, mif = 9, slept, refuse_from, lost_wish; static int lines, cuts;
static void b2l_mif_for_display(int on) { mif = on; }
static void b2l_diag_record(const char *f, ...) { (void)f; lines++; }
#define B2L_PANEL_ON_PACKETS 25u
static const uint8_t kPanelKey2On[] = { 0xf0, 0x5a, 0x5a }, kPanelKey2Off[] = { 0xf0, 0xa5, 0xa5 };
struct AppleCLCD {
	bool fBlanked, fPanelInit, fPanelSleep, fHoldFrames, fPanelAsleep, fAonShown; int fBlankWanted; uint32_t fAorWanted, fOutWidth, fOutHeight, fRowBytes;
	uint32_t fAonTop, fAonRows, fAonFailures, fAonTimes, fAonPictures; uintptr_t fPixels;
	bool dcsWrite(const uint8_t *b, size_t n) {
		NEED(!frames && awake && mif != 0);
		if (refuse_from && ++sent >= refuse_from) return false;
		if (b[0] == 0xf0) { key2 = b[1] == 0x5a; return n == 3; }
		if (b[0] == 0xb1) NEED(key2 && n == 3);
		if (b[0] == 0xbb && b[1] == 5) NEED(key2 && n == 7);
		if (b[0] == 0xf4) NEED(key2 && n == 6);
		if (b[0] == 0x53) { NEED(n == 2); NEED(b[1] == 0 || slept - out_at >= 124); low = b[1] != 0; }
		return true;
	}
	unsigned panelOn(void) { NEED(!frames && !awake); awake = true; out_at = slept; return refuse_from == 1 ? 21 : 22; }
	void panelRested(unsigned ms) { if (slept - out_at < ms) slept += ms - (slept - out_at); }
	unsigned panelLit(void) { NEED(awake && !frames); if (deaf_light && deaf_light--) return 2; lit = true; return 3; }
	unsigned panelOff(void) { NEED(!frames && (!low || refuse_from)); lit = awake = low = false; return 6; }
	void powerCut(void) { NEED(!awake && fPanelAsleep && !fAonShown && !frames && mif != 0); cuts++; }      /* round 171 */
	bool holdFrames(bool hold) { if (!hold) NEED(mif != 0 && awake); frames = !hold; return true; }
	unsigned alwaysOnEnter(unsigned level); unsigned alwaysOnLeave(void); void alwaysOnDraw(const uint8_t *grey, uint32_t rows, uint32_t top); void alwaysOnSend(void);
	bool alwaysOnShow(const uint8_t *grey, uint32_t rows, uint32_t top, unsigned level); void alwaysOnDark(void); bool alwaysOnWake(void); bool firstLight(void);
};
static AppleCLCD d;
static void IOSleep(unsigned ms) { slept += ms; if (frames) { NEED(!lit || low || ms >= 100); shown_for += ms; } if (frames && ms >= 34) for (unsigned y = 0; y < ROWS; y++) { panel[y] = memory[y][0]; panel_mid[y] = memory[y][700]; } if (lost_wish && slept >= lost_wish) d.fBlankWanted = 0; }
#define B2L_DCS(table) dcsWrite(table, sizeof(table))
#include "B2LAlwaysOn.h"
static uint8_t grey[900 * 1440];
static void off(void)
{
	memset(&d, 0, sizeof(d)); d.fBlanked = d.fPanelInit = d.fPanelSleep = d.fHoldFrames = d.fPanelAsleep = true; d.fBlankWanted = 1; d.fAorWanted = 0xbc9;
	d.fOutWidth = 1440; d.fOutHeight = ROWS; d.fRowBytes = WIDE * 4; d.fPixels = (uintptr_t)memory; awake = lit = low = frames = key2 = false; sent = refuse_from = slept = lost_wish = 0; mif = 0; lines = 0;
	for (unsigned y = 0; y < ROWS; y++) for (unsigned x = 0; x < WIDE; x++) memory[y][x] = 0xff010101u; for (unsigned y = 0; y < ROWS; y++) panel[y] = panel_mid[y] = 0xff010101u;
}
static void is(unsigned top, unsigned rows, uint32_t mid) { for (unsigned y = 0; y < ROWS; y++) { NEED(panel_mid[y] == (y >= top && y < top + rows ? mid : 0xff000000u)); NEED(panel[y] == panel_mid[y]); NEED(memory[y][1440] == 0xff000000u); } }
int main(void)
{
	memset(grey, 0x80, sizeof(grey));
	off(); NEED(!d.alwaysOnShow(NULL, 0, 0, 1) && !awake && mif == 0);                              /* dark, and dark is wanted */
	NEED(d.alwaysOnShow(grey, 460, 300, 1) && awake && lit && low && !frames && !key2 && !d.fPanelAsleep && mif == 0 && d.fAonPictures == 1 && lines == 1); is(300, 460, 0xff808080u);
	const unsigned first = slept; memset(grey, 0x20, sizeof(grey)); NEED(d.alwaysOnShow(grey, 460, 320, 1) && low && lit && mif == 0 && slept - first == 110); is(320, 460, 0xff202020u);
	NEED(d.alwaysOnShow(grey, 100, 10, 1)); is(10, 100, 0xff202020u); NEED(d.alwaysOnShow(grey, 460, 540, 1)); is(540, 460, 0xff202020u);
	NEED(d.alwaysOnShow(NULL, 0, 0, 1) && !awake && !lit && !low && d.fPanelAsleep && !d.fAonShown && mif == 0 && cuts == 1); is(0, 0, 0); /* the switch went off */
	NEED(!d.alwaysOnWake());                                                                        /* iOS wants it: the long way */
	NEED(d.alwaysOnShow(grey, 460, 300, 3) && d.fAonTimes == 2); mif = 1; NEED(d.alwaysOnWake() && awake && lit && !low && !d.fPanelAsleep && !d.fAonShown && !d.alwaysOnWake());
	/* a wake: the picture is in the panel before its light is on */
	off(); mif = 1; d.panelOn(); shown_for = 0; memset(panel, 0x5a, sizeof(panel)); NEED(d.firstLight() && lit && !frames && shown_for >= 34 && slept - out_at >= 50 && slept - out_at < 120 && panel[0] == 0xff010101u && panel[ROWS - 1] == 0xff010101u);
	off(); mif = 1; d.panelOn(); deaf_light = 2; NEED(d.firstLight() && lit); off(); mif = 1; d.panelOn(); deaf_light = 3; NEED(!d.firstLight() && !lit && !frames); deaf_light = 0;
	/* not now */
	off(); d.fBlankWanted = 0; NEED(!d.alwaysOnShow(grey, 460, 300, 1)); d.fBlankWanted = 1; d.fBlanked = false; NEED(!d.alwaysOnShow(grey, 460, 300, 1)); d.fBlanked = true;
	d.fAorWanted = 0; NEED(!d.alwaysOnShow(grey, 460, 300, 1)); d.fAorWanted = 1; d.fHoldFrames = false; NEED(!d.alwaysOnShow(grey, 460, 300, 1)); d.fHoldFrames = true;
	d.fPanelAsleep = false; NEED(!d.alwaysOnShow(grey, 460, 300, 1)); d.fPanelAsleep = true; d.fPanelInit = false; NEED(!d.alwaysOnShow(grey, 460, 300, 1)); d.fPanelInit = true;
	d.fOutWidth = 1080; NEED(!d.alwaysOnShow(grey, 460, 300, 1) && !awake && mif == 0 && !slept);
	/* the display is wanted while the panel wakes for the time: it is lit at once, and out of its low power mode */
	off(); lost_wish = 1; NEED(!d.alwaysOnShow(grey, 460, 300, 1) && awake && lit && d.fAonShown && d.fAonTimes == 0 && mif != 0); NEED(d.alwaysOnWake() && !low && lit);
	/* a panel that does not answer: dark, and after two times left alone */
	for (unsigned from = 1; from <= 10; from++) { off(); refuse_from = from; NEED(!d.alwaysOnShow(grey, 460, 300, 1) && d.fPanelAsleep && !lit && !d.fAonShown && d.fAonFailures == 1 && mif == 0);
		refuse_from = 0; NEED(d.alwaysOnShow(grey, 460, 300, 1) && lit); NEED(d.alwaysOnShow(NULL, 0, 0, 1)); refuse_from = 1; sent = 0; NEED(!d.alwaysOnShow(grey, 460, 300, 1) && d.fAonFailures == 2);
		refuse_from = 0; const unsigned s = slept; NEED(!d.alwaysOnShow(grey, 460, 300, 1) && slept == s); }
	off(); NEED(d.alwaysOnShow(grey, 460, 300, 1)); mif = 1; refuse_from = 5; sent = 0; NEED(!d.alwaysOnWake() && d.fPanelAsleep && !d.fAonShown && d.fAonFailures == 1);
	puts("shown: ok"); return 0;
}
"""

BARRIER = '__asm__ volatile("dsb sy":::"memory");'          # the phone's processor's alone
assert PANEL.count(BARRIER) == 1


def run(rules, panel):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'b2l_always_on.h').write_text(rules, encoding='utf-8')
        (d / 'B2LAlwaysOn.h').write_text(panel.replace(BARRIER, ''), encoding='utf-8')
        (d / 'w.c').write_text(WHEN, encoding='utf-8')
        (d / 's.cpp').write_text(SHOWN, encoding='utf-8')
        said = ''
        for tool, name, std in (('clang', 'w.c', 'c11'), ('clang++', 's.cpp', 'c++17')):
            subprocess.run([tool, '-std=' + std, '-O1', '-Wall', '-Wno-unused-const-variable', '-Wno-unused-function', '-I', str(d), str(d / name), '-o', str(d / 't')],
                           check=True, capture_output=True)
            r = subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)
            said += r.stdout + r.stderr
            if r.returncode:
                return False, said
        return True, said


well, said = run(RULES, PANEL)
assert well, said
for old, new in [
    ('		*wait = B2L_AON_AFTER_US - (now - a->since);\n		return false;', '		*wait = 0;'),
    ('a->asked && (a->minute == minute || into < B2L_AON_LATE_US)', 'a->asked && a->minute == minute'),
    ('		a->asked = false;\n', ''),
    ('(now - a->since < B2L_AON_AFTER_US)', '(false)'),
    ('w->top <= panel_rows &&\n	       w->rows <= panel_rows - w->top', 'w->rows + w->top <= panel_rows'),
    ('nits >= l->nits || now - l->at >= 10000000u', 'true'),
    ('a->number == UINT32_MAX ? 1 : a->number + 1', 'a->number + 1'),
    ('minute * 4 % 11', 'minute % 13 % 11'),
]:
    assert RULES.count(old) == 1, old
    assert not run(RULES.replace(old, new), PANEL)[0], 'not noticed: ' + old
for old, new in [
    ('__atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) != 1 || fAonFailures', 'false || fAonFailures'),
    ('fAorWanted == 0 || ', ''),
    ('(!fPanelAsleep || rows == 0)', '(rows == 0)'),
    ('	(void)alwaysOnLeave();\n	(void)panelOff();', '	(void)panelOff();'),
    ('	fAonTop = top;\n', ''),
    ('		panelRested(124);  ', '		'),
    ('	(void)holdFrames(false);\n	IOSleep(36);\n	(void)holdFrames(true);', '	IOSleep(36);'),
    ('panelRested(50);', ''),
    ('fAonShown ? first : 0', 'first'),
    ('2 * x + 1 < B2L_AON_WIDTH', 'true'),
    ('			alwaysOnDark();\n			b2l_mif_for_display(0);\n			return false;', '			b2l_mif_for_display(0);\n			return false;'),
    ('			(void)panelLit();       /* somebody', '			/* somebody'),
    ('	IOSleep(110);\n	(void)holdFrames(true);\n', '	IOSleep(110);\n'),
    ('fAonFailures >= B2L_AON_FAILURES', 'false'),
]:
    assert PANEL.count(old) == 1, old
    assert not run(RULES, PANEL.replace(old, new))[0], 'not noticed: ' + old

# the display: off for iOS all the while; the low power mode ends before anything else is said to the panel
light = DISPLAY[DISPLAY.index('auto light = [this]()'):DISPLAY.index('bool held = holdFrames(false);')]
assert light.index('alwaysOnWake()') < light.index('if (!fPanelAsleep && !awake) return;') < light.index('panelOn()') < light.index('aorPackets(fAorWanted)') < light.index('firstLight()')
power = DISPLAY[DISPLAY.index('\nb2l_fb_display_power(int on)\n'):]
assert power.index('thread_call_enter(fb->fBlankCall);') < power.index('b2l_home_screen_display(!on);') < power.index('\n}\n')
shown = DISPLAY[DISPLAY.index('\nb2l_fb_always_on('):]
assert shown.index('IOLockLock(fb->fPanelLock);') < shown.index('alwaysOnShow(') < shown.index('IOLockUnlock(fb->fPanelLock);') < shown.index('\n}\n')
assert '(fb == NULL || !fb->fAonShown)' in DISPLAY and 'gB2LDisplayOff' not in PANEL and 'b2l_aon_lit(&fAonLight, nits16 >> 16' in LIGHT
# who may, and that nobody waits with the lock held by the panel
body = TALK[TALK.index('sysctl_always_on SYSCTL_HANDLER_ARGS'):]
assert body.index('return ENOTSUP;') < body.index('from_springboard()') < body.index('always_on_answer(req)') < body.index('always_on_ask(&ask)')
answer = TALK[TALK.index('\nalways_on_answer('):TALK.index('sysctl_always_on SYSCTL')]
assert answer.index('b2l_aon_answer_is_well(') < answer.index('kalloc_data(') < answer.index('lck_mtx_unlock(&home_lock)') < answer.index('b2l_fb_always_on(') < answer.index('kfree_data(')
assert '+bsd/dev/b2l_home_screen.c optional b2l' in (ROOT / 'patches/0108-b2l-home-screen.patch').read_text()
# the library in SpringBoard: the same words, and the picture where the kernel takes it
words = lambda text, name: re.sub(r'\s+', ' ', re.search(r'struct ' + name + r' \{(.*?)\};', text, re.S).group(1).split('/*')[0]).strip()
fields = lambda text, name: re.findall(r'\b(number|width|move_x|move_y|rows|top)\b', re.sub(r'/\*.*?\*/', '', re.search(r'struct ' + name + r' \{(.*?)\};', text, re.S).group(1)))
assert fields(RULES, 'b2l_aon_ask') == fields(BOARD, 'aon_ask') == ['number', 'width', 'move_x', 'move_y']
assert fields(RULES, 'b2l_aon_answer') == fields(BOARD, 'aon_answer') == ['number', 'width', 'rows', 'top']
number = lambda text, name: int(re.search(r'#define ' + name + r'\s+(\d+)', text).group(1))
assert number(BOARD, 'AON_ROWS') <= number(RULES, 'B2L_AON_ROWS_MOST') and number(BOARD, 'AON_TOP') > number(RULES, 'B2L_AON_MOVES_Y')
assert '"' + 'kern.b2l_always_on"' in BOARD and '_kern, OID_AUTO, b2l_always_on,' in TALK
library = (ROOT / 'userspace/b2l-kbd.c').read_text(encoding='utf-8')
assert library.count('#include "b2l-always-on.h"\n') == 1 and library.count('\t\taon_install(args);\n') == 1
# a name for every call, in the calls' order
calls = re.search(r'static struct aon_calls \{(.*?)\} aon_do;', BOARD, re.S).group(1)
assert calls.count('(*') + calls.count('*k_') == len(re.findall(r'"\w+"', re.search(r'aon_names\[\] = \{(.*?)\};', BOARD, re.S).group(1))) == 14
print('the time on a display that is off: ok')
