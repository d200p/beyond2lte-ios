#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The USB serial port, whole, against a pretended DWC3 and a pretended PC: the steps, what Windows asks when the device
is plugged in, the log going out and sent again when the port closes, the console, a stuck link restarted."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DEV = ROOT / 'xnu-overlay/bsd/dev'

BEFORE = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef MIN
#undef EPERM
#define EPERM 1
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define NSEC_PER_MSEC 1000000ull
#define NSEC_PER_SEC 1000000000ull
#define PAGE_MASK 0x3fffull
#define round_page(x) (((x) + PAGE_MASK) & ~PAGE_MASK)
#define KERN_SUCCESS 0
#define KMA_KOBJECT 1
#define KMA_ZERO 2
#define KMA_DATA 4
#define VM_KERN_MEMORY_IOKIT 0
#define VM_WIMG_WCOMB 6
#define THREAD_CALL_PRIORITY_KERNEL_HIGH 1
#define PROC_ALLPROCLIST 1
#define PROC_RETURNED 0
#define B2L_LOG_TEXT_CAPACITY (4u * 1024u * 1024u)
typedef uintptr_t vm_offset_t;
typedef size_t vm_size_t;
typedef void *thread_call_param_t;
typedef void (*thread_call_func_t)(thread_call_param_t, thread_call_param_t);
typedef thread_call_func_t thread_call_t;
typedef struct proc *proc_t;
static int kernel_map;

/* time passes only when asked to */
static uint64_t now_ns = 1;
static uint64_t mach_absolute_time(void) { return now_ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = now_ns + (uint64_t)n * scale; }
static void clock_delay_until(uint64_t t) { now_ns = t > now_ns ? t : now_ns; }
void delay(int usec);
void delay(int usec) { now_ns += (uint64_t)usec * 1000; }
static uint64_t next_tick;
static thread_call_func_t tick_call;
static thread_call_t thread_call_allocate_with_priority(thread_call_func_t f, void *p, int prio) { (void)p; (void)prio; return tick_call = f; }
static void thread_call_enter(thread_call_t c) { (void)c; next_tick = now_ns; }
static void thread_call_enter_delayed(thread_call_t c, uint64_t d) { (void)c; next_tick = d; }

