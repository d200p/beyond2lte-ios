#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 140: the disk's commands side by side. The whole of b2l_ufs_transport.c and b2l_ufs_queue.h, with threads,
against a controller that has its own view of memory: it sees what was cleaned and nothing else, the processor sees what
was invalidated and nothing else, commands end out of order, and the device's cache is lost unless it was flushed.
Round 151: the link asleep between requests (b2l_ufs_link.h), against one that notices every step out of order, and a bell
rung while it sleeps; then the driver broken in each way that matters."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
DEV = ROOT / 'xnu-overlay/bsd/dev'

PRE = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#ifdef __APPLE__
/* Round 179: out at once. By abort() the Mac first writes a report of the crash, fourteen threads and all, beside the other tests:
 * a driver broken on purpose, which falls here within a second on a PC, was not over after 600 s (build 166). */
#undef assert
#define assert(x) ((x) ? (void)0 : (fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x), _Exit(1)))
#endif
/* Who waits here waits by yield(). The made-up clock goes on when somebody has looked at it since: a machine that takes the
 * processor away from the test's own thread for a millisecond (GitHub's, round 151) must not let half a second go by between
 * two of its lines. With nobody looking it still goes, two hundred times slower. */
static unsigned looks;
#define yield() (__atomic_fetch_add(&looks, 1, __ATOMIC_SEQ_CST), (void)sched_yield())
#define B2L_DIAGNOSTIC_READ_ONLY 0
typedef uintptr_t vm_offset_t;
typedef uint64_t ppnum_t, addr64_t;
typedef void *event_t, *DTEntry, *thread_call_param_t;
typedef int wait_result_t, kern_return_t;
#define THREAD_AWAKENED 0
#define THREAD_TIMED_OUT 1
#define THREAD_NOT_WAITING 10
#define THREAD_WAITING (-1)
#define THREAD_UNINT 0
#define THREAD_CONTINUE_NULL 0
#define TIMEOUT_URGENCY_SYS_CRITICAL 1
#define LCK_SLEEP_DEFAULT 0
#define KERN_SUCCESS 0
#define kSuccess 0
#define NSEC_PER_USEC 1000ull
#define NSEC_PER_MSEC 1000000ull
#define NSEC_PER_SEC 1000000000ull
#define PAGE_SIZE 16384
#define PAGE_MASK (PAGE_SIZE - 1)
#define ptoa_64(x) ((uint64_t)(x) * PAGE_SIZE)
#define KMA_DATA 1
#define KMA_ZERO 2
#define KMA_PERMANENT 4
#define VM_KERN_MEMORY_IOKIT 1
#define __builtin_arm_dsb(x) __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define LCK_GRP_DECLARE(g, n) int g
#define LCK_MTX_DECLARE(m, g) pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER
#define lck_mtx_lock(m) pthread_mutex_lock(m)
#define lck_mtx_unlock(m) pthread_mutex_unlock(m)
#ifndef bzero
#define bzero(p, n) memset((p), 0, (n))
#endif
static _Thread_local int me = -1;               /* the place of this thread in the table of the sleepers */
/* Time is the controller's: it moves when the controller does, whatever this computer is busy with. */
static uint64_t ticks = 1000;
static uint64_t mach_absolute_time(void) { return __atomic_load_n(&ticks, __ATOMIC_SEQ_CST); }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void clock_interval_to_deadline(uint32_t n, uint64_t scale, uint64_t *t) { *t = mach_absolute_time() + n * scale; }
static void delay(int us) { const uint64_t end = mach_absolute_time() + (uint64_t)us * 1000; while (mach_absolute_time() < end) yield(); }

#define SLEEPERS 32
static pthread_mutex_t sched_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { event_t event; uint64_t deadline; int woken; } sleeper[SLEEPERS];
static int current_thread(void) { return me; }
static wait_result_t assert_wait_deadline_with_leeway(event_t e, int how, int urgency, uint64_t deadline, uint64_t leeway)
{
    (void)how; (void)urgency; (void)leeway;
    assert(me >= 0 && me < SLEEPERS);
    pthread_mutex_lock(&sched_lock);
    assert(!sleeper[me].event);
    sleeper[me].event = e; sleeper[me].deadline = deadline; sleeper[me].woken = 0;
    pthread_mutex_unlock(&sched_lock);
    return THREAD_WAITING;
}
static wait_result_t thread_block(int continuation)
{
    (void)continuation;
    for (;;) {
        int result = THREAD_WAITING;
        pthread_mutex_lock(&sched_lock);
        assert(sleeper[me].event);
        if (sleeper[me].woken) result = THREAD_AWAKENED;
        else if (sleeper[me].deadline && mach_absolute_time() >= sleeper[me].deadline) result = THREAD_TIMED_OUT;
        if (result != THREAD_WAITING) sleeper[me].event = NULL;
        pthread_mutex_unlock(&sched_lock);
        if (result != THREAD_WAITING) return result;
        yield();
    }
}
static void clear_wait(int thread, int result)
{
    (void)result;
    pthread_mutex_lock(&sched_lock);
    assert(sleeper[thread].event);
    sleeper[thread].event = NULL;
    pthread_mutex_unlock(&sched_lock);
}
static void thread_wakeup(event_t e)
{
    pthread_mutex_lock(&sched_lock);
    for (int i = 0; i < SLEEPERS; i++) if (sleeper[i].event == e) sleeper[i].woken = 1;
    pthread_mutex_unlock(&sched_lock);
}
static void lck_mtx_sleep(pthread_mutex_t *m, int action, event_t e, int how)
{
    (void)action;
    assert_wait_deadline_with_leeway(e, how, 0, 0, 0);
    pthread_mutex_unlock(m);
    thread_block(0);
    pthread_mutex_lock(m);
}
/* Two thread calls (the later flush, the look at the link): a thread of its own runs each when its time has come. */
typedef struct call { void (*function)(void *, void *); uint64_t at; uint32_t set, runs; } *thread_call_t;
#define THREAD_CALL_PRIORITY_KERNEL 1
#define THREAD_CALL_OPTIONS_ONCE 1
static struct call calls[2];
#define the_call calls[0]
static unsigned calls_made;
static int no_calls;
static thread_call_t thread_call_allocate_with_options(void (*f)(void *, void *), void *p, int priority, int options)
{ (void)p; (void)priority; (void)options; if (no_calls) return NULL; assert(calls_made < 2); calls[calls_made].function = f; return &calls[calls_made++]; }
static void thread_call_enter_delayed(thread_call_t c, uint64_t at)
{ assert(!__atomic_load_n(&c->set, __ATOMIC_SEQ_CST)); c->at = at; __atomic_store_n(&c->set, 1, __ATOMIC_SEQ_CST); }

static char said[4096];
static pthread_mutex_t said_lock = PTHREAD_MUTEX_INITIALIZER;
static int host_printf(const char *format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    pthread_mutex_lock(&said_lock);
    if (strlen(said) + strlen(line) + 1 < sizeof(said)) memcpy(said + strlen(said), line, strlen(line) + 1);
    pthread_mutex_unlock(&said_lock);
    return 0;
}
static int queue_wanted = 1;
static int PE_parse_boot_argn(const char *name, void *out, size_t n)
{ if (!strcmp(name, "b2l_ufs_burst")) return 0; assert(!strcmp(name, "b2l_ufs_queue") && n == 4); memcpy(out, &queue_wanted, 4); return 1; }

/* The DMA memory, three times: the processor's caches, the RAM the controller reads, and what a line of the first was
 * when the two last agreed (it differs: the line is dirty). */
