#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 114: the console a panic saves. The real log writer, the real UFS descriptors and the transport's own panic
path, over a controller and a disk kept in memory."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
DEV = ROOT / 'xnu-overlay/bsd/dev'
ARM = ROOT / 'xnu-overlay/osfmk/arm64'


def between(text, start, end):
    return text[text.index(start):text.index(end)]


PRE = r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define B2L_LOG_TEXT_CAPACITY 65536u
#define B2L_DIAGNOSTIC_READ_ONLY 0
typedef uintptr_t vm_offset_t;
#define lck_mtx_lock(m) lock_taken()
#define lck_mtx_unlock(m) lock_dropped()
static unsigned locks, delays;
static void lock_taken(void) { locks++; }
static void lock_dropped(void) { assert(locks); locks--; }
static void delay(int us);
'''
DISK = r'''
/* A controller with one slot over LOG_BLOCKS blocks: ringing the doorbell runs the command in the descriptors. */
#define LOG_LBA 1000u
#define LOG_BLOCKS (B2L_LOG_REGION_BYTES / 4096u)
static uint8_t disk[B2L_LOG_REGION_BYTES], cache_dirty;
static _Alignas(4096) uint8_t dma[B2L_UFS_DMA_SIZE];
static uint32_t doorbell;
static unsigned writes, syncs, fail_write, other_cpu_left;
static int printed;
#define printf(...) (printed++)
static uint64_t clock_now;
static uint64_t native_clock(void *u) { (void)u; return clock_now++; }
static void native_pause(void *u) { (void)u; }
static uint32_t native_read(void *u, uint32_t offset) { (void)u; return offset == 0x58 ? doorbell : 0; }
static void vs_write(uint32_t offset, uint32_t value) { (void)offset; (void)value; }
static void run_command(void);
#define CleanPoC_DcacheRegion(at, n) ((void)(at), (void)(n))
#define FlushPoC_DcacheRegion(at, n) ((void)(at), (void)(n))
#define __builtin_arm_dsb(x) ((void)0)
static int queued;
int b2l_ufs_transport_queued(void) { return queued; }
static unsigned wakes;                          /* round 151: the disk's link may be asleep (tests/test_ufs_queue.py) */
static void rest_panic(void) { wakes++; }
static int queue_flush(void) { return EIO; }
static int queue_transfer(uint64_t lba, uint32_t blocks, uint8_t *out, const uint8_t *in)
{ (void)lba; (void)blocks; (void)out; (void)in; return EIO; }
static void native_write(void *u, uint32_t offset, uint32_t value)
{ (void)u; if (offset == 0x58) { assert(value == 1); run_command(); } }
'''
RUN = r'''
static void run_command(void)
{
    struct b2l_ufs_utrd *tr = (void *)(dma + B2L_UFS_UTRL_OFFSET);
    struct b2l_ufs_ucd *ucd = (void *)(dma + B2L_UFS_UCD_OFFSET);
    const uint8_t *cdb = ucd->command + 16;
    if (cdb[0] == 0x35) {
        syncs++;
        cache_dirty = 0;
    } else {
        assert(cdb[0] == 0x2a);
        const uint32_t lba = b2l_ufs_be32(cdb + 2), blocks = (uint32_t)cdb[7] << 8 | cdb[8];
        assert(lba >= LOG_LBA && blocks == 1 && lba - LOG_LBA < LOG_BLOCKS);
        writes++;
        if (fail_write && writes == fail_write) { doorbell = 0; tr->dword[2] = 7; return; }
        memcpy(disk + (size_t)(lba - LOG_LBA) * 4096, dma + B2L_UFS_DATA_OFFSET, 4096);
        cache_dirty = 1;
    }
    tr->dword[2] = 0;
    ucd->response[0] = 0x21;
    ucd->response[2] = (uint8_t)host.geometry.lun;
    doorbell = 0;
}
static void delay(int us)
{
    (void)us;
    delays++;
    if (other_cpu_left && --other_cpu_left == 0) host_in_use = 0;       /* the other CPU's transfer ends */
}
'''
POST = r'''
#undef printf
static struct b2l_log_ring ring;
static struct b2l_log_writer disk_writer;
#define console_ring ring
static uint32_t start_state;
#define B2L_LOG_STARTED 2
PANIC_LOG
static void say(const char *s) { while (*s) b2l_log_ring_append(&ring, (uint8_t)*s++); }
static int worker_read(void *c, uint64_t off, void *out, size_t n) { (void)c; memcpy(out, disk + off, n); return 0; }
static int worker_write(void *c, uint64_t off, const void *in, size_t n)
{ (void)c; return b2l_ufs_transport_write(LOG_LBA + off / 4096, (uint32_t)(n / 4096), in); }
static int worker_sync(void *c) { (void)c; return b2l_ufs_transport_sync(); }
static int panic_write(void *c, uint64_t off, const void *in, size_t n)
{ (void)c; return b2l_ufs_transport_panic_write(LOG_LBA + off / 4096, (uint32_t)(n / 4096), in); }
static int panic_sync(void *c) { (void)c; return b2l_ufs_transport_panic_sync(); }
/* The text on the disk: the records of the last header's epoch, in order. */
static unsigned text_on_disk(char *out, unsigned room)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 64; i++) {
        const uint8_t *p = disk + B2L_LOG_DATA_OFFSET + i * 4096u;
        if (memcmp(p, "B2LLOGPG", 8)) break;
        uint32_t span, crc;
        memcpy(&span, p + 40, 4);
        memcpy(&crc, p + 48, 4);
        assert(crc == b2l_log_page_crc(p));
        for (unsigned k = 0; k < span && n + 1 < room; k++) out[n++] = (char)p[512 + k];
    }
    out[n] = 0;
    return n;
}
int main(void)
{
    static char text[65536];
    const struct b2l_log_sink worker = { worker_read, worker_write, worker_sync, NULL, B2L_LOG_REGION_BYTES };
    const struct b2l_log_sink panicking = { worker_read, panic_write, panic_sync, NULL, B2L_LOG_REGION_BYTES };
    host.dma = (vm_offset_t)dma;
    host.dma_pa = 0x80000000u;
    host.geometry = (struct b2l_ufs_geometry){ LOG_LBA + LOG_BLOCKS, 4096, 0 };
    host.initialized = 1;
    host.io = (struct b2l_ufs_io){ NULL, native_read, native_write, native_clock, native_pause, native_sync, 1000000 };
    /* Before the log is open a panic saves nothing, and says so. */
    assert(b2l_log_panic_flush() != 0);
    b2l_log_make_header(disk, 4);
    assert(!b2l_log_writer_open(&disk_writer, &worker));
    b2l_log_set_panic_sink(&panicking);
    assert(b2l_log_panic_flush() != 0 && !host_panicked);               /* open, its worker not started yet */
    start_state = B2L_LOG_STARTED;
    say("boot goes on\n");
    assert(!b2l_log_writer_drain(&disk_writer, &ring, 128) && !locks && !host_in_use);
    say("B2L TICK sec=181\n");
    printed = 0;                                    /* the first write of a boot is announced */
    /* The worker had begun a batch and not committed it: the panic writes the same record again, and more. */
    const unsigned before = writes;
    host_in_use = 1;
    other_cpu_left = 5;                             /* another CPU's transfer, which ends 5 ms later */
    say("B2L FIRST PANIC: MPIDR=0x0\nB2L FAULT: pc=0x1234 lr=0x5678\n");
    const unsigned synced = syncs;
    assert(!b2l_log_panic_flush() && syncs == synced + 1);
    assert(delays == 5 && host_panicked && writes == before + 1 && !cache_dirty && !locks && wakes);
    host_in_use = 1;                                /* a thread stopped with the mutex: never ends */
    for (unsigned i = 0; i < 300; i++) say("B2L PANIC MESSAGE: Kernel data abort\n");
    say("the end\n");
    assert(!b2l_log_panic_flush() && delays == 5 + 4 * 1000 && !cache_dirty);
    const unsigned n = text_on_disk(text, sizeof(text));
    assert(n == b2l_log_ring_end(&ring) && !strncmp(text, "boot goes on\nB2L TICK sec=181\nB2L FIRST PANIC", 45));
    assert(!strcmp(text + n - 8, "the end\n"));
    /* A write that fails is reported, nothing is printed and the controller is not asked again. */
    host_in_use = 0;
    fail_write = writes + 1;
    say("more\n");
    assert(b2l_log_panic_flush() != 0 && !printed && !locks);
    assert(b2l_ufs_transport_panic_write(LOG_LBA + LOG_BLOCKS, 1, dma) == EINVAL);
    /* A controller left busy is not touched. */
    const unsigned stuck = writes;
    doorbell = 1;
    say("lost\n");
    assert(b2l_log_panic_flush() == EBUSY && writes == stuck);
    puts("Panic log: saved without locks over the real descriptors, after another CPU's transfer, twice: passed");
    return 0;
}
'''


def main():
    transport = (DEV / 'b2l_ufs_transport.c').read_text()
    log = (ARM / 'b2l_persistent_log.c').read_text()
    state = between(transport, 'static struct {', 'static uint32_t native_read(')
    commands = between(transport, 'static int to_errno(', 'static int geometry(')
    rest = between(transport, '/* The old path\'s piece of a request', 'int b2l_ufs_transport_read(') + \
        transport[transport.index('static int sync_locked('):transport.rindex('#endif')]
    memory = between(transport, 'static vm_offset_t polled_utrd(', 'static int to_errno(')
    panic = log[log.index('static struct b2l_log_sink panic_sink;'):]
    protocol = (DEV / 'b2l_ufs_protocol.h').read_text().replace('#include "b2l_ufs_transport.h"',
                                                              (DEV / 'b2l_ufs_transport.h').read_text())
    core = (ARM / 'b2l_log_core.c').read_text().replace('#include "b2l_log_core.h"', (ARM / 'b2l_log_core.h').read_text())
    source = PRE + protocol + core + DISK + state + memory + commands + rest + RUN + POST.replace('PANIC_LOG', panic)
    with tempfile.TemporaryDirectory(prefix='b2l-panic-log-') as temporary:
        path, binary = Path(temporary) / 'test.c', Path(temporary) / 'test'
        path.write_text(source)
        subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + ['-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                       '-Wno-unused-function', '-fsanitize=address,undefined', str(path), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
