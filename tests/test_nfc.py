#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 151: the NFC controller's first words (xnu-overlay/bsd/dev/b2l_nfc.h and b2l_nfc.c).

The whole driver, its registers in the place of the real ones: a made-up PMIC, clocks, pins, I2C controller and chip. The
chip speaks NCI 2.0 or 1.1, sleeps through the first message, says nothing, refuses, answers nonsense, is not there. After
each of them it must be off and everything as it was found. Then the driver broken on purpose, each time caught.
"""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV = ROOT / 'xnu-overlay/bsd/dev'
HOST = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t; typedef void *thread_t; typedef int wait_result_t; typedef void *event_t;
#undef __unused
#define __unused __attribute__((unused))
#define KERN_SUCCESS 0
extern const char *scene;
#define SCENE(s) (strcmp(scene, s) == 0)
static int arg_nfc = -1;
static bool PE_parse_boot_argn(const char *n, void *v, unsigned s) { if (strcmp(n, "b2l_idle_chips") == 0) return false; assert(strcmp(n, "b2l_nfc") == 0 && s == 4); if (arg_nfc < 0) return false; *(int *)v = arg_nfc; return true; }
static vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t size) { (void)size; return pa; }
static char log_[8][256]; static unsigned lines;
static void keep(const char *f, va_list a) { assert(lines < 8); const int n = vsnprintf(log_[lines], 256, f, a); assert(n > 0 && n < 256 && log_[lines++][n - 1] == '\n'); }
void b2l_diag_record(const char *f, ...) { va_list a; va_start(a, f); keep(f, a); va_end(a); }
static int said(const char *f, ...) { va_list a; va_start(a, f); keep(f, a); va_end(a); return 0; }
static bool logged(const char *s) { for (unsigned i = 0; i < lines; i++) if (strstr(log_[i], s)) return true; return false; }

/* ---- the made-up phone ---- */
static uint64_t us;                                     /* its time */
static uint8_t l22 = 0x2c; static bool pmic_dead;       /* 1.8 V, off */
static uint32_t gpp5[3] = { 0, 0, 0x5 }, gpp6[3] = { 0x22, 0, 0 }, clkout = 0x0d01, cmu_[0x1000], usi = 0, begun_pins;
static uint32_t ctl, aut, status_, addr_, conf; static unsigned resets;
static uint8_t txq[80]; static unsigned txn;
static const uint8_t *rxp; static unsigned rxn, rx_wanted;
/* the chip */
static bool on_; static uint64_t on_at, off_at; static unsigned orders, passed, sleeps;
static uint8_t say_[2][300]; static unsigned say_n, say_i, say_at; static uint64_t say_when;
static bool l22_on(void) { return (l22 & 0xc0) == 0xc0; }
static bool clock_on(void) { return (clkout & 0x3f01) == 0; }
static void chip_says(const uint8_t *d, unsigned n) { assert(say_n < 2); memcpy(say_[say_n++], d, n); say_when = us + 3000; }
static bool chip_asks(void) { return on_ && l22_on() && say_i < say_n && us >= say_when; }
static void chip_hears(const uint8_t *d, unsigned n)
{
	orders++;
	assert(on_ && clock_on() && us - on_at >= 25000 && (gpp6[1] >> 3 & 1) == 1);
	if (SCENE("silent")) return;
	if (d[1] == 0) {
		assert(n == 4 && d[0] == 0x20 && d[2] == 1 && d[3] == 1);
		if (SCENE("refuses")) { chip_says((const uint8_t[]){ 0x40, 0, 1, 3 }, 4); return; }
		if (SCENE("nonsense")) { chip_says((const uint8_t[]){ 0xff, 0xff, 0xff, 0xff }, 4); return; }
		if (SCENE("nci1")) { chip_says((const uint8_t[]){ 0x40, 0, 3, 0, 0x11, 1 }, 6); return; }
		if (SCENE("notice first")) { chip_says((const uint8_t[]){ 0x6f, 1, 1, 9 }, 4); chip_says((const uint8_t[]){ 0x40, 0, 3, 0, 0x10, 1 }, 6); return; }
		chip_says((const uint8_t[]){ 0x40, 0, 1, 0 }, 4);
		if (SCENE("half")) return;
		chip_says((const uint8_t[]){ 0x60, 0, 9, 2, 1, 0x20, 0x75, 4, 0x82, 0x0a, 0x11, 0x06 }, 12);
		return;
	}
	assert(d[1] == 1);
	if (SCENE("nci1") || SCENE("notice first")) {
		assert(n == 3 && d[2] == 0);
		chip_says((const uint8_t[]){ 0x40, 1, 20, 0, 0x02, 0x0e, 0x02, 0, 3, 0x80, 0x81, 0x82, 1, 0xff, 1, 0xff, 0xff, 0, 0x75, 0x71, 0x04, 0x13, 0x05 }, 23);
		return;
	}
	assert(n == 5 && d[2] == 2 && d[3] == 0 && d[4] == 0);
	if (SCENE("init refused")) { chip_says((const uint8_t[]){ 0x40, 1, 1, 6 }, 4); return; }
	chip_says((const uint8_t[]){ 0x40, 1, 24, 0, 0x1a, 0x7e, 0x06, 0x01, 1, 0xff, 1, 0xff, 0xff, 1, 0xff, 0, 5, 0, 0, 1, 0, 2, 0, 3, 0, 0x90, 0 }, 27);
}
/* what the kernel's own lets be written (B2LMali.cpp) */
MAYWRITE
static int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v)
{
	assert(type == 1 && reg == 0x5b && (func == 0 || b2l_pmic_may_write(reg, *v)));
	assert(!b2l_pmic_may_write(0x5b, 0xed) && !b2l_pmic_may_write(0x5b, 0xeb) && !b2l_pmic_may_write(0x5c, 0xec) && !b2l_pmic_may_write(0x57, 0xe9));
	if (pmic_dead) return -1;
	if (func == 0) *v = l22; else { assert((*v & 0x3f) == 0x2c); l22 = *v; }
	return 0;
}
static uint32_t *pin_word(uintptr_t a)
{
	if (a >= 0x10830020 && a < 0x1083002c) return &gpp5[(a - 0x10830020) / 4];
	assert(a >= 0x10830040 && a < 0x1083004c); return &gpp6[(a - 0x10830040) / 4];
}
static void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
	uint32_t *w = pin_word((uintptr_t)reg), was = *w; assert((value & ~mask) == 0);
	*w = (was & ~mask) | value; begun_pins++;
	if (w >= gpp6 && w < gpp6 + 3) {
		assert((*w & (w == gpp6 ? 0xffu : 3u)) == (was & (w == gpp6 ? 0xffu : 3u)));    /* the light's bus */
		const bool held = (gpp6[0] >> 8 & 15) == 1 && (gpp6[1] >> 2 & 1) == 1, now = !held && (gpp6[0] >> 8 & 15) == 1;
		if (now && !on_) { on_at = us; assert(us - off_at >= 20000 && l22_on() && (gpp6[1] >> 3 & 1) == 0); }
		if (held && (on_ || off_at == 0)) off_at = us;
		on_ = now;
	}
}
static uint32_t rd(vm_offset_t b, uint32_t off)
{
	us++;
	switch (b) {
	case 0x15860000: assert(off == 0xa0c); return clkout;
	case 0x10830000: return *pin_word(b + off);
	case 0x15850000: assert(off == 0x24 || off == 0x44); return off == 0x24 ? (uint32_t)chip_asks() << 2 | 0xf8 : (uint32_t)(on_ ? 1 : 0) << 6;
	case 0x10800000: return cmu_[off / 4];
	case 0x10821000: assert(off == 0x28); return usi;
	}
	assert(b == 0x108e0000 && (cmu_[0x20c8 / 4] >> 20 & 3) == 3 && (cmu_[0x20cc / 4] >> 20 & 3) == 3 && (cmu_[0x2070 / 4] >> 20 & 3) == 3);
	switch (off) {
	case 0x00: return ctl;
	case 0x24: return status_;
	case 0x30: return (rxn == 0 ? 1u << 24 : 0) | (txn == 0 ? 1u << 8 : 0) | (txn >= 64 ? 1u << 7 : 0);
	case 0x38: { assert(rxn > 0); rxn--; const uint8_t v = *rxp++; if (rxn == 0) status_ |= 1u << 7; return v; }
	case 0x40: return conf;
	}
	return 0;
}
/* round 171: the heart rate sensor on the same wires, with a supply of its own switch's making; it forgets where it is read from never */
static uint8_t heart_mode = 0x03, heart_at, heart_out; static unsigned heart_asked, heart_resets;
static void run(void)
{
	const unsigned n = aut & 0xffff; const bool in = aut >> 16 & 1;
	if (addr_ == (7u << 24 | 0x57u << 10)) {
		assert((aut >> 17 & 1) == 1 && n > 0 && gpp5[2] == 0 && (gpp5[0] & 0xff) == 0x22 && !on_);
		if (!l22_on() || SCENE("no heart")) { status_ |= 1u << 10; txn = 0; return; }
		if (in) { assert(n == 1); heart_out = heart_at == 0xff ? (SCENE("other heart") ? 0x15 : 0x2b) : heart_at == 9 ? heart_mode : 0; rxp = &heart_out; rxn = 1; return; }
		if (txn < n) return;
		heart_asked++; heart_at = txq[0];
		if (n == 2) { assert(txq[0] == 9 && !SCENE("other heart")); if (txq[1] == 0x40) { heart_mode = 0; heart_resets++; } else { assert(txq[1] == 0x80 && heart_resets == 1); heart_mode = 0x80; } }
		txn = 0; status_ |= 1u << 7;
		return;
	}
	assert((aut >> 17 & 1) == 1 && addr_ == (7u << 24 | 0x27u << 10) && n > 0 && (conf >> 31) == 1 && gpp5[2] == 0 && (gpp5[0] & 0xff) == 0x22);
	const bool there = on_ && l22_on() && !SCENE("absent") && us - on_at >= 10000;
	if (!there || (!in && SCENE("sleeps first") && sleeps++ == 0)) { status_ |= 1u << 10; txn = 0; return; }
	if (!in) { rx_wanted = 0; if (txn >= n) { assert(txn == n); chip_hears(txq, n); txn = 0; status_ |= 1u << 7; } return; }
	assert(chip_asks() && say_at + n <= sizeof(say_[0]));
	rxp = say_[say_i] + say_at; rxn = n; say_at += n; passed += n;
	if (say_at == 3u + say_[say_i][2] || (SCENE("nonsense") && say_at == 3)) { say_i++; say_at = 0; say_when = us + 2000; if (say_i == say_n) say_i = say_n = 0; }
}
static void wr(vm_offset_t b, uint32_t off, uint32_t v)
{
	us++;
	switch (b) {
	case 0x15860000: assert(off == 0xa0c && ((v ^ clkout) & ~0x3f01u) == 0); clkout = v; return;
	case 0x10800000: assert(off == 0x220 || off == 0x1820 || off == 0x2030 || off == 0x2094 || off == 0x2070 || off == 0x20c8 || off == 0x20cc ||
	    off == 0x3010 || off == 0x3034 || off == 0x3050); cmu_[off / 4] = v; return;
	case 0x10821000: assert(off == 0x28 && v == 4); usi = v; return;
	}
	assert(b == 0x108e0000 && usi == 4);
	switch (off) {
	case 0x00: if (v >> 31) { resets++; txn = rxn = 0; status_ = 0; } ctl = v; return;
	case 0x24: status_ &= ~v; return;
	case 0x34: assert(txn < 64 && (ctl & 0xc0) == 0x80); txq[txn++] = (uint8_t)v; if (aut >> 31 && txn == (aut & 0xffff)) { run(); } return;
	case 0x40: conf = v; return;
	case 0x44: aut = v; if (v >> 31 && (v >> 16 & 1)) { assert((ctl & 0xc0) == 0x40); run(); } return;
	case 0x70: addr_ = v; return;
	}
}
static void delay(int t) { us += (unsigned)t; }
static void nap(void *ctx, unsigned ms) { (void)ctx; us += ms * 1000ull; }
/* the mark on the disk */
static char mark_; static bool mark_no;
static bool b2l_try_begin(const char *p) { assert(strcmp(p, "/usr/local/lib/.b2l-nfc") == 0); if (mark_no) return false; mark_ = 'S'; return true; }
static void b2l_try_end(const char *p) { (void)p; assert(mark_ == 'S'); mark_ = 'D'; }
static bool b2l_try_done(const char *p) { (void)p; return mark_ == 'D'; }
typedef void (*filo)(void *, wait_result_t); static filo thread_;
static int kernel_thread_start(filo f, void *a, thread_t *t) { (void)a; *t = NULL; thread_ = f; return 0; }
static void thread_deallocate(thread_t t) { (void)t; }
#define thread_terminate(t) return
#define printf said
'''
MAIN = r'''
#undef printf
const char *scene;
int main(int n, char **v)
{
	scene = n > 1 ? v[1] : "nci2";
	cmu_[0x220 / 4] = 1u << 4; cmu_[0x1820 / 4] = 3; cmu_[0x20c8 / 4] = 1u << 28; cmu_[0x20cc / 4] = 1u << 28; cmu_[0x2070 / 4] = 1u << 28; cmu_[0x3050 / 4] = 2;
	uint32_t cmu_was[0x1000]; memcpy(cmu_was, cmu_, sizeof(cmu_));
	if (SCENE("not asked for")) arg_nfc = 0;
	if (SCENE("wrong volts")) l22 = 0x20;
	if (SCENE("no pmic")) pmic_dead = true;
	if (SCENE("done") || SCENE("done, again")) mark_ = 'D';
	if (SCENE("done, again")) arg_nfc = 2;
	if (SCENE("fell twice")) mark_no = true;
	if (SCENE("left on")) { gpp6[0] = 0x1122; l22 = 0xec; }
	us = 1000000; on_ = SCENE("left on");
	b2l_nfc_init();
	const uint8_t l22_first = l22;
	/* its supply on, as the stock leaves it, but not at another voltage, and not when nobody may touch it */
	assert(l22 == (SCENE("wrong volts") ? 0x20 : SCENE("no pmic") || SCENE("not asked for") ? 0x2c : 0xec));
	if (SCENE("not asked for")) { assert(thread_ == NULL && begun_pins == 0 && lines == 0); goto end; }
	assert(!on_ && gpp6[0] == 0x1122 && gpp6[1] == 1u << 2 && logged("switched off (its pins were gpp6 CON"));      /* held off, whatever comes next */
	assert(thread_ != NULL);
	thread_(NULL, 0);
	/* the heart sensor, at each start: shut down; one that is not it is asked its name and no more; without the supply nobody is asked */
	if (SCENE("no pmic") || SCENE("wrong volts")) assert(!heart_asked && heart_mode == 3);
	else if (SCENE("other heart")) assert(heart_asked == 1 && heart_mode == 3 && logged("not the chip this is for"));
	else if (SCENE("no heart")) assert(heart_mode == 3 && logged("(00, its mode 00): no answer"));
	else assert(heart_mode == 0x80 && heart_resets == 1 && logged("the heart rate sensor (2b, its mode 03): shut down"));
	/* off again, and all as it was found, however it went */
	assert(!on_ && gpp6[0] == 0x1122 && gpp6[1] == 1u << 2 && l22 == l22_first && clkout == 0x0d01);
	for (unsigned a = 0x2070; a <= 0x3050; a++) if (a == 0x2070 || a == 0x20c8 || a == 0x20cc || a == 0x3050) assert(cmu_[a / 4] == cmu_was[a / 4]);
	if (SCENE("done")) { assert(orders == 0 && mark_ == 'D'); goto end; }
	if (SCENE("fell twice")) { assert(orders == 0 && us > 90000000); goto end; }
	assert(mark_ == 'D' && us > 90000000);
	if (SCENE("nci2") || SCENE("no heart") || SCENE("other heart") || SCENE("sleeps first") || SCENE("done, again") || SCENE("left on")) {
		assert(orders == 2 && logged("NCI 2.0, maker 75, its program 820a1106, features 01067e1a, 5 interfaces") && logged("3 messages") && (resets > (SCENE("no heart") ? 3 : 2)) == SCENE("sleeps first"));
	} else if (SCENE("nci1")) assert(orders == 2 && logged("NCI 1.1, maker 75, its program 71041305, features 00020e02, 3 interfaces") && logged("2 messages"));
	else if (SCENE("notice first")) assert(orders == 2 && logged("NCI 1.0") && logged("3 messages"));
	else if (SCENE("silent")) assert(orders == 1 && logged("CORE_RESET taken, never answered, CORE_INIT taken, never answered") && !logged("NCI "));
	else if (SCENE("half")) assert(orders == 1 && logged("CORE_RESET taken, never answered"));
	else if (SCENE("refuses")) assert(orders == 1 && logged("CORE_RESET refused, CORE_INIT refused (status 3)"));
	else if (SCENE("init refused")) assert(orders == 2 && logged("CORE_RESET answered, CORE_INIT refused (status 6)") && logged("NCI 2.0"));
	else if (SCENE("nonsense")) assert(orders == 1 && logged("not NCI"));
	else if (SCENE("absent")) assert(orders == 0 && resets == 4 && logged("CORE_RESET nobody at its address"));
	else if (SCENE("no pmic")) assert(orders == 0 && resets == 0 && logged("not reached"));
	else if (SCENE("wrong volts")) assert(orders == 0 && logged("1500 mV, not 1800") && logged("not reached"));
	else assert(!"scene");
end:
	puts("ok");
	return 0;
}
'''
SCENES = ('nci2', 'nci1', 'sleeps first', 'notice first', 'silent', 'half', 'refuses', 'init refused', 'nonsense', 'absent', 'no pmic', 'wrong volts',
          'not asked for', 'done', 'done, again', 'fell twice', 'left on', 'no heart', 'other heart')
mali = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LMali.cpp').read_text()
MAY = (ROOT / 'xnu-overlay/iokit/Kernel/arm/b2l_touch_power.h').read_text() + (ROOT / 'xnu-overlay/iokit/Kernel/arm/b2l_idle_chips.h').read_text() + (ROOT / 'xnu-overlay/iokit/Kernel/arm/b2l_card_power.h').read_text() + ''.join(re.findall(r'^#define B2L_PMIC_L(?:18|22)\w+ .*\n', mali, re.M)) + mali[mali.index('static bool\nb2l_pmic_may_write('):mali.index('extern "C" int\nb2l_pmic_rw(')]
driver, header = (DEV / 'b2l_nfc.c').read_text(), (DEV / 'b2l_nfc.h').read_text()

def once(text, a, b):
    assert text.count(a) == 1, (text.count(a), a)
    return text.replace(a, b)

def body(source):
    for name in (r'static inline uint32_t\nrd\(', r'static inline void\nwr\(', r'static void\nnap\('):
        source, n = re.subn(name + r'.*?\n}\n', '', source, count=1, flags=re.S)
        assert n == 1, name
    source = re.sub(r'^extern .*$', '', source, flags=re.M)
    source = re.sub(r'^#include (<.*>|"b2l_try.h")$', '', source, flags=re.M)
    return source

def build(tmp, name, source, head):
    d = tmp / name; d.mkdir()
    (d / 'b2l_nfc.h').write_text(head)
    (d / 'check.c').write_text('#define ARM64_BOARD_CONFIG_B2L 1\n' + HOST.replace('MAYWRITE', MAY) + body(source) + MAIN)
    subprocess.run(['clang', '-std=c11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', '-I', str(d),
                    str(d / 'check.c'), '-o', str(d / 'check')], check=True)
    return d / 'check'

def ok(program, scene):
    r = subprocess.run([str(program), scene], capture_output=True, text=True)
    return r.returncode == 0 and r.stdout.strip() == 'ok', r.stdout + r.stderr

BROKEN = (
    ('it is not switched off at the start', 'c', '	enable(NULL, false);\n	wake(NULL, false);\n	const bool known', '	const bool known', 'left on'),
    ('left on after the look', 'h', '	w->wake(w->ctx, false);\n	w->enable(w->ctx, false);\n	(void)w->power', '	(void)w->power', 'nci2'),
    ('its supply left off under a pin that is high', 'c', '		(void)b2l_pmic_rw(PMIC_TYPE, L22CTRL, 1, &supply);\n', '', 'done'),
    ('its clock left on', 'c', '			wr(pmu, CLKOUT1, clkout_was);\n', '', 'nci2'),
    ('the clock never comes on', 'c', '	wr(pmu, CLKOUT1, clkout_was & ~CLKOUT1_BITS);\n', '	wr(pmu, CLKOUT1, clkout_was | 1u);\n', 'nci2'),
    ('no second try', 'h', '		if (!w->send(w->ctx, order, n)) {\n			return B2L_NFC_NOT_SENT;\n		}\n', '		return B2L_NFC_NOT_SENT;\n', 'sleeps first'),
    ('no patience', 'h', '#define B2L_NFC_BOOT_MS         20u', '#define B2L_NFC_BOOT_MS         1u', 'nci2'),
    ('the supply is not looked at', 'c', 'if (L22_MV(l22_was) != 1800)', 'if (false)', 'wrong volts'),
    ('asked at every start', 'c', 'look_owed = on == 2 || !b2l_try_done(MARK_PATH);', 'look_owed = true;', 'done'),
    ('the heart sensor told whoever it is', 'c', 'if (name == HEART_NAME && ', 'if (', 'other heart'),
    ('its clocks left on after the heart sensor', 'c', '	bus_close();\n	address = B2L_NFC_ADDRESS;', '	address = B2L_NFC_ADDRESS;', 'done'),
    ('the first notice taken for the answer', 'h', 'if ((d[0] & 0xe0) == 0x40) {', 'if (true) {', 'notice first'),
)
with tempfile.TemporaryDirectory(prefix='b2l-nfc-') as tmp:
    tmp = Path(tmp)
    whole = build(tmp, 'whole', driver, header)
    for s in SCENES:
        good, text = ok(whole, s)
        assert good, (s, text)
    for i, (what, where, a, b, s) in enumerate(BROKEN):
        broken = build(tmp, f'broken{i}', once(driver, a, b) if where == 'c' else driver, once(header, a, b) if where == 'h' else header)
        assert not ok(broken, s)[0], what
assert '	b2l_nfc_init();' in (ROOT / 'xnu-overlay/bsd/kern/b2l_hakios_dev.h').read_text()
assert '+bsd/dev/b2l_nfc.c optional b2l' in (ROOT / 'patches/0104-b2l-nfc.patch').read_text()
print(f'the NFC controller: {len(SCENES)} scenes, {len(BROKEN)} drivers broken on purpose caught: PASS')