/* the console's ring, small */
static char text[1 << 20];
static uint64_t text_end, hole_at = UINT64_MAX;
static uint64_t b2l_log_console_end(void) { return text_end; }
static int b2l_log_console_read(uint64_t at, uint8_t *c)
{
	if (at >= text_end || at == hole_at) return 0;
	*c = (uint8_t)text[at];
	return 1;
}
static void b2l_diag_record(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void b2l_diag_record(const char *f, ...)
{
	char line[640];
	va_list ap;
	va_start(ap, f);
	int n = vsnprintf(line, sizeof(line), f, ap);
	va_end(ap);
	assert(n > 0 && n < (int)sizeof(line));                 /* nothing the driver says is cut */
	assert(text_end + (uint64_t)n < sizeof(text));
	memcpy(text + text_end, line, (size_t)n);
	text_end += (uint64_t)n;
}
static bool said(const char *what) { text[text_end] = 0; return strstr(text, what) != NULL; }

static int recoveries, processes;
void b2l_power_request_recovery(void);
void b2l_power_request_recovery(void) { recoveries++; }
static char dumped[64];
void b2l_task_dump(const char *name);
void b2l_task_dump(const char *name) { snprintf(dumped, sizeof(dumped), "%s", name); }
static int library = 1;
int b2l_kbd_is_ready(void);
int b2l_kbd_is_ready(void) { return library; }
void b2l_kbd_set(int on);
void b2l_kbd_set(int on) { library = on; }
static int flip = 2, touch = 240, launch;
const char *b2l_fb_flip_set(int mode);
const char *b2l_fb_flip_set(int mode) { static const char *const n[] = { "one picture", "the newest", "a queue" }; if (mode >= 0) flip = mode; return n[flip]; }
unsigned b2l_touch_hz_set(int hz);
unsigned b2l_touch_hz_set(int hz) { if (hz >= 0) touch = hz; return (unsigned)touch; }
int b2l_launch_set(int on);
int b2l_launch_set(int on) { if (on >= 0) launch = on; return launch; }
static char followed[32];
int b2l_launch_follow(const char *name);
int b2l_launch_follow(const char *name) { if (followed[0]) return 0; snprintf(followed, sizeof(followed), "%s", name); return 1; }
char b2l_metal_apps[160];                                       /* patch 0077's, in kern_sysctl.c */
static int proc_pid(proc_t p) { return (int)(uintptr_t)p; }
static int proc_ppid(proc_t p) { return p ? 1 : 0; }
static void proc_name(int pid, char *out, int n) { snprintf(out, (size_t)n, "p%d", pid); }
static void proc_iterate(int f, int (*one)(proc_t, void *), void *arg, void *a, void *b)
{
	(void)f; (void)a; (void)b;
	for (processes = 0; processes < 3; processes++) one((proc_t)(uintptr_t)(processes + 1), arg);
}
int kernel_sysctlbyname(const char *n, void *o, size_t *ol, void *w, size_t wl);
int kernel_sysctlbyname(const char *n, void *o, size_t *ol, void *w, size_t wl)
{
	assert(w == NULL && wl == 0);                           /* reads only */
	if (strcmp(n, "kern.ostype") == 0) { memcpy(o, "Darwin", 7); *ol = 7; return 0; }
	if (strcmp(n, "kern.maxproc") == 0) { int v = 4000; memcpy(o, &v, 4); *ol = 4; return 0; }
	return EPERM;
}

/* the hardware: the blocks' registers, and what writing some of them does */
static uint32_t pmu_r[0x3000 / 4], cmu_r[0x4000 / 4], con_r[0x1000 / 4], dwc_r[0x10000 / 4];
static bool allow_dwc, allow_con, stuck_reset, phy_first;
static int socket = -1;                 /* what the charger's chip says of it: b2l_battery_cable() */
int b2l_battery_cable(void);
int b2l_battery_cable(void) { return socket; }
static unsigned touched_dwc, writes;
static uint8_t *dma_mem;
static struct { bool on; uint64_t trb; } ep[6];
vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t size);
vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t size)
{
	switch (pa) {
	case 0x15860000: assert(size <= sizeof(pmu_r)); return (vm_offset_t)pmu_r;
	case 0x10A00000: assert(size <= sizeof(cmu_r)); return (vm_offset_t)cmu_r;
	case 0x10B00000: return (vm_offset_t)con_r;
	case 0x10C00000: return (vm_offset_t)dwc_r;
	}
	abort();
}
static int kmem_alloc_contig(int map, vm_offset_t *va, vm_size_t size, uint64_t mask, uint64_t maxp, uint64_t pmask, int f, int tag)
{
	(void)map; (void)mask; (void)maxp; (void)pmask; (void)f; (void)tag;
	dma_mem = malloc(size + 64);
	*va = ((vm_offset_t)dma_mem + 63) & ~(vm_offset_t)63;
	dma_mem = (uint8_t *)*va;
	return 0;
}
void FlushPoC_DcacheRegion(vm_offset_t va, size_t n);
void FlushPoC_DcacheRegion(vm_offset_t va, size_t n) { (void)va; (void)n; }
uint64_t kvtophys(vm_offset_t va);
uint64_t kvtophys(vm_offset_t va) { return va; }
vm_offset_t ml_io_map_unmappable(vm_offset_t pa, vm_size_t size, unsigned flags);
vm_offset_t ml_io_map_unmappable(vm_offset_t pa, vm_size_t size, unsigned flags) { (void)size; assert(flags == VM_WIMG_WCOMB); return pa; }

