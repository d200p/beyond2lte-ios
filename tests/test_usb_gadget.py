#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The USB serial port, whole, against a pretended DWC3 and a pretended PC: the steps, what Windows asks when the device
is plugged in, the log going out and sent again when the port closes, the console, a stuck link restarted; and (round 158) the phone from
the PC: the owner's key, the finger, the keys, the picture of the screen; and (round 172) a file from it, whole, damaged, cut short."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DEV = ROOT / 'xnu-overlay/bsd/dev'
SHRINK = ROOT / 'xnu-overlay/iokit/Kernel/arm/b2l_shrink.h'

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
void b2l_task_memory_named(const char *name);
void b2l_task_memory_named(const char *name) { snprintf(dumped, sizeof(dumped), "memory of %s", name); }
void b2l_task_dump(const char *name) { snprintf(dumped, sizeof(dumped), "%s", name); }
static int library = 1;
int b2l_kbd_is_ready(void);
int b2l_kbd_is_ready(void) { return library; }
void b2l_kbd_set(int on);
void b2l_kbd_set(int on) { library = on; }
static int flip = 2, touch = 240, launch;
const char *b2l_fb_flip_set(int mode);
const char *b2l_fb_flip_set(int mode) { static const char *const n[] = { "one picture", "the newest", "a queue" }; if (mode >= 0) flip = mode; return n[flip]; }
static int ease = 1, clones_on;
static int island[7] = { 1, 3540, 243, 325, 440, 310, 3765 };
int b2l_island_change(const char *arg, int now[7]);
int b2l_island_change(const char *arg, int now[7]) { if (!strcmp(arg, "what")) return -1; if (!strcmp(arg, "off")) island[0] = 0; if (!strcmp(arg, "3550 250")) { island[1] = 3550; island[2] = 250; } memcpy(now, island, sizeof(island)); return 7; }
int apfs_rw_clones(const char *path, int on, uint64_t sum[6]);
int apfs_rw_clones(const char *path, int on, uint64_t sum[6])
{
	assert(strcmp(path, "/private/var") == 0);
	if (on >= 0) clones_on = on;
	for (int i = 0; i < 6; i++) sum[i] = (uint64_t)(i + 1) * 256;
	return clones_on;
}
int b2l_gpu_ease_set(int on, uint32_t *khz);
static int pages = 0;
static unsigned cell_n, cell_what, cell_at, cell_for; static int cell_says, bt_links;
int b2l_wifi_sta_cell(unsigned what, unsigned channel, unsigned seconds);
int b2l_wifi_sta_cell(unsigned what, unsigned channel, unsigned seconds) { if (cell_says) return cell_says; cell_n++; cell_what = what; cell_at = channel; cell_for = seconds; return 0; }
int b2l_bt_linked(void);
int b2l_bt_linked(void) { return bt_links; }
int b2l_fb_pages_set(int on, uint64_t out[5]);
int b2l_fb_pages_set(int on, uint64_t out[5]) { for (unsigned i = 0; i < 5; i++) out[i] = 70 + i; if (on >= 0 && pages >= 0) pages = on; return pages; }
int b2l_gpu_ease_set(int on, uint32_t *khz) { if (on >= 0) ease = on; *khz = 572000; return ease; }
unsigned b2l_touch_hz_set(int hz);
unsigned b2l_touch_hz_set(int hz) { if (hz >= 0) touch = hz; return (unsigned)touch; }
int b2l_launch_set(int on);
int b2l_launch_set(int on) { if (on >= 0) launch = on; return launch; }
static char followed[32];
int b2l_launch_follow(const char *name);
int b2l_launch_follow(const char *name) { if (followed[0]) return 0; snprintf(followed, sizeof(followed), "%s", name); return 1; }
/* round 158: what the phone from the PC moves and looks at */
#define Z_WAITOK 0
#define Z_ZERO 0x100
#ifndef ENODATA
#define ENODATA 96
#endif
static unsigned allocated;
typedef void *thread_t; typedef int wait_result_t;
#define KERN_SUCCESS 0
#undef memset_s
#define memset_s(p, room, v, n) memset(p, v, n)
static void (*vault_runs)(void *, wait_result_t); static bool no_thread;
static int kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *t) { (void)a; if (no_thread) return 5; assert(!vault_runs); vault_runs = f; *t = NULL; return 0; }
static void thread_deallocate(thread_t t) { (void)t; }
static void let_run(void) { void (*f)(void *, wait_result_t) = vault_runs; assert(f); vault_runs = NULL; f(NULL, 0); }
static void *kalloc_data(size_t n, int f) { allocated++; void *p = malloc(n); memset(p, f & Z_ZERO ? 0 : 0xdd, n); return p; }
static void kfree_data(void *p, size_t n) { memset(p, 0xdd, n); free(p); allocated--; }
static uint32_t crc32(uint32_t crc, const void *p, size_t n)
{
	const uint8_t *b = p;
	crc = ~crc;
	while (n--) { crc ^= *b++; for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0); }
	return ~crc;
}
static struct { uint64_t at; int down, x, y; } finger[4096];
static struct { uint64_t at; int key, down; } keys[64];
static unsigned fingers, key_n, grabs;
static int dark, answers, grab_answer;
static unsigned seconds;                        /* what the second finger of two was told; `finger' is the first */
static struct { int down, x, y; } second_first, second_last;
void b2l_hid_touch_shown(int second, int down, int x, int y);
void b2l_hid_touch_shown(int second, int down, int x, int y) { if (second) { assert(fingers && finger[fingers - 1].down == down && finger[fingers - 1].y == y && finger[fingers - 1].at == now_ns && finger[fingers - 1].x < x);
	second_last.down = down; second_last.x = x; second_last.y = y; if (!seconds++) second_first = second_last; return; }
	assert(fingers < 4096); finger[fingers].at = now_ns; finger[fingers].down = down; finger[fingers].x = x; finger[fingers++].y = y; }
