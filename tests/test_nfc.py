#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 151: the NFC controller's first words (xnu-overlay/bsd/dev/b2l_nfc.h and b2l_nfc.c).

The whole driver, its registers in the place of the real ones: a made-up PMIC, clocks, pins, I2C controller and chip. The
chip speaks NCI 2.0 or 1.1, sleeps through the first message, says nothing, refuses, answers nonsense, is not there. After
each of them it must be off and everything as it was found. Then the driver broken on purpose, each time caught.

Round 177: and /dev/hakios-nfc, for nfcd alone, one at a time: the chip on between POWER 1 and POWER 0, a close or an end; one message a
read and a write; the waits; the look and the heart rate sensor never on the wires while the chip is on for the device.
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
#define _IOR(g, n, t) (0x40000000ul | sizeof(t) << 16 | (g) << 8 | (n))
#define _IOW(g, n, t) (0x80000000ul | sizeof(t) << 16 | (g) << 8 | (n))
#define _IOWR(g, n, t) (0xc0000000ul | sizeof(t) << 16 | (g) << 8 | (n))
enum { EPERM = 1, EINTR = 4, EIO = 5, ENXIO = 6, EBUSY = 16, EINVAL = 22, ENOTTY = 25, EAGAIN = 35 };
typedef unsigned long u_long; typedef char *caddr_t; typedef int dev_t; typedef long long user_ssize_t;
struct proc { const char *path; }; typedef struct proc *proc_t; typedef struct proc *vnode_t;
#define NULLVP ((vnode_t)0)
static int vnodes;
static vnode_t proc_getexecutablevnode(proc_t p) { if (p->path == NULL) return NULLVP; vnodes++; return p; }
static int vn_getpath(vnode_t v, char *path, int *length) { if ((int)strlen(v->path) >= *length) return 28; strcpy(path, v->path); return 0; }
static int vnode_put(vnode_t v) { (void)v; vnodes--; return 0; }
struct uio { uint8_t *d; user_ssize_t left; bool out; };
static user_ssize_t uio_resid(struct uio *u) { return u->left; }
static int uiomove(caddr_t k, int n, struct uio *u) { assert(n <= u->left); if (u->out) memcpy(k, u->d, (size_t)n); else memcpy(u->d, k, (size_t)n); u->d += n; u->left -= n; return 0; }
struct cdevsw { int (*d_open)(dev_t, int, int, struct proc *); int (*d_close)(dev_t, int, int, struct proc *); int (*d_read)(dev_t, struct uio *, int);
	int (*d_write)(dev_t, struct uio *, int); int (*d_ioctl)(dev_t, u_long, caddr_t, int, struct proc *);
	int d_stop, d_reset; void *d_ttys; int d_select, d_mmap, d_strategy, d_reserved_1, d_reserved_2, d_type; };