static void check_block(vm_offset_t b)
{
	/* round 149: the controller's clock is the PHY's: with the PHY off the phone would stop here */
	if (b == (vm_offset_t)dwc_r && phy_first) { assert((pmu_r[0x72c / 4] & 1) && !(con_r[0x5c / 4] >> 24 & 1) && !(con_r[0x50 / 4] & 3)); }
	if (b == (vm_offset_t)dwc_r) { assert(allow_dwc); touched_dwc++; }
	if (b == (vm_offset_t)con_r) assert(allow_con);
}
static uint32_t reg_rd(vm_offset_t b, uint32_t o)
{
	assert(b != 0 && (o & 3) == 0);
	check_block(b);
	return ((uint32_t *)b)[o / 4];
}
static void reg_wr(vm_offset_t b, uint32_t o, uint32_t v)
{
	uint32_t *r = (uint32_t *)b;
	check_block(b);
	writes++;
	if (b == (vm_offset_t)dwc_r) {
		if (o == 0xc704) {                              /* DCTL */
			if ((v & (1u << 30)) && !stuck_reset) v &= ~(1u << 30);
			if (v & (1u << 31)) r[0xc70c / 4] &= ~(1u << 22); else r[0xc70c / 4] |= 1u << 22;
		}
		if (o == 0xc40c) { r[o / 4] -= v & 0xfffc; return; }    /* GEVNTCOUNT: takes off what was handled */
		if (o >= 0xc80c && o < 0xc80c + 6 * 16 && ((o - 0xc80c) & 15) == 0) {
			unsigned p = (o - 0xc80c) / 16, cmd = v & 0xf;
			assert(v & (1u << 10));
			if (cmd == 6) {                         /* start transfer */
				assert(!ep[p].on);
				ep[p].on = true;
				ep[p].trb = (uint64_t)r[(o - 4) / 4] << 32 | r[o / 4 - 2];
				ep[p].trb = (uint64_t)r[o / 4 - 1] << 32 | r[o / 4 - 2];
				v = (v & 0xf) | (p + 1) << 16;
			} else if (cmd == 8) {
				assert((v >> 16 & 0x7f) == p + 1);
				ep[p].on = false;
				v &= 0xf;
			} else {
				v &= 0xf;
			}
		}
	}
	r[o / 4] = v;
}
'''

AFTER = r'''
static void pass(uint64_t ms)
{
	const uint64_t until = now_ns + ms * NSEC_PER_MSEC;
	while (next_tick != 0 && next_tick <= until) {
		const uint64_t at = next_tick;
		now_ns = now_ns > at ? now_ns : at;
		next_tick = 0;
		dwc_r[0xc70c / 4] = (dwc_r[0xc70c / 4] & ~(0x3fffu << 3)) | (frames ? (uint32_t)((now_ns / 125000) & 0x3fff) << 3 : 0);
		tick_call(NULL, NULL);
	}
	now_ns = now_ns > until ? now_ns : until;
}
static void event(uint32_t e)
{
	*(uint32_t *)(dma_mem + pc_ev) = e;
	pc_ev = (pc_ev + 4) % EVT_SIZE;
	dwc_r[0xc40c / 4] += 4;
}
static struct trb *ep_trb(int p) { assert(ep[p].on); return (struct trb *)(uintptr_t)ep[p].trb; }
static uint8_t *ep_buf(int p) { struct trb *t = ep_trb(p); return (uint8_t *)(uintptr_t)((uint64_t)t->bph << 32 | t->bpl); }
static void ep_done(int p, uint32_t moved)
{
	struct trb *t = ep_trb(p);
	assert((t->size & 0xffffff) >= moved);
	t->size -= moved;
	ep[p].on = false;
	event((uint32_t)p << 1 | DEPEVT_XFERCOMPLETE << 6);
}
static uint32_t kind(int p) { return ep_trb(p)->ctrl & (0x3fu << 4); }