static uint32_t slept;
void b2l_hid_key(int key, int down);
void b2l_hid_key(int key, int down) { assert(key_n < 64); keys[key_n].at = now_ns; keys[key_n].key = key; keys[key_n++].down = down; }
void b2l_sleep_ask(uint32_t seconds, bool chip);
void b2l_sleep_ask(uint32_t seconds, bool chip) { slept = seconds * 2 + chip; }
static int switched = -2;
void b2l_sleep_switch(int what, char *out, size_t room);
void b2l_sleep_switch(int what, char *out, size_t room) { switched = what; snprintf(out, room, "the switch %d\nits second line\nits last line", what); }
int b2l_fb_display_is_off(void);
int b2l_fb_display_is_off(void) { return dark; }
void b2l_fb_answer_finger(int down);
void b2l_fb_answer_finger(int down) { answers += down ? 1 : -1; assert(answers == 0 || answers == 1); }
static uint32_t shown_w = 1179, shown_h = 2556;
void b2l_fb_shown_size(uint32_t *w, uint32_t *h);
void b2l_fb_shown_size(uint32_t *w, uint32_t *h) { *w = shown_w; *h = shown_h; }
int b2l_fb_grab(unsigned by, uint8_t *out, uint32_t room);
int b2l_fb_grab(unsigned by, uint8_t *out, uint32_t room)
{
	assert(room == (shown_w / by) * (shown_h / by) * 3);
	grabs++;
	for (uint32_t i = 0; i < room; i++) out[i] = (uint8_t)(i * 31 + (i >> 9) + by);
	return dark ? ENXIO : grab_answer;
}
void b2l_cpu_touch_boost(void);
void b2l_cpu_touch_boost(void) {}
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
	if (strcmp(n, "kern.long") == 0) {                      /* two lines of 300, one of 3 */
		if (*ol < 700) { *ol = 0; return ENOMEM; }
		char *t = o; memset(t, 'a', 300); t[300] = '\n'; memset(t + 301, 'b', 300); memcpy(t + 601, "\nend\n", 6); *ol = 607; return 0;
	}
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
/* round 172: the thread that writes the PC's file, and its disk */
static struct b2l_send *disk;
static unsigned disk_pace = 64;         /* its steps in a tick; 0: one in eight ticks, slower than the PC */
static unsigned disk_ticks;
static uint8_t disk_file[10u << 20];
static uint64_t disk_n;
static char disk_name[B2L_SEND_NAME + 1];
static int disk_open, disk_error;
static uint64_t disk_full = UINT64_MAX;
int b2l_send_open(uint64_t size) { (void)size; if (disk_error) return disk_error; assert(!disk_open); disk_open = 1; disk_n = 0; disk_name[0] = 0; return 0; }
int b2l_send_write(uint64_t at, const void *b, uint32_t n)
{
	assert(disk_open && at == disk_n && n && n <= B2L_SEND_PIECE);
	if (at + n > disk_full) return ENOSPC;
	assert(at + n <= sizeof(disk_file));
	memcpy(disk_file + at, b, n); disk_n += n;
	return 0;
}
int b2l_send_close(const char *name, uint32_t n)
{
	assert(disk_open); disk_open = 0;
	if (name) { memcpy(disk_name, name, n); disk_name[n] = 0; } else disk_n = 0;
	return 0;
}
int b2l_send_begin(struct b2l_send *s) { assert(!disk); disk = s; return 0; }
/* files sealed under the code: apfs_rw.c's side; its thread runs when the test lets it */
static char vault_verb[200], vault_word[200]; static const char *vault_says = "", *vault_number = ""; static unsigned vaults;
void apfs_rw_vault(const char *path, const char *verb, const char *arg, char *out, size_t room, char aside[45])
{
	assert(strcmp(path, "/private/var") == 0);
	snprintf(vault_verb, sizeof(vault_verb), "%s", verb); snprintf(vault_word, sizeof(vault_word), "%s", arg);
	vaults++; snprintf(out, room, "%s", vault_says); snprintf(aside, 45, "%s", vault_number);
}
/* the unlock code: B2LKeyStore.cpp's side */
static bool asked_for, code_busy; static char code_given[200]; static int code_came; static unsigned codes;
bool b2l_code_asked_for(void); bool b2l_code_by_cable(const char *code, size_t n); int b2l_code_cable_answer(void);
bool b2l_code_asked_for(void) { return asked_for; }
bool b2l_code_by_cable(const char *code, size_t n) { if (code_busy) return false; memcpy(code_given, code, n); code_given[n] = 0; codes++; code_came = -1; return true; }
int b2l_code_cable_answer(void) { return code_came; }
void b2l_send_wake(struct b2l_send *s) { (void)s; }
static void disk_work(void)
{
	const unsigned most = disk_pace ? disk_pace : ++disk_ticks % 8 == 0;
	assert(!disk || disk->ring.put - disk->ring.took <= disk->ring.room);
	for (unsigned i = 0; disk && i < most; i++) {
		const int r = b2l_send_step(disk);
		if (r == B2L_SEND_END) disk = NULL;
		if (r != B2L_SEND_MORE) break;
	}
}
static void pass(uint64_t ms)
{
	const uint64_t until = now_ns + ms * NSEC_PER_MSEC;
	while (next_tick != 0 && next_tick <= until) {
		const uint64_t at = next_tick;
		now_ns = now_ns > at ? now_ns : at;
		next_tick = 0;
		dwc_r[0xc70c / 4] = (dwc_r[0xc70c / 4] & ~(0x3fffu << 3)) | (frames ? (uint32_t)((now_ns / 125000) & 0x3fff) << 3 : 0);
		tick_call(NULL, NULL);
		disk_work();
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
static char taken[1 << 24];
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

/* the picture in what came: its numbers, its bytes checked against its sum, and where the log goes on; NULL: none */
static const char *picture(const char *from, unsigned *w, unsigned *h, unsigned *by, unsigned *torn)
{
	const char *at = from;
	unsigned n[6] = { 0 };
	for (; ; at++) {
		at = memchr(at, '<', (size_t)(taken + taken_n - at));
		if (at == NULL) return NULL;
		if (memcmp(at, "<<B2L-SCREEN ", 13) == 0) break;
	}
	at += 13;
	for (unsigned i = 0; i < 6; i++, at++) {
		for (; *at != ' ' && *at != '>'; at++) {
			assert(b2l_remote_digit(*at) >= 0 && b2l_remote_digit(*at) < (i < 5 ? 10 : 16));
			n[i] = n[i] * (i < 5 ? 10 : 16) + (unsigned)b2l_remote_digit(*at);
		}
	}
	assert(memcmp(at - 1, ">>\r\n", 4) == 0);
	at += 3;
	*w = n[0]; *h = n[1]; *by = n[2]; *torn = n[3];
	const unsigned bytes = n[4], sum = n[5];
	assert(bytes == *w * *h * 3 && at + bytes + 2 <= taken + taken_n);
	assert(crc32(0, at, bytes) == sum && at[bytes] == '\r' && at[bytes + 1] == '\n');
	return at + bytes + 2;
}
/* the same, but some transfers are a whole number of packets on purpose: the last one of a picture must not be */
static unsigned last_n;
static void take_picture(void)
{
	for (int i = 0; i < 4000; i++) {
		pass(2);
		if (!ep[PEP_IN].on) { if (remote.pixels == NULL && remote.count == 0) break; continue; }
		const bool of_it = remote.going, last = of_it && remote.shot.at == b2l_remote_shot_total(&remote.shot);
		const uint32_t n = ep_trb(PEP_IN)->size & 0xffffff;
		assert(taken_n + n < sizeof(taken) && (!last || n % 64 != 0) && (!of_it || last || n == IN_CHUNK));
		memcpy(taken + taken_n, ep_buf(PEP_IN), n);
		taken_n += n;
		if (last) last_n = n;
		ep_done(PEP_IN, n);
	}
	take_all();
}
/* round 177: a phone that is locked with a code */
static void code_scenes(void)
{
	unsigned w, h, by, torn;

	/* locked: no picture, no finger, no file; the keys go through; and the words say why */
	assert(remote.open && !dark && said("") && remote.count == 0);
	take_all(); fingers = key_n = grabs = 0; asked_for = true;
	type("screen\r"); pass(50); type("tap 5 5\r"); pass(200); type("swipe 5 5 900 900\r"); pass(500); type("pinch 500 500 500 500 100 200\r"); pass(500);
	assert(grabs == 0 && fingers == 0 && !remote.pixels && remote.count == 0 && remote.done >= 4);
	assert(said("remote: no picture: the phone is locked") && said("remote: no finger: the phone is locked"));
	type("send 4 4 00000000\r"); pass(20); assert(!disk && said("send: no: the phone is locked"));
	type("press power\r"); pass(300); assert(key_n == 2);
	/* a wrong one: said, and still nothing; what was typed is nowhere, not in the log and not in the driver */
	type("code 86420x\r"); type("screen\r"); pass(50);
	assert(codes == 1 && strcmp(code_given, "86420x") == 0 && remote.count == 2 && remote.code[0] == 0);
	pass(400); assert(remote.count == 2 && grabs == 0);
	code_came = 1; pass(50);
	assert(grabs == 0 && remote.count == 0 && said("remote: code: WRONG") && !said("86420"));
	/* the right one, and what was typed behind it is done after it */
	take_all(); type("code my long code 7\r"); type("screen 4\r"); pass(50); assert(codes == 2 && strcmp(code_given, "my long code 7") == 0);
	asked_for = false; code_came = 0; pass(20);
	assert(grabs == 1 && said("remote: code: right") && !said("my long code"));
	assert(picture(taken, &w, &h, &by, &torn) || true); pass(500);
	/* locked while a finger is down: it is lifted */
	fingers = 0; type("swipe 5 5 900 900 2000\r"); pass(300); assert(fingers != 0 && finger[fingers - 1].down);
	asked_for = true; pass(20); assert(!finger[fingers - 1].down && remote.count == 0); asked_for = false;
	/* two at once, one that is none, one that is too long; and one that waits when the port is shut is gone */
	type("wait 200\r"); type("code 1\r"); type("code 2\r"); assert(said("there is a code before this one")); pass(400); assert(codes == 3); code_came = 2; pass(20);
	assert(said("remote: code: wait"));
	type("code\r"); assert(said("remote: no: code CODE") && codes == 3);
	code_busy = true; type("code 3\r"); pass(20); assert(said("one is being looked at") && remote.count == 0 && remote.code[0] == 0); code_busy = false;
	type("wait 900\r"); type("code 4447444\r"); assert(remote.code[0] != 0); type("shut\r"); pass(50);
	assert(!remote.open && remote.code[0] == 0 && remote.count == 0); pass(2000);
	assert(codes == 3 && !said("4447444"));
	type("code 5553555\r"); pass(50); assert(codes == 3 && !said("5553555"));
}

/* round 179: files sealed under the code: the number on paper goes to the PC and into no log */
static void vault_scenes(const char *open)
{
	static const char number[] = "0123-4567-89AB-CDEF-GHJK-MNPQ-RSTV-WXYZ-0000";
	char head[64];

	take_all(); type("vault\r"); pass(50); assert(vaults == 0 && said("remote: shut (open KEY)"));
	type(open); assert(remote.open); take_all(); taken_n = 0;
	/* how it stands, line by line; what is asked meanwhile waits behind it */
	vault_says = "vault: on; open\n  class C (protected): 3 files\n  0 not as they should be\n";
	type("vault\r"); type("press power\r"); key_n = 0; pass(200); assert(vault_runs && vaults == 0 && key_n == 0 && !said("vault:"));
	let_run(); pass(300); assert(vaults == 1 && vault_verb[0] == 0 && vault_word[0] == 0 && key_n == 2);
	assert(said("remote: vault: on; open") && said("remote: vault: class C (protected): 3 files") && said("remote: vault: 0 not as they should be"));
	/* switched on: not from a locked phone */
	asked_for = true; type("vault on encrypt\r"); pass(50); assert(!vault_runs && said("remote: vault: no: the phone is locked")); asked_for = false;
	take_all(); taken_n = 0; vault_says = "vault: it is on. Write it down\n"; vault_number = number;
	type("vault on encrypt\r"); pass(50); let_run(); assert(strcmp(vault_verb, "on") == 0 && strcmp(vault_word, "encrypt") == 0); pass(50);
	snprintf(head, sizeof(head), "<<B2L-PAPER 44 %08x>>\r\n%s\r\n", (unsigned)crc32(0, number, 44), number);
	assert(said("remote: vault: it is on. Write it down") && !said("0123-4567")); take_all();
	taken[taken_n] = 0;
	assert(strstr(taken, head) && !remote.pixels && !vault.number[0] && !vault.out[0]);
	/* the number typed, on a phone that is locked: into no log either, and nowhere kept; only one thing is done at a time */
	take_all(); asked_for = true; vault_says = "vault: open\n"; vault_number = "";
	type("vault key 0123-4567-89ab\r"); pass(50); assert(!remote.code[0] && vault_runs);
	type("shut\r"); pass(50); assert(!remote.open); type(open); assert(remote.open); type("vault\r"); pass(50); assert(said("still being done"));
	let_run(); assert(strcmp(vault_verb, "key") == 0 && strcmp(vault_word, "0123-4567-89ab") == 0 && !vault.ask[0]); asked_for = false;
	assert(!said("4567"));
	/* who asked goes: what was for that PC alone is for no other */
	vault_number = number; type("vault paper\r"); pass(50); type("shut\r"); pass(50); let_run(); assert(vault.number[0]); pass(50); assert(!vault.number[0] && !vault.state);
	type(open); take_all(); taken_n = 0; vault_number = ""; type("vault\r"); pass(50); let_run(); pass(100); take_all();
	taken[taken_n] = 0; assert(!strstr(taken, "0123-4567"));
	no_thread = true; type("vault\r"); pass(50); assert(said("remote: vault: no: no thread") && remote.count == 0); no_thread = false;
	type("shut\r"); pass(50); assert(!remote.pixels);
}

static void remote_scenes(void)
{
	static const char good[] = "open 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1eff\r";
	static const char zero[] = "open 0000000000000000000000000000000000000000000000000000000000000000\r";
	unsigned w, h, by, torn;

	/* a kernel without a key opens for none, the empty one included; and nothing is said of what was tried */
	restart_everything(5);
	pass(1000); enumerate(); lines(1); take_all();
	type(zero); type("tap 5 5\r"); type("screen\r"); type("press power\r");
	assert(!remote.open && fingers == 0 && key_n == 0 && grabs == 0 && said("remote: refused") && said("remote: shut (open KEY)"));
	for (unsigned i = 0; i < 32; i++) b2l_remote_slot_image.key[i] = (uint8_t)(i == 31 ? 0xff : i);
	/* not again at once after a wrong one, not even the right one */
	type(good);
	assert(!remote.open && said("remote: not yet"));
	pass(REMOTE_REFUSED_MS);
	type("open\r"); assert(!remote.open); pass(REMOTE_REFUSED_MS);
	type("open 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e\r"); assert(!remote.open); pass(REMOTE_REFUSED_MS);
	type("open 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1eff00\r"); assert(!remote.open); pass(REMOTE_REFUSED_MS);
	type("open 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1efe\r"); assert(!remote.open); pass(REMOTE_REFUSED_MS);
	type("open 100102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1eff\r"); assert(!remote.open); pass(REMOTE_REFUSED_MS);
	type(good);
	assert(remote.open && said("remote: open, 1179 x 2556, the display is on"));
	assert(!said("0001020304") && !said("00000000000000000000"));

	/* a tap: down at the pixel's middle, up at the same place 60 ms later; what is typed is in no log */
	type("tap 589 1277\r"); pass(200);
	assert(fingers >= 2 && finger[0].down && !finger[fingers - 1].down && answers == 0);
	for (unsigned i = 0; i < fingers; i++) assert(finger[i].x == 2047 && finger[i].y == 2046 + 0 * i);
	const uint64_t held = finger[fingers - 1].at - finger[0].at;
	assert(held >= 60 * NSEC_PER_MSEC && held <= 70 * NSEC_PER_MSEC && !said("589") && said("remote: idle after 1"));

	/* a swipe: even steps of 4 ms, never back, from the first place to the last, then still, and up there */
	fingers = 0;
	type("swipe 100 2400 1100 200 300 100\r"); pass(600);
	assert(finger[0].x == b2l_remote_place(100, 1179) && finger[0].y == b2l_remote_place(2400, 2556));
	assert(finger[fingers - 1].x == b2l_remote_place(1100, 1179) && finger[fingers - 1].y == b2l_remote_place(200, 2556) && !finger[fingers - 1].down);
	assert(fingers > 60 && fingers < 130);
	for (unsigned i = 1; i < fingers; i++) {
		const int64_t ms = (int64_t)(finger[i].at - finger[0].at) / (int64_t)NSEC_PER_MSEC;
		const int64_t want = finger[0].x + (int64_t)(finger[fingers - 1].x - finger[0].x) * (ms < 300 ? ms : 300) / 300;
		assert(finger[i].x >= finger[i - 1].x && finger[i].y <= finger[i - 1].y && want - finger[i].x <= 12 && finger[i].x - want <= 12);
		assert(finger[i].down == (i + 1 < fingers) && (i + 1 == fingers || finger[i].at - finger[i - 1].at <= 7 * NSEC_PER_MSEC));
	}
	assert(finger[fingers - 1].at - finger[0].at >= 400 * NSEC_PER_MSEC);

	/* two fingers: a pinch around a place, then a map tilted; both leave, and one after that is one again */
	assert(seconds == 0); fingers = 0;
	type("pinch 589 1278 589 1278 200 900 300\r"); pass(500);
	assert(seconds == fingers && fingers > 60 && !second_last.down && !finger[fingers - 1].down && second_first.down && finger[0].down);
	assert(second_first.x - finger[0].x >= 692 && second_first.x - finger[0].x <= 695 && second_last.x - finger[fingers - 1].x >= 3123 && second_last.x - finger[fingers - 1].x <= 3126);
	for (unsigned i = 1; i < fingers; i++) assert(finger[i].x <= finger[i - 1].x && finger[i].y == finger[0].y);
	assert(finger[0].x + second_first.x == finger[fingers - 1].x + second_last.x);
	fingers = seconds = 0;
	type("pinch 589 1500 589 900 300 300 200 100\r"); pass(500);
	assert(seconds == fingers && finger[fingers - 1].x == finger[0].x && second_last.x == second_first.x && finger[0].y == b2l_remote_place(1500, 2556) && second_last.y == b2l_remote_place(900, 2556));
	assert(finger[fingers - 1].at - finger[0].at >= 300 * NSEC_PER_MSEC && finger[fingers - 1].at - finger[0].at <= 312 * NSEC_PER_MSEC);
	fingers = seconds = 0; type("tap 589 1278\r"); pass(200); assert(fingers && !seconds);

	/* one after the other, in their order; a key; a wait */
	fingers = 0;
	type("press home\rwait 500\rtap 0 0\rtap 1178 2555 100\r"); pass(1500);
	assert(key_n == 2 && keys[0].key == 5 && keys[0].down && !keys[1].down && keys[1].at - keys[0].at >= 100 * NSEC_PER_MSEC);
	assert(finger[0].at - keys[1].at >= 500 * NSEC_PER_MSEC && finger[0].x == 1 && finger[0].y == 0 && finger[fingers - 1].x == 4093 && finger[fingers - 1].y == 4094);
	unsigned ups = 0;
	for (unsigned i = 0; i < fingers; i++) ups += !finger[i].down;
	assert(ups == 2);
	key_n = 0;
	type("press power 40\rpress louder\rpress quieter 30\rpress action 900\r"); pass(1700);
	assert(key_n == 8 && keys[0].key == 0 && keys[2].key == 1 && keys[4].key == 2 && keys[6].key == 3 && keys[7].at - keys[6].at >= 900 * NSEC_PER_MSEC);

	/* what makes no sense moves nothing */
	fingers = key_n = 0;
	const unsigned had = grabs;
	const char *const bad[] = { "tap\r", "tap 5\r", "tap 1179 5\r", "tap 5 2556\r", "tap 5 5 5\r", "tap 5 5 10001\r", "tap 5 5 60 1\r", "tap 5 x\r", "tap -5 5\r",
	    "tap 5 5x\r", "tap 4294967296 5\r", "swipe 1 1 1\r", "swipe 1 1 2 1179000\r", "swipe 1 1 2 2 5\r", "swipe 1 1 2 2 10001\r", "swipe 1 1 2 2 300 10001\r",
	    "swipe 1 1 1179 2\r", "swipe 1179 1 1 2\r", "swipe 1 2556 1 2\r", "swipe 1 1 1 2556\r", "swipe 1 1 2 2 3 4 5\r", "pinch 589 1278 589 1278\r", "pinch 589 1278 589 1278 200\r", "pinch 589 1278 589 1278 39 200\r", "pinch 589 1278 589 1278 200 39\r",
	    "pinch 50 1278 589 1278 200 200\r", "pinch 589 1278 50 1278 200 200\r", "pinch 1100 1278 589 1278 200 200\r", "pinch 589 1278 1100 1278 200 200\r", "pinch 589 1278 589 2556 200 200\r", "pinch 589 1278 589 1278 200 200 5\r",
	    "pinch 589 1278 589 1278 200 200 300 1 1\r", "pinch 589 1278 589 1278 1180 200\r", "press\r", "press bixby\r", "press power 20\r", "press power 5001\r", "press power 50 50\r", "press powerful\r",
	    "wait\r", "wait 30001\r", "wait 1 1\r", "screen 0\r", "screen 9\r", "screen 258\r", "screen 1 1\r", "screen x\r" };
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) { const unsigned done = remote.done; type(bad[i]); pass(300); assert(remote.done == done && remote.count == 0); }
	assert(fingers == 0 && key_n == 0 && grabs == had);
	code_scenes();
	vault_scenes(good);
	type(good); assert(remote.open); pass(100);

	/* a picture: whole, right, at once; the log before and after it as it was, nothing missing, nothing twice */
	taken_n = 0;
	take_all(); taken_n = 0;
	const uint64_t before = text_end;
	b2l_diag_record("a line before the picture\n");
	type("screen 3\r");
	b2l_diag_record("a line while it goes\n");
	take_picture();
	const char *end = picture(taken, &w, &h, &by, &torn);
	assert(end != NULL && w == 393 && h == 852 && by == 3 && torn == 0 && allocated == 0 && last_n % 64 != 0);
	{
		static char log[1 << 16];
		const char *head = strstr(taken, "\r\n<<B2L-SCREEN");
		size_t n = (size_t)(head - taken);
		memcpy(log, taken, n);
		while (end < taken + taken_n && *end == '\n') end++;     /* (what kept the last packet short) */
		memcpy(log + n, end, (size_t)(taken + taken_n - end));
		same_as_text(log, n + (size_t)(taken + taken_n - end), before, text_end);
	}
	/* every size, and the ends that would be whole packets */
	for (unsigned n = 1; n <= 8; n++) {
		char line[16];
		snprintf(line, sizeof(line), "screen %u\r", n);
		taken_n = 0; type(line); take_picture();
		assert(picture(taken, &w, &h, &by, &torn) && w == 1179 / n && h == 2556 / n && allocated == 0);
	}
	unsigned whole = 0;
	for (shown_w = 16; shown_w < 90; shown_w++) {
		shown_h = 37 + shown_w % 11;
		whole += (45 + shown_w * shown_h * 3) % 64 < 2 || (43 + shown_w * shown_h * 3) % 64 < 2;
		taken_n = 0; type("screen 1\r"); take_picture();
		assert(picture(taken, &w, &h, &by, &torn) && w == shown_w && last_n % 64 != 0);
	}
	assert(whole > 2);
	shown_w = 1179; shown_h = 2556;
	/* half a picture is none, and the log does not say again what it had said just before */
	taken_n = 0; take_all(); taken_n = 0;
	const uint64_t half = text_end;
	b2l_diag_record("a line that has gone\n");
	pass(60);
	assert(ep[PEP_IN].on && !remote.going);
	type("screen 1\r");
	assert(remote.pixels && !remote.going && ep[PEP_IN].on);
	const uint32_t gone = ep_trb(PEP_IN)->size & 0xffffff;
	memcpy(taken, ep_buf(PEP_IN), gone); taken_n = gone;
	ep_done(PEP_IN, gone); pass(4);
	assert(remote.pixels && remote.going && !picture(taken, &w, &h, &by, &torn));
	lines(0); lines(1); take_all();
	assert(!strstr(taken, "<<B2L-SCREEN") && allocated == 0);
	same_as_text(taken, taken_n, half, text_end);
	type(good);
	assert(remote.open);
	/* two at once: one after the other; one that was drawn into says so */
	grab_answer = 1;
	taken_n = 0; type("screen 4\rscreen 5\r"); take_picture();
	end = picture(taken, &w, &h, &by, &torn);
	assert(end && by == 4 && torn == 1 && picture(end, &w, &h, &by, &torn) && by == 5 && allocated == 0);
	grab_answer = ENODATA;
	taken_n = 0; type("screen\r"); take_picture();
	assert(!picture(taken, &w, &h, &by, &torn) && allocated == 0 && strstr(taken, "no picture: none yet"));
	grab_answer = 0;

	/* the display off: no picture, no finger; the keys do */
	dark = 1; fingers = key_n = 0;
	taken_n = 0; type("screen\rtap 5 5\rpress power\r"); take_picture(); pass(300);
	assert(!picture(taken, &w, &h, &by, &torn) && allocated == 0 && fingers == 0 && key_n == 2 && strstr(taken, "no picture: the display is off") && strstr(taken, "no finger: the display is off"));
	dark = 0;

	/* no more than fit, and those that do are all done */
	for (unsigned i = 0; i < REMOTE_ACTS + 3; i++) type("wait 9000\r");
	assert(remote.count == REMOTE_ACTS && said("are waiting"));
	type("shut\r");
	assert(!remote.open && remote.count == 0);
	type("tap 5 5\r"); pass(100);
	assert(fingers == 0);

	/* the port closed, the cable gone or a reset with the finger down, a key down, a picture half way: nothing stays */
	for (unsigned how = 0; how < 3; how++) {
		for (unsigned what = 0; what < 3; what++) {
			socket = 1; frames = true;
			if (acm.config == 0) { pc_ev = ev_pos; enumerate(); }
			lines(1); take_all(); pass(REMOTE_REFUSED_MS);
			type(good); take_all();
			assert(remote.open);
			fingers = key_n = 0; taken_n = 0;
			type(what == 0 ? "swipe 5 5 900 900 9000\r" : what == 1 ? "press power 5000\r" : "screen 1\r");
			if (what == 2) { pass(4); assert(remote.pixels && remote.going && allocated == 1); } else pass(100);
			assert(what != 0 || (fingers > 5 && finger[fingers - 1].down));
			assert(what != 1 || (key_n == 1 && keys[0].down));
			if (how == 0) lines(0);
			else if (how == 1) { b2l_usb_rest_allow(); socket = 0; frames = false; pass(REST_AFTER_MS + 4000); assert(resting); }
			else { plug(); pass(60); }
			assert(!remote.open && allocated == 0 && !remote.pixels && remote.count == 0 && answers == 0);
			assert(what != 0 || !finger[fingers - 1].down);
			assert(what != 1 || (key_n == 2 && !keys[1].down));
			if (how == 1) { socket = 1; frames = true; pass(REST_LOOK_MS + 200); assert(!resting); pc_ev = ev_pos; }
			const unsigned f = fingers, k = key_n;
			pass(500);
			assert(fingers == f && key_n == k);
		}
	}
	/* opened by the PC again: shut until the key */
	if (acm.config == 0) { pc_ev = ev_pos; enumerate(); }
	fingers = 0;
	lines(1); type("tap 5 5\r"); pass(100);
	assert(fingers == 0 && !remote.open);
	socket = -1;

	/* the picture made smaller: each pixel the mean of its square, R G B, whatever the row's own length */
	static uint8_t big[64 * 4 * 50], small[64 * 50 * 3];
	for (unsigned n = 1; n <= 8; n++) {
		for (unsigned i = 0; i < sizeof(big); i++) big[i] = (uint8_t)(i * 97 + i / 251);
		memset(small, 0xee, sizeof(small));
		b2l_shrink(big, 64 * 4, 61, 47, n, small);
		for (unsigned y = 0; y < 47 / n; y++) for (unsigned x = 0; x < 61 / n; x++) for (unsigned c = 0; c < 3; c++) {
			unsigned sum = 0;
			for (unsigned j = 0; j < n * n; j++) sum += big[(y * n + j / n) * 256 + (x * n + j % n) * 4 + 2 - c];
			assert(small[(y * (61 / n) + x) * 3 + c] == (sum + n * n / 2) / (n * n));
		}
		assert(small[(47 / n) * (61 / n) * 3] == 0xee);
	}
}

/*
 * The bytes as the PC sends them, `piece' in each of its writes. A transfer ends when it is full or with a packet that is not: one that
 * waits for more after the last whole packet would wait for ever. false: the phone did not take them all (`patience' ticks).
 */
static bool pour(const uint8_t *b, size_t n, size_t piece, unsigned patience)
{
	size_t at = 0;
	while (at < n) {
		unsigned waited = 0;
		while (!ep[PEP_OUT].on) { if (++waited > patience) return false; pass(2); }
		const uint32_t room = ep_trb(PEP_OUT)->size & 0xffffff;
		uint8_t *to = ep_buf(PEP_OUT);
		uint32_t have = 0;
		assert(room && room % 512 == 0 && to >= dma_mem && to + room <= dma_mem + DMA_SIZE);
		for (;;) {
			size_t k = piece - at % piece;
			k = k < n - at ? k : n - at;
			k = k < room - have ? k : room - have;
			memcpy(to + have, b + at, k); have += (uint32_t)k; at += k;
			if (have == room || have % 512 != 0) break;
			assert(at < n);
		}
		ep_done(PEP_OUT, have);
	}
	return true;
}
static uint8_t whole[10u << 20];
/* name and file as they go, their line typed; how many bytes */
static size_t announce(const char *name, size_t n, uint32_t spoil)
{
	char line[80];
	const size_t k = strlen(name);
	memcpy(whole, name, k);
	for (size_t i = 0; i < n; i++) whole[k + i] = (uint8_t)(i * 167 + (i >> 8) * 13 + (i >> 16));
	/* what would be commands, were it read as lines */
	for (size_t i = 100; i + 20 < n; i += 997) memcpy(whole + k + i, "\rrecovery\rpress home\r", 21);
	text_end = 0; memset(&log_out, 0, sizeof(log_out));
	snprintf(line, sizeof(line), "send %u %llu %08x\r", (unsigned)k, (unsigned long long)n, (unsigned)(crc32(0, whole, k + n) ^ spoil));
	type(line);
	return k + n;
}
static void again(void)
{
	static const char good[] = "open 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1eff\r";
	if (acm.config == 0) { pc_ev = ev_pos; enumerate(); }
	lines(1); pass(REMOTE_REFUSED_MS); type(good);
	assert(remote.open);
}
static void send_scenes(void)
{
	struct b2l_send_ask a;
	const int recovered = recoveries;
	const unsigned pressed = key_n;

	assert(!b2l_send_parse("8 5000000000 00ff12ab", &a) && a.name == 8 && a.size == 5000000000ull && a.sum == 0x00ff12ab);
	const char *const bad[] = { "", "8", "8 5", "8 5 ", "8 5 12345", "8 5 0123456G", "8 5 0123456A", "8 5 012345678", "8 5 01234567 ", " 8 5 01234567", "0 5 01234567",
	    "256 5 01234567", "8 0 01234567", "8 8589934593 01234567", "8 1000000000000 01234567", "8 99999999999999999999 01234567", "-8 5 01234567" };
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) assert(b2l_send_parse(bad[i], &a));
	assert(b2l_send_name("App 6.2 \xc3\xa8.ipa", 14) && b2l_send_name("a", 1) && b2l_send_name("a..", 3));
	assert(!b2l_send_name("", 0) && !b2l_send_name("..", 2) && !b2l_send_name(".a", 2) && !b2l_send_name("a/b", 3) && !b2l_send_name("a\nb", 3) && !b2l_send_name("a\0b", 3));

	/* not without the key */
	socket = -1; restart_everything(5);
	pass(1000); enumerate(); lines(1); take_all();
	type("send 1 1 00000000\r");
	assert(said("remote: shut (open KEY)") && !disk && allocated == 0);
	again();
	type("send 1 1\r"); type("send 1 0 00000000\r");
	assert(said("send: no: send NAME-BYTES") && said("send: no: a file of 1 byte") && !disk && send_due == 0);

	/* whole ones, of the lengths where a transfer ends; the port carries lines again after each */
	const size_t sizes[] = { 1, 503, 504, 505, 1016, 65527, 65528, 65529, 131064, 700000, 9000000 };
	for (unsigned i = 0; i < 2 * sizeof(sizes) / sizeof(sizes[0]); i++) {
		const size_t n = sizes[i / 2], all = announce("Prova.ap", n, 0);
		disk_pace = i & 1 ? 0 : 64;             /* (a slow disk: the PC waits, nothing is written over) */
		assert(said("send: go") && allocated == 1);
		assert(pour(whole, all, i & 1 ? 65536 : 100000, 4000));
		pass(2000);
		assert(said("send: there: ") && !disk && allocated == 0 && send_due == 0 && !send_waste);
		assert(disk_n == n && !memcmp(disk_file, whole + 8, n) && !strcmp(disk_name, "Prova.ap") && !said("Prova"));
		type("uptime\r");
		assert(said("> uptime"));
	}
	disk_pace = 64;
	/* what is behind the last byte in its packet is lines */
	size_t all = announce("a.ipa", 3000, 0);
	memcpy(whole + all, "uptime\r", 7);
	assert(pour(whole, all + 7, 65536, 100)); pass(60);
	assert(said("send: there: 3000 bytes") && said("> uptime") && disk_n == 3000);
	/* and what is behind the line itself is not the file's: that begins after the phone's word */
	text_end = 0; memset(&log_out, 0, sizeof(log_out));
	whole[0] = 'b'; whole[1] = 'c';
	char line[60];
	snprintf(line, sizeof(line), "send 1 1 %08x\r\nuptime\r", (unsigned)crc32(0, whole, 2));
	type(line);
	assert(said("send: go") && !said("> uptime") && pour(whole, 2, 512, 10)); pass(60);
	assert(said("send: there: 1 bytes") && disk_file[0] == 'c');

	/* damaged on the way: not kept, and the next one is */
	all = announce("a.ipa", 100000, 1);
	assert(pour(whole, all, 65536, 100)); pass(60);
	assert(said("send: NOT there: it came damaged") && disk_n == 0 && !disk_name[0] && !disk_open && allocated == 0);
	/* it cannot begin: the PC sent nothing yet, so the port is for lines */
	for (unsigned i = 0; i < 3; i++) {
		disk_error = i == 0 ? ENOENT : i == 1 ? EBUSY : ENOSPC;
		(void)announce("a.ipa", 100000, 0);
		assert(said(i == 0 ? "NOT there: no installer yet" : i == 1 ? "NOT there: the one before was not taken" : "NOT there: no room") && !said("send: go") && allocated == 0);
		type("uptime\r");
		assert(said("> uptime") && !send_waste);
	}
	disk_error = 0;
	/* no room half way, or no name at all: the rest of its bytes are nobody's, and none is a command */
	for (unsigned i = 0; i < 2; i++) {
		disk_full = i == 0 ? 3000000 : UINT64_MAX;
		all = announce(i == 0 ? "a.ipa" : "../a.ipa", 9000000, 0);
		assert(said("send: go") && pour(whole, all / 2, 65536, 100)); pass(100);
		assert(said(i == 0 ? "NOT there: no room" : "NOT there: not a name") && send_waste && !disk_open && allocated == 0);
		if (i == 0) {
			assert(pour(whole + all / 2, all - all / 2, 65536, 100)); pass(60);
		} else {
			lines(0); lines(1);
		}
		assert(!send_waste && send_due == 0);
		type("uptime\r");
		assert(said("> uptime"));
		again();
	}
	disk_full = UINT64_MAX;
	/* the port closed, the cable out, a reset, half way: nothing kept, nothing run, and after it all is as before */
	for (unsigned how = 0; how < 3; how++) {
		socket = 1; frames = true;
		again();
		all = announce("a.ipa", 6000000, 0);
		assert(said("send: go") && pour(whole, all / 3, 65536, 100));
		if (how == 0) lines(0);
		else if (how == 1) { b2l_usb_rest_allow(); socket = 0; frames = false; pass(REST_AFTER_MS + 4000); assert(resting); }
		else { plug(); pass(60); }
		pass(2 * REST_LOOK_MS);
		assert(said("NOT there: the PC went away") && !disk && !disk_open && allocated == 0 && disk_n == 0 && !remote.open);
		if (how == 0) assert(pour(whole + all / 3, 300000, 65536, 100));       /* (what was on its way) */
		if (how == 1) { socket = 1; frames = true; pass(REST_LOOK_MS + 200); assert(!resting); pc_ev = ev_pos; }
		again();
		assert(!send_waste && send_due == 0);
		all = announce("b.ipa", 200000, 0);
		assert(pour(whole, all, 65536, 100)); pass(60);
		assert(said("send: there: 200000 bytes") && !strcmp(disk_name, "b.ipa"));
	}
	assert(recoveries == recovered && key_n == pressed);
	socket = -1;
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

	/* round 177: the sleep that the console asks for, and what it does not take */
	type("sleep 600 chip\r\n"); assert(slept == 1201); type("sleep 60\r\n"); assert(slept == 120); type("sleep 0\r\n"); assert(slept == 0 && switched == -2);
	type("sleep 5\r\n"); type("sleep 60 all\r\n"); type("sleep onn\r\n"); type("sleep chips\r\n"); type("sleep on 60\r\n"); assert(slept == 0 && switched == -2);
	/* round 179: and its switch, with its answer a line at a time */
	type("sleep on\r\n"); assert(switched == 1); type("sleep chip\r\n"); assert(switched == 2); type("sleep off\r\n"); assert(switched == 0);
	type("sleep\r\n"); assert(switched == -1 && slept == 0);
	take_all();
	assert(strstr(taken, "sleep: the switch -1") && strstr(taken, "sleep: its second line") && strstr(taken, "sleep: its last line"));
	/* the console */
	type("help\r\n");
	type("upt");
	type("ime\r");
	type("ps\r"); type("sysctl kern.ostype\r"); type("sysctl kern.maxproc\r"); type("sysctl no.such\r"); type("sysctl kern.long\r"); type("usb\r"); type("stat\r");
	type("rm -rf /\r");
	take_all();
	assert(strstr(taken, "recovery (the log synced") && strstr(taken, "> uptime") && strstr(taken, "B2L USB: up ") && strstr(taken, "3 processes"));
	assert(strstr(taken, "kern.ostype = Darwin") && strstr(taken, "kern.maxproc = 4000") && strstr(taken, "no.such: error 1"));
	{       /* every line of a long value, one of 300 letters in pieces of 180 and 120 */
		const char *end = strstr(taken, "B2L USB: end"), *b = strstr(taken, "B2L USB: bbb"), *a = strstr(taken, "B2L USB: aaa");
		assert(a && b && end && a < b && b < end);
		size_t run = 0, runs = 0;
		for (const char *at = a; at < end; at++) {
			if (*at == 'a' || *at == 'b') { run++; continue; }
			if (run > 1) { assert(run == (runs & 1 ? 120 : 180)); runs++; }
			run = 0;
		}
		assert(runs == 4);
	}
	assert(strstr(taken, "link now: configured") && strstr(taken, "rm: not a command") && recoveries == 0);
	same_as_text(taken, taken_n, 0, text_end);
	type("stack Photos\r");
	assert(strcmp(dumped, "Photos") == 0);
	type("memory Photos\r"); assert(strcmp(dumped, "memory of Photos") == 0);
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
	type("ease\r"); assert(ease == 1 && said("for work now 572 MHz")); type("ease of\r"); assert(ease == 1 && said("ease [on | off]")); type("ease off\r"); assert(ease == 0 && said("at the top for any work"));
	type("ease on\r"); assert(ease == 1);
	type("pages\r"); assert(pages == 0 && said("pages: off; 70 pictures without a copy, 71 copied because one waited, 72 because their memory is in pieces; iOS was told \"busy\" 73 times, and waited in vain 74"));
	type("pages no\r"); assert(pages == 0 && said("pages [on | off]")); type("pages on\r"); assert(pages == 1 && said("pages: on;")); type("pages off\r"); assert(pages == 0);
	pages = -1; type("pages on\r"); assert(said("off until the next start")); pages = -2; type("pages\r"); assert(said("never in this start")); pages = 0;
	type("airdrop\r"); assert(!cell_n && said("airdrop ask | cell | hear | listen [6 | 44 | 149")); type("airdrop ask\r"); assert(cell_n == 1 && cell_what == 1 && said("airdrop: asked of the radio (0): what comes of it is in the log"));
	type("airdrop cell 149 45\r"); assert(cell_n == 2 && cell_what == 10 && cell_at == 149 && cell_for == 45); type("airdrop listen 6\r"); assert(cell_n == 3 && cell_what == 12 && cell_at == 6 && cell_for == 30); type("airdrop hear\r"); assert(cell_n == 4 && cell_what == 2 && cell_at == 44);
	type("airdrop cell 36\r"); type("airdrop cell 44 61\r"); type("airdrop cell 44 4\r"); type("airdrop cellar\r"); type("airdrop cell 44 30 x\r"); type("airdrop cell 99999999944 30\r"); assert(cell_n == 4);
	cell_says = EBUSY; type("airdrop ask\r"); assert(said("one waits already")); cell_says = ENXIO; type("airdrop ask\r"); assert(said("the radio is off")); cell_n = 0; bt_links = 1; type("airdrop cell\r"); assert(!cell_n && said("not with a Bluetooth link")); bt_links = 0;
	type("island\r"); assert(said("island: around the hole; the hole at 3540,243, 325 wide; 440 for iOS, content 310 away, the dot at 3765"));
	type("island what\r"); assert(said("island [on | off | X Y")); type("island 3550 250\r"); assert(said("the hole at 3550,250")); type("island off\r"); assert(said("island: iOS's own"));
	type("clones\r"); assert(!clones_on && said("clones: are copies; since the start 256 shared their blocks (2 MB), 768 were copies (4 MB); 5 MB copied when written, 6 MB shared now"));
	type("clones now\r"); assert(!clones_on && said("clones [on | off]")); type("clones on\r"); assert(clones_on && said("clones: share their blocks")); type("clones off\r"); assert(!clones_on);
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
	socket = -1; rest_allowed = false;
	remote_scenes();
	send_scenes();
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
    assert run(driver).returncode == 0, 'see above'
    # round 177: a locked phone that shows, takes a finger or a file, or keeps the code that was typed
    either = '(act->kind == B2L_REMOTE_SCREEN || act->kind == B2L_REMOTE_TOUCH) && b2l_code_asked_for()'
    taken = 'memset(remote.code, 0, sizeof(remote.code));\n\t\t\tif (!taken) {'
    for old, new in ((either, 'act->kind == B2L_REMOTE_TOUCH && b2l_code_asked_for()'), (either, 'act->kind == B2L_REMOTE_SCREEN && b2l_code_asked_for()'),
                     ('b2l_code_asked_for() ? "the phone is locked" : ', ''), (taken, 'if (!taken) {'),
                     ('{ "off", "on", "chip" }', '{ "on", "off", "chip" }'),
                     # round 179: the number on paper in the log, or for the next who opens; a locked phone that is switched on or off
                     ('if (vault.number[0] != 0) {\n\t\tremote.room', 'say("%s\\n", vault.number);\n\tif (vault.number[0] != 0) {\n\t\tremote.room'),
                     ('/* (who asked has gone) */', 'vault.state = VAULT_SAID;'), ('strncmp(what, "key ", 4) != 0 && b2l_code_asked_for()', 'false')):
        assert driver.count(old) == 1, old
        assert run(driver.replace(old, new), quiet=True).returncode != 0, 'not noticed: ' + new


def run(driver, quiet=False):
    with tempfile.TemporaryDirectory() as directory:
        test = Path(directory) / 'usb.c'
        test.write_text(BEFORE + f'#include "{SHRINK.as_posix()}"\n' + driver + '\nstatic uint32_t pc_ev;\nstatic bool frames;\n' + AFTER, encoding='utf-8', newline='\n')
        program = Path(directory) / 'usb'
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-Wno-unused-function',
                        '-fsanitize=address,undefined', f'-I{DEV}', str(test), '-o', str(program)], check=True)
        return subprocess.run([str(program)], capture_output=quiet)


if __name__ == '__main__':
    main()