#define MEMORY (B2L_UFS_DMA_SIZE + 65536u)
#define RAM_AT 0x890000000ull
static _Alignas(16384) uint8_t cpu[MEMORY];
static uint8_t ram[MEMORY], agreed[MEMORY];
static pthread_mutex_t model = PTHREAD_MUTEX_INITIALIZER;
static void lines(vm_offset_t at, size_t n, int invalidate)
{
    size_t from = (at - (uintptr_t)cpu) & ~(size_t)63;
    const size_t to = at - (uintptr_t)cpu + n;
    assert(to <= MEMORY);
    pthread_mutex_lock(&model);
    for (; from < to; from += 64) {
        if (memcmp(cpu + from, agreed + from, 64)) {
            assert(!memcmp(ram + from, agreed + from, 64));     /* a dirty line over what the controller wrote */
            memcpy(ram + from, cpu + from, 64);
            memcpy(agreed + from, cpu + from, 64);
        }
        if (invalidate) {
            memcpy(cpu + from, ram + from, 64);
            memcpy(agreed + from, ram + from, 64);
        }
    }
    pthread_mutex_unlock(&model);
}
static void CleanPoC_DcacheRegion(vm_offset_t at, size_t n) { lines(at, n, 0); }
static void FlushPoC_DcacheRegion(vm_offset_t at, size_t n) { lines(at, n, 1); }
static void clean_here(uint64_t at, size_t n) { assert(!memcmp(cpu + at, agreed + at, n)); }

static int kernel_map, kernel_pmap;
static uint32_t lun = 2;
static int SecureDTLookupEntry(void *a, const char *path, DTEntry *e) { (void)a; (void)path; *e = NULL; return 0; }
static int SecureDTGetProperty(DTEntry e, const char *name, const void **p, unsigned *n)
{ (void)e; (void)name; *p = &lun; *n = 4; return 0; }
static vm_offset_t ml_io_map(vm_offset_t p, vm_offset_t n) { (void)n; return p; }
static int kmem_alloc_contig(int map, vm_offset_t *p, unsigned n, unsigned mask, int a, int b, int c, int d)
{ (void)map; (void)mask; (void)a; (void)b; (void)c; (void)d; assert(n <= MEMORY); *p = (vm_offset_t)cpu; return 0; }
static ppnum_t pmap_find_phys(int pmap, addr64_t va) { (void)pmap; return (RAM_AT + (va - (uintptr_t)cpu)) / PAGE_SIZE; }
static int b2l_owned_ram; static unsigned b2l_owned_ram_count = 1;
static int b2l_ram_contains_range(int r, unsigned n, uint64_t at, uint64_t size)
{ (void)r; (void)n; return at == RAM_AT && size == B2L_UFS_DMA_SIZE; }

/* The link: what of it is awake. Every step out of its order stops the test. */
static struct {
    int asleep, stopped, put_away, may_stop, uic_ready, enter_fails, exit_fails, lane_deaf, lanes, mode;
    uint32_t pma[2][0x400], argument[3], sleeps, wakes, kicks, upmcrs;
    uint64_t ready_at;
    uint32_t pending;
} l;
#define PMA(lane, at) l.pma[lane][(at) / 4]
static int link_up(void) { return !l.asleep && !l.stopped && !l.put_away; }
static void panic(const char *format, ...) { puts(format); exit(9); }
/* The registers. */
static uint32_t link_error[5];
static uint32_t doorbell, status_bits, enabled, list_low, list_high, task_low, task_high, list_runs, nexus, gathering = 0x80000000u;
static int (*handler)(void *, unsigned);
static int no_attach, no_interrupts, fatal_now, takeovers;
static uint32_t rung;                           /* bells the controller has not looked at yet */
static uint64_t rang_at[32], order[32], writes_begun[32], written_so_far;
static uint32_t in_flight_max, commands, flushes_seen;
static int b2l_spi_attach(unsigned intid, int (*f)(void *, unsigned), void *context)
{ (void)context; assert(intid == 281); if (no_attach) return 5; handler = f; return 0; }
static uint32_t ones(uint32_t v) { uint32_t n = 0; for (; v; v &= v - 1) n++; return n; }
/* The panic's own is the third place of the list, and the ninth slot. */
static uint64_t slot_of(unsigned bell) { assert(bell % 4 == 0 || bell == 2); return bell == 2 ? 8 : bell / 4; }
static uint32_t reg_read(uint32_t offset)
{
    uint32_t v = 0;
    pthread_mutex_lock(&model);
    if (l.pending && ticks >= l.ready_at) { status_bits |= l.pending | 1u << 10; l.pending = 0; l.uic_ready = 1; }
    switch (offset) {
    case 0: v = 1u << 24 | 31; break;
    case 0x20: v = status_bits; break;
    case 0x38: case 0x3c: case 0x40: case 0x44: case 0x48: v = link_error[(offset - 0x38) / 4]; link_error[(offset - 0x38) / 4] = 0; break;
    case 0x24: v = enabled; break;
    case 0x30: v = 7u | (l.uic_ready ? 8u : 0) | l.upmcrs << 8; break;
    case 0x94: case 0x98: case 0x9c: v = l.argument[(offset - 0x94) / 4]; break;
    case 0x34: v = 1; break;
    case 0x50: v = list_low; break;
    case 0x54: v = list_high; break;
    case 0x58: v = doorbell; break;
    case 0x60: v = list_runs; break;
    case 0x70: v = task_low; break;
    case 0x74: v = task_high; break;
    case 0x78: case 0x80: break;
    default: assert(!"a register nobody reads");
    }
    pthread_mutex_unlock(&model);
    return v;
}
static void reg_write(uint32_t offset, uint32_t value)
{
    pthread_mutex_lock(&model);
    switch (offset) {
    case 0x20: status_bits &= ~value; break;
    case 0x24: enabled = value; break;
    case 0x4c: gathering = value; break;
    case 0x50: list_low = value; break;
    case 0x54: list_high = value; break;
    case 0x58:
        assert(link_up() && !l.pending);
        assert(ones(value) == 1 && !(doorbell & value) && nexus == 0xffffffffu && list_runs);
        for (unsigned i = 0; i < 32; i++) if (value >> i & 1) {
            /* Nothing the controller is about to write may lie dirty in a cache. */
            const uint64_t slot = slot_of(i);
            clean_here(i * 32u & ~63u, 64);
            clean_here(8192 + slot * 4096, 4096);
            clean_here(B2L_UFS_DATA_OFFSET + slot * B2L_UFS_SLOT_BYTES, i == 2 ? B2L_UFS_PANIC_BYTES : B2L_UFS_SLOT_BYTES);
            rang_at[i] = ticks;
            order[i] = written_so_far;
        }
        doorbell |= value; rung |= value; commands++;
        if (ones(doorbell) > in_flight_max) in_flight_max = ones(doorbell);
        break;
    case 0x60: list_runs = value; break;
    case 0x70: task_low = value; break;
    case 0x74: task_high = value; break;
    case 0x80: takeovers++; break;
    case 0x94: case 0x98: case 0x9c: l.argument[(offset - 0x94) / 4] = value; break;
    case 0x90:
        assert(l.uic_ready && !l.pending && !doorbell && !l.stopped);
        l.uic_ready = 0; l.ready_at = ticks + 60000; l.upmcrs = 1;
        if (value == 1) {
            assert(link_up() && !l.argument[1] && !l.argument[2]);
            l.argument[2] = l.argument[0] == 0x15800000u ? (uint32_t)l.lanes : l.argument[0] == 0x15710000u ? (uint32_t)l.mode : 0;
            assert(l.argument[2]);
            l.pending = 1u << 10;
        } else if (value == 0x17) {
            assert(link_up());
            if (l.enter_fails) { l.enter_fails--; l.upmcrs = 5; } else { l.asleep = 1; l.sleeps++; }
            l.pending = 1u << 6;
        } else if (value == 0x18) {
            assert(!l.put_away && (PMA(0, 0x7b8) & PMA(1, 0x7b8) & 8));
            if (l.exit_fails) { l.exit_fails--; l.upmcrs = 4; } else { l.asleep = 0; l.wakes++; }
            l.pending = 1u << 5;
        } else assert(!"a command nobody gives");
        break;
    default: assert(!"a register nobody writes");
    }
    pthread_mutex_unlock(&model);
}
static uint32_t clock_stop = 0x100, clock_may = 0x400, pieces_ahead = 12, bursts = 3;
static uint32_t vendor_read(uint32_t offset) { return offset == 0 ? pieces_ahead : offset == 0x6c ? bursts : offset == 0x60 ? 0xa : offset == 0xb0 ? clock_stop : offset == 0xb4 ? clock_may : 12; }
static void vendor_write(uint32_t offset, uint32_t value)
{
    if (offset == 0xb0) {
        pthread_mutex_lock(&model);
        assert((value & ~0x17u) == 0x100);
        if (value & 0x17) { assert((value & 0x17) == 0x17 && l.asleep && l.put_away && (clock_may & 0x8e0) == 0x8e0 && !doorbell); }
        clock_stop = value; l.stopped = (value & 0x17) != 0;
        pthread_mutex_unlock(&model);
        return;
    }
    if (offset == 0xb4) { assert(value == (0x400 | 0x8e0)); clock_may = value; return; }
    /* round 171: only at the takeover, with nothing asked for */
    if (offset == 0) { assert(value == 0x8000000cu && !doorbell); pieces_ahead = value; return; }
    if (offset == 0x6c) { assert(value == 0x98000003u && !doorbell); bursts = value; return; }
    assert(offset == 0x40 && link_up()); __atomic_store_n(&nexus, value, __ATOMIC_SEQ_CST);
}
/* The analogue part: put away only asleep and before the clocks stop, taken back only with them. A lane's receiver has its
 * clock again a while after its last register, or, when it is deaf, after two kicks. */