/* one control request as the PC's controller does it; the bytes answered, -1 for a stall */
static int ask(const uint8_t setup[8], uint8_t *in, const uint8_t *out_data)
{
	const uint64_t stalls = n_stalls;
	const uint32_t length = setup[6] | setup[7] << 8;
	int got = 0;
	assert(kind(0) == TRBCTL_CONTROL_SETUP);
	memcpy(ep_buf(0), setup, 8);
	ep_done(0, 8);
	pass(60);
	if (n_stalls != stalls) { assert(kind(0) == TRBCTL_CONTROL_SETUP); return -1; }
	if (length && (setup[0] & 0x80)) {
		assert(kind(1) == TRBCTL_CONTROL_DATA);
		got = (int)(ep_trb(1)->size & 0xffffff);
		assert((uint32_t)got <= length);
		memcpy(in, ep_buf(1), (size_t)got);
		ep_done(1, (uint32_t)got);
		pass(60);
		event(0u << 1 | DEPEVT_XFERNOTREADY << 6 | DEPEVT_STATUS_CONTROL_STATUS << 12);
		pass(60);
		assert(kind(0) == TRBCTL_CONTROL_STATUS3);
		ep_done(0, 0);
	} else if (length) {
		assert(kind(0) == TRBCTL_CONTROL_DATA);
		memcpy(ep_buf(0), out_data, length);
		ep_done(0, length);
		pass(60);
		event(1u << 1 | DEPEVT_XFERNOTREADY << 6 | DEPEVT_STATUS_CONTROL_STATUS << 12);
		pass(60);
		assert(kind(1) == TRBCTL_CONTROL_STATUS3);
		ep_done(1, 0);
	} else {
		event(1u << 1 | DEPEVT_XFERNOTREADY << 6 | DEPEVT_STATUS_CONTROL_STATUS << 12);
		pass(60);
		assert(kind(1) == TRBCTL_CONTROL_STATUS2);
		ep_done(1, 0);
	}
	pass(60);
	assert(kind(0) == TRBCTL_CONTROL_SETUP);
	return got;
}
static int get_desc(uint8_t type, uint8_t index, uint16_t length, uint8_t *in)
{
	const uint8_t s[8] = { 0x80, 6, index, type, (uint8_t)(type == 3 && index ? 9 : 0), (uint8_t)(type == 3 && index ? 4 : 0),
	    (uint8_t)length, (uint8_t)(length >> 8) };
	return ask(s, in, NULL);
}
static void plug(void)
{
	frames = true;
	dwc_r[0xc70c / 4] &= ~7u;                               /* high speed */
	event(1 | DEVT_RESET << 8);
	event(1 | DEVT_CONNECT_DONE << 8);
	pass(60);
}
/* what Windows 10 asks when a serial device is plugged in, in its order */
static void enumerate(void)
{
	uint8_t d[256];
	plug();
	assert(get_desc(1, 0, 64, d) == 18 && d[0] == 18 && d[1] == 1 && d[4] == 2 && d[7] == 64);
	assert((d[8] | d[9] << 8) == 0x1209 && (d[10] | d[11] << 8) == 0x0001 && d[17] == 1);
	plug();                                                 /* a second reset, as it does */
	assert(ask((const uint8_t[8]){ 0, 5, 7, 0, 0, 0, 0, 0 }, d, NULL) == 0);
	assert((dwc_r[0xc700 / 4] >> 3 & 0x7f) == 7);
	assert(get_desc(1, 0, 18, d) == 18);
	assert(get_desc(2, 0, 9, d) == 9 && (d[2] | d[3] << 8) == USBACM_CONFIG_LEN);
	assert(get_desc(2, 0, 255, d) == USBACM_CONFIG_LEN && d[4] == 2);
	unsigned at = 0, endpoints = 0, interfaces = 0;
	while (at < USBACM_CONFIG_LEN) {
		assert(d[at] >= 2);
		if (d[at + 1] == 5) { endpoints++; if ((d[at + 3] & 3) == 2) assert((d[at + 4] | d[at + 5] << 8) == 512); }
		if (d[at + 1] == 4) interfaces++;
		at += d[at];
	}
	assert(at == USBACM_CONFIG_LEN && endpoints == 3 && interfaces == 2);
	assert(get_desc(6, 0, 10, d) == 10);                    /* the device qualifier */
	assert(get_desc(3, 0, 255, d) == 4 && d[2] == 9 && d[3] == 4);
	assert(get_desc(3, 2, 255, d) > 4 && d[1] == 3 && d[2] == 'G');
	assert(get_desc(3, 0xee, 18, d) == -1);                 /* Microsoft's OS string: not had */
	assert(get_desc(15, 0, 5, d) == -1);                    /* no BOS */
	assert(ask((const uint8_t[8]){ 0, 9, 1, 0, 0, 0, 0, 0 }, d, NULL) == 0);
	assert(ask((const uint8_t[8]){ 0xa1, 0x21, 0, 0, 0, 0, 7, 0 }, d, NULL) == 7 && d[6] == 8);
	assert(ask((const uint8_t[8]){ 0x21, 0x20, 0, 0, 0, 0, 7, 0 }, d, (const uint8_t[7]){ 0, 0x10, 0x0e, 0, 0, 0, 8 }) == 0);
	assert(acm.config == 1 && acm.line_coding[2] == 0x0e);
	assert((dwc_r[0xc720 / 4] & 0x2f) == 0x2f && ep[PEP_OUT].on);
}
static void lines(unsigned v)
{
	uint8_t d[8];
	assert(ask((const uint8_t[8]){ 0x21, 0x22, (uint8_t)v, 0, 0, 0, 0, 0 }, d, NULL) == 0);
}
static char taken[1 << 21];
static size_t taken_n;
static void take_all(void)
{
	for (int i = 0; i < 200; i++) {
		pass(60);
		if (!ep[PEP_IN].on) continue;
		const uint32_t n = ep_trb(PEP_IN)->size & 0xffffff;
		assert(n > 0 && n <= IN_CHUNK && taken_n + n < sizeof(taken));
		memcpy(taken + taken_n, ep_buf(PEP_IN), n);
		taken_n += n;
		ep_done(PEP_IN, n);
	}
	taken[taken_n] = 0;
}
static void type(const char *line)
{
	const size_t n = strlen(line);
	memcpy(ep_buf(PEP_OUT), line, n);
	ep_done(PEP_OUT, (uint32_t)n);
	pass(60);
}
/* what came is the ring's text, LF as CR LF, nothing missing, nothing twice */
static void same_as_text(const char *got, size_t got_n, uint64_t from, uint64_t to)
{
	size_t g = 0;
	for (uint64_t i = from; i < to; i++) {
		if (text[i] == '\n') assert(g < got_n && got[g++] == '\r');
		assert(g < got_n && got[g++] == text[i]);
	}
	assert(g == got_n);
}
static void restart_everything(unsigned n)
{
	memset(&pep, 0, sizeof(pep)); memset(ep, 0, sizeof(ep)); memset(&log_out, 0, sizeof(log_out));
	call = NULL; started = connected = false; stage = 0; text_end = 0; pc_ev = 0; taken_n = 0; frames = false;
	resets_no_setup = resets_no_config = quiet_restarts = 0; last_heard = restart_after = n_restarts = last_phy_say = 0;
	slow_restarts = 0; slow_drop_until = 0; restart_unsaid = hush = false;
	n_resets = n_setups = n_stalls = n_in = n_out = n_events = 0; restart_wait = RESTART_WAIT_FIRST; say_waits = 3;
	phy_quiet = false; ep0_state = EP0_IDLE; writes = touched_dwc = 0; next_tick = 0;
	memset(dwc_r, 0, sizeof(dwc_r)); memset(con_r, 0, sizeof(con_r)); memset(pmu_r, 0, sizeof(pmu_r)); memset(cmu_r, 0, sizeof(cmu_r));
	/* as B1L-0375 found another S10 after its boot, and boot 101 this one's power domain */
	pmu_r[0x2200 / 4] = pmu_r[0x2204 / 4] = 1;
	cmu_r[0x2014 / 4] = cmu_r[0x2020 / 4] = cmu_r[0x202c / 4] = 0x200000;
	con_r[0] = 0x30000; con_r[0x5c / 4] = 0x01000000;
	dwc_r[0xc120 / 4] = 0x33313130; dwc_r[0xc110 / 4] = 0x30c12004; dwc_r[0xc704 / 4] = 0x00f00000; dwc_r[0xc70c / 4] = 0x00d33b04;
	allow_con = allow_dwc = true; stuck_reset = false;
	b2l_usb_gadget_start(n);
}