enum { eno_stop, eno_reset, eno_select, eno_mmap, eno_strat, eno_getc, eno_putc, DEVFS_CHAR, UID_ROOT, GID_WHEEL };
#define makedev(a, b) (a)
static const struct cdevsw *node_; static int cdevsw_add(int at, const struct cdevsw *c) { assert(at == -1 && node_ == NULL); node_ = c; return 9; }
static void *devfs_make_node(dev_t d, int k, int u, int g, int mode, const char *name) { (void)k, (void)u, (void)g; assert(d == 9 && mode == 0666 && strcmp(name, "hakios-nfc") == 0); return &node_; }
/* one lock */
static int locked;
#define LCK_GRP_DECLARE(a, b) int a
#define LCK_MTX_DECLARE(a, b) int a
static void lck_mtx_lock(int *l) { (void)l; assert(!locked); locked = 1; }
static void lck_mtx_unlock(int *l) { (void)l; assert(locked); locked = 0; }
enum { THREAD_ABORTSAFE, THREAD_INTERRUPTED = 7 }; enum { NSEC_PER_MSEC = 1000000 };
#define THREAD_CONTINUE_NULL 0
static uint64_t block_us; static unsigned blocks; static bool killed;
static void assert_wait_timeout(void *e, int how, unsigned ms, int scale) { (void)e; assert(how == THREAD_ABORTSAFE && scale == NSEC_PER_MSEC && ms > 0); block_us = ms * 1000ull; }
extern const char *scene;
#define SCENE(s) (strcmp(scene, s) == 0)
static int arg_nfc = 1;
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
static uint64_t pmic_opens = 4000000;                   /* its channel, with launchd running: after b2l_nfc_init() in every start there was */
static uint32_t gpp5[3] = { 0, 0, 0x5 }, gpp6[3] = { 0x22, 0, 0 }, clkout = 0x0d01, cmu_[0x1000], usi = 0, begun_pins;
static uint32_t ctl, aut, status_, addr_, conf; static unsigned resets;
static uint8_t txq[80]; static unsigned txn;
static const uint8_t *rxp; static unsigned rxn, rx_wanted;
/* the chip */
static bool on_; static uint64_t on_at, off_at; static unsigned orders, passed, sleeps;
static uint8_t say_[2][300]; static unsigned say_n, say_i, say_at; static uint64_t say_when;
static bool l22_on(void) { return (l22 & 0xc0) != 0; }
static bool clock_on(void) { return (clkout & 0x3f01) == 0; }
static void chip_says(const uint8_t *d, unsigned n) { assert(say_n < 2); memcpy(say_[say_n++], d, n); say_when = us + 3000; }
static bool chip_asks(void) { return on_ && l22_on() && say_i < say_n && us >= say_when; }
static void chip_hears(const uint8_t *d, unsigned n)
{
	orders++;
	assert(on_ && (l22 & 0xc0) == 0xc0 && clock_on() && us - on_at >= 25000 && (gpp6[1] >> 3 & 1) == 1);
	if (SCENE("silent")) return;
	if (d[1] == 0) {
		assert(n == 4 && d[0] == 0x20 && d[2] == 1 && d[3] == 1);
		if (SCENE("refuses")) { chip_says((const uint8_t[]){ 0x40, 0, 1, 3 }, 4); return; }
		if (SCENE("nonsense")) { chip_says((const uint8_t[]){ 0xff, 0xff, 0xff, 0xff }, 4); return; }
		if (SCENE("nci1") || node_ != NULL) { chip_says((const uint8_t[]){ 0x40, 0, 3, 0, 0x11, 1 }, 6); return; }
		if (SCENE("notice first")) { chip_says((const uint8_t[]){ 0x6f, 1, 1, 9 }, 4); chip_says((const uint8_t[]){ 0x40, 0, 3, 0, 0x10, 1 }, 6); return; }
		chip_says((const uint8_t[]){ 0x40, 0, 1, 0 }, 4);
		if (SCENE("half")) return;
		chip_says((const uint8_t[]){ 0x60, 0, 9, 2, 1, 0x20, 0x75, 4, 0x82, 0x0a, 0x11, 0x06 }, 12);
		return;
	}
	assert(d[1] == 1);
	if (SCENE("nci1") || SCENE("notice first") || node_ != NULL) {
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
	if (pmic_dead || us < pmic_opens) return -1;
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
static int thread_block(int c) { (void)c; assert(!locked); us += block_us; blocks++; return killed ? THREAD_INTERRUPTED : 0; }
static void (*while_napping)(void);
static void nap(void *ctx, unsigned ms) { (void)ctx; us += ms * 1000ull; if (ms == 5000 && while_napping != NULL) while_napping(); }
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
static struct proc nfcd = { "/usr/libexec/nfcd" }, app = { "/var/containers/x/nfcd" }, like = { "/usr/libexec/nfcd2" }, nobody = { NULL };
static int tell(unsigned long what, uint32_t *v) { return node_->d_ioctl(9, what, (caddr_t)v, 0, &nfcd); }
#define HOW _IOR('N', 1, uint32_t)
#define POWER _IOW('N', 2, uint32_t)
#define WAIT _IOWR('N', 3, uint32_t)
static int hear(uint8_t *d, int n) { struct uio u = { d, n, false }; const int e = node_->d_read(9, &u, 0); return e != 0 ? -e : (int)(n - u.left); }
static int say(const uint8_t *d, int n) { struct uio u = { (uint8_t *)(uintptr_t)d, n, true }; return node_->d_write(9, &u, 0); }
static void talk(void)
{
	static const uint8_t reset[] = { 0x20, 0, 1, 1 }, init[] = { 0x20, 1, 0 };
	uint8_t d[258]; uint32_t v = 1;
	assert(hear(d, 258) == -ENXIO && say(reset, 4) == ENXIO && !on_);
	v = 100; assert(tell(WAIT, &v) == ENXIO);
	/* nfcd is there before the PMIC answers: waited for, and told so at once if it is being ended */
	assert(us < pmic_opens); killed = true; v = 1; assert(tell(POWER, &v) == ENXIO && !on_ && us < pmic_opens); killed = false;
	v = 1; assert(tell(POWER, &v) == 0 && us >= pmic_opens && us < pmic_opens + 400000 && on_ && clock_on() && tell(POWER, &v) == 0 && on_);
	assert(hear(d, 258) == -EAGAIN && hear(d, 257) == -EINVAL && say(reset, 2) == EINVAL && say(reset, 3) == EINVAL);
	assert(orders == 0);
	/* nothing to say: the whole wait, at 2 ms and then at 10; a second at most; a program that ends is let go */
	uint64_t t = us; v = 100; blocks = 0; assert(tell(WAIT, &v) == 0 && v == 0 && us - t >= 100000 && us - t < 102000 && blocks <= 28 && blocks >= 24);
	t = us; v = 100000; assert(tell(WAIT, &v) == 0 && v == 0 && us - t < 1010000);
	v = 50; killed = true; assert(tell(WAIT, &v) == EINTR); killed = false;
	assert(say(reset, 4) == 0 && orders == 1);
	t = us; v = 500; assert(tell(WAIT, &v) == 0 && v == 1 && us - t < 8000);
	assert(hear(d, 258) == 6 && d[0] == 0x40 && d[4] == 0x11 && hear(d, 258) == -EAGAIN);
	assert(say(init, 3) == 0); v = 500; assert(tell(WAIT, &v) == 0 && v == 1 && hear(d, 258) == 23 && d[22] == 0x05);
	/* the word of the program's in the log: what cannot be printed is not */
	char s[120] = "hello\n\x01there"; assert(node_->d_ioctl(9, _IOW('N', 4, char[120]), s, 0, &nfcd) == 0 && logged("B2L NFC: hello??there"));
	assert(node_->d_ioctl(9, 7, s, 0, &nfcd) == ENOTTY);
}
static void let_go(void) { assert(on_); assert(node_->d_close(9, 0, 0, &nfcd) == 0 && !on_); while_napping = NULL; }
static void device(uint32_t level_)
{
	uint32_t v = 0;
	assert(node_ != NULL && b2l_nfc_reads());
	assert(node_->d_open(9, 0, 0, &app) == EPERM && node_->d_open(9, 0, 0, &like) == EPERM && node_->d_open(9, 0, 0, &nobody) == EPERM);
	assert(node_->d_open(9, 0, 0, &nfcd) == 0 && node_->d_open(9, 0, 0, &nfcd) == EBUSY && vnodes == 0 && !on_);
	assert(tell(HOW, &v) == 0 && v == level_);
	const uint32_t clk = clkout;
	talk();
	/* it ends, falls, or is done: off, and all as it was found; and whoever comes next finds it so */
	if (level_ == 3) { v = 0; assert(tell(POWER, &v) == 0 && !on_ && clkout == clk && tell(POWER, &v) == 0); }
	assert(node_->d_close(9, 0, 0, &nfcd) == 0 && !on_ && clkout == clk && gpp6[1] == 1u << 2 && l22 == (SCENE("reads") ? 0xac : 0xec));
	assert(node_->d_open(9, 0, 0, &nfcd) == 0); v = 1; assert(tell(POWER, &v) == 0 && on_);
	/* a minute and a half later, while a tag is waited for: the others keep off the wires until it is over */
	while_napping = SCENE("reads long") ? NULL : let_go;
	orders = 0;
}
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
	if (SCENE("reads long")) arg_nfc = 3;
	if (SCENE("reads")) { arg_nfc = -1; l22 = 0xac; }       /* nothing said is 3; and the supply as the phone has it, on and saving */
	if (SCENE("saving")) { l22 = 0xac; mark_ = 'D'; }
	if (SCENE("reads behind")) arg_nfc = 4;
	if (SCENE("reads, no pmic")) { arg_nfc = 3; pmic_dead = true; }
	us = 1000000; on_ = SCENE("left on");
	b2l_nfc_init();
	const uint8_t l22_first = l22;
	/* nobody answers for the supply yet, and the device is there all the same */
	assert(l22 == l22_first && (node_ != NULL) == (arg_nfc >= 3 || arg_nfc < 0) && b2l_nfc_reads() == (node_ != NULL));
	if (SCENE("reads, no pmic")) {
		/* ten seconds of waiting in all, once */
		uint64_t t = us; uint32_t w = 1;
		assert(thread_ != NULL && node_->d_open(9, 0, 0, &nfcd) == 0 && tell(POWER, &w) == ENXIO && us - t > 9900000 && us - t < 10200000);
		t = us; assert(tell(POWER, &w) == ENXIO && us - t < 1000 && !on_ && node_->d_close(9, 0, 0, &nfcd) == 0);
		thread_(NULL, 0); assert(!locked && !on_ && orders == 0 && heart_asked == 0 && l22 == l22_first); goto end;
	}
	if (SCENE("not asked for")) { assert(thread_ == NULL && begun_pins == 0 && lines == 0); goto end; }
	assert(!on_ && gpp6[0] == 0x1122 && gpp6[1] == 1u << 2 && logged("switched off (its pins were gpp6 CON"));      /* held off, whatever comes next */
	assert(thread_ != NULL);
	if (node_ != NULL) device(arg_nfc < 0 ? 3u : (uint32_t)arg_nfc);
	thread_(NULL, 0);
	assert(!locked);
	if (SCENE("reads long")) {
		/* ten minutes, twice; then neither: the chip is still the device's, untouched */
		assert(on_ && orders == 0 && heart_asked == 0 && us > 1290000000ull && us < 1300000000ull);
		assert(node_->d_close(9, 0, 0, &nfcd) == 0 && !on_ && clkout == 0x0d01); goto end;
	}
	if (SCENE("reads") || SCENE("reads behind")) { assert(while_napping == NULL && orders == 2 && heart_mode == 0x80 && logged("NCI 1.1")); goto end; }
	/* the heart sensor, at each start: shut down; one that is not it is asked its name and no more; without the supply nobody is asked */
	if (SCENE("no pmic") || SCENE("wrong volts")) assert(!heart_asked && heart_mode == 3);
	else if (SCENE("other heart")) assert(heart_asked == 1 && heart_mode == 3 && logged("not the chip this is for"));
	else if (SCENE("no heart")) assert(heart_mode == 3 && logged("(00, its mode 00): no answer"));
	else assert(heart_mode == 0x80 && heart_resets == 1 && logged("the heart rate sensor (2b, its mode 03): shut down"));
	/* off again, and all as it was found, however it went */
	assert(!on_ && gpp6[0] == 0x1122 && gpp6[1] == 1u << 2 && clkout == 0x0d01);
	/* its supply on, as the stock leaves it, but not at another voltage, and not when nobody may touch it */
	assert(l22 == (l22_first == 0x2c && !pmic_dead ? 0xec : l22_first));
	for (unsigned a = 0x2070; a <= 0x3050; a++) if (a == 0x2070 || a == 0x20c8 || a == 0x20cc || a == 0x3050) assert(cmu_[a / 4] == cmu_was[a / 4]);
	if (SCENE("done") || SCENE("saving")) { assert(orders == 0 && mark_ == 'D'); goto end; }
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
          'not asked for', 'done', 'done, again', 'fell twice', 'left on', 'no heart', 'other heart', 'reads', 'reads behind', 'reads long', 'reads, no pmic', 'saving')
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
    ('it is not switched off at the start', 'c', '	enable(NULL, false);\n	wake(NULL, false);\n	printf(', '	printf(', 'left on'),
    ('left on after the look', 'h', '	w->wake(w->ctx, false);\n	w->enable(w->ctx, false);\n	(void)w->power', '	(void)w->power', 'nci2'),
    ('its supply left off under a pin that is high', 'c', '	if ((*v & L22_ON) == 0) {', '	if (false) {', 'done'),
    ('its clock left on', 'c', '			wr(pmu, CLKOUT1, clkout_was);\n', '', 'nci2'),
    ('the clock never comes on', 'c', '	wr(pmu, CLKOUT1, clkout_was & ~CLKOUT1_BITS);\n', '	wr(pmu, CLKOUT1, clkout_was | 1u);\n', 'nci2'),
    ('no second try', 'h', '		if (!w->send(w->ctx, order, n)) {\n			return B2L_NFC_NOT_SENT;\n		}\n', '		return B2L_NFC_NOT_SENT;\n', 'sleeps first'),
    ('no patience', 'h', '#define B2L_NFC_BOOT_MS         20u', '#define B2L_NFC_BOOT_MS         1u', 'nci2'),
    ('the supply is not looked at', 'c', ' || L22_MV(*v) != 1800) {', ') {', 'wrong volts'),
    ('asked at every start', 'c', 'look_owed = level == 2 || !b2l_try_done(MARK_PATH);', 'look_owed = true;', 'done'),
    ('the heart sensor told whoever it is', 'c', 'if (name == HEART_NAME && ', 'if (', 'other heart'),
    ('its clocks left on after the heart sensor', 'c', '	bus_close();\n	address = B2L_NFC_ADDRESS;', '	address = B2L_NFC_ADDRESS;', 'done'),
    ('the chip left on when the program ends', 'c', '	(void)reader(false);\n	taken = false;', '	taken = false;', 'reads behind'),
    ('any program may have the chip', 'c', '		if (vn_getpath(program, path, &length) == 0 && strncmp(path, READER, sizeof(READER)) == 0) {', '		if (vn_getpath(program, path, &length) == 0) {', 'reads'),
    ('two programs at once', 'c', 'e = taken ? EBUSY : 0;', 'e = 0;', 'reads'),
    ('the look on the wires while a tag is read', 'c', '		if (!reading) {\n			return true;\n		}\n		lck_mtx_unlock(&lock);', '		if (true) {\n			return true;\n		}\n		lck_mtx_unlock(&lock);', 'reads'),
    ('the wires waited for without an end', 'c', 'for (unsigned i = 0; i < 120; i++) {\n		lck_mtx_lock', 'for (unsigned i = 0; i < 12000; i++) {\n		lck_mtx_lock', 'reads long'),
    ('looked at every 2 ms for ever', 'c', 'quiet_ms < 40 ? 2 : 10', '2', 'reads'),
    ('a message of the wrong length sent', 'c', 'if (e == 0 && n != 3 + packet[2]) {', 'if (false) {', 'reads'),
    ('a wait that nothing ends', 'c', 'if (thread_block(THREAD_CONTINUE_NULL) == THREAD_INTERRUPTED) {\n			return EINTR;', 'if (thread_block(THREAD_CONTINUE_NULL) == -1) {\n			return EINTR;', 'reads'),
    ('no device, for nobody answers for the supply yet (build 166)', 'c', 'if (level >= 3) { ', 'uint8_t s; if (level >= 3 && supply_on(&s)) { ', 'reads'),
    ('the PMIC not waited for', 'c', 'patience = 40;', 'patience = 0;', 'reads'),
    ('the PMIC waited for each time', 'c', '	static uint32_t patience', '	uint32_t patience', 'reads, no pmic'),
    ('the heart sensor left alone when its supply is saving', 'c', '	if (!supply_on(&supply)) {\n		return;', '	if (!supply_on(&supply) || (supply & L22_ON) != L22_ON) {\n		return;', 'saving'),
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
# the device's words are the same on both sides
words = lambda text, name: re.search(r'#define\s+(?:B2L_)?NFC_' + name + r'\s+(_IO.*)', text)[1].strip()
wire = (ROOT / 'userspace/nfc27/nfc_dev.h').read_text()
for name in ('HOW', 'POWER', 'WAIT', 'SAY'):
    assert words(wire, name) == words(driver, name), name
assert '"/dev/hakios-nfc"' in wire and '"hakios-nfc")' in driver
assert '	b2l_nfc_init();' in (ROOT / 'xnu-overlay/bsd/kern/b2l_hakios_dev.h').read_text()
assert '+bsd/dev/b2l_nfc.c optional b2l' in (ROOT / 'patches/0104-b2l-nfc.patch').read_text()
print(f'the NFC controller: {len(SCENES)} scenes, {len(BROKEN)} drivers broken on purpose caught: PASS')