static uint32_t analogue_read(uint32_t offset)
{
    uint32_t v;
    pthread_mutex_lock(&model);
    assert(!l.stopped && (offset & 0x3ff) == 0x3b8 && offset < 0x1000);
    v = l.pma[offset >= 0xb00][0x7b8 / 4];
    pthread_mutex_unlock(&model);
    return v;
}
static void analogue_write(uint32_t offset, uint32_t value)
{
    static const uint16_t common[] = { 0x00, 0x04, 0x18 }, lane[] = { 0x558, 0x568, 0x460, 0x4e8 };
    static const uint8_t away[] = { 0x86, 0x08, 0x60, 0x10, 0x0a, 0x08, 0x01 }, back[] = { 0xc6, 0x0c, 0xe0, 0, 0, 0x18, 0x03 };
    unsigned which = 99, side = 0, gone = 0, here = 0;
    pthread_mutex_lock(&model);
    assert(!l.stopped);
    for (unsigned i = 0; i < 3; i++) if (offset == common[i]) which = i;
    for (unsigned i = 0; i < 4; i++) for (unsigned s = 0; s < 2; s++) if (offset == lane[i] + s * 0x400) { which = 3 + i; side = s; }
    assert(which < 7 && (value == away[which] || value == back[which] || (which == 5 && value == 0x10)));
    if (value == away[which]) assert(l.asleep);
    if (which == 5 && value == 0x10) l.kicks++;
    PMA(side, which < 3 ? common[which] : lane[which - 3]) = value;
    for (unsigned i = 0; i < 7; i++) for (unsigned s = 0; s < (i < 3 ? 1u : 2u); s++) {
        gone += PMA(s, i < 3 ? common[i] : lane[i - 3]) == away[i];
        here += PMA(s, i < 3 ? common[i] : lane[i - 3]) == back[i];
    }
    l.put_away = gone == 11 || (l.put_away && here != 11);
    if (gone) assert(l.asleep);
    for (unsigned s = 0; s < 2; s++) PMA(s, 0x7b8) = here == 11 && (!(l.lane_deaf >> s & 1) || l.kicks >= 2) ? 8 : 0;
    pthread_mutex_unlock(&model);
}
'''

CONTROLLER = r'''
/* The device: what a block is now, what of it is on the flash, and when it was written. */
#define BLOCKS 3072u
static uint8_t disk[BLOCKS][4096], flash[BLOCKS][4096];
static uint64_t written[BLOCKS], safe[BLOCKS];
#define NONE 0xffu
static uint32_t fail_op = NONE, stick_op = NONE;        /* the next command with this opcode fails, or never ends */
static uint32_t dice = 12345;
static uint32_t roll(void) { dice = dice * 1103515245u + 12345u; return dice >> 8; }
static uint32_t stop_controller, controller_stopped, slow, stuck;
static uint32_t back_op = NONE, back_times, back_key, back_status = 2, back_kind = 0x70, comes_back;     /* a command sent back undone, so many times */
static uint64_t back_at[8];
static uint32_t skip_ops, mixes;                           /* several reads at once: one gets what another asked for */