static uint64_t fake_end(void) { return 5000; }
static int fake_read(uint64_t at, uint8_t *c) { *c = 'x'; return at != 4001 && at != 4002; }

int main(void)
{
	/* the log's place: an overwritten stretch is counted and said once, a hole is waited for and then passed */
	const struct b2l_usb_log_source s = { .end = fake_end, .read = fake_read, .kept = 1000 };
	struct b2l_usb_log l = { 0 };
	uint8_t buf[8192];
	assert(b2l_usb_log_fill(&l, &s, buf, sizeof(buf)) == 1 && l.lost == 4000 && l.unsaid == 4000 && l.at == 4001);
	for (unsigned i = 1; i < B2L_USB_LOG_WAIT; i++) assert(b2l_usb_log_fill(&l, &s, buf, sizeof(buf)) == 0 && l.at == 4001);
	assert(b2l_usb_log_fill(&l, &s, buf, sizeof(buf)) == 997 && l.at == 5000 && l.holes == 2 && l.lost == 4000);
	b2l_usb_log_again(&l);
	assert(l.at == 4001);
	b2l_usb_log_rewind(&l, &s);
	assert(l.at == 4000 && b2l_usb_log_fill(&l, &s, buf, 2) == 1);

	/* 0: nothing; a block that is off, or a shut clock, is never read */
	restart_everything(0);
	assert(next_tick == 0 && text_end == 0);
	restart_everything(5);
	pmu_r[0x2204 / 4] = 0; allow_con = allow_dwc = false;
	pass(100);
	assert(writes == 0 && next_tick == 0 && said("(off)"));
	restart_everything(5);
	cmu_r[0x2020 / 4] = 1u << 20; allow_con = allow_dwc = false;
	pass(100);
	assert(writes == 0 && next_tick == 0 && said("gate is shut"));

	/* 1: reads only; 2: the PHY only; 3: no pull-up */
	restart_everything(1);
	pass(100);
	assert(writes == 0 && next_tick == 0 && touched_dwc > 0 && said("GSNPSID 33313130"));
	restart_everything(2);
	pass(100);
	assert(writes > 0 && (pmu_r[0x72c / 4] & 1) && !(con_r[0x5c / 4] & (1u << 24)) && !said("NOT as written") && !(dwc_r[0xc704 / 4] >> 31));
	assert((con_r[0x50 / 4] & 0x30) == 0x30 && !(con_r[0x20 / 4] & (1u << 13)) && next_tick == 0);
	restart_everything(3);
	pass(1000);
	assert(said("reset done") && !(dwc_r[0xc704 / 4] >> 31) && next_tick == 0);
	restart_everything(5);
	stuck_reset = true;
	pass(1000);
	assert(said("did not finish") && next_tick == 0 && !(dwc_r[0xc704 / 4] >> 31));

	/* no PC: five tries in 49 s; then (round 136) one every half minute, the pull-up off for a second before each;
	 * polled slowly; few lines in the log (the first three slow ones, then one in thirty) */
	restart_everything(5);
	pass(1000);
	assert((dwc_r[0xc704 / 4] >> 31) && stage == 5);
	pass(60 * 1000);
	assert(n_restarts == QUIET_RESTARTS && quiet_restarts == QUIET_RESTARTS);
	uint64_t off_ms = 0, slow_seen = 0;
	for (unsigned i = 0; i < 540 * 20; i++) {       /* 540 s more, looked at every 50 ms */
		const uint64_t before = n_restarts;
		const bool off = !(dwc_r[0xc704 / 4] >> 31);
		pass(50);
		off_ms += off ? 50 : 0;
		if (n_restarts != before) {
			/* each slow retry came after about a second without the pull-up, and leaves it on */
			assert(off_ms >= SLOW_DROP_MS - 100 && off_ms <= SLOW_DROP_MS + 200 && (dwc_r[0xc704 / 4] >> 31));
			off_ms = 0;
			slow_seen++;
		}
	}
	/* one every 31 s; the last may still be in its second without the pull-up */
	assert(slow_restarts - slow_seen <= 1 && slow_seen >= 16 && slow_seen <= 19 && n_restarts == QUIET_RESTARTS + slow_seen);
	assert(said("the pull-up off for a second first"));
	assert(text_end < 16000);
	const uint64_t quiet = text_end, slow_before = slow_restarts;
	pass(600 * 1000);
	assert(slow_restarts >= slow_before + 15 && text_end - quiet < 1200);   /* twenty more, one of them said */

	/* a PC comes: enumerated; nothing goes out before the port is open, then everything from the start */
	enumerate();
	pass(1000);
	assert(!ep[PEP_IN].on && n_in == 0);
	lines(3);
	take_all();
	same_as_text(taken, taken_n, 0, text_end);
	assert(taken_n > quiet && n_in == taken_n);

	/* the console */
	type("help\r\n");
	type("upt");
	type("ime\r");
	type("ps\r"); type("sysctl kern.ostype\r"); type("sysctl kern.maxproc\r"); type("sysctl no.such\r"); type("usb\r"); type("stat\r");
	type("rm -rf /\r");
	take_all();
	assert(strstr(taken, "recovery (the log synced") && strstr(taken, "> uptime") && strstr(taken, "B2L USB: up ") && strstr(taken, "3 processes"));
	assert(strstr(taken, "kern.ostype = Darwin") && strstr(taken, "kern.maxproc = 4000") && strstr(taken, "no.such: error 1"));
	assert(strstr(taken, "link now: configured") && strstr(taken, "rm: not a command") && recoveries == 0);
	same_as_text(taken, taken_n, 0, text_end);
	type("stack Photos\r");
	assert(strcmp(dumped, "Photos") == 0);
	assert(b2l_metal_apps[0] == 0);
	type("metal Weather,com.apple.Maps\r");
	assert(strcmp(b2l_metal_apps, "Weather,com.apple.Maps") == 0);
	type("metal\r"); type("metal a b\r"); type("metal x=1\r");         /* a space would end the list in kern.bootargs */
	assert(strcmp(b2l_metal_apps, "Weather,com.apple.Maps") == 0);
	type("metal all\r");
	assert(strcmp(b2l_metal_apps, "all") == 0);
	type("metal off\r");
	assert(b2l_metal_apps[0] == 0);
	type("library\r"); type("library x\r");
	assert(library == 1);
	type("library off\r");
	assert(library == 0 && said("library: not in the apps"));
	type("library on\r");
	assert(library == 1);
	type("metal -com.apple.WebKit.GPU\r");
	assert(strcmp(b2l_metal_apps, "-com.apple.WebKit.GPU") == 0);
	type("metal off\r");
	type("flip\r"); type("flip two\r");
	assert(flip == 2);
	type("flip one\r");
	assert(flip == 0 && said("flip: one picture"));
	type("flip queue\r");
	type("touch\r"); type("touch 59\r"); type("touch 1001\r"); type("touch 12x\r"); type("touch 99999999999999999999\r");
	assert(flip == 2 && touch == 240);
	type("touch 120\r");
	assert(touch == 120);
	type("touch raw\r");
	assert(touch == 0 && said("as the panel's reports come"));
	type("launch\r");
	assert(!launch && said("not followed") && !followed[0]);
	type("launch SpringBoard\r");
	assert(!launch && !strcmp(followed, "SpringBoard") && said("launch: SpringBoard, for 3 s"));
	type("launch x\r");
	assert(!launch && !strcmp(followed, "SpringBoard") && said("one at a time, not x now"));
	type("launch on\r");
	assert(launch == 1 && said("followed for 3 s"));
	type("launch off\r");
	assert(!launch);
	type("recovery\r");
	assert(recoveries == 1);

	/* the port closed with a transfer waiting: sent again when it opens; "log" starts over */
	take_all();
	taken_n = 0;
	uint64_t from = text_end;
	b2l_diag_record("a line while nobody reads\n");
	pass(60);
	assert(ep[PEP_IN].on);
	lines(0);
	assert(!ep[PEP_IN].on);
	b2l_diag_record("another\n");
	pass(5000);
	assert(!ep[PEP_IN].on);
	lines(3);
	take_all();
	same_as_text(taken, taken_n, from, text_end);
	taken_n = 0;
	type("log\r");
	take_all();
	same_as_text(taken, taken_n, 0, text_end);

	/* the PC puts the port to sleep: no restart */
	uint64_t restarts = n_restarts;
	frames = false;
	pass(120 * 1000);
	assert(n_restarts == restarts && acm.config == 1);

	/* the cable out and in: another PC finds it again */
	enumerate();
	lines(1);
	b2l_diag_record("after the replug\n");
	taken_n = 0;
	take_all();
	assert(strstr(taken, "after the replug"));

	/* a stuck link: resets and never a SETUP */
	restarts = n_restarts;
	for (int i = 0; i < STORM_NO_SETUP; i++) plug();
	pass(60);
	assert(n_restarts == restarts + 1 && said("no SETUP"));
	pc_ev = 0;
	enumerate();
	lines(1);
	taken_n = 0;
	type("uptime\r");
	take_all();
	assert(strstr(taken, "B2L USB: up "));

	/* a console line too long is dropped whole */
	char longer[400];
	memset(longer, 'a', sizeof(longer)); longer[399] = 0; longer[398] = '\r';
	taken_n = 0;
	type(longer);
	type("uptime\r");
	take_all();
	assert(!strstr(taken, "aaaa") && strstr(taken, "> uptime"));

	/* round 149: nothing in the socket */
	socket = 0;
	restart_everything(5);
	pass(20 * 1000);
	assert(!resting && n_rests == 0 && phy_first == false);         /* not before it is allowed */
	b2l_usb_rest_allow();
	phy_first = true;
	pass(REST_AFTER_MS + 200);
	assert(resting && n_rests == 1 && !(dwc_r[0xc704 / 4] >> 31) && !(pmu_r[0x72c / 4] & 1) && (con_r[0x5c / 4] >> 24 & 1) && said("nothing in the socket"));
	const uint64_t still = n_restarts, lines_before = text_end;
	const unsigned wrote = writes, touched = touched_dwc;
	pass(3600 * 1000);
	assert(n_restarts == still && writes == wrote && touched_dwc == touched && text_end == lines_before);   /* an hour: nothing */
	socket = 1;                             /* the cable: up within a second, and a PC finds it */
	pass(REST_LOOK_MS + 200);
	assert(!resting && n_restarts == still + 1 && (dwc_r[0xc704 / 4] >> 31) && said("a cable is there"));
	pc_ev = 0;
	enumerate();
	lines(1);
	taken_n = 0;
	type("uptime\r");
	take_all();
	assert(strstr(taken, "B2L USB: up "));
	/* a PC that talks while the charger says there is nothing (a port with little voltage): left alone */
	frames = true; socket = 0;
	pass(60 * 1000);
	assert(!resting && n_restarts == still + 1);
	/* out for a moment only: not off */
	frames = false;
	pass(REST_AFTER_MS - 1500); socket = 1; pass(2000); socket = 0; pass(REST_AFTER_MS - 1500);
	assert(!resting);
	pass(3000);
	assert(resting && n_rests == 2);
	/* the charger not heard any more: as before round 149, on and looking for a PC */
	socket = -1;
	pass(REST_LOOK_MS + 200);
	assert(!resting && (dwc_r[0xc704 / 4] >> 31));
	/* a reset that does not end does not leave it neither here nor there */
	socket = 0; pass(REST_AFTER_MS + 200); assert(resting);
	stuck_reset = true; socket = 1; pass(3000); assert(!resting && !(dwc_r[0xc704 / 4] >> 31));
	stuck_reset = false; pass(40 * 1000); assert(dwc_r[0xc704 / 4] >> 31);
	phy_first = false;
	puts("usb gadget: ok");
	return 0;
}
'''


def main():
    driver = (DEV / 'b2l_usb_gadget.c').read_text(encoding='utf-8')
    driver = re.sub(r'#include <[^>]*>\n', '', driver)
    driver = driver.replace('__asm__ volatile ("dsb sy" ::: "memory");', '')
    # round 144: the events' memory is read after their count, on arm64 too
    barrier = '__asm__ volatile ("dmb oshld" ::: "memory");'
    taken = driver[driver.index('\nevents(void)\n{'):]
    assert taken.index('rd(GEVNTCOUNT)') < taken.index(barrier) < taken.index('(dma + EVT_OFF + ev_pos)')
    driver = driver.replace(barrier, '')
    # the two accessors become the pretended hardware's
    start = driver.index('static inline uint32_t\nreg_rd')
    driver = driver[:start] + driver[driver.index("/* ---- the Exynos 9820's side"):]
    with tempfile.TemporaryDirectory() as directory:
        test = Path(directory) / 'usb.c'
        test.write_text(BEFORE + driver + '\nstatic uint32_t pc_ev;\nstatic bool frames;\n' + AFTER, encoding='utf-8', newline='\n')
        program = Path(directory) / 'usb'
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-Wno-unused-function',
                        '-fsanitize=address,undefined', f'-I{DEV}', str(test), '-o', str(program)], check=True)
        subprocess.run([str(program)], check=True)


if __name__ == '__main__':
    main()