static void answer(unsigned bell, struct b2l_ufs_utrd *tr, struct b2l_ufs_ucd *ucd, uint32_t ocs)
{
    ucd->response[0] = 0x21; ucd->response[2] = ucd->command[2]; ucd->response[3] = ucd->command[3];
    tr->dword[2] = ocs;
    doorbell &= ~(1u << bell);
    status_bits |= 1;
}
static void run(unsigned bell)
{
    assert(((uint64_t)list_high << 32 | list_low) == RAM_AT);
    struct b2l_ufs_utrd *tr = (struct b2l_ufs_utrd *)(void *)ram + bell;
    const uint64_t at = (uint64_t)tr->command_high << 32 | tr->command_low;
    assert(at == RAM_AT + 8192 + slot_of(bell) * 4096 && tr->dword[2] == 15);
    struct b2l_ufs_ucd *ucd = (struct b2l_ufs_ucd *)(void *)(ram + (at - RAM_AT));
    const uint8_t *cdb = ucd->command + 16;
    const uint32_t bytes = b2l_ufs_be32(ucd->command + 12);
    assert(ucd->command[0] == 1 && ucd->command[2] == lun && ucd->command[3] == bell);
    assert(!ucd->response[0] && tr->prdt_length == (bytes + 4095) / 4096 * 16);
    if (cdb[0] == fail_op && skip_ops) skip_ops--;
    else if (cdb[0] == fail_op) { fail_op = NONE; answer(bell, tr, ucd, 7); return; }
    assert((ucd->command[1] & 0x9f) == (cdb[0] == 0x28 ? 4 : cdb[0] == 0x35 ? 2 : 0));
    if (cdb[0] == back_op && back_times) {
        back_times--;
        if (comes_back < 8) back_at[comes_back] = ticks;
        comes_back++;
        ucd->response[7] = (uint8_t)back_status;
        if (back_status == 2) {
            ucd->response[33] = 18; ucd->response[34] = (uint8_t)back_kind; ucd->response[back_kind >= 0x72 ? 35 : 36] = (uint8_t)back_key;
        }
        answer(bell, tr, ucd, 0);
        return;
    }
    if (cdb[0] == 0) { answer(bell, tr, ucd, 0); return; }
    if (cdb[0] == 0x25) {
        uint8_t *to = ram + B2L_UFS_DATA_OFFSET;
        b2l_ufs_be32_store(to, BLOCKS - 1); b2l_ufs_be32_store(to + 4, 4096);
        answer(bell, tr, ucd, 0);
        return;
    }
    if (cdb[0] == 0x35) {
        /* What had ended when the bell rang; no more is promised. */
        for (unsigned b = 0; b < BLOCKS; b++) if (safe[b] < written[b] && written[b] <= order[bell]) {
            memcpy(flash[b], disk[b], 4096);
            safe[b] = written[b];
        }
        flushes_seen++;
        answer(bell, tr, ucd, 0);
        return;
    }
    assert(cdb[0] == 0x28 || cdb[0] == 0x2a);
    const uint32_t lba = b2l_ufs_be32(cdb + 2), count = (uint32_t)cdb[7] << 8 | cdb[8];
    assert(count && lba + count <= BLOCKS && count * 4096 == bytes && bytes <= B2L_UFS_SLOT_BYTES);
    for (uint32_t i = 0; i < count; i++) {
        const uint64_t page = (uint64_t)ucd->prdt[i].high << 32 | ucd->prdt[i].low;
        const uint64_t room = RAM_AT + B2L_UFS_DATA_OFFSET + slot_of(bell) * B2L_UFS_SLOT_BYTES;
        assert(page == room + i * 4096 && ucd->prdt[i].length_minus_one == 4095);
        if (cdb[0] == 0x28) {
            memcpy(ram + (page - RAM_AT), disk[mixes && bell == 12 && doorbell & (doorbell - 1) ? lba + i + 1 : lba + i], 4096);
        } else {
            memcpy(disk[lba + i], ram + (page - RAM_AT), 4096);
            written[lba + i] = written_so_far + 1;
        }
    }
    if (cdb[0] == 0x2a) written_so_far++;
    answer(bell, tr, ucd, 0);
}
static void *controller(void *unused)
{
    (void)unused;
    unsigned seen = 0, alone = 0;
    while (!__atomic_load_n(&stop_controller, __ATOMIC_SEQ_CST)) {
        int raise = 0;
        pthread_mutex_lock(&model);
        /* 5 us; 200 while nothing is left but the command that never ends, whose ten seconds were a million turns. */
        const unsigned looked = __atomic_load_n(&looks, __ATOMIC_SEQ_CST);
        if (looked != seen || ++alone == 200) {
            __atomic_store_n(&ticks, ticks + (stuck && !rung ? 200000 : 5000), __ATOMIC_SEQ_CST);
            seen = looked, alone = 0;
        }
        if (rung && !fatal_now) {
            unsigned bell = roll() % 32;
            while (!(rung >> bell & 1)) bell = (bell + 1) % 32;                 /* in no order */
            const struct b2l_ufs_utrd *tr = (struct b2l_ufs_utrd *)(void *)ram + bell;
            const uint8_t op = ram[(((uint64_t)tr->command_high << 32 | tr->command_low) - RAM_AT) + 16];
            const uint64_t takes = slow ? slow : op == 0x35 ? 900000 : 150000 + roll() % 300000;
            if (ticks - rang_at[bell] >= takes) {
                rung &= ~(1u << bell);
                if (op == stick_op) { stick_op = NONE; stuck = 1; }      /* its bell stays up for ever */
                else run(bell);
            }
        }
        if (fatal_now == 1) { fatal_now = 2; status_bits |= 1u << 16; }
        raise = (status_bits & enabled) && handler && !no_interrupts;
        pthread_mutex_unlock(&model);
        if (raise) handler(NULL, 281);
        sched_yield();
    }
    __atomic_store_n(&controller_stopped, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void *caller(void *unused)
{
    (void)unused;
    me = SLEEPERS - 1;
    while (!__atomic_load_n(&stop_controller, __ATOMIC_SEQ_CST)) {
        for (unsigned i = 0; i < 2; i++) if (__atomic_load_n(&calls[i].set, __ATOMIC_SEQ_CST) && mach_absolute_time() >= calls[i].at) {
            __atomic_store_n(&calls[i].set, 0, __ATOMIC_SEQ_CST);
            calls[i].function(NULL, NULL);
            __atomic_fetch_add(&calls[i].runs, 1, __ATOMIC_SEQ_CST);
        }
        sched_yield();
    }
    return NULL;
}

/* A block says which it is and how many times it was written. */
static void fill(uint8_t *p, uint32_t block, uint32_t version)
{
    uint32_t v = block * 2654435761u ^ version * 40503u;
    for (unsigned i = 0; i < 1024; i++) { v = v * 1664525u + 1013904223u; memcpy(p + i * 4, &v, 4); }
}
static int is(const uint8_t *p, uint32_t block, uint32_t version)
{
    static _Thread_local uint8_t want[4096];
    fill(want, block, version);
    return !memcmp(p, want, 4096);
}
static uint32_t version[BLOCKS];
#define SHARED 512u                             /* the first blocks: everybody reads them, nobody writes */
#define THREADS 8u
#define OWN ((BLOCKS - SHARED) / THREADS)
static uint32_t rounds, trouble;
static void *user(void *argument)
{
    const uint32_t who = (uint32_t)(uintptr_t)argument, base = SHARED + who * OWN;
    uint32_t seed = who * 7919 + 17;
    uint8_t *data = malloc(128 * 4096);
    me = (int)who + 1;
    assert(data);
    for (uint32_t i = 0; i < rounds; i++) {
        seed = seed * 1103515245u + 12345u;
        const uint32_t what = seed >> 8 & 7, count = 1 + (seed >> 12) % (seed >> 11 & 1 ? 128 : 8);
        const uint32_t at = base + (seed >> 20) % (OWN - count);
        int error;
        if (what < 3) {
            for (uint32_t b = 0; b < count; b++) fill(data + b * 4096, at + b, ++version[at + b]);
            error = b2l_ufs_transport_write(at, count, data);
            if (error) for (uint32_t b = 0; b < count; b++) version[at + b] = 0;       /* unknown from here on */
        } else if (what < 5) {
            memset(data, 0xa5, count * 4096);
            error = b2l_ufs_transport_read(at, count, data);
            for (uint32_t b = 0; !error && b < count; b++) assert(!version[at + b] || is(data + b * 4096, at + b, version[at + b]));
        } else if (what < 7) {
            const uint32_t from = (seed >> 20) % (SHARED - count);
            error = b2l_ufs_transport_read(from, count, data);
            for (uint32_t b = 0; !error && b < count; b++) assert(is(data + b * 4096, from + b, 1));
        } else {
            error = b2l_ufs_transport_sync();
            pthread_mutex_lock(&model);
            for (uint32_t b = base; !error && b < base + OWN; b++) assert(!version[b] || is(flash[b], b, version[b]));
            pthread_mutex_unlock(&model);
        }
        if (error) __atomic_fetch_add(&trouble, 1, __ATOMIC_SEQ_CST);
    }
    free(data);
    return NULL;
}
static void all_users(uint32_t n)
{
    pthread_t t[THREADS];
    rounds = n; trouble = 0;
    for (uintptr_t i = 0; i < THREADS; i++) assert(!pthread_create(&t[i], NULL, user, (void *)i));
    for (unsigned i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
}
static pthread_t threads[2];
static uint32_t fails_in_check;
static void begin(int wanted)
{
    struct b2l_ufs_geometry g = { 0, 0, 0 };
    memset(&host, 0, sizeof(host)); memset(&queue, 0, sizeof(queue)); memset(calls, 0, sizeof(calls));
    memset(&rest, 0, sizeof(rest)); memset(&l, 0, sizeof(l)); calls_made = 0; l.uic_ready = 1; l.lanes = 2; l.mode = 0x11; clock_stop = 0x100; clock_may = 0x400;
    memset(sleeper, 0, sizeof(sleeper));
    memset(cpu, 0x5a, sizeof(cpu)); memset(ram, 0x5a, sizeof(ram)); memset(agreed, 0x5a, sizeof(agreed));
    doorbell = rung = enabled = list_runs = nexus = 0; gathering = 0x80000000u; status_bits = 1u << 2;    /* an old, harmless one */
    handler = NULL; fatal_now = 0; fail_op = stick_op = NONE; in_flight_max = commands = flushes_seen = 0; takeovers = 0;
    host_in_use = host_panicked = 0; said[0] = 0; stop_controller = 0; written_so_far = 0; slow = stuck = 0;
    for (uint32_t b = 0; b < BLOCKS; b++) { version[b] = 1; fill(disk[b], b, 1); memcpy(flash[b], disk[b], 4096); written[b] = safe[b] = 0; }
    queue_wanted = wanted;
    skip_ops = fails_in_check ? 8 + 5 : 0;      /* the eight one by one go well, the sixth of those together does not */
    fail_op = fails_in_check ? 0x28 : NONE;
    assert(!pthread_create(&threads[0], NULL, controller, NULL) && !pthread_create(&threads[1], NULL, caller, NULL));
    assert(!b2l_ufs_transport_init(&g) && g.block_count == BLOCKS && g.block_size == 4096 && g.lun == lun);
    assert(b2l_ufs_transport_queued() == (wanted && !no_calls && !mixes && !fails_in_check));
    in_flight_max = 0;
}
static void end(void)
{
    __atomic_store_n(&stop_controller, 1, __ATOMIC_SEQ_CST);
    pthread_join(threads[0], NULL); pthread_join(threads[1], NULL);
}
static void wait_for(uint64_t ns) { const uint64_t until = mach_absolute_time() + ns; while (mach_absolute_time() < until) yield(); }
static uint32_t the_same(void)
{
    uint32_t n = 0;
    pthread_mutex_lock(&model);
    for (uint32_t b = 0; b < BLOCKS; b++) n += safe[b] == written[b];
    pthread_mutex_unlock(&model);
    return n == BLOCKS;
}
static uint64_t count_of(unsigned what) { uint64_t p[B2L_UFS_PERF_COUNT]; b2l_ufs_transport_perf(p); return p[what]; }

struct one { uint32_t lba, count, write; int error; uint8_t *data; int who; };
static void *one_request(void *p)
{
    struct one *o = p;
    me = o->who;
    o->error = o->write == 2 ? b2l_ufs_transport_sync() : o->write ? b2l_ufs_transport_write(o->lba, o->count, o->data) :
        b2l_ufs_transport_read(o->lba, o->count, o->data);
    return NULL;
}
'''

MAIN = r'''
static uint8_t big[2][128 * 4096];
/* Each part is a run of its own: what a panic stopped in the third never returns. */
#define PART(n) if (part == (n))
int main(int argc, char **argv)
{
    const int part = argc > 1 ? argv[1][0] - '0' : 0;
    assert(part >= 1 && part <= 8);
    me = 0;
    for (unsigned b = 0; b < 128; b++) fill(big[0] + b * 4096, 600 + b, 77);
    PART(1) {
    /* Eight threads for a while, with the interrupt. */
    begin(1);
    assert(strstr(said, "8 commands at once, 128 KB each; interrupt 281 attached") && takeovers == 1 && !gathering);
    assert(enabled == (1u | B2L_UFS_FATAL) && queue.count == 8 && commands == 2 + 8 + 4 * 8);
    assert(strstr(said, "1024 KB read one command at a time in ") && strstr(said, " us, the same") && !count_of(B2L_UFS_PERF_READS));
    all_users(ROUNDS);
    assert(!trouble && !host.poisoned && !queue.busy && !queue.writing && !queue.given && !doorbell && queue.irq);
    assert(in_flight_max >= 6 && count_of(B2L_UFS_PERF_IRQS) > 100 && !count_of(B2L_UFS_PERF_ERRORS));
    /* Few ends are found by a sleep running out: those that came just as it did. */
    assert(count_of(B2L_UFS_PERF_MISSED) * 20 < count_of(B2L_UFS_PERF_READS));
    /* Nobody asks: what was written is on the flash about half a second later, and then the disk is left alone. */
    wait_for(520000000);
    while (queue.flushing) yield();
    assert(the_same() && !the_call.set);
    const uint32_t quiet = commands, spared = (uint32_t)count_of(B2L_UFS_PERF_FLUSHES_SPARED);
    assert(!b2l_ufs_transport_sync() && commands == quiet && count_of(B2L_UFS_PERF_FLUSHES_SPARED) == spared + 1);
    for (unsigned b = 0; b < 128; b++) fill(big[0] + b * 4096, 600 + b, 77);
    assert(!b2l_ufs_transport_write(600, 128, big[0]) && commands == quiet + 4 && !the_same() && the_call.set);
    for (const uint64_t at = the_call.at;;) {           /* not before its time */
        const uint32_t so_far = __atomic_load_n(&commands, __ATOMIC_SEQ_CST);
        if (mach_absolute_time() >= at) break;
        assert(so_far == quiet + 4);
        yield();
    }
    wait_for(20000000);
    while (queue.flushing) yield();
    assert(the_same() && commands == quiet + 5 && is(flash[727], 727, 77));
    /* A long request: its pieces go together, and come back each to its own place. */
    in_flight_max = 0;
    slow = 200000000;
    memset(big[1], 0, sizeof(big[1]));
    assert(!b2l_ufs_transport_read(600, 128, big[1]) && in_flight_max == 4 && !memcmp(big[0], big[1], sizeof(big[0])));
    slow = 0;
    /* Bounds, as before the queue: nothing reaches the controller. */
    const uint32_t before = commands;
    assert(b2l_ufs_transport_read(BLOCKS - 1, 2, big[1]) == EINVAL && b2l_ufs_transport_write(BLOCKS, 1, big[0]) == EINVAL);
    assert(b2l_ufs_transport_write(0, 129, big[0]) == EINVAL && b2l_ufs_transport_read(0, 1, NULL) == EINVAL);
    assert(!b2l_ufs_transport_read(0, 0, NULL) && commands == before);
    /* One command fails: its request does, the others and the disk do not. */
    for (int write = 0; write < 2; write++) {
        fail_op = write ? 0x2a : 0x28;
        said[0] = 0;
        assert((write ? b2l_ufs_transport_write(600, 128, big[0]) : b2l_ufs_transport_read(600, 128, big[1])) == EIO);
        assert(strstr(said, "failed error=2 OCS=0x7") && !host.poisoned && !queue.busy && !queue.given && fail_op == NONE);
        assert(!b2l_ufs_transport_read(600, 128, big[1]) && !memcmp(big[0], big[1], sizeof(big[0])));
    }
    assert(!b2l_ufs_transport_sync() && the_same());
    end();
    }
    PART(8) {
    begin(1);
    for (unsigned b = 0; b < 128; b++) fill(big[0] + b * 4096, 600 + b, 77);
    /* Commands sent back undone: given again, with the same data, and nobody hears of it. */
    static const struct { uint32_t status, kind, key, times, waits, error; } back[] = {
        { 0x08, 0, 0, 1, 1, 0 }, { 0x28, 0, 0, 5, 1, 0 }, { 2, 0x70, 6, 2, 0, 0 }, { 2, 0x72, 6, 1, 0, 0 }, { 2, 0x70, 0xb, 5, 0, 0 },
        { 0x08, 0, 0, 6, 1, EIO }, { 2, 0x70, 3, 1, 0, EIO }, { 2, 0x72, 5, 1, 0, EIO }, { 0x18, 0, 0, 1, 0, EIO } };
    for (unsigned k = 0; k < sizeof(back) / sizeof(back[0]); k++) for (unsigned what = 0; what < 3; what++) {
        back_op = what == 0 ? 0x28 : what == 1 ? 0x2a : 0x35;
        back_status = back[k].status; back_kind = back[k].kind; back_key = back[k].key; comes_back = 0;
        const uint32_t give_up = back[k].error != 0, tries = give_up && back[k].times == 1 ? 1 : back[k].times;
        for (uint32_t b = 0; b < 5; b++) fill(big[1] + b * 4096, 640 + b, 1000 + 10 * k + what);
        said[0] = 0; queue.again = 0;
        if (what == 2) assert(!b2l_ufs_transport_write(640, 5, big[1]));
        while (queue.armed) yield();                                    /* (not the later flush) */
        wait_for(20000000);
        while (queue.flushing) yield();
        if (what == 2) assert(!b2l_ufs_transport_write(640, 5, big[1]));
        back_times = back[k].times;
        const int got = what == 0 ? b2l_ufs_transport_read(640, 5, big[1]) : what == 1 ? b2l_ufs_transport_write(640, 5, big[1]) : b2l_ufs_transport_sync();
        back_times = 0; back_op = NONE;
        assert(got == (int)back[k].error && comes_back == tries && !host.poisoned && !queue.busy && !queue.given);
        if (!give_up || back[k].times > 1) for (uint32_t b = 1; b < comes_back; b++) assert(!back[k].waits || back_at[b] - back_at[b - 1] >= 1000000u << (b - 1));
        assert(!strstr(said, "given again") == (give_up && back[k].times == 1) && !strstr(said, "failed error=5") == !give_up);
        if (what == 1 && !got) for (uint32_t b = 0; b < 5; b++) assert(is(disk[640 + b], 640 + b, 1000 + 10 * k + what));
        if (what == 2 && !got) assert(is(flash[640], 640, 1000 + 10 * k + what));
        assert(!b2l_ufs_transport_sync());
    }
    /* What the link's layers had to send again is said, and costs nothing. */
    said[0] = 0;
    link_error[1] = 0x80000005; status_bits |= 4;
    assert(!b2l_ufs_transport_read(0, 1, big[1]) && strstr(said, "sent something again, 1 times by now: PHY 0x0 data link 0x80000005") && !(status_bits & 4) && !link_error[1]);
    said[0] = 0;
    assert(!b2l_ufs_transport_read(0, 1, big[1]) && !said[0]);
    assert(!b2l_ufs_transport_write(600, 128, big[0]));
    fail_op = 0x35;
    assert(b2l_ufs_transport_sync() == EIO && queue.kept < queue.wrote);        /* not taken for done */
    assert(!b2l_ufs_transport_sync() && queue.kept == queue.wrote && the_same());
    end();
    }

    PART(2) {
    /* The interrupt was attached and never comes: found out after eight, and nothing is lost meanwhile. */
    no_interrupts = 1;
    begin(1);
    all_users(ROUNDS / 4);
    assert(!trouble && !queue.irq && !enabled && strstr(said, "8 commands in a row ended and no interrupt came"));
    end();
    no_interrupts = 0;
    /* It could not be attached. */
    no_attach = 1;
    begin(1);
    assert(strstr(said, "NOT attached, looked for (5)") && !enabled);
    all_users(ROUNDS / 4);
    assert(!trouble && in_flight_max >= 6);
    end();
    no_attach = 0;

    /* The check at the start finds that several at once do not get what the old path reads, or that one fails: the old
     * path stays, and works. */
    for (int how = 0; how < 2; how++) {
        if (how) fails_in_check = 1; else mixes = 1;
        begin(1);
        assert(strstr(said, how ? "failed error=2 OCS=0x7" : "slot 3 does not have what the old path read"));
        assert(strstr(said, "the check of several commands at once failed (5)") && !enabled && !host.poisoned && !queue.given && !doorbell);
        all_users(ROUNDS / 8);
        assert(!trouble && in_flight_max == 1 && the_same());
        end();
        mixes = fails_in_check = 0;
    }
    }

    PART(3) {
    /* A command that never ends: its request is told after ten seconds, the disk refuses from then on, nobody hangs,
     * and the slot is never used again. */
    begin(1);
    stick_op = 0x28;
    said[0] = 0;
    all_users(200);
    assert(trouble > 100 && host.poisoned && ones(queue.busy) == 1 && ones(doorbell) == 1);
    assert(strstr(said, "failed error=3") && strstr(said, "the disk is given up"));
    assert(b2l_ufs_transport_read(0, 1, big[1]) == ENXIO && b2l_ufs_transport_write(600, 1, big[0]) == ENXIO &&
        b2l_ufs_transport_sync() == ENXIO);
    end();
    /* The controller stops with an error of its own. */
    begin(1);
    pthread_t late;
    struct one stopped = { 600, 128, 0, 0, big[1], 9 };
    slow = 3000000000ull;
    assert(!pthread_create(&late, NULL, one_request, &stopped));
    while (ones(__atomic_load_n(&doorbell, __ATOMIC_SEQ_CST)) < 4) yield();
    fatal_now = 1;
    pthread_join(late, NULL);
    assert(stopped.error == EIO && host.poisoned && b2l_ufs_transport_sync() == ENXIO);
    end();

    /* Writes never take more than half of the slots, and a reader does not wait for them. */
    begin(1);
    {
        pthread_t w[3];
        struct one writer[3];
        slow = 200000000;
        for (int i = 0; i < 3; i++) {
            writer[i] = (struct one){ SHARED + 130u * (uint32_t)i, 128, 1, 0, big[0], 10 + i };
            assert(!pthread_create(&w[i], NULL, one_request, &writer[i]));
        }
        while (ones(__atomic_load_n(&doorbell, __ATOMIC_SEQ_CST)) < 4) yield();
        wait_for(5000000);
        assert(ones(doorbell) == 4);
        assert(!b2l_ufs_transport_read(0, 1, big[1]) && written_so_far < 12);   /* of the writers' twelve */
        for (int i = 0; i < 3; i++) { pthread_join(w[i], NULL); assert(!writer[i].error); }
    }
    /* A flush on its way covers what had ended when it left; who wrote afterwards gets another one. */
    slow = 0;
    assert(!b2l_ufs_transport_sync());
    assert(!b2l_ufs_transport_write(700, 1, big[0]));
    {
        pthread_t f;
        struct one flush = { 0, 0, 2, 0, NULL, 14 };
        const uint32_t seen = flushes_seen;
        slow = 20000000;
        assert(!pthread_create(&f, NULL, one_request, &flush));
        while (!(__atomic_load_n(&doorbell, __ATOMIC_SEQ_CST))) yield();
        assert(!b2l_ufs_transport_write(701, 1, big[0]) && !b2l_ufs_transport_sync());
        pthread_join(f, NULL);
        assert(!flush.error && the_same() && flushes_seen == seen + 2);
    }
    end();

    /* b2l_ufs_queue=0: one command at a time and a flush after each request that writes; long requests cut. */
    begin(0);
    assert(strstr(said, "one command at a time, a flush after every write") && !enabled && !handler);
    all_users(ROUNDS / 8);
    assert(!trouble && in_flight_max == 1 && the_same() && !queue.busy);
    end();
    /* No thread call to be had: the same. */
    no_calls = 1;
    begin(1);
    assert(!b2l_ufs_transport_write(600, 128, big[0]) && the_same() && flushes_seen == 1);
    end();
    no_calls = 0;

    /* A panic in the middle of it all: what is on its way ends, the doorbell is shut to the rest, the log is written. */
    begin(1);
    {
        pthread_t u;
        rounds = 1000000;
        for (uintptr_t i = 0; i < THREADS; i++) assert(!pthread_create(&u, NULL, user, (void *)i));
        while (__atomic_load_n(&commands, __ATOMIC_SEQ_CST) < 200) yield();
        fill(big[0], 3000, 99);
        const uint32_t log = 5;         /* a shared block: nobody else writes it */
        assert(!b2l_ufs_transport_panic_write(log, 1, big[0]) && !enabled);
        assert(!b2l_ufs_transport_panic_sync());
        assert(host.slot == 8 && host.tag == 2 && b2l_ufs_transport_panic_write(log, 5, big[0]) == EINVAL);
        const uint32_t last = commands;
        assert(!memcmp(flash[log], big[0], 4096));
        wait_for(20000000);
        assert(commands == last && !doorbell);
        assert(b2l_ufs_transport_panic_write(BLOCKS, 1, big[0]) == EINVAL);
    }
    }
    PART(4) {
    uint64_t r[B2L_UFS_REST_COUNT];
    /* Not in force until it was tried; tried, it says so, and the disk reads as it did. */
    begin(1);
    all_users(40);
    wait_for(900000000);
    assert(!l.sleeps && !trouble);
    l.lane_deaf = 2;
    assert(!b2l_ufs_transport_rest() && l.sleeps == B2L_UFS_REST_TRIES && l.wakes == l.sleeps && link_up() && l.kicks >= 2 && rest.may);
    assert(strstr(said, "the link (2 lanes, power mode 0x11) slept and woke 8 times of 8, the same data after each; awake again in ") ||
        strstr(said, "slept and woke 8 times of 8, the same data after each: awake again in "));
    l.lane_deaf = 0;
    /* Left alone it sleeps once and stays so. Asked, it wakes: one request, and it is gone again. */
    wait_for(400000000);
    assert(l.sleeps == B2L_UFS_REST_TRIES + 1 && l.asleep && l.stopped && l.put_away && rest.state == B2L_REST_ASLEEP);
    wait_for(1500000000);
    assert(l.sleeps == B2L_UFS_REST_TRIES + 1 && l.asleep && !calls[1].set);
    b2l_ufs_transport_rested(r);
    assert(r[B2L_UFS_REST_TIMES] == 1 && r[B2L_UFS_REST_TICKS] > 1600000000u && !r[B2L_UFS_REST_WAKE_TICKS]);
    wait_for(5000000);
    assert(!b2l_ufs_transport_read(3, 1, big[1]) && is(big[1], 3, 1) && link_up());
    b2l_ufs_transport_rested(r);
    assert(!r[B2L_UFS_REST_TIMES] && r[B2L_UFS_REST_TICKS] && r[B2L_UFS_REST_TICKS] < 100000000u && r[B2L_UFS_REST_WAKE_MOST] == r[B2L_UFS_REST_WAKE_TICKS] && r[B2L_UFS_REST_WAKE_MOST]);
    wait_for(B2L_UFS_REST_AFTER_MS * 600000);
    assert(link_up());                                  /* not before its time */
    assert(!b2l_ufs_transport_read(3, 1, big[1]));
    wait_for(B2L_UFS_REST_AFTER_MS * 750000);
    assert(link_up());                                  /* counted from the last request, not from the first */
    wait_for(300000000);
    assert(l.asleep);
    /* A command that takes longer than the quiet time: the look at the link comes while it is on its way. */
    slow = 500000000;
    assert(!b2l_ufs_transport_read(3, 1, big[1]) && link_up());
    slow = 0;
    assert(!b2l_ufs_transport_read(4, 1, big[1]));
    slow = 500000000;
    assert(!b2l_ufs_transport_read(5, 1, big[1]) && is(big[1], 5, 1) && link_up());
    slow = 0;
    wait_for(300000000);
    assert(l.asleep);
    /* A write: it sleeps soon after, wakes for its flush half a second later, and sleeps again. */
    const uint32_t sleeps = l.sleeps;
    assert(!b2l_ufs_transport_write(600, 128, big[0]) && !the_same());
    for (unsigned b = 0; b < 128; b++) version[600 + b] = 77;
    wait_for(300000000);
    assert(l.sleeps == sleeps + 1 && l.asleep && the_call.set);
    wait_for(900000000);
    assert(the_same() && l.sleeps == sleeps + 2 && l.asleep && is(flash[727], 727, 77));
    end();
    }
    /* Eight threads, with pauses now and then in which it goes to sleep under them: twelve lengths of a pause, six in each part. */
    for (int half = 0; half < 2; half++) PART(5 + half) {
    begin(1);
    assert(!b2l_ufs_transport_rest());
    const uint32_t sleeps = l.sleeps;
    for (int i = half * 6; i < half * 6 + 6; i++) { all_users(25); assert(!trouble && !host.poisoned); wait_for(690000000u + (unsigned)i * 15000000u); }
    wait_for(1200000000);
    assert(the_same() && l.sleeps > sleeps + 2 && l.asleep && l.sleeps == l.wakes + 1);
    assert(!b2l_ufs_transport_rest() && l.asleep);      /* asked for twice: it is in force */
    end();
    }
    PART(7) {
    /* It does not go to sleep: awake, and never tried again. */
    begin(1);
    assert(!b2l_ufs_transport_rest());
    assert(!b2l_ufs_transport_read(3, 1, big[1]));
    l.enter_fails = 1;
    wait_for(500000000);
    assert(link_up() && !rest.may && strstr(said, "the link did not go to sleep (3)") && rest.state == B2L_REST_AWAKE);
    all_users(25);
    wait_for(1500000000);
    assert(!trouble && link_up() && !calls[1].set);
    end();
    /* The first time it wakes it takes two attempts: no harm. */
    begin(1);
    l.exit_fails = 2;
    assert(!b2l_ufs_transport_rest() && !l.exit_fails);
    end();
    /* Another link than the one the values are for, the queue off, no thread call: left alone. */
    begin(1);
    l.mode = 0x55;
    assert(b2l_ufs_transport_rest() == ENOTSUP && !l.sleeps && strstr(said, "2 lanes, power mode 0x55") && !rest.may);
    l.mode = 0x11; l.lanes = 1;
    assert(b2l_ufs_transport_rest() == ENOTSUP && !l.sleeps && !rest.may);
    end();
    begin(0);
    assert(b2l_ufs_transport_rest() == ENOTSUP && !l.sleeps);
    end();
    /* A panic finds it asleep: awake, and the log is written. */
    begin(1);
    assert(!b2l_ufs_transport_rest());
    wait_for(400000000);
    assert(l.asleep);
    fill(big[0], 3000, 99);
    assert(!b2l_ufs_transport_panic_write(5, 1, big[0]) && !b2l_ufs_transport_panic_sync() && link_up() && !memcmp(flash[5], big[0], 4096));
    end();
    }
    static const char *const what[] = { "threads, order, caches, flushes, a failure", "a lost interrupt, none, a check that fails",
        "one that never ends, writers and readers, one at a time, a panic", "the link asleep and awake",
        "asleep under eight threads, the shorter pauses", "asleep under eight threads, the longer pauses",
        "a link that does not go to sleep, another link, a panic", "commands sent back undone" };
    printf("UFS queue, part %d: %s: passed\n", part, what[part - 1]);
    exit(0);                                    /* (and says it; the threads the panic stopped never return) */
}
'''


PARTS = '12345678'
# What is wrong, the file, what is there, what is put instead, the part that notices.
BROKEN = [
    ('a command to a link that sleeps', 'b2l_ufs_queue.h', '\t\t\trest_wake();\n\t\t\tbreak;', '\t\t\tbreak;', '4'),
    ('asleep with a command on its way', 'b2l_ufs_queue.h', 'rest.state == B2L_REST_AWAKE && !queue.busy &&', 'rest.state == B2L_REST_AWAKE &&', '4'),
    ('awake until the flush', 'b2l_ufs_queue.h', 'if (now - rest.last < rest.after) {', 'if (queue.armed || now - rest.last < rest.after) {', '4'),
    ('asleep too early', 'b2l_ufs_queue.h', 'if (now - rest.last < rest.after) {', 'if (now < rest.last) {', '4'),
    ('asked again without a pause', 'b2l_ufs_queue.h', 'if (b2l_ufs_again(ucd) == 2) {', 'if (0) {', '8'),
    ('a refusal taken for an error', 'b2l_ufs_queue.h', 'error == B2L_UFS_SCSI_ERROR && again && b2l_ufs_again(ucd)', 'again && 0', '8'),
    ('any refusal given again', 'b2l_ufs_queue.h', 'error == B2L_UFS_SCSI_ERROR && again && b2l_ufs_again(ucd)', 'error == B2L_UFS_SCSI_ERROR && again', '8'),
    ('a panic that does not wake it', 'b2l_ufs_transport.c', '    rest_panic();\n', '', '7'),
    ('put away in the wrong order', 'b2l_ufs_link.h', 'e = b2l_link_command(io, B2L_LINK_DME_EXIT, 0, B2L_LINK_ENDED_EXIT, 0);', 'e = B2L_LINK_OK;', '7'),
    ('the clocks stopped before the rest', 'b2l_ufs_link.h', '\tb2l_link_analogue(io, b2l_link_away, sizeof(b2l_link_away) / sizeof(b2l_link_away[0]));\n', '', '7'),
    ('a value of one lane only', 'b2l_ufs_link.h', '{ 0x568, 0x00, 1 }', '{ 0x568, 0x00, 0 }', '7'),
    ('any link', 'b2l_ufs_link.h', '*lanes == 2 && *mode == B2L_LINK_FAST ?', '*lanes == 2 ?', '7'),
    ('a sleep that failed taken for one', 'b2l_ufs_link.h', '\tif (e == B2L_LINK_OK && b2l_link_change(io) != B2L_LINK_LOCAL) {\n\t\te = B2L_LINK_REFUSED;\n\t}\n\tif (e != B2L_LINK_OK) {', '\tif (e != B2L_LINK_OK) {', '7'),
]


def source_of(changed=None):
    def read(name):
        text = (DEV / name).read_text(encoding='utf-8')
        if changed and changed[1] == name:
            assert text.count(changed[2]) == 1, changed[0]
            text = text.replace(changed[2], changed[3])
        return text
    text = read('b2l_ufs_transport.c')
    body = text[text.index('static LCK_GRP_DECLARE('):text.rindex('#endif')]
    for old, new in (
            (r'\{ \(void\)unused; return \*\(volatile uint32_t \*\)\(host\.hci\+offset\); \}', '{ (void)unused; return reg_read(offset); }'),
            (r'\{ \(void\)unused; \*\(volatile uint32_t \*\)\(host\.hci\+offset\)=value; __builtin_arm_dsb\(0xf\); \}',
             '{ (void)unused; reg_write(offset,value); }'),
            (r'\{ return \*\(volatile uint32_t \*\)\(host\.vs\+offset\); \}', '{ return vendor_read(offset); }'),
            (r'\{ \*\(volatile uint32_t \*\)\(host\.vs\+offset\)=value; __builtin_arm_dsb\(0xf\); \}', '{ vendor_write(offset,value); }'),
            (r'\{ return \*\(volatile uint32_t \*\)\(host\.phy\+offset\); \}', '{ return analogue_read(offset); }'),
            (r'\{ \*\(volatile uint32_t \*\)\(host\.phy\+offset\)=value; __builtin_arm_dsb\(0xf\); \}', '{ analogue_write(offset,value); }')):
        body, n = re.subn(old, new, body)
        assert n == 1, old
    assert body.count('#include "b2l_ufs_queue.h"') == 1 and '(volatile' not in body
    body = body.replace('#include "b2l_ufs_queue.h"', read('b2l_ufs_queue.h'))
    assert body.count('#include "b2l_ufs_link.h"') == 1
    body = body.replace('#include "b2l_ufs_link.h"', read('b2l_ufs_link.h'))
    protocol = (DEV / 'b2l_ufs_protocol.h').read_text(encoding='utf-8').replace(
        '#include "b2l_ufs_transport.h"', (DEV / 'b2l_ufs_transport.h').read_text(encoding='utf-8'))
    source = PRE.replace('#define MEMORY', protocol + '\n#define MEMORY', 1) + '#define printf host_printf\n' + body + \
        '#undef printf\n' + CONTROLLER + MAIN
    return source.replace('ROUNDS', os.environ.get('B2L_UFS_ROUNDS', '60'))


# Round 172: 60 rounds where nobody says otherwise (300 in round 171). Fourteen threads that hand each other the turn take a second for them on a PC and
# minutes on GitHub's Macs: the second part was cut off after 45, 36, 15 and 45 minutes (builds 158 to 160) and proved
# nothing. The 1200 are for the PC, before a push: B2L_UFS_ROUNDS=1200.
def build_and_run(source, part, quiet=False):
    with tempfile.TemporaryDirectory(prefix='b2l-ufs-queue-') as temporary:
        path, binary = Path(temporary) / 'test.c', Path(temporary) / 'test'
        path.write_text(source, encoding='utf-8')
        subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + ['-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                       '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', '-pthread', str(path), '-o', str(binary)], check=True)
        # Only against one that hangs: fourteen threads take turns here, and beside a compilation on GitHub's Macs the
        # same test took 198 s to 1040 s. It has a Mac without one now, and each part of it can be run alone.
        said = {'stdout': subprocess.DEVNULL, 'stderr': subprocess.DEVNULL} if quiet else {}
        try:
            return subprocess.run([str(binary), part], timeout=600 if quiet else 2400, **said).returncode
        except subprocess.TimeoutExpired:
            return None


def main():
    part = sys.argv[1] if len(sys.argv) > 1 else os.environ.get('B2L_UFS_PART', '')
    # Round 174: "broken/1" and on, a part each of the drivers broken on purpose, for the 15 minutes a test has on GitHub.
    # Round 177: the fourth part took 881 s there and is three now, and the first is two. A driver broken on purpose is run
    # with the part that notices it and with no other, and one that runs out of its time is not noticed any more: four of
    # them were taken for noticed after 300 s, before the line that notices them was reached.
    share = int(part.split('/')[1]) if part.startswith('broken/') else 0
    if not share:
        for one in part or PARTS:
            code = build_and_run(source_of(), one)
            assert code == 0, code
    if not part or share:
        those = BROKEN[share - 1::8] if share else BROKEN
        for changed in those:
            began = time.monotonic()
            code = build_and_run(source_of(changed), changed[4], True)
            assert code is not None, 'neither noticed nor over after 600 s: ' + changed[0]
            assert code != 0, 'not noticed: ' + changed[0]
            print(f'{changed[0]}: noticed, {time.monotonic() - began:.0f} s', flush=True)
        print(f'UFS queue: {len(those)} drivers broken on purpose, all noticed')


if __name__ == '__main__':
    main()
