#!/usr/bin/env python3
"""Exercise actual Gen1 and read-only endpoint flows with strict MMIO guards."""
import os
import hashlib
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[1]
data_header = (repo / 'xnu-overlay/osfmk/arm64/b2l_wifi_phy_data.h').read_text()
for name, count, digest in [
    ('b2l_wifi_cmn', 48, 'd2133509bb6aa73d82ece56d896a8c7f5867681506fd981f093582bb00d0302c'),
    ('b2l_wifi_trsv', 80, '444696357d4794f501d3996c64427188a806ee78a0b2e0f0de2e25d58742c180'),
]:
    match = re.search(name + r'\[\d+\]\s*=\s*\{(.*?)\};', data_header, re.S)
    assert match
    values = bytes(int(value, 16) for value in re.findall(r'0x[0-9a-fA-F]+', match.group(1)))
    assert len(values) == count and hashlib.sha256(values).hexdigest() == digest
source = (repo / 'xnu-overlay/osfmk/arm64/b2l_wifi_diag.c').read_text()
source = '\n'.join(line for line in source.splitlines() if not line.startswith('#include'))
rd = 'return *(volatile const uint32_t *)(region->mapped + offset);'
wr = '''    *(volatile uint32_t *)(region->mapped + offset) = value;
    __asm__ volatile ("dsb sy" ::: "memory");'''
assert source.count(rd) == source.count(wr) == 1
source = source.replace(rd, 'return host_read(region->mapped, offset);')
source = source.replace(wr, '    host_write(region->mapped, offset, value);')

pre = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "b2l_wifi_crypto.h"
#include "b2l_wifi_chanspec.h"
#include "b2l_wifi_cell.h"
#include "b2l_wifi_signal_pace.h"
#include "b2l_wifi_doze.h"
#include "b2l_wifi_beacons.h"
#include "b2l_wifi_link_rest.h"
#include "b2l_wifi_sleep.h"
#include "b2l_wifi_air.h"
#include "b2l_wifi_phy_data.h"
#include "wifi_firmware_fixture.h"
typedef uintptr_t vm_offset_t;
typedef unsigned long vm_size_t;
#define VM_WIMG_IO 0x66
#define NSEC_PER_MSEC 1000000u
static _Alignas(16384) uint32_t memory[11][4096];
static const uintptr_t physical[] = {
    0x15860000, 0x10430000, 0x13c40000, 0x13c00000, 0x13ed0000,
    0x13ef0000, 0x13ee0000, 0x13c10000, 0x13f00000, 0x14ffc000, 0x14400000
};
static unsigned maps, unmaps, fail_map, writes, drop_write, link_polls;
static unsigned trained, scenario, gen1_reads;
static unsigned invalid_profile_once;
static unsigned mode = 4, endpoint_reads, endpoint_fault, atu_enable_write, fault_served;
static uint32_t atu[7];
static uint32_t atu0[7];
static unsigned chip_reads, chip_fault, config_writes;
static unsigned erom_reads, erom_fault;
static uint32_t erom[896];
static unsigned wrapper_reads[2], r4_cap_reads, core_fault;
static uint32_t wrapper_values[2][3];
static unsigned bank_reads, bank_writes, bank_index, tcm_fault;
static uint32_t bank_info[13];
static uint32_t firmware_ram[1297036/4];
static unsigned fw_reads, fw_writes, fw_guards, fw_fault, fw_drop_word, fw_windows, fw_drop_window;
static uint32_t original_viewport;
static uint32_t original_endpoint_command, original_bar0;
static uint64_t enabled_at;
static uint64_t now_us;
static char logs[262144];
static unsigned log_size;
static void b2l_early_trace(const char *fmt, ...) {
    va_list args; va_start(args, fmt);
    int n = vsnprintf(logs + log_size, sizeof(logs) - log_size, fmt, args);
    va_end(args); assert(n >= 0 && (unsigned)n < sizeof(logs) - log_size);
    log_size += (unsigned)n;
}
static unsigned band23;          /* round 103: b2l_wifi_band, 0 when not given */
static unsigned home135, slow135;        /* round 135: b2l_wifi_home, b2l_wifi_slow, 0 when not given */
static unsigned refused135;              /* round 135: the scenario of a bring-up whose scan the firmware refuses */
/* round 135: a join's first pass, where the network was last heard. 0: not heard anywhere (no such pass); 1: heard on
 * channel 36 and still there; 2: heard there, gone now (the pass hears nothing, every channel follows) */
static unsigned on135, on135_asked, on135_listed;
static unsigned heavy144;       /* round 144: b2l_wifi_light=0 */
static unsigned signal144;      /* round 144: 0 the signal is not asked (b2l_wifi_signal=0), 1 it is, 2 and the chip does not answer */
/* a scan iOS asks for while its network is joined: which case (0: none is asked), and the model's side of it */
static unsigned air150, air_steps, air_done_n, air_begun_n, air_cut_said, air_called_off, air_final, air_joined_ms, air_begun_ms;
static int air_done_what[8];
static unsigned air_done_nets[8], air_over_ms[8], air_ending_n;
static int PE_parse_boot_argn(const char *name, void *value, unsigned size) {
    assert(size == 4);
    if (!strcmp(name, "b2l_wifi_defer")) return 0;     /* round 103: the default, 360 s */
    if (!strcmp(name, "b2l_wifi_band")) {
        if (!band23) return 0;
        *(uint32_t *)value = band23; return 1;
    }
    if (!strcmp(name, "b2l_wifi_hostcap")) return 0;   /* round 115: the default, 1 */
    /* round 135: not given (the kernel joins nothing by itself; a brisk bring-up in mode 26), 1, or a value that
     * means nothing */
    if (!strcmp(name, "b2l_wifi_home") || !strcmp(name, "b2l_wifi_slow")) {
        const unsigned given = name[9] == 'h' ? home135 : slow135;
        if (!given) return 0;
        *(uint32_t *)value = given; return 1;
    }
    /* a scan while a network is joined: on unless told otherwise */
    if (!strcmp(name, "b2l_wifi_air")) {
        if (air150 != 7) return 0;
        *(uint32_t *)value = 0; return 1;
    }
    if (!strcmp(name, "b2l_air_again")) return 0;      /* round 177: the default */
    if (!strcmp(name, "b2l_wifi_dark_ms")) return 0;   /* round 136: the default, 50 ms (the display is lit here) */
    if (!strcmp(name, "b2l_wifi_skip") || !strcmp(name, "b2l_wifi_arp") || !strcmp(name, "b2l_wifi_manners")) { assert(size == 4); return 0; }     /* round 171: not given */
    if (!strcmp(name, "b2l_wifi_doze")) { assert(size == 4); return 0; }     /* round 148: not given */
    if (!strcmp(name, "b2l_wifi_light")) {      /* round 144: not given, or 0 (as before it) */
        if (!heavy144) return 0;
        *(uint32_t *)value = 0; return 1;
    }
    if (!strcmp(name, "b2l_wifi_signal")) {
        if (signal144) return 0;
        *(uint32_t *)value = 0; return 1;
    }
    assert(!strcmp(name, "b2l_wifi_diag")); *(uint32_t *)value = mode; return 1;
}
static uint64_t mach_absolute_time(void) { return now_us; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000; }
static void clock_interval_to_deadline(unsigned n, unsigned unit, uint64_t *at) {
    assert((n == 500 || (mode >= 5 && n == 100) || (mode >= 10 && n == 5000) || (mode >= 11 && n == 2000) || (mode >= 25 && n == 1)) &&
        unit == NSEC_PER_MSEC); *at = now_us + n * 1000;
}
static void delay(unsigned us) { assert(us == 10 || us == 20 || us == 100); now_us += us; }
/* S10 port, mode 11: the deferral, the R4 model and its synthetic firmware. */
#define NSEC_PER_SEC 1000000000u
#define KERN_SUCCESS 0
typedef int kern_return_t;
typedef int wait_result_t;
typedef struct host_thread *thread_t;
typedef void (*thread_continue_t)(void *, wait_result_t);
static unsigned thread_starts, thread_fail, threads_released, deferred_s;
/* Round 144: a link that is served, one thing at a time. 1: nothing moves, what a look costs; 2: frames waiting in
 * en0, what sending them costs; 3: the display off and a frame for everybody each second; 4: the pairwise key
 * renewed, after somebody else's message 1; 5: scans, and the radio down and up, again and again; 6: an access to
 * the chip's rings that fails; 7: how the network is heard, asked and told for a minute and a half. */
static unsigned r144, step144, reads144, writes144, moves144, tx_db144, pair144, keys144, quick144, mark144, rx_posts144;
static uint64_t since144;
static int rssi144;
/* Round 164: the whole chip asleep (b2l_wifi_sleep.h). nap164: 1 as it should be, 2 it does not answer, 3 it does not come back, 4 its pin
 * stays low, 5 a frame comes together with its answer, 6 a Bluetooth link from the fortieth second on. */
static unsigned arp171, arps171, manners171;
#define GUARD171 (arp171 == 4 ? 5u : 7u)         /* the filters in force: not the one for ARP where the chip answers by itself */
static unsigned nap164, maps164, filters164, added164, chip164, naps164, answers164, held164, dropped164, second164, sent164, bt164;
static uint32_t sq151[0x1000], alive164[0x1000];
static unsigned rests167, held167, woken167, deaf167;       /* round 167: looks at a link at rest, accesses over one held awake, waits until it is; nap164 7: it does not wake while it can hear silence */
extern volatile uint32_t b2l_wifi_sleep_asked, b2l_wifi_sleep_answer;
enum { AWAKE164, TOLD164, ASLEEP164, BACK164 };         /* what the chip is: told that the host sleeps, in D3hot, in D0 but not told yet */
static void time164(void);
int b2l_bt_linked(void) { return (int)bt164; }
/* Round 182: the trial of Apple's direct link. cell182: 1 as it should be, 2 the cell is refused, 3 each frame of ours is, 4 a Bluetooth link
 * comes meanwhile, 5 the chip gives another address. wanted: asked on the console; on: the radio has taken it. What it set, to be put back. */
static unsigned cell182, wanted182, channel182, seconds182, on182, open182, sent182, mif182, taken182, mask182, events182, offered182;
static uint32_t pm182, mpc182, infra182, beacon182; static uint8_t desired182[6];
char b2l_wifi_country[3] = "IT";
int b2l_wifi_sta_cell_wanted(void) { return wanted182 != 0; }
unsigned b2l_wifi_sta_cell_take(unsigned *channel, unsigned *seconds) { const unsigned w = wanted182; *channel = channel182; *seconds = seconds182; wanted182 = 0; on182 = w; taken182++; return w; }
int b2l_net_address4(uint8_t ip[4]) { ip[0] = 192; ip[1] = 0; ip[2] = 2; ip[3] = 7; return 1; }
static void frame144(int group);
static unsigned lit148, pm148, pm148_n;  /* round 148: the display on again; what the radio was told last, how often */
static unsigned asked144[3], told144, sent144, failed144, heard144, asked175, whole175;
static void delay_for_interval(unsigned n, unsigned unit) {
    if (unit == NSEC_PER_SEC) {
        /* The deferral sleeps before any mapping; it is not part of the probe's time. */
        assert(mode >= 11 && n == 360 && !deferred_s && !maps); deferred_s = n; return;
    }
    assert(unit == NSEC_PER_MSEC && (n == 1 || n == 20 || n == 200 ||
        (mode >= 5 && (n == 9 || n == 100)) || (on182 && (n == 3 || n == 10)) || (mode >= 11 && n == 6000) || (mode >= 18 && n == 1000) ||
        (mode >= 25 && (n == 2 || n == 10)) || (mode >= 26 && n == 50 && (r144 == 3 || r144 == 8)))); now_us += n * 1000;
    if (nap164) time164();
}
static kern_return_t kernel_thread_start(thread_continue_t fn, void *arg, thread_t *out) {
    assert(mode >= 11 && !thread_starts++ && !maps);
    if (thread_fail) return 5;
    *out = (thread_t)&thread_starts;
    fn(arg, 0); /* The thread's whole run, synchronously. */
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t thread) { assert(thread == (thread_t)&thread_starts); threads_released++; }
void thread_set_thread_name(thread_t thread, const char *name);
void thread_set_thread_name(thread_t thread, const char *name) { (void)thread; assert(!strncmp(name, "b2l ", 4)); }
void read_frandom(void *p, unsigned n) {
    assert(mode >= 11 && (n == 128 || (mode >= 23 && (n == 32 || n == 4))));   /* mode 23: SNonce, xid */
    static unsigned nonces;
    if (n == 32) nonces++;                      /* round 144: no nonce comes twice */
    for (unsigned i = 0; i < n; i++) ((uint8_t *)p)[i] = (uint8_t)(0xa5u ^ i ^ (n == 32 ? nonces << 5 : 0));
}
/* S10 port, mode 13: phone memory as the CPU sees it (host_cpu) and as the
 * chip sees it (host_dram); only the cache calls move bytes between them. */
typedef unsigned ppnum_t;
typedef uint64_t addr64_t;
typedef void *pmap_t;
typedef void *vm_map_t;
#define PAGE_SIZE 16384u
#define PAGE_MASK 16383u
#define PAGE_SHIFT 14
#define KMA_DATA 1u
#define KMA_ZERO 2u
#define KMA_PERMANENT 4u
#define VM_KERN_MEMORY_IOKIT 1
#define ptoa_64(p) ((uint64_t)(p) << PAGE_SHIFT)
#define HOST13_PA 0x9f000000u
#define HOST13_BYTES 0x100000u          /* the most: mode 24's 1 MiB */
/* mode 24 (the S9's settings): 1 MiB, 255 receive buffers from 0x40000, no host_cap */
#define HOST13_SIZE (mode >= 24 ? 0x100000u : 0x40000u)
#define RX_BASE (mode >= 24 ? 0x50000u : 0x30000u)
#define EV_BASE (mode >= 24 ? 0x40000u : 0x16000u)  /* round 106: mode 24's event buffers high */
#define RX_COUNT (mode >= 24 ? 255u : 32u)
static vm_map_t kernel_map;
static pmap_t kernel_pmap;
static _Alignas(16384) uint8_t host_cpu[HOST13_BYTES];
static uint8_t host_dram[HOST13_BYTES], host_dev[HOST13_BYTES];
static unsigned host13_fault, host_allocs, cleans, flushes, bme_ever, hostready13, db0_13, ioctl14_db, iovar15_db;
static uint32_t mailbox13;
static kern_return_t kmem_alloc_contig(vm_map_t map, vm_offset_t *va, vm_size_t size, vm_offset_t mask,
    ppnum_t max, ppnum_t pmask, unsigned flags, int tag) {
    assert(mode >= 13 && !map && size == HOST13_SIZE && mask == PAGE_MASK && max == 0x3ffff && !pmask);
    assert(flags == (KMA_DATA | KMA_ZERO | KMA_PERMANENT) && tag == VM_KERN_MEMORY_IOKIT && !host_allocs++);
    if (host13_fault == 1) return 3;
    memset(host_cpu, 0, sizeof(host_cpu));      /* KMA_ZERO, through the cache */
    memset(host_dram, 0xee, sizeof(host_dram)); /* stale until cleaned */
    *va = (vm_offset_t)host_cpu;
    return KERN_SUCCESS;
}
ppnum_t pmap_find_phys(pmap_t pmap, addr64_t va) {
    uintptr_t base = (uintptr_t)host_cpu;
    assert(!pmap && va >= base && va < base + HOST13_SIZE && !((va - base) % PAGE_SIZE));
    unsigned page = (unsigned)((va - base) / PAGE_SIZE);
    return (HOST13_PA >> PAGE_SHIFT) + page + (host13_fault == 2 && page == 3 ? 7u : 0u);
}
static unsigned host13_offset(vm_offset_t va, unsigned long size) {
    uintptr_t base = (uintptr_t)host_cpu;
    assert(mode >= 13 && host_allocs == 1 && va >= base && size && va + size <= base + HOST13_SIZE);
    return (unsigned)(va - base);
}
static void CleanPoC_DcacheRegion(vm_offset_t va, unsigned long size) {
    unsigned off = host13_offset(va, size);
    memcpy(host_dram + off, host_cpu + off, size);
    cleans++;
}
static void FlushPoC_DcacheRegion(vm_offset_t va, unsigned long size) {
    unsigned off = host13_offset(va, size);
    for (unsigned long i = off; i < off + size; i++) {
        if (!host_dev[i]) assert(host_cpu[i] == host_dram[i]); /* no CPU write left uncleaned */
        host_cpu[i] = host_dram[i];
    }
    flushes++;
}
struct b2l_ram_range { uint64_t base, size; };
static struct b2l_ram_range b2l_owned_ram[1] = { { 0x80000000u, 0x20000000u } };
static unsigned b2l_owned_ram_count = 1;
static int b2l_ram_contains_range(const struct b2l_ram_range *r, unsigned n, uint64_t pa, uint64_t size) {
    assert(r == b2l_owned_ram && n == 1 && size == HOST13_SIZE);
    return host13_fault != 3 && pa >= r->base && pa + size <= r->base + r->size;
}
/* Bus mastering: off on both sides, or (mode 13, host memory in place) on at
 * the root port, with the endpoint on or not yet. */
static int bme_ok(void) {
    uint32_t rc = memory[8][4/4] & 0x145, ep = memory[9][0x2004/4] & 4;
    if (!(rc & 4)) return !rc && !ep;
    return mode >= 13 && host_allocs && rc == 4;
}
static int master13_on(void) {
    return mode >= 13 && (memory[9][0x2004/4] & 7) == 6 && (memory[8][4/4] & 0x145) == 4;
}
#define TCM11_TOP ((0x2ffffcu - 0x170000u) / 4)
static uint32_t tcm11[0x190000 / 4];
static uint32_t vector0, r4_io, r4_reset;
static unsigned r4_running, r4_runs, run_polls, status_stuck, boot_fault, nvram_fixture_bytes;
static const char console_text[] =
    "\r\nRTE (PCIE-MSG_BUF) 17.10.157 (r) on BCM4375 r5 @ 37.4/168.0/1600.0MHz\n"
    "000000.007 pciedev ready\nlast line without newline";
static void tcm11_put(uint32_t address, uint32_t value) {
    assert(address >= 0x170000 && address < 0x300000 && !(address & 3));
    tcm11[(address - 0x170000) / 4] = value;
}
static void start_firmware(void) {
    /* Released only after NVRAM, token and reset vector are in place. */
    uint32_t words = nvram_fixture_bytes / 4;
    assert(tcm11[TCM11_TOP] == ((~words << 16) | words) && vector0 == 0x2e211407); /* fixture bytes 7,20,33,46 */
    tcm11_put(0x2f0000, mode >= 13 && host13_fault != 4 ? 0x30040007u : boot_fault == 2 ? 0x407 : 7);
    tcm11_put(0x2f0004, 0x2f0200);
    tcm11_put(0x2f0014, 0x2f0100);
    tcm11_put(0x2f001c, 0x5a5a1234);
    tcm11_put(0x2f0108, 0x2f1000);
    tcm11_put(0x2f010c, 0x2000);
    tcm11_put(0x2f0110, sizeof(console_text) - 1);
    memcpy((uint8_t *)tcm11 + (0x2f1000 - 0x170000), console_text, sizeof(console_text) - 1);
    for (unsigned i = 0; i < 20; i++) tcm11_put(0x2f0200 + 4 * i, 0x100 + i);
    /* Mode 12: the rest of pciedev_shared_t, ring_info_t, ring_mem_t, indices. */
    tcm11_put(0x2f0020, 0x00400010);        /* lfrag 16, host rx buffers 64 */
    tcm11_put(0x2f0028, 0x2f0500);          /* h2d mailbox data */
    tcm11_put(0x2f002c, 0x2f0504);          /* d2h mailbox data */
    tcm11_put(0x2f0030, 0x2f0400);          /* rings_info */
    tcm11_put(0x2f0050, 0x12);              /* flags2 */
    static const uint32_t info[5] = { 0x2f0600, 0x2f0700, 0x2f0710, 0x2f0720, 0x2f0730 };
    for (unsigned i = 0; i < 5; i++) tcm11_put(0x2f0400 + 4 * i, info[i]);
    tcm11_put(0x2f0434, (42u << 16) | 40u); /* submission queues, tx flow rings */
    tcm11_put(0x2f0438, (8u << 16) | 3u);   /* vdevs, completion rings */
    static const uint32_t rings[5][2] = { { 1, 64 | 40u << 16 }, { 3, 512 | 32u << 16 }, { 1, 64 | 24u << 16 },
                                          { 2, 1024 | 16u << 16 }, { 3, 512 | 32u << 16 } };
    for (unsigned r = 0; r < 5; r++) {
        tcm11_put(0x2f0600 + 16 * r, r | rings[r][0] << 16);
        tcm11_put(0x2f0604 + 16 * r, rings[r][1]);
    }
    tcm11_put(0x2f0720, 1);                 /* the firmware wrote one control completion */
}
static unsigned rx22_db, rx22_take;     /* mode 22: rx post doorbells; how many the chip takes */
static unsigned rxbufpost24;            /* round 104: rxbufpost_sz asked before the receive buffers */
#define RXLEN (mode >= 24 ? 1670u : 2048u)  /* the length the receive buffers are posted with */
/* Mode 23: the access point. */
static unsigned j23_link, j23_flow, j23_tx_r, j23_msg, j23_keys, j23_offers, j23_left, j23_fault, j23_rx_w, j23_tx_cw;
static unsigned j26_silent, j26_downs, j26_deaf, sta_step;
static unsigned j26_notx, j26_stuck, j26_burst, j26_lost1, j26_gone, j26_pm, j26_joins, j26_tx_items, j26_rx_items, j26_torn;
static unsigned j23_nocmplt;    /* round 109: frames written into the buffers, no completion (boot 108) */
/* round 110, mode 25: allmulti set, the group key renewed (1: message 1 sent, 2: message 2 checked), en0's ARP */
static unsigned j23_allmulti, j23_rekey, j23_arp, roam_off_set;
static uint32_t apart171, every171 = 1;
static unsigned skips171, accounts171;
static const uint8_t j23_gtk2[16] = { 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f };
/* en0 as the stubs of bsd/net/b2l_net.c see it */
static unsigned net_attached, net_up, net_inputs, net_dequeues, net_reports;
static uint8_t net_mac[6], net_frame23[14 + 20 + 8 + 8];
static unsigned rx23_free[512], nrx23_free;
static uint8_t j23_aa[6], j23_spa[6], j23_anonce[32], j23_snonce[32], j23_pmk[32], j23_ptk[48];
static const uint8_t j23_rsn[22] = { 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
static const uint8_t j23_gtk[16] = { 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x6b, 0x6c, 0x6d, 0x6e, 0x6f };
static void flowcreate23(const uint8_t *b);
static void flowdelete23(const uint8_t *b);
/* round 111, mode 26: bsd/net/b2l_wifi_sta.c as the radio sees it (a script of iOS's requests) */
static unsigned sta_started, sta_step, sta_done_n, sta_heard, sta_heard_resets, sta_joined, sta_left_n, net_wireless;
static int sta_done_err[16], sta_left_err[4];
/* round 134: a scan's list of channels and time, what the radio says came of it, a join of ours that gives way.
 * r134: which script of requests (0: the older ones); plan134_*: the list the next scans carry, what the chip makes
 * of a list (refused; nothing heard); gives134: somebody waits for the radio. */
static unsigned r134, plan134_n, plan134_dwell, plan134_refuse, plan134_silent, plan134_listed, plan134_whole;
static unsigned plan134_asked, plan134_told, plan134_refused_told, plan134_again, plan134_networks, plan134_now_silent;
static unsigned gives134, gives134_asked, deaf134, heard134;
static int plan134_believed;
static const uint16_t plan134[3] = { 0xd095, 0x1006, 0xd024 };       /* channels 149, 6 and 36, 20 MHz wide */
static void ev23(unsigned type, unsigned status, unsigned reason, unsigned flags);
/* Mode 13 writes into the running firmware's RAM only what dhd_prot_init
 * writes, all before bus mastering except the control submission write index. */
static uint32_t tcm13(uint32_t address) { return tcm11[(address - 0x170000) / 4]; }
static void tcm13_write(uint32_t address, uint32_t value) {
    int ring_mem = address >= 0x2f0600 && address < 0x2f0650 && (address & 15) >= 4;
    int index = (address >= 0x2f0700 && address < 0x2f070c) || (address >= 0x2f0710 && address < 0x2f071c) ||
        (address >= 0x2f0720 && address < 0x2f072c) || (address >= 0x2f0730 && address < 0x2f073c);
    int shared = address == 0x2f0034 || address == 0x2f0038 || address == 0x2f003c || address == 0x2f0054;
    assert(mode >= 13 && host_allocs == 1 && (ring_mem || index || shared));
    if (r144 == 6 && step144 > 20 && address == 0x2f0738) return;      /* round 144: a write the chip loses */
    if (address == 0x2f0700 && hostready13)  /* mode 19: the indices wrap */
        assert(master13_on() && ((value == 6 && !db0_13) || (mode >= 14 && value == 7 && db0_13 == 1) ||
            (mode >= 15 && db0_13 >= 2 && value != tcm13(0x2f0700) && value < 64)));
    else if (address == 0x2f0730 && hostready13)     /* the read index given back */
        assert(mode >= 15 && master13_on() && db0_13 >= 2 && value == tcm13(0x2f0720));
    else if (address == 0x2f0704 && hostready13)     /* mode 22: the rx post ring; mode 23 posts again */
        assert(mode >= 22 && master13_on() && (!rx22_db ? value == RX_COUNT && !tcm13(0x2f0704) && !tcm13(0x2f0714) :
            mode >= 23 && value < 512));
    else if ((address == 0x2f0708 || address == 0x2f0718) && hostready13)     /* mode 23: flow ring 2 */
        assert(mode >= 23 && master13_on() && (j23_flow ? address == 0x2f0708 && value < 64 : !value));
    else if ((address == 0x2f0734 || address == 0x2f0738) && hostready13)     /* mode 23: tx, rx completions read */
        assert(mode >= 23 && master13_on() && value < (address == 0x2f0734 ? 1024u : 512u));
    else assert(!bme_ever && !hostready13 && (index ? !value : 1));
    tcm11[(address - 0x170000) / 4] = value;
}
/* Mode 14: the ioctl, then (unless fault 7) its acknowledgement, its
 * completion and WLC_IOCTL_MAGIC in the first ioctl-response buffer. */
static const char *iovar_name(unsigned cmd, const char *input) { return cmd == 262 || cmd == 263 ? input : "(not an iovar)"; }
static void ioctl14(uint32_t value) {
    assert(mode >= 14 && value == 0xff000007 && tcm13(0x2f0700) == 7 && tcm13(0x2f0710) == 6 && !ioctl14_db++);
    /* Round 104: every mode posts the receive buffers after the scans; mode 24 after rxbufpost_sz too. */
    assert(!rx22_db);
    db0_13++;
    const uint8_t *item = host_dram + 40 * 6;
    uint32_t request, cmd, low, high;
    memcpy(&request, item + 4, 4); memcpy(&cmd, item + 8, 4); memcpy(&low, item + 24, 4); memcpy(&high, item + 28, 4);
    assert(item[0] == 9 && !item[1] && !item[2] && item[3] == 7 && request == 0xfffe && cmd == 0);
    assert((item[12] | item[13] << 8) == 1 && (item[14] | item[15] << 8) == 4 && (item[16] | item[17] << 8) == 4);
    assert(low == HOST13_PA + 0x11800 && !high);
    for (unsigned b = 18; b < 24; b++) assert(!item[b]);
    for (unsigned b = 32; b < 40; b++) assert(!item[b]);
    for (unsigned b = 0; b < 64; b++) assert(!host_dram[0x11800 + b]);
    if (host13_fault == 7) return;  /* no answer */
    tcm11[(0x2f0710 - 0x170000) / 4] = 7;
    uint32_t ack[6] = { 0x0200000au, 0xfffe, 0x00020000u, 0, 0, 0 };
    uint32_t cpl[6] = { 0x0300000cu, 1, 0x00020000u, 4u | 1u << 16, 0, 0 };
    ack[5] = ack[0] ^ ack[1] ^ ack[2] ^ ack[3] ^ ack[4];
    cpl[5] = cpl[0] ^ cpl[1] ^ cpl[2] ^ cpl[3] ^ cpl[4];
    memcpy(host_dram + 0x5000 + 24, ack, sizeof(ack)); memset(host_dev + 0x5000 + 24, 1, sizeof(ack));
    memcpy(host_dram + 0x5000 + 48, cpl, sizeof(cpl)); memset(host_dev + 0x5000 + 48, 1, sizeof(cpl));
    const uint32_t magic = 0x14e46c77;
    memcpy(host_dram + 0x12000, &magic, 4); memset(host_dev + 0x12000, 1, 4);
    tcm11[(0x2f0720 - 0x170000) / 4] = 3;
    mailbox13 = 0x200;
}
/* Modes 15 to 17: whatever the host posted since the firmware's read index
 * (ioctl-response buffers, then one ioctl), checked and answered as the
 * chip does: an ack, a completion naming the newest posted buffer, the
 * value in it; WLC_UP also brings one event. Faults: 8 "ver" unanswered,
 * 9 the set unanswered, 10 the chip keeps its address, 11 WLC_UP unanswered. */
static uint8_t chip16[6];
static unsigned have16, up17, posted15[16], nposted15;
/* Mode 18: the event buffers the chip holds (newest last), the event mask,
 * and the scan: five results (one network twice), then the final event.
 * "scan_ver" answers major 2 as the chip did (boot 79), so escan version 2.
 * Faults: 12 the escan refused, 15 the final event never comes, 16
 * "scan_ver" unsupported (escan version 1), 17 the first escan refused with
 * BCME_EPERM, 18 both. After an escan the console gains a line naming an
 * address, which must reach the log masked. */
static unsigned ev18[8], nev18, escan18, scan18_next, escans18;
/* Mode 23: the escan in progress names the network (the fourth, directed one) */
static unsigned scan18_directed;
/* Mode 19: the CLM bytes taken, chunks, loaded, the country set. Fault 19:
 * the seventh chunk unanswered. Without the CLM and the country an escan is
 * refused with BCME_EPERM, as the chip did (boot 81). */
static unsigned clm19_got, clm19_chunks, clm19_loaded, country19;
static void console18(const char *line) {
    const unsigned at = tcm13(0x2f0110);
    memcpy((uint8_t *)tcm11 + (0x2f1000 - 0x170000) + at, line, strlen(line));
    tcm11_put(0x2f0110, at + (unsigned)strlen(line));
}
static uint8_t mask18[16];
/* Round 131: the two 5 GHz networks are wide ones, as real ones are: 36 to 48 at 80 MHz (the chanspec's low byte is
 * 42, the middle) and 149 with 153 at 40 MHz (151). `channel` is the primary one, which is all iOS may be told. */
static const struct { uint8_t bssid[6]; uint16_t chanspec; int16_t rssi; uint8_t channel; } scan18[5] = {
    { { 0x00, 0x11, 0x22, 0xaa, 0xbb, 0x01 }, 0x1001, -40, 1 },
    { { 0x00, 0x11, 0x22, 0xaa, 0xbb, 0x02 }, 0x1006, -67, 6 },
    { { 0x00, 0x11, 0x22, 0xaa, 0xbb, 0x01 }, 0x1001, -42, 1 },
    { { 0x00, 0x11, 0x22, 0xaa, 0xbb, 0x03 }, 0xe02a, -71, 36 },
    { { 0x00, 0x11, 0x22, 0xaa, 0xbb, 0x04 }, 0xd897, -80, 149 },
};
static unsigned buffer13(unsigned id) {
    return id <= 2 ? 0x12000 + 0x2000 * (id - 1) : id <= 6 ? EV_BASE + 0x800 * (id - 3) :
        id <= 8 ? 0x18000 + 0x2000 * (id - 7) : id <= 10 ? 0x1e000 + 0x1000 * (id - 9) : 0x1d000 + 0x800 * (id - 11);
}
static unsigned d2h_total13, h2d_seen13;   /* mode 19: completions written, submissions read, through wraps */
static void d2h13(const uint32_t words[6]) {
    const unsigned at = tcm13(0x2f0720);
    assert(at < 64 && (at + 1) % 64 != tcm13(0x2f0730));     /* a full ring: the chip would wait */
    if (d2h_total13 % 64 != at) d2h_total13 = at;           /* the first completions, written directly */
    uint32_t w[6];
    memcpy(w, words, sizeof(w));
    w[0] |= (uint32_t)((d2h_total13 + 1) % 253) << 24;       /* the epoch */
    w[5] = w[0] ^ w[1] ^ w[2] ^ w[3] ^ w[4];
    memcpy(host_dram + 0x5000 + 24 * at, w, sizeof(w)); memset(host_dev + 0x5000 + 24 * at, 1, sizeof(w));
    tcm11[(0x2f0720 - 0x170000) / 4] = (at + 1) % 64;
    d2h_total13++;
}
static void scan18_deliver(void) {
    while (escan18 && scan18_next <= 5 && nev18) {
        if (scan18_next == 5 && host13_fault == 15) return;
        if (j26_deaf && sta_step > 1 && !j26_downs) { if (!scan18_next) j26_silent++; scan18_next = 5; }   /* only the final event */
        if (r144 == 5 && quick144) { if (!scan18_next) j26_silent++; scan18_next = 5; }
        if (plan134_now_silent || (deaf134 && mode >= 26 && sta_started)) scan18_next = 5;    /* round 134: likewise */
        const unsigned id = ev18[--nev18], last = scan18_next == 5, datalen = last ? 12 : mode >= 23 ? 162 : 140;
        uint8_t packet[256] = { 0 };
        memcpy(packet, firmware_chip_mac, 6); memcpy(packet + 6, firmware_chip_mac, 6);
        uint8_t *m = packet + 24;          /* wl_event_msg_t, big-endian */
        m[7] = 69; m[11] = (uint8_t)(last ? air_final : 8); m[23] = (uint8_t)datalen;
        uint8_t *e = m + 48;               /* wl_escan_result_t, little-endian */
        e[0] = (uint8_t)datalen; e[4] = 1; e[8] = 0x18; e[9] = 0x53;
        if (!last) {
            uint8_t *bi = e + 12;
            e[10] = 1; bi[0] = 109; bi[4] = 128;
            memcpy(bi + 8, scan18[scan18_next].bssid, 6);
            if (!(j23_fault == 5 || (j23_fault == 4 && !scan18_directed))) {
                bi[18] = 8; memcpy(bi + 19, "ModelNet", 8);
            }
            bi[72] = (uint8_t)scan18[scan18_next].chanspec; bi[73] = (uint8_t)(scan18[scan18_next].chanspec >> 8);
            bi[78] = (uint8_t)scan18[scan18_next].rssi; bi[79] = (uint8_t)((uint16_t)scan18[scan18_next].rssi >> 8);
            if (mode >= 23) { bi[4] = 150; bi[116] = 128; bi[120] = 22; memcpy(bi + 128, j23_rsn, 22); }
        }
        const unsigned length = 72 + datalen;
        memcpy(host_dram + buffer13(id), packet, length); memset(host_dev + buffer13(id), 1, length);
        const uint32_t event[6] = { 0x0eu, id, 0x00020000u, length, 0, 0 };
        d2h13(event);
        scan18_next++;
    }
}
static void event182(unsigned type, unsigned status, unsigned flags, const uint8_t *d, unsigned bytes) {
    uint8_t packet[72 + 16 + B2L_CELL_FRAME_MOST] = { 0 }, *m = packet + 24;
    if (!nev18) { assert(0); return; }
    memcpy(packet, firmware_chip_mac, 6); m[3] = (uint8_t)flags; m[7] = (uint8_t)type; m[11] = (uint8_t)status; m[22] = (uint8_t)(bytes >> 8); m[23] = (uint8_t)bytes;
    static const uint8_t she[6] = { 6, 1, 2, 3, 4, 5 }; memcpy(m + 24, she, 6); if (bytes) memcpy(packet + 72, d, bytes);
    const unsigned eid = ev18[--nev18]; memcpy(host_dram + buffer13(eid), packet, 72 + bytes); memset(host_dev + buffer13(eid), 1, 72 + bytes);
    d2h13((const uint32_t[6]){ 0x0eu, eid, 0x00020000u, 72 + bytes, 0, 0 }); events182++;
}
/* what the trial asks of the chip: 0 when it is not the trial's */
static unsigned cell182_asked(uint32_t cmd, const uint8_t *q, unsigned length, const void **data, unsigned *resp, int *status) {
    static uint32_t word, form[2]; uint32_t v; const char *name = (const char *)q; const unsigned head = cmd == 262 || cmd == 263 ? (unsigned)strlen(name) + 1 : 0;
    memcpy(&v, q + head, 4);
    if (cmd == 262) {
        if (!strcmp(name, "event_msgs")) return 0;
        *data = &word; *resp = 4; word = 0;
        if (!strcmp(name, "mpc")) { assert(length == 32); word = mpc182; return 1; }
        assert(on182 & B2L_CELL_ASK);
        if (!strcmp(name, "interface_create")) { assert(length == 40); for (unsigned k = 0; k < 20; k++) assert(!q[head + k]); form[0] = 2; form[1] = 9; *data = form; *resp = 8; return 1; }
        assert(length == 32 && (!strcmp(name, "actframe_ver") || !strcmp(name, "aibss") || !strcmp(name, "ibss_coalesce_allowed") || !strcmp(name, "mchan") || !strcmp(name, "rsdb_mode") || !strcmp(name, "nan")));
        if (!strcmp(name, "aibss")) { *resp = 0; *data = NULL; *status = -23; }
        return 1;
    }
    if (cmd == 85) { word = pm182; *data = &word; *resp = 4; return 1; }
    if (cmd == 19 || cmd == 75 || cmd == 107) { assert((on182 & B2L_CELL_ASK) && length == 4 && !v); word = cmd == 19 ? infra182 : cmd == 75 ? beacon182 : 0; *data = &word; *resp = 4; return 1; }
    if (cmd == 86) { assert(length == 4); pm182 = v; return 1; }
    if (cmd == 20) { assert(length == 4 && v < 2 && open182 != 1); infra182 = v; return 1; }
    if (cmd == 22) { assert(length == 4 && !v && !infra182); return 1; }
    if (cmd == 76) { assert(length == 4); beacon182 = v; return 1; }
    if (cmd == 282) { assert(length == 6 && open182 != 1); memcpy(desired182, q, 6); return 1; }
    if (cmd == 26) {
        assert((on182 & B2L_CELL_OPEN) && length == 52 && v == 8 && !memcmp(q + 4, "b2l-cell", 8) && !memcmp(q + 36, b2l_cell_bssid, 6) && !memcmp(desired182, b2l_cell_bssid, 6));
        for (unsigned k = 12; k < 36; k++) assert(!q[k]);
        assert(q[44] == 1 && !q[45] && !q[46] && !q[47] && (unsigned)(q[48] | q[49] << 8) == b2l_cell_chanspec(channel182) && !infra182 && beacon182 == 10000 && !pm182 && !mpc182);
        open182 = cell182 == 2 ? 3 : 1; return 1;
    }
    if (cmd == 23) { static uint8_t other[6] = { 2, 2, 2, 2, 2, 2 }; assert(length == 6); if (open182 != 1) { *status = -17; return 1; } *data = cell182 == 5 ? other : b2l_cell_bssid; *resp = 6; return 1; }
    if (cmd == 52) { assert(length == 12 && v == 3 && !memcmp(q + 4, b2l_cell_bssid, 6) && open182); open182 = 2; return 1; }
    if (cmd == 263 && (!strcmp(name, "wsec") || !strcmp(name, "wpa_auth"))) { assert(!v && !open182); return 1; }
    if (cmd == 263 && !strcmp(name, "mpc")) { mpc182 = v; return 1; }
    if (cmd == 263 && !strcmp(name, "event_msgs")) {
        assert(length == 27);
        for (unsigned k = 0; k < 16; k++) assert(q[head + k] == (uint8_t)(mask18[k] | (mask182 ? 0 : k == 7 ? 0x18 : k == 8 ? 0x40 : k == 9 ? 0x08 : 0)) || (mask182 && k >= 7 && k <= 9));
        memcpy(mask18, q + head, 16); mask182++; return 1;
    }
    if (cmd == 263 && !strcmp(name, "actframe")) {
        const uint8_t *h = q + head; const unsigned bytes = length - head - B2L_CELL_ACTION_HEAD; uint8_t want[B2L_CELL_ACTION_HEAD];
        assert((on182 & B2L_CELL_SEND) && mask182 == 1 && (open182 == 1 || cell182 == 2 || !(on182 & B2L_CELL_OPEN)) && bytes > 200 && bytes <= B2L_CELL_FRAME_MOST);
        sent182++; b2l_cell_action_head(want, channel182, open182 == 1 ? (cell182 == 3 && sent182 > 1 ? 10 : 0) : 100, sent182, bytes); assert(!memcmp(h, want, sizeof(want)));
        assert(h[52] == 127 && h[53 + 5 - 1] == 0x10 - 0 && h[52 + 6] == ((sent182 - 1) % 4 ? 0 : 3)); mif182 += h[52 + 6] == 3;
        if (cell182 == 3) *status = -2;
        return 1;
    }
    printf("the trial asks %u %s\n", cmd, cmd == 262 || cmd == 263 ? name : ""); assert(0); return 0;
}
static void cell182_after(uint32_t cmd, const char *input, int status) {
    if (cmd == 26) { event182(0, cell182 == 2 ? 1 : 0, 0, NULL, 0); if (cell182 != 2) event182(16, 0, 1, NULL, 0); }
    if (cmd == 52) { event182(16, 0, 0, NULL, 0); on182 |= 0x100; }
    if (cmd == 263 && !strcmp(input, "mpc") && mask182 == 2) on182 = 0;      /* the last it puts back: iOS's own from here */
    if (cmd == 263 && !strcmp(input, "actframe") && !status) {
        uint8_t d[16 + B2L_CELL_FRAME_MOST] = { 0, 1 }; static const uint8_t she[6] = { 6, 1, 2, 3, 4, 5 };
        d[4] = d[5] = d[6] = 0xff; d[7] = (uint8_t)-61;
        event182(60, sent182 == 5, 0, NULL, 0);
        if (sent182 % 2) { const unsigned n = b2l_cell_frame(d + 16, B2L_CELL_FRAME_MOST, she, channel182, now_us, 0, "IT"); event182(75, 0, 0, d, 16 + n); offered182++; }
        if (cell182 == 4 && sent182 == 7) bt164 = 1;
    }
}
static void iovar15(uint32_t value) {
    const unsigned w = tcm13(0x2f0700), r = tcm13(0x2f0710);
    assert(mode >= 15 && value == (0xff000000u | w) && w != r && w < 64);
    if (h2d_seen13 % 64 != r) h2d_seen13 = r;              /* before the first wrap */
    const unsigned end = h2d_seen13 + (w + 64 - r) % 64;   /* one past the newest item, counted through wraps */
    db0_13++; iovar15_db++;
    const unsigned posts_only = host_dram[40 * ((end - 1) % 64)] != 9;
    for (unsigned item = h2d_seen13; item + 1 < end + posts_only; item++) {     /* the reposts */
        const uint8_t *b = host_dram + 40 * (item % 64);
        uint32_t request, low, high;
        memcpy(&request, b + 4, 4); memcpy(&low, b + 16, 4); memcpy(&high, b + 20, 4);
        if (b[0] == 0x03) {         /* mode 23: flow ring 2 */
            assert((unsigned)b[3] == (254 + item) % 253);
            flowcreate23(b);
            continue;
        }
        if (b[0] == 0x05) {         /* mode 26: flow ring 2 deleted after a link */
            assert((unsigned)b[3] == (254 + item) % 253);
            flowdelete23(b);
            continue;
        }
        if (b[0] == 0x0d) {         /* mode 18: an event buffer given back */
            assert(mode >= 18 && (unsigned)b[3] == (254 + item) % 253 && request >= 3 && request <= 6);
            assert((unsigned)(b[8] | b[9] << 8) == 0x800u && low == HOST13_PA + buffer13(request) && !high);
            assert(tcm13(0x2f0730) == tcm13(0x2f0720) && nev18 < 8);
            for (unsigned k = 0; k < nev18; k++) assert(ev18[k] != request);    /* never posted twice */
            ev18[nev18++] = request;
            continue;
        }
        if (b[0] == 0x23) {         /* round 164: the host sleeps */
            assert(nap164 && (unsigned)b[3] == (254 + item) % 253 && b[8] == 1 && chip164 == AWAKE164 && filters164 == GUARD171 && pm148 == 2 && !lit148);
            chip164 = TOLD164; answers164++;
            if (nap164 == 5 && answers164 == 2) frame144(0);
            if (nap164 != 2) d2h13((const uint32_t[6]){ 0x24u, 0, 0, 1, 0, 0 });
            continue;
        }
        assert(b[0] == 0x0b && (unsigned)b[3] == (254 + item) % 253 && request >= 7 && request <= 12);
        assert((unsigned)(b[8] | b[9] << 8) == (request < 9 ? 0x2000u : request < 11 ? 0x1000u : 0x800u));
        assert(low == HOST13_PA + buffer13(request) && !high && tcm13(0x2f0730) == tcm13(0x2f0720));
        assert(nposted15 < 16); posted15[nposted15++] = request;
    }
    if (posts_only) {
        assert(mode >= 18 && escan18);
        tcm11[(0x2f0710 - 0x170000) / 4] = w;
        h2d_seen13 = end;
        scan18_deliver();
        return;
    }
    const unsigned item = end - 1;
    const uint8_t *e = host_dram + 40 * (item % 64);
    uint32_t request, cmd, low, high;
    memcpy(&request, e + 4, 4); memcpy(&cmd, e + 8, 4); memcpy(&low, e + 24, 4); memcpy(&high, e + 28, 4);
    const unsigned length = e[16] | e[17] << 8;     /* the answer's room; the input is at most 1536 (DHD) */
    assert((unsigned)(e[14] | e[15] << 8) == (length < 1536 ? length : 1536u));
    assert(e[0] == 9 && (unsigned)e[3] == (254 + item) % 253 && request == 0xfffe &&
        (unsigned)(e[12] | e[13] << 8) == item - 7);
    assert(!high &&
        ((low >= HOST13_PA + 0x1c000 && low < HOST13_PA + 0x1d000) || (mode >= 19 && low == HOST13_PA + 0x20000)));
    const char *input = (const char *)host_dram + (low - HOST13_PA);
    static const char version[32] = "wl0: test version 18.41.117";
    const void *data = NULL;
    unsigned resp = 0, answer = 1, start_scan = 0;
    int status = 0;
    if (on182 && (answer = cell182_asked(cmd, (const uint8_t *)input, length, &data, &resp, &status)) != 0) {
    } else if (answer = 1, cmd == 262 && !strcmp(input, "ver")) {
        assert(length == 256); data = version; resp = 32; answer = host13_fault != 8;
    } else if (cmd == 262 && !strcmp(input, "cur_etheraddr")) {
        assert(length == 32); data = have16 && host13_fault != 10 ? chip16 : firmware_chip_mac; resp = 6;
    } else if (cmd == 263 && !strcmp(input, "cur_etheraddr")) {
        assert(mode >= 16 && length == 20 && !memcmp(input + 14, firmware_chosen_mac, 6));
        memcpy(chip16, input + 14, 6); have16 = 1; answer = host13_fault != 9;
    } else if (cmd == 3) {                           /* round 115: WLC_DOWN, after three silent scans */
        assert(mode >= 26 && length == 4 && up17 && !j23_link && j26_silent >= 3); up17 = 0; j26_downs++;
    } else if (cmd == 2) {
        static const uint8_t zero[4];
        assert(mode >= 17 && length == 4 && !memcmp(input, zero, 4)); up17 = 1; answer = host13_fault != 11;
    } else if (cmd == 262 && !strcmp(input, "cap")) {
        static const char cap[256] = "ap sta wme 802.11d 802.11h rm idsup sae "
            "word00 word01 word02 word03 word04 word05 word06 word07 word08 word09 word10 word11 word12 word13 word14 word15 word16 word17 word18 word19 "
            "nan nanp2p nanrange";     /* round 177: longer than a line of the log */
        assert(mode >= 21 && length == 2048); data = cap; resp = sizeof(cap);
    } else if (cmd == 262 && !strcmp(input, "sup_wpa")) {
        static const uint32_t one = 1;
        assert(mode >= 21 && length == 32); data = &one; resp = 4;
    } else if (cmd == 262 && !strcmp(input, "rxbufpost_sz")) {
        static const uint32_t size = 1670;     /* what the BCM4375's firmware answers (boots 99-103) */
        assert(mode >= 24 && length == 32 && !rx22_db); data = &size; resp = 4; rxbufpost24 = 1;
    } else if (cmd == 262 && !strcmp(input, "counters")) {
        /* round 101: wl_cnt_info_t, version 30: one xtlv 0x100 of 32 counts (k * 3), then 0x400 of 8 */
        static uint8_t cnt[4 + 4 + 128 + 4 + 32];
        memset(cnt, 0, sizeof(cnt));
        cnt[0] = 30; cnt[2] = (uint8_t)(sizeof(cnt) - 4);
        cnt[4] = 0x00; cnt[5] = 0x01; cnt[6] = 128;
        for (unsigned k = 0; k < 32; k++) cnt[8 + 4 * k] = (uint8_t)(k * 3);
        cnt[136] = 0x00; cnt[137] = 0x04; cnt[138] = 32;
        assert(mode >= 24 && length == 2048); data = cnt; resp = sizeof(cnt);
    } else if (cmd == 217) {
        /* mode 20: WLC_GET_VALID_CHANNELS, a wl_uint32_list_t; in, its room */
        static const uint32_t valid[22] = { 21, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
                                            36, 40, 44, 48, 52, 56, 60, 64 };
        assert(mode >= 20 && length == 260 && (uint8_t)input[0] == 64 && !input[1]);
        data = valid; resp = sizeof(valid);
    } else if (cmd == 262 && !strcmp(input, "isup")) {
        assert(mode >= 17 && length == 32 && up17); data = &up17; resp = 4;
    } else if (cmd == 262 && !strcmp(input, "scan_ver")) {
        static const uint8_t version[32] = { 1, 0, 6, 0, 2, 0 };     /* version 1, length 6, major 2 */
        assert(mode >= 18 && length == 32 && up17);
        if (host13_fault == 16) status = -23;   /* BCME_UNSUPPORTED */
        else { data = version; resp = 32; }
    } else if (cmd == 262 && !strcmp(input, "clmver")) {
        static const char clm[64] = "API: 20.0\nData: Model.CLM 1.2\nCreation: test\n";
        static const char generic[64] = "API: 20.0\nData: Generic.Min\nCreation: test\n";
        assert(mode >= 18 && length == 512); data = mode >= 19 && !clm19_loaded ? generic : clm; resp = 64;
    } else if (cmd == 262 && !strcmp(input, "country")) {
        /* Mode 19, as the chip did at boot 82: with the CLM loaded the
         * NVRAM's ccode (GB rev 0); "IT" with rev -1 becomes the CLM's
         * default revision (4 here). Fault 20: a CLM that leaves "#n" and
         * refuses IT, so XZ rev 11 is set. */
        static const uint8_t country[12] = { 'X', 'Z', 0, 0, 7, 0, 0, 0, 'X', 'Z', 0, 0 };
        static const uint8_t null[12] = { '#', 'n', 0, 0, 0, 0, 0, 0, '#', 'n', 0, 0 };
        static const uint8_t xz11[12] = { 'X', 'Z', 0, 0, 11, 0, 0, 0, 'X', 'Z', 0, 0 };
        static const uint8_t gb[12] = { 'G', 'B', 0, 0, 0, 0, 0, 0, 'G', 'B', 0, 0 };
        static const uint8_t it4[12] = { 'I', 'T', 0, 0, 4, 0, 0, 0, 'I', 'T', 0, 0 };
        assert(mode >= 18 && length == 32);
        data = mode < 19 ? country : country19 == 2 ? it4 : country19 == 1 ? xz11 :
            clm19_loaded && host13_fault != 20 ? gb : null;
        resp = 12;
    } else if (cmd == 263 && !strcmp(input, "country")) {
        static const uint8_t xz11[12] = { 'X', 'Z', 0, 0, 11, 0, 0, 0, 'X', 'Z', 0, 0 };
        static const uint8_t it[12] = { 'I', 'T', 0, 0, 0xff, 0xff, 0xff, 0xff, 'I', 'T', 0, 0 };
        assert(mode >= 19 && length == 20 && clm19_loaded && !country19);
        if (!memcmp(input + 8, it, 12)) {
            if (host13_fault == 20) status = -2;        /* BCME_BADARG */
            else country19 = 2;
        } else {
            assert(!memcmp(input + 8, xz11, 12) && host13_fault == 20);
            country19 = 1;
        }
    } else if (cmd == 263 && !strcmp(input, "clmload")) {
        const uint8_t *q = (const uint8_t *)input + 8;
        const unsigned flag = q[0] | q[1] << 8, type = q[2] | q[3] << 8;
        uint32_t n, crc;
        memcpy(&n, q + 4, 4); memcpy(&crc, q + 8, 4);
        assert(mode >= 19 && type == 2 && !crc && (flag & 0xf001) == 0x1000 && n >= 1 && n <= 1400);
        assert(length == 8 + ((12 + n + 7) & ~7u) && !!(flag & 2) == !clm19_got && clm19_got + n <= FIXTURE_CLM_BYTES);
        assert(!memcmp(q + 12, firmware_clm_at() + clm19_got, n));
        clm19_got += n; clm19_chunks++;
        assert(!!(flag & 4) == (clm19_got == FIXTURE_CLM_BYTES));
        if (flag & 4) clm19_loaded = 1;
        if (host13_fault == 19 && clm19_chunks == 7) answer = 0;
    } else if (cmd == 262 && !strcmp(input, "clmload_status")) {
        static const uint32_t ok = 0;
        assert(mode >= 19 && length == 32 && clm19_loaded); data = &ok; resp = 4;
    } else if (cmd == 262 && !strcmp(input, "mpc")) {
        static const uint32_t mpc = 1;
        assert(mode >= 18 && length == 32); data = &mpc; resp = 4;
    } else if (cmd == 262 && !strcmp(input, "event_msgs")) {
        assert(mode >= 18 && length == 32); data = mask18; resp = 16;
    } else if (cmd == 263 && !strcmp(input, "event_msgs")) {
        assert(mode >= 18 && length == 27 && (uint8_t)input[11 + 8] == 0x20);
        const unsigned assoc = (uint8_t)input[11] != 0;    /* mode 22: the association events */
        assert(!assoc || (mode >= 22 && (uint8_t)input[11] == 0xeb && (uint8_t)input[12] == 0x1a &&
            (uint8_t)input[13] == 0x01 && (uint8_t)input[16] == 0x40));
        for (unsigned b = 0; b < 16; b++) assert(b == 8 || !input[11 + b] || (assoc && (b <= 2 || b == 5)));
        memcpy(mask18, input + 11, 16);
    } else if (cmd == 20 || cmd == 22) {             /* mode 23: WLC_SET_INFRA 1, WLC_SET_AUTH 0 */
        uint32_t v; memcpy(&v, input, 4);
        assert(mode >= 23 && length == 4 && v == (cmd == 20 ? 1u : 0u) && !j23_link);
    } else if (cmd == 263 && (!strcmp(input, "wsec") || !strcmp(input, "wpa_auth") || !strcmp(input, "mfp"))) {
        uint32_t v; const unsigned n = (unsigned)strlen(input) + 1; memcpy(&v, input + n, 4);
        assert(mode >= 23 && length == n + 4 && !j23_link &&
            v == (!strcmp(input, "wsec") ? 4u : !strcmp(input, "wpa_auth") ? 0x80u : 0u));
    } else if (cmd == 263 && !strcmp(input, "roam_off")) {    /* round 116: the firmware does not move by itself */
        uint32_t v; memcpy(&v, input + strlen(input) + 1, 4);
        assert(mode >= 23 && length == strlen(input) + 5 && v == 1 && !j23_link);
        roam_off_set++;
    } else if (cmd == 263 && !strcmp(input, "assoc_listen")) {        /* round 171 */
        uint32_t v; memcpy(&v, input + strlen(input) + 1, 4);
        assert(mode >= 23 && length == strlen(input) + 5 && v == 10 && !j23_link);
    } else if (cmd == 75 || cmd == 77) {             /* round 171: the network's beacons, asked before some are left out */
        static uint32_t beacons171[2] = { 100, 1 };
        assert(net_up && length == 4 && pm148 == 2 && !apart171);
        data = &beacons171[cmd == 77]; resp = 4;
    } else if (cmd == 263 && !strncmp(input, "bcn_li_", 7)) {
        uint32_t v; const unsigned n = (unsigned)strlen(input) + 1; memcpy(&v, input + n, 4);
        assert(net_up && length == n + 4 && chip164 == AWAKE164);
        if (!strcmp(input + 7, "dtim")) { assert(v == (apart171 ? 0u : 3u) && (v ? pm148 == 2 && !lit148 : 1)); apart171 = v; skips171++; }
        else { assert(v == !apart171); every171 = v; }
    } else if (cmd == 263 && !strncmp(input, "arp", 3)) {        /* round 171: the chip answers for the phone's address; every third link it will not */
        const unsigned n = (unsigned)strlen(input) + 1; uint32_t v = 0; if (length == n + 4) memcpy(&v, input + n, 4);
        assert(nap164 && net_up && chip164 == AWAKE164 && (length == n + 4 || (length == n && !strcmp(input, "arp_hostip_clear"))));
        if (!strcmp(input, "arp_hostip_clear")) { assert(arp171 == 0 && !lit148); arp171 = 1; }
        else if (!strcmp(input, "arp_hostip")) { assert(arp171 == 1 && input[n] == (char)192 && input[n + 1] == 0 && input[n + 2] == 2 && input[n + 3] == 7); arp171 = 2; }
        else if (!strcmp(input, "arp_ol")) { assert(arp171 == 2 && v == 0x19); arp171 = 3; if (nap164 == 2) { status = -23; arp171 = 9; } }
        else { assert(!strcmp(input, "arpoe") && (v ? arp171 == 3 && v == 1 : arp171 == 4 || arp171 == 9)); if (v) arp171 = 4; else if (arp171 == 4) arp171 = 0; arps171 += v; }
    } else if (cmd == 263 && !strcmp(input, "mkeep_alive")) {   /* and what else it is told once a link */
        static const uint8_t alive[11] = { 1, 0, 11, 0, 0x30, 0x75, 0, 0, 0, 0, 0 };
        assert(net_up && length == 12 + 11 && !memcmp(input + 12, alive, 11)); manners171++;
    } else if (cmd == 33 || cmd == 218) {
        static uint32_t was[2] = { 7, 0 }; assert(net_up && length == 4); data = &was[cmd == 218]; resp = 4;
    } else if (cmd == 34 || cmd == 219) {
        uint32_t v; memcpy(&v, input, 4); assert(net_up && length == 4 && v == (cmd == 34 ? 12u : 1u) && !(cmd == 219 && bt164)); manners171++;
    } else if (cmd == 262 && (!strcmp(input, "lpc") || !strcmp(input, "txbf") || !strcmp(input, "vht_features"))) {
        static const uint32_t none; assert(net_up); if (input[0] == 'l') status = -23; else { data = &none; resp = 4; }
    } else if (cmd == 262 && !strcmp(input, "phy_rssi_ant")) {      /* round 175: wl_rssi_ant_t */
        static uint8_t ants[16];
        assert(r144 == 7 && signal144 == 1 && net_up && length == 32);
        asked175++;
        memset(ants, 0, sizeof(ants)); ants[0] = 1; ants[4] = 2;
        ants[8] = (uint8_t)rssi144; ants[9] = (uint8_t)(rssi144 - 3);
        if (whole175) status = -23;
        else data = ants, resp = 16;
    } else if (cmd == 262 && !strcmp(input, "pwrstats")) {
        assert(net_up && length == 512 && lit148 && input[9] == 1 && !input[10] && input[11] == 6 && !input[12]);
        accounts171++; status = -23;
    } else if (cmd == 263 && !strcmp(input, "allmulti")) {
        uint32_t v; memcpy(&v, input + strlen(input) + 1, 4);
        assert(mode >= 25 && v == 1 && j23_keys == 2 && !j23_allmulti++);
    } else if (cmd == 263 && !strncmp(input, "pkt_filter_", 11)) {      /* round 164: what may wake the chip */
        const uint8_t *v = (const uint8_t *)input + strlen(input) + 1;
        const unsigned bytes = length - (unsigned)strlen(input) - 1, n = v[0] - 164u;
        assert(nap164 && net_up && chip164 == AWAKE164);
        if (!strcmp(input + 11, "enable") && n == 1) assert(!v[4] || arp171 == 9);      /* not needed where the chip answers, needed where it does not */
        if (!strcmp(input + 11, "mode")) { assert(bytes == 4 && v[0] == 1 && !added164); }
        else if (!strcmp(input + 11, "add")) { assert(n < 3 && !(added164 >> n & 1) && bytes == 20u + 2u * v[16]); added164 |= 1u << n; }
        else {
            assert(!strcmp(input + 11, "enable") && bytes == 8 && n < 3 && added164 == 7 && v[4] < 2);
            filters164 = v[4] ? filters164 | 1u << n : filters164 & ~(1u << n);
        }
    } else if (cmd == 262 && !strcmp(input, "dump")) {
        /* round 105: the firmware's own text; an address and the name must be held back */
        static const char text[] = "pool shared: len 64 avail 60\npool rxlfrag: len 225 avail 0\n"
            "peer 00:11:22:aa:bb:01 rx 4\nbss ModelNet up\n";
        assert(mode >= 24 && length == 2048);
        if (!strcmp(input + 5, "pktpool")) {
            data = text; resp = (unsigned)sizeof(text);
        } else {
            status = -23;
        }
    } else if (cmd == 263 && !strcmp(input, "wpaie")) {
        assert(mode >= 23 && length == 28 && !memcmp(input + 6, j23_rsn, 22));
    } else if (cmd == 127 || cmd == 135 || cmd == 12) {      /* round 144: the signal, the noise, the speed */
        static const uint8_t none[12];
        static uint32_t said;
        assert(r144 == 7 && signal144 && net_up && length == (cmd == 127 ? 12 : 4) && !memcmp(input, none, length));
        asked144[cmd == 127 ? 0 : cmd == 135 ? 1 : 2]++;
        said = cmd == 127 ? (uint32_t)rssi144 : cmd == 135 ? (uint32_t)-91 : 866;
        data = &said; resp = cmd == 127 ? 12 : 4; answer = signal144 == 1;
        static uint8_t whole[12];
        memset(whole, 0, sizeof(whole)); memcpy(whole, &said, 4); data = whole;
    } else if (cmd == 86) {                          /* round 115: WLC_SET_PM 0 */
        uint32_t v; memcpy(&v, input, 4);
        assert(mode >= 26 && length == 4 && j23_keys == 2);
        if (v || pm148) {                            /* round 148: asleep in the dark after ten quiet seconds, awake at once */
            const unsigned dark_ms = (unsigned)((now_us - since144) / 1000);
            assert((r144 == 3 || r144 == 8) && net_up && v == (pm148 ? 0 : 2) && !lit148 == !!v && (!v || (dark_ms >= 9990 && dark_ms < 12000)));
            pm148 = v; pm148_n++;
            /* the whole chip asks to sleep deeper, twice, and says once that it is back: no answer, nothing else */
            for (unsigned i = 0; v && i < 3; i++) d2h13((const uint32_t[6]){ 0x24u, 0, 0, i < 2 ? 2 : 4, 0, 0 });
        } else {
            j26_pm++;
        }
    } else if (cmd == 26) {                          /* mode 23: WLC_SET_SSID, the join */
        uint32_t n, count; memcpy(&n, input, 4); memcpy(&count, input + 44, 4);
        assert(mode >= 23 && length == 52 && n == 8 && !memcmp(input + 4, "ModelNet", 8) && !j23_link);
        j26_joins++;
        assert(count == (mode >= 26 && (j26_lost1 || j26_gone) && j26_joins == 2 ? 0u : 1u));
        unsigned best = 0;
        for (unsigned k = 1; k < 5; k++) {
            const unsigned ch = scan18[k].channel, bch = scan18[best].channel;
            const int ok = band23 == 5 ? ch > 14 : band23 == 2 ? ch <= 14 : 1;
            const int bok = band23 == 5 ? bch > 14 : band23 == 2 ? bch <= 14 : 1;
            if ((ok && !bok) || (ok == bok && scan18[k].rssi > scan18[best].rssi)) best = k;
        }
        assert(!memcmp(input + 36, scan18[best].bssid, 6) && (unsigned)((uint8_t)input[48] | (uint8_t)input[49] << 8) ==
            (count ? scan18[best].chanspec : 0u));
        memcpy(j23_aa, scan18[best].bssid, 6);
        j23_link = j26_lost1 && j26_joins == 1 ? 5 : 2;        /* events after the completion */
    } else if (cmd == 263 && !strcmp(input, "wsec_key")) {
        const uint8_t *k = (const uint8_t *)input + 9;
        uint32_t index, len, algo, flags, init, hi; uint16_t lo;
        memcpy(&index, k, 4); memcpy(&len, k + 4, 4); memcpy(&algo, k + 112, 4); memcpy(&flags, k + 116, 4);
        memcpy(&init, k + 132, 4); memcpy(&hi, k + 140, 4); memcpy(&lo, k + 144, 2);
        assert(mode >= 23 && length == 173 && j23_msg == 4 && len == 16 && algo == 4);
        if (r144 == 4 && j23_keys >= 2) {       /* round 144: each key set once, the pairwise one after message 4 */
            keys144++;
            if (keys144 == 2) {
                assert(pair144 == 3 && index == 0 && flags == 2 && !init && !memcmp(k + 8, j23_ptk + 32, 16) &&
                    !memcmp(k + 156, j23_aa, 6));
                pair144 = 4;
            } else {
                assert((keys144 == 1 && index == 2 && !memcmp(k + 8, j23_gtk2, 16)) ||
                    (keys144 == 3 && index == 1 && !memcmp(k + 8, j23_gtk, 16) && pair144 == 6));
                assert(!flags && init == 1 && lo == 5 && !hi && j23_rekey == 2);
            }
        }
        else if (j23_keys == 0) assert(index == 0 && flags == 2 && !memcmp(k + 8, j23_ptk + 32, 16) && !memcmp(k + 156, j23_aa, 6));
        else if (j23_keys == 1) assert(index == 1 && !flags && !memcmp(k + 8, j23_gtk, 16) && init == 1 && lo == 5 && !hi);
        else assert(mode >= 25 && j23_keys == 2 && j23_rekey == 2 && index == 2 && !flags && !memcmp(k + 8, j23_gtk2, 16) &&
            init == 1 && lo == 5 && !hi);       /* round 110: the renewed group key */
        j23_keys++;
    } else if (cmd == 52) {                          /* mode 23: WLC_DISASSOC, reason 3 */
        uint32_t v; memcpy(&v, input, 4);
        assert(mode >= 23 && length == 12 && v == 3 && !memcmp(input + 4, j23_aa, 6) && j23_link == 1);
        j23_link = 3;
    } else if (cmd == 50) {                          /* WLC_SCAN: a scan made on the link called off, the way DHD does */
        const uint8_t *q = (const uint8_t *)input;
        assert(mode >= 26 && air150 && net_up && length == 76 && q[0] == 2 && !q[1] && q[2] == 76 && !q[3]);
        for (unsigned b = 40; b < 46; b++) assert(q[b] == 0xff);
        assert(q[68] == 1 && !q[69] && !q[70] && !q[71] && q[72] == 0xff && q[73] == 0xff && !q[74] && !q[75]);
        assert(!air_called_off++ && escan18 && scan18_next == 5);
        if (air150 != 4) { host13_fault = 0; air_final = 4; start_scan = 2; }  /* (4: not even then) */
    } else if (cmd == 262 && (!strcmp(input, "wsec") || !strcmp(input, "wpa_auth"))) {
        static const uint32_t none = 0;
        assert(mode >= 22 && length == 32); data = &none; resp = 4;
    } else if (cmd == 263 && !strcmp(input, "escan")) {
        const uint8_t *q = (const uint8_t *)input + 6;
        const unsigned v2 = host13_fault != 16, ssid = v2 ? 12 : 8, times = v2 ? 60 : 52;
        uint32_t version, nprobes, active, passive, home, channels;
        memcpy(&version, q, 4); memcpy(&nprobes, q + times, 4); memcpy(&active, q + times + 4, 4);
        memcpy(&passive, q + times + 8, 4); memcpy(&home, q + times + 12, 4); memcpy(&channels, q + times + 16, 4);
        /* round 134: a list of channels after the parameters, in whole words; none is every channel */
        const unsigned listed = channels & 0xffffu, list_at = v2 ? 80 : 72, list_bytes = (2 * listed + 3) & ~3u;
        assert(!(channels >> 16) && listed <= 32);
        /* mode 20: the second pass starts after the first one's final event */
        assert(mode >= 18 && length == (v2 ? 86u : 78u) + list_bytes && (mask18[8] & 0x20) &&
            (!escan18 || (mode >= 20 && scan18_next == 6)));
        const unsigned join135 = listed && on135 && q[ssid];    /* round 135: a list and a name: a join's first pass */
        if (join135) {
            assert(mode >= 26 && sta_started && listed == 1 && (unsigned)(q[list_at] | q[list_at + 1] << 8) == plan134[2]);
            assert(!q[list_at + 2] && !q[list_at + 3] && active == 100);
            on135_listed++;
        } else if (listed) {
            /* round 177: a list that only listens, on a link in the first five minutes, is gone through three times */
            const unsigned times177 = air150 && air_begun_n ? 3 : 1;
            assert(mode >= 26 && sta_started && listed == plan134_n * times177);
            for (unsigned c = 0; c < listed; c++)
                assert((unsigned)(q[list_at + 2 * c] | q[list_at + 2 * c + 1] << 8) == plan134[c % plan134_n]);
            for (unsigned b = list_at + 2 * listed; b < list_at + list_bytes; b++) assert(!q[b]);
            assert(active == (plan134_dwell ? plan134_dwell : UINT32_MAX));
            plan134_listed++;
        } else {
            assert(active == UINT32_MAX);
            if (mode >= 26 && sta_started) plan134_whole++;
        }
        plan134_now_silent = join135 ? on135 == 2 : listed && plan134_silent;
        assert(version == (v2 ? 2u : 1u) && q[4] == 1 && !q[5] && q[6] == 0x18 && q[7] == 0x53);
        if (v2) assert(q[8] == 2 && !q[9] && q[10] == 76 && !q[11]);  /* wl_scan_params_v2_t version, length */
        /* mode 23: the fourth escan names it; mode 26: a join's directed pass names the network iOS asked for */
        const unsigned directed = mode >= 26 ? q[ssid] != 0 : mode >= 23 && escans18 == 3;
        /* round 144: each scan iOS asks for starts with all four event buffers in the chip's hands, whatever took
         * one before it (WLC_UP's event was read by its command's wait and its buffer never given back) */
        if (mode >= 26 && sta_started) assert(nev18 == 4);
        if (directed) {
            assert(q[ssid] == 8 && !q[ssid + 1] && !q[ssid + 2] && !q[ssid + 3] &&
                !memcmp(q + ssid + 4, mode >= 26 && !r134 && !join135 ? "OtherNet" : "ModelNet", 8));
            for (unsigned b = ssid + 12; b < ssid + 36; b++) assert(!q[b]);
        } else {
            for (unsigned b = ssid; b < ssid + 36; b++) assert(!q[b]);    /* no SSID */
        }
        scan18_directed = directed;
        for (unsigned b = ssid + 36; b < ssid + 42; b++) assert(q[b] == 0xff);     /* the broadcast BSSID */
        assert(q[ssid + 42] == 2);                                    /* any BSS type */
        /* mode 21: the third escan is active; round 135, mode 26 without b2l_wifi_slow: the bring-up has one pass,
         * the passive one, and every scan after it is iOS's (active in this model) */
        const unsigned want_passive = air150 && listed ? 1 : mode >= 26 && slow135 != 1 ? !sta_started : !(mode >= 21 && escans18 >= 2);
        if (v2) assert(!q[55] && q[56] == want_passive && !q[57] && !q[58] && !q[59]);  /* pad, scan type (a word) */
        else assert(q[51] == want_passive);                           /* scan type (a byte) */
        assert(nprobes == UINT32_MAX && passive == 110 && home == UINT32_MAX);
        /* (what a list left in the parameters is gone with it: nothing after them but the list itself) */
        for (unsigned b = list_at + list_bytes; b < list_at + 64 + 8; b++) assert(!q[b]);
        /* mode 20: a second pass, 21: an active one, 23: a directed one when the network was not heard */
        assert(escans18 < (mode >= 26 ? (r144 ? 20u : r134 ? 12u : 8u) : mode >= 23 && (j23_fault == 4 || j23_fault == 5) ? 5u :
            mode >= 21 ? 4u : mode >= 20 ? 3u : 2u));
        escans18++;
        console18("000001.500 wl0: escan from 00:90:4c:c5:12:38\n");
        if (host13_fault == 12) status = -2;
        else if (listed && plan134_refuse) status = -23;        /* round 134: BCME_UNSUPPORTED for a list */
        else if (host13_fault == 18 || (host13_fault == 17 && escans18 == 1) ||
            (mode >= 19 && (!clm19_loaded || (host13_fault == 20 && !country19))))
            status = -26;   /* BCME_EPERM */
        else start_scan = 1;
    } else {
        printf("model: unexpected ioctl %u %s in mode %u\n", cmd, iovar_name(cmd, input), mode);
        assert(0);
    }
    if (!answer) {
        if (cmd == 127) { tcm11[(0x2f0710 - 0x170000) / 4] = w; h2d_seen13 = end; }     /* (taken, and nothing said) */
        return;
    }
    tcm11[(0x2f0710 - 0x170000) / 4] = w;
    h2d_seen13 = end;
    assert(nposted15);
    const unsigned id = posted15[--nposted15];  /* the newest posted buffer, as the chip did */
    const uint32_t ack[6] = { 0x0au, 0xfffe, 0x00020000u, 0, 0, 0 };
    const uint32_t cpl[6] = { 0x0cu, id, 0x00020000u | (uint16_t)status, resp | (item - 7) << 16, cmd, 0 };
    d2h13(ack); d2h13(cpl);
    if (resp) {
        memcpy(host_dram + buffer13(id), data, resp); memset(host_dev + buffer13(id), 1, resp);
    }
    if (cmd == 2) {
        /* one event in event buffer id 4: ether header (the chip's address),
         * bcmeth header, then wl_event_msg_t with type 54, status 0 */
        uint8_t packet[48] = { 0 };
        memcpy(packet, firmware_chip_mac, 6); memcpy(packet + 6, firmware_chip_mac, 6);
        packet[24 + 7] = 54;
        assert(nev18);
        const unsigned eid = ev18[--nev18];
        memcpy(host_dram + buffer13(eid), packet, sizeof(packet)); memset(host_dev + buffer13(eid), 1, sizeof(packet));
        const uint32_t event[6] = { 0x0eu, eid, 0x00020000u, 48, 0, 0 };
        d2h13(event);
    }
    if (start_scan) {
        escan18 = 1;
        if (start_scan == 1) scan18_next = 0;       /* (2: only its last event is left) */
        scan18_deliver();
    }
    if (on182) cell182_after(cmd, input, status);
    if (j23_link == 2) { j23_link = 1; ev23(0, 0, 0, 0); ev23(16, 0, 0, 1); }    /* SET_SSID, LINK up */
    if (j23_link == 5) { j23_link = 0; ev23(0, 3, 0, 0); }      /* SET_SSID: no such network */
    if (j23_link == 3) { j23_link = j26_gone == 2 ? 0 : 4; j23_left = 1; ev23(16, 0, 0, 0); }       /* LINK down */
}
/* ---- mode 23: the access point ---- */
static void ev23(unsigned type, unsigned status, unsigned reason, unsigned flags) {
    uint8_t packet[72] = { 0 };
    memcpy(packet, firmware_chip_mac, 6); memcpy(packet + 6, firmware_chip_mac, 6);
    uint8_t *m = packet + 24;
    m[2] = (uint8_t)(flags >> 8); m[3] = (uint8_t)flags; m[7] = (uint8_t)type; m[11] = (uint8_t)status;
    m[15] = (uint8_t)reason;
    assert(nev18);
    const unsigned eid = ev18[--nev18];
    memcpy(host_dram + buffer13(eid), packet, sizeof(packet)); memset(host_dev + buffer13(eid), 1, sizeof(packet));
    const uint32_t event[6] = { 0x0eu, eid, 0x00020000u, sizeof(packet), 0, 0 };
    d2h13(event);
}
/* Round 115: the D2H sync: the epoch counts the ring's items from 1, modulo 253, and the words XOR to 0. */
static void whole23(uint8_t *c, unsigned size, unsigned *items) {
    uint32_t x = 0, w;
    c[3] = (uint8_t)((1 + (*items)++) % 253);
    for (unsigned i = 0; i < size; i += 4) { memcpy(&w, c + i, 4); x ^= w; }
    memcpy(c + size - 4, &x, 4);
}
static void rx23(const uint8_t *frame, unsigned len) {
    assert(nrx23_free && len <= 2048);
    const unsigned id = rx23_free[0];
    memmove(rx23_free, rx23_free + 1, --nrx23_free * sizeof(rx23_free[0]));
    const unsigned k = id - 0x100;
    if (j23_nocmplt) {
        /* boot 108's shape: a receive status at bytes 12 to 40, the frame's type at byte 94, no completion */
        assert(mode >= 24);
        for (unsigned i = 12; i < 40; i++) host_dram[RX_BASE + 2048 * k + i] = (uint8_t)(0x10 + i);
        memset(host_dev + RX_BASE + 2048 * k + 12, 1, 28);
        memcpy(host_dram + RX_BASE + 2048 * k + 82, frame, len); memset(host_dev + RX_BASE + 2048 * k + 82, 1, len);
        return;
    }
    memcpy(host_dram + RX_BASE + 2048 * k, frame, len); memset(host_dev + RX_BASE + 2048 * k, 1, len);
    uint8_t c[40] = { 0 };
    c[0] = 0x12; memcpy(c + 4, &id, 4); c[14] = (uint8_t)len; c[15] = (uint8_t)(len >> 8);
    whole23(c, 40, &j26_rx_items);
    memcpy(host_dram + 0xc000 + 40 * j23_rx_w, c, 40); memset(host_dev + 0xc000 + 40 * j23_rx_w, 1, 40);
    j23_rx_w = (j23_rx_w + 1) % 512;
    tcm11[(0x2f0728 - 0x170000) / 4] = j23_rx_w;
}
static void tx23_status(uint32_t pktid) {
    uint8_t c[24] = { 0 };
    c[0] = 0x10; memcpy(c + 4, &pktid, 4);
    whole23(c, 24, &j26_tx_items);
    if (j26_torn) { j26_torn = 0; c[23] ^= 0x80; }      /* one item that never comes whole */
    memcpy(host_dram + 0x6000 + 24 * j23_tx_cw, c, 24); memset(host_dev + 0x6000 + 24 * j23_tx_cw, 1, 24);
    j23_tx_cw = (j23_tx_cw + 1) % 1024;
    tcm11[(0x2f0724 - 0x170000) / 4] = j23_tx_cw;
}
static void ptk23(void) {
    uint8_t data[76];
    const int a = memcmp(j23_aa, j23_spa, 6) < 0, n = memcmp(j23_anonce, j23_snonce, 32) < 0;
    memcpy(data, a ? j23_aa : j23_spa, 6); memcpy(data + 6, a ? j23_spa : j23_aa, 6);
    memcpy(data + 12, n ? j23_anonce : j23_snonce, 32); memcpy(data + 44, n ? j23_snonce : j23_anonce, 32);
    b2l_prf_sha1(j23_pmk, 32, "Pairwise key expansion", data, 76, j23_ptk, 48);
}
static void mic23(uint8_t *frame, unsigned len, uint8_t out[16]) {
    uint8_t copy[256], mac[20];
    assert(len <= sizeof(copy));
    memcpy(copy, frame, len); memset(copy + 81, 0, 16);
    const uint8_t *parts[1] = { copy }; const size_t lens[1] = { len };
    b2l_hmac_sha1(j23_ptk, 16, parts, lens, 1, mac); memcpy(out, mac, 16);
}
/* An EAPOL-Key frame from the access point to the station. */
static void eapol23(unsigned info, unsigned replay, const uint8_t *data, unsigned data_len, int with_mic) {
    uint8_t f[14 + 4 + 95 + 64] = { 0 };
    memcpy(f, j23_spa, 6); memcpy(f + 6, j23_aa, 6); f[12] = 0x88; f[13] = 0x8e;
    uint8_t *e = f + 14;
    e[0] = 2; e[1] = 3; e[3] = (uint8_t)(95 + data_len); e[4] = 2; e[5] = (uint8_t)(info >> 8); e[6] = (uint8_t)info;
    e[8] = 16; e[16] = (uint8_t)replay; memcpy(e + 17, j23_anonce, 32); e[65] = 5;      /* the group key's RSC */
    e[98] = (uint8_t)data_len; memcpy(e + 99, data, data_len);
    if (with_mic) { mic23(e, 4 + 95 + data_len, e + 81); if (j23_fault == 1) e[81] ^= 1; }
    rx23(f, 14 + 4 + 95 + data_len);
}
static void flowcreate23(const uint8_t *b) {
    uint32_t request, low, high;
    memcpy(&request, b + 4, 4); memcpy(&low, b + 32, 4); memcpy(&high, b + 36, 4);
    assert(mode >= 23 && j23_link == 1 && !j23_flow && request == 0x300 && !memcmp(b + 8, j23_aa, 6));
    assert(b[20] == (mode >= 26 ? 0 : 7) && !b[21] && (b[22] | b[23] << 8) == 2 && (b[28] | b[29] << 8) == 64 && (b[30] | b[31] << 8) == 48);
    assert(low == HOST13_PA + 0x28000 && !high && !tcm13(0x2f0708) && !tcm13(0x2f0718));
    memcpy(j23_spa, b + 14, 6);
    j23_flow = 1;
    const uint32_t done[6] = { 0x04u, 0x300u, 0x00020000u, 0, 0, 0 };
    d2h13(done);
    if (j26_gone == 1) { j26_gone = 2; ev23(6, 0, 15, 0); return; }     /* let go before the handshake (reason 15) */
    for (unsigned i = 0; i < 32; i++) j23_anonce[i] = (uint8_t)(0x30 + 7 * i);
    eapol23(0x008a, 1, NULL, 0, 0);                         /* message 1 */
}
static void flowdelete23(const uint8_t *b) {
    uint32_t request;
    memcpy(&request, b + 4, 4);
    assert(mode >= 26 && j23_flow && request == 0x301 && (b[8] | b[9] << 8) == 2 && !b[10] && !b[11]);
    j23_flow = 0;
    j23_tx_r = 0;               /* the ring made again starts at 0 */
    const uint32_t done[6] = { 0x06u, 0x301u, 0x00020000u, 0, 0, 0 };
    d2h13(done);
}
static void message3_144(unsigned replay) {
    /* the group key it carries is the one in use: key id 2 */
    static const uint8_t kde[8] = { 0xdd, 22, 0x00, 0x0f, 0xac, 0x01, 0x02, 0x00 };
    uint8_t plain[48] = { 0 }, wrapped[56];
    memcpy(plain, j23_rsn, 22); memcpy(plain + 22, kde, 8); memcpy(plain + 30, j23_gtk2, 16); plain[46] = 0xdd;
    b2l_aes_wrap(j23_ptk + 16, plain, 6, wrapped);
    eapol23(0x13ca, replay, wrapped, sizeof(wrapped), 1);
}
static void tx23(uint32_t value) {
    const unsigned w = tcm13(0x2f0708);
    tx_db144++;
    if (j26_stuck && j23_keys >= 2) return;             /* the firmware takes no more frames */
    assert(mode >= 23 && j23_flow && value == (0xff000000u | w) && w != j23_tx_r);
    for (; j23_tx_r != w; j23_tx_r = (j23_tx_r + 1) % 64) {
        const uint8_t *t = host_dram + 0x28000 + 48 * j23_tx_r;
        uint32_t pktid, low, high;
        memcpy(&pktid, t + 4, 4); memcpy(&low, t + 32, 4); memcpy(&high, t + 36, 4);
        const unsigned len = t[42] | t[43] << 8, type = (unsigned)(t[20] << 8 | t[21]);
        assert(t[0] == 0x0f && pktid >= 0x400 && t[22] == (mode >= 26 ? 0x01 : 0xe1) && t[23] == 1 && !high && !memcmp(t + 14, j23_spa, 6));
        if (mode >= 25)         /* round 110: 64 buffers of 2 KiB at 0xd0000 */
            assert(low >= HOST13_PA + 0xd0000 && low + len <= HOST13_PA + 0xf0000 && len <= 2048 &&
                (low - HOST13_PA - 0xd0000) % 2048 == 0);
        else
            assert(low >= HOST13_PA + 0x29000 && low + len <= HOST13_PA + 0x2a000 && len <= 1024);
        const uint8_t *p = host_dram + (low - HOST13_PA);
        if (!j26_notx || type == 0x888e) tx23_status(pktid);    /* boot 114: data frames without a completion */
        if (type == 0x888e) {
            assert(!memcmp(t + 8, j23_aa, 6) && p[1] == 3 && p[4] == 2);
            const unsigned info = (unsigned)(p[5] << 8 | p[6]);
            uint8_t frame[256], mic[16];
            memcpy(frame, p, len);
            if (r144 == 4 && j23_msg == 4 && info == 0x010a && pair144 == 0) {
                /* what the station says to somebody who does not know the network's key: nothing that counts */
                assert(len == 121 && p[16] == 0x40);
            } else if (r144 == 4 && j23_msg == 4 && info == 0x010a) {
                assert(pair144 == 1 && len == 121 && p[16] == 4 && p[98] == 22 && !memcmp(p + 99, j23_rsn, 22));
                assert(memcmp(j23_snonce, p + 17, 32));     /* a nonce of its own */
                memcpy(j23_snonce, p + 17, 32);
                ptk23();
                mic23(frame, len, mic);
                assert(!memcmp(mic, p + 81, 16));
                pair144 = 2;
                message3_144(5);
            } else if (r144 == 4 && info == 0x030a && pair144) {
                assert((pair144 == 2 && p[16] == 5) || (pair144 == 4 && p[16] == 6));
                assert(len == 99);
                mic23(frame, len, mic);
                assert(!memcmp(mic, p + 81, 16));
                pair144++;                                  /* 3: the new key is due; 5: message 4 a second time */
            } else if (r144 == 4 && info == 0x0302 && pair144) {
                assert((pair144 == 6 || pair144 == 7) && j23_rekey == 1 && len == 99 && p[16] == pair144 + 1);
                mic23(frame, len, mic);
                assert(!memcmp(mic, p + 81, 16));
                j23_rekey = 2;
            } else if (info == 0x010a) {                           /* message 2 */
                assert(j23_msg == 0 && len == 121 && p[16] == 1 && p[98] == 22 && !memcmp(p + 99, j23_rsn, 22));
                memcpy(j23_snonce, p + 17, 32);
                ptk23();
                mic23(frame, len, mic);
                assert(!memcmp(mic, p + 81, 16));           /* the station knows the passphrase */
                j23_msg = 2;
                uint8_t plain[48] = { 0 }, wrapped[56];
                memcpy(plain, j23_rsn, 22);
                static const uint8_t kde[8] = { 0xdd, 22, 0x00, 0x0f, 0xac, 0x01, 0x01, 0x00 };
                memcpy(plain + 22, kde, 8); memcpy(plain + 30, j23_gtk, 16); plain[46] = 0xdd;
                b2l_aes_wrap(j23_ptk + 16, plain, 6, wrapped);
                eapol23(0x13ca, 2, wrapped, sizeof(wrapped), 1);   /* message 3 */
            } else if (info == 0x0302) {                    /* round 110: group key message 2 */
                assert(mode >= 25 && j23_msg == 4 && j23_rekey == 1 && len == 99 && p[16] == 3);
                mic23(frame, len, mic);
                assert(!memcmp(mic, p + 81, 16));
                j23_rekey = 2;
            } else if (info == 0x030a) {                    /* message 4 */
                assert(j23_msg == 2 && len == 99 && p[16] == 2);
                mic23(frame, len, mic);
                assert(!memcmp(mic, p + 81, 16));
                j23_msg = 4;
            } else {
                assert(0);
            }
            continue;
        }
        if (mode >= 25) {
            /* round 110: en0's frame, the stub's ARP request (broadcast, who-has) */
            assert(type == 0x0806 && j23_keys >= 2 && len == 28 && p[0] == 0 && p[1] == 1 && p[7] == 1);
            assert(pair144 != 3);       /* round 144: none between message 4 and the new pairwise key */
            for (unsigned i = 0; i < 6; i++) assert(t[8 + i] == 0xff);
            j23_arp++;
            assert(!j26_burst || p[27] == (uint8_t)(j23_arp - 1));      /* in order, none twice */
            continue;
        }
        /* A DHCP discover once the keys are in: answered with an offer. */
        assert(type == 0x0800 && j23_keys == 2 && len == 277);
        for (unsigned i = 0; i < 6; i++) assert(t[8 + i] == 0xff);
        const uint8_t *b = p + 28;
        assert(p[0] == 0x45 && p[9] == 17 && p[16] == 0xff && p[19] == 0xff && p[21] == 68 && p[23] == 67);
        assert(b[0] == 1 && b[1] == 1 && b[2] == 6 && b[10] == 0x80 && !memcmp(b + 28, j23_spa, 6));
        assert(b[236] == 0x63 && b[237] == 0x82 && b[238] == 0x53 && b[239] == 0x63 && b[240] == 53 && b[242] == 1);
        uint8_t o[14 + 20 + 8 + 248] = { 0 };
        memset(o, 0xff, 6); memcpy(o + 6, j23_aa, 6); o[12] = 0x08;
        uint8_t *ip = o + 14, *udp = ip + 20, *r = udp + 8;
        ip[0] = 0x45; ip[2] = (20 + 8 + 248) >> 8; ip[3] = (20 + 8 + 248) & 0xff; ip[8] = 64; ip[9] = 17; ip[12] = 192; ip[13] = 168; ip[15] = 1;
        memset(ip + 16, 0xff, 4);
        udp[1] = 67; udp[3] = 68; udp[4] = (8 + 248) >> 8; udp[5] = (8 + 248) & 0xff;
        r[0] = 2; r[1] = 1; r[2] = 6; memcpy(r + 4, b + 4, 4); r[16] = 192; r[17] = 168; r[19] = 50;
        memcpy(r + 28, j23_spa, 6); r[236] = 0x63; r[237] = 0x82; r[238] = 0x53; r[239] = 0x63;
        static const uint8_t options[8] = { 53, 1, 2, 54, 4, 192, 168, 0 };
        memcpy(r + 240, options, 8);    /* the server option runs past: the parser stops at the frame's end */
        rx23(o, sizeof(o));
        j23_offers++;
    }
    tcm11[(0x2f0718 - 0x170000) / 4] = w;
}
/* Round 110: the network renews its group key (group key message 1, key id 2, wrapped with the KEK). */
static void rekey23(void) {
    static const uint8_t kde[8] = { 0xdd, 22, 0x00, 0x0f, 0xac, 0x01, 0x02, 0x00 };
    uint8_t plain[24], wrapped[32];
    memcpy(plain, kde, 8); memcpy(plain + 8, j23_gtk2, 16);
    b2l_aes_wrap(j23_ptk + 16, plain, 3, wrapped);
    j23_rekey = 1;
    eapol23(0x1382, 3, wrapped, sizeof(wrapped), 1);
}
/* bsd/net/b2l_net.c's calls, the round 110 scenario: en0 sends an ARP request, the network sends one frame for en0,
 * renews its group key, then lets the station go. */
int b2l_net_attach(const uint8_t address[6]) {
    if (mode >= 26) {   /* en0 is there from the start (b2l_net_attach_wireless): the same one */
        assert(net_wireless && net_attached == 1 && j23_keys == 2 && j23_allmulti && !memcmp(address, net_mac, 6));
        return 0;
    }
    assert(mode >= 25 && j23_keys == 2 && j23_allmulti && roam_off_set && !net_attached++);
    memcpy(net_mac, address, 6);
    return 0;
}
void b2l_net_link(int up) { assert(net_attached && !up == !!net_up); net_up = (unsigned)up; }
void b2l_net_input(const uint8_t *frame, unsigned length) {
    const unsigned to = r144 == 8 ? 6 : 0;      /* (there two may come together, one for this phone and one for all) */
    assert(net_up && length == sizeof(net_frame23) && !memcmp(frame + to, net_frame23 + to, length - to));
    net_inputs++;
}
static uint64_t burst_end_us;
/* Round 144: asked once in each pass of the service loop, so the script of a served link is here. */
static void frame144(int group) {
    memset(net_frame23, 0, sizeof(net_frame23));
    memcpy(net_frame23, j23_spa, 6); if (group) memset(net_frame23, 0xff, 6);
    memcpy(net_frame23 + 6, j23_aa, 6); net_frame23[12] = 0x08;
    net_frame23[14] = 0x45; net_frame23[17] = 36; net_frame23[22] = 64; net_frame23[23] = 17;
    rx23(net_frame23, sizeof(net_frame23));
}
static void pass144(void) {
    const unsigned pass = ++step144;
    if (r144 == 1 || r144 == 2) {
        if (pass == 10) { reads144 = writes144 = moves144 = tx_db144 = 0; }
        if (r144 == 2 && pass == 10) { j23_arp = 0; j26_burst = 1200; net_dequeues = 0; }
        /* (frames both ways, more than the completion rings hold: they wrap within a look) */
        if (r144 == 2 && pass >= 10 && pass < 110) for (unsigned i = 0; i < 10; i++) frame144(0);
        if (pass != 110) return;
        if (r144 == 1) {
            printf("  a look at a link where nothing moves: %u.%02u register reads, %u.%02u writes, %u window moves in 100\n",
                reads144 / 100, reads144 % 100, writes144 / 100, writes144 % 100, moves144);
            /* two guards and three indices, no window moved, the read index not written again */
            assert(heavy144 ? moves144 == 200 && reads144 / 100 > 300 : !moves144 && reads144 / 100 <= 20);
        } else {
            printf("  1200 frames of en0 sent with %u doorbells, %u window moves while 1000 came in; %u register reads, %u writes in 100 passes\n",
                tx_db144, moves144, reads144, writes144);
            assert(j23_arp == 1200 && net_inputs == 1000 && (heavy144 ? tx_db144 == 1200 : tx_db144 <= 30 && reads144 <= 100 * 45));
            j26_burst = 0;
        }
        ev23(6, 0, 3, 0);
    } else if (r144 == 6) {
        if (pass == 30) frame144(0);            /* its completion's read index does not reach the chip */
        assert(pass < 40);
    } else if (r144 == 3) {
        /* the display off: a frame for everybody each second for a minute, then one for this phone */
        if (pass == 1) since144 = now_us;
        const unsigned s = (unsigned)((now_us - since144) / 1000000);
        if (quick144 < s && s <= 60) { quick144 = s; frame144(1); if (s == 1) mark144 = pass; }
        if (s == 61 && quick144 == 60) {
            printf("  the display off, a frame for everybody each second: %u passes in 60 s\n", pass - mark144);
            assert(net_inputs == 60 && pass - mark144 < 1800);
            quick144 = 61; since144 = now_us - 61000000; frame144(0); mark144 = pass;
        }
        if (s == 62 && quick144 == 61) {        /* after it a hundred quick looks, as with the display lit */
            assert(net_inputs == 61 && pass - mark144 >= 100 && pass - mark144 < 130 && pm148 == 2);
            quick144 = 62; lit148 = 1; mark144 = pass;
        }
        if (quick144 == 62 && pass == mark144 + 3) {
            assert(!pm148 && pm148_n == 2 && skips171 == 2 && !apart171 && every171 == 1);      /* (round 171: fewer beacons, and all again) */
            ev23(6, 0, 4, 0);                   /* (nothing heard of us: the sleep may be why; 3 is its own going) */
        }
    } else if (r144 == 8) {
        if (pass == 1) since144 = now_us;
        assert(chip164 == AWAKE164);
        if (lit148 && pass == mark144 + 40) ev23(6, 0, 3, 0);
    } else if (r144 == 7) {
        /* nothing moves but one frame of the network's a second; after half a minute it is heard less */
        if (pass == 1) { since144 = now_us; j23_arp = 0; }
        const unsigned s = (unsigned)((now_us - since144) / 1000000);
        if (quick144 < s && s <= 97) { quick144 = s; if (s % 2) frame144(0); }
        rssi144 = s < 30 ? -57 : -70;
        if (s == 97 && !mark144) { mark144 = 1; ev23(6, 0, 3, 0); }
    } else if (r144 == 4) {
        static const uint8_t kde1[8] = { 0xdd, 22, 0x00, 0x0f, 0xac, 0x01, 0x01, 0x00 };
        uint8_t plain[24], wrapped[32], kept[32];
        switch (pass) {
        case 5:         /* somebody else's message 1: another nonce, a high replay counter, no MIC (it has none) */
            memcpy(kept, j23_anonce, 32);
            memset(j23_anonce, 0x99, 32);
            eapol23(0x008a, 0x40, NULL, 0, 0);
            memcpy(j23_anonce, kept, 32);
            break;
        case 15:        /* the keys in use are as before: the group key is renewed with them */
            assert(!keys144); rekey23();
            break;
        case 25:        /* the network's own: a new nonce, the next replay counter */
            assert(keys144 == 1 && j23_rekey == 2);
            for (unsigned i = 0; i < 32; i++) j23_anonce[i] = (uint8_t)(0x31 + 11 * i);
            pair144 = 1;
            eapol23(0x008a, 4, NULL, 0, 0);
            break;
        case 45:        /* message 4 got lost: message 3 again, a counter higher */
            assert(pair144 == 4 && keys144 == 2); message3_144(6);
            break;
        case 55:        /* and once more as it was, by somebody who heard it */
            assert(pair144 == 5 && keys144 == 2); message3_144(6);
            break;
        case 65:        /* the group key is renewed with the new keys */
        case 70:        /* round 174: and once more, its message 2 lost: answered, the key in use not set again */
            assert(pair144 == (pass == 65 ? 5 : 6) && keys144 == (pass == 65 ? 2 : 3));
            pair144++;
            memcpy(plain, kde1, 8); memcpy(plain + 8, j23_gtk, 16);
            b2l_aes_wrap(j23_ptk + 16, plain, 3, wrapped);
            j23_rekey = 1;
            eapol23(0x1382, pass == 65 ? 7 : 8, wrapped, sizeof(wrapped), 1);
            break;
        case 75:
            assert(keys144 == 3 && j23_rekey == 2 && j23_arp >= 60);
            ev23(6, 0, 3, 0);
            break;
        }
    }
}
/* Round 164: the network goes on while the chip sleeps, and it wakes nobody but by its pin. */
static void time164(void) {
    if (r144 != 8 || !since144 || !net_up) return;
    const unsigned s = (unsigned)((now_us - since144) / 1000000), end = nap164 == 3 ? 60 : 200;
    if (s == second164 || lit148) return;
    second164 = s;
    if (chip164 == TOLD164) return;                     /* (what comes in that moment: nap164 5) */
    if (filters164 != GUARD171 && chip164 == AWAKE164) frame144(1);
    else dropped164++;
    if (s % 25 == 0 || (nap164 == 4 && s > 20 && s % 9 == 0)) {         /* one for this phone */
        if (chip164 == ASLEEP164) { held164++; if (nap164 != 4) alive164[1] |= 0x80; }
        else frame144(0);
    }
    if (s == 40 && nap164 == 6) bt164 = 1;
    if (s == 40 && nap164 == 1) { j26_burst = 1; net_dequeues = 0; }
    if (s >= end && nap164 != 3) { lit148 = 1; mark144 = step144; }
}
/* round 136: whether frames wait (the service loop counts why it left them) */
unsigned b2l_net_waiting(void) {
    if (r144 && chip164 != ASLEEP164) pass144();
    return j26_burst && net_dequeues != j26_burst;
}
/* round 136: the display, for the slower look at an idle link (lit but in round 144's case 3) */
int b2l_fb_display_is_off(void) { return (r144 == 3 || r144 == 8) && !lit148; }
/* round 171: asleep until the pin rises, or something of ours for the chip (tests/test_wake_pins.py runs the real one) */
static unsigned waits171, looks171;
_Bool b2l_wake_pin_wait(unsigned pin, uint32_t ms);
_Bool b2l_wake_pin_wait(unsigned pin, uint32_t ms) {
    assert(pin == 7 && nap164 && (ms == 50 || ms == 1000) && chip164 == ASLEEP164);
    waits171++;
    for (uint32_t past = 0; past < ms; past += 50) {
        delay_for_interval(50, NSEC_PER_MSEC);
        looks171++;
        if (alive164[1] >> 7 & 1u) return 1;
        if (!b2l_fb_display_is_off() || b2l_net_waiting() || bt164) return 0;
    }
    return 0;
}
uint32_t b2l_report_apart(uint32_t seconds) { return seconds; }
int b2l_dark_drew_lately(void) { return 0; }
uint32_t b2l_touched_ms_ago(void) { return 0; }         /* (round 171: somebody uses it; the rule itself: test_wifi_doze.py) */
uint32_t b2l_mfc_encoded_ms_ago(void) { return UINT32_MAX; }
static char country148[3];               /* round 148: what iOS is told the radio runs with */
void b2l_wifi_sta_country(const char country[2]) { assert(mode >= 19); country148[0] = country[0]; country148[1] = country[1]; }
static unsigned air_dequeue(uint8_t *frame);
unsigned b2l_net_dequeue(uint8_t *frame, unsigned room) {
    assert(net_up && room >= 1514 && net_dequeues < 100000);
    if (air150) return air_dequeue(frame);
    if (j26_burst) {
        /* round 115: 200 ARP requests as fast as they are taken, then nothing, then the network lets go */
        if (net_dequeues == j26_burst) {
            if (!j26_stuck && !r144 && now_us > burst_end_us + 2000000) { j26_burst = 0; net_dequeues = 100; ev23(6, 0, 3, 0); }
            return 0;
        }
        uint8_t a[42] = { 0 };
        memset(a, 0xff, 6); memcpy(a + 6, net_mac, 6); a[12] = 0x08; a[13] = 0x06;
        a[15] = 1; a[16] = 0x08; a[18] = 6; a[19] = 4; a[21] = 1; a[41] = (uint8_t)net_dequeues++;
        burst_end_us = now_us;
        memcpy(frame, a, sizeof(a));
        return sizeof(a);
    }
    if (r144 && (r144 != 4 || (net_dequeues++ & 1))) return 0;      /* case 4: a frame of en0 in every pass */
    switch (r144 ? 1 : ++net_dequeues) {
    case 1: {   /* the stack's ARP request: who has (an address), broadcast */
        uint8_t a[42] = { 0 };
        memset(a, 0xff, 6); memcpy(a + 6, net_mac, 6); a[12] = 0x08; a[13] = 0x06;
        a[15] = 1; a[16] = 0x08; a[18] = 6; a[19] = 4; a[21] = 1;
        memcpy(frame, a, sizeof(a));
        return sizeof(a);
    }
    case 2:     /* a frame from the network for en0: IPv4, UDP */
        memset(net_frame23, 0, sizeof(net_frame23));
        memcpy(net_frame23, j23_spa, 6); memcpy(net_frame23 + 6, j23_aa, 6); net_frame23[12] = 0x08;
        net_frame23[14] = 0x45; net_frame23[17] = 36; net_frame23[22] = 64; net_frame23[23] = 17;
        rx23(net_frame23, sizeof(net_frame23));
        return 0;
    case 4:
        rekey23();
        return 0;
    case 8:
        ev23(6, 0, 3, 0);   /* the network lets go: deauthentication, reason 3 */
        return 0;
    default:
        return 0;
    }
}
void b2l_net_report(void) { assert(net_attached); net_reports++; }
/* Round 111, mode 26: iOS's requests, in order: a scan; a join of the record's network, served until a leave is asked
 * (after the group key is renewed); the leave; a join of a network nobody answers for; the first network again,
 * served until the network lets go; then the end. */
/* Round 112: en0 is made before launchd (before any chip access), then asked for again with the radio: the same en0. */
static unsigned net_wireless_calls, net_wireless_early;
int b2l_net_attach_wireless(const uint8_t address[6]) {
    assert(mode >= 26 && net_wireless_calls++ < 2);
    if (net_attached) {
        assert(net_wireless == 1 && !memcmp(net_mac, address, 6));
        return 0;
    }
    assert(!net_wireless++ && !net_attached++);
    net_wireless_early = !writes && !thread_starts;
    memcpy(net_mac, address, 6);
    return 0;
}
int b2l_wifi_sta_start(const uint8_t address[6], const uint8_t *ssid, unsigned ssid_len, const uint8_t *pass,
    unsigned pass_len) {
    assert(mode >= 26 && net_wireless && !net_up && !sta_started++ && !memcmp(address, net_mac, 6));
    /* round 135: the private record's network is the station side's own only with b2l_wifi_home=1 */
    if (home135 == 1)
        assert(ssid_len == 8 && !memcmp(ssid, "ModelNet", 8) && pass_len == 16 && !memcmp(pass, "model passphrase", 16));
    else
        assert(!ssid && !ssid_len && !pass && !pass_len);
    return 0;
}
static unsigned sta_only_join;
int b2l_wifi_sta_next(unsigned wait_ms, uint8_t ssid[32], unsigned *ssid_len, uint8_t pass[64], unsigned *pass_len,
    unsigned *flags) {
    assert(sta_started && wait_ms && !net_up);
    *flags = 0;
    *ssid_len = *pass_len = 0;
    on182 = 0;
    if (cell182) {
        /* (wanted while nothing is joined: the thread is woken with nothing of iOS's; 2: with its scan, which is done after it) */
        switch (sta_step++) {
        case 0: wanted182 = B2L_CELL_OPEN | B2L_CELL_SEND; channel182 = 44; seconds182 = cell182 == 1 ? 10 : 5; return cell182 == 2 ? 1 : 0;
        case 1:
            assert(taken182 == 1 && !wanted182 && open182 == 2 && sta_done_n == (cell182 == 2) && !memcmp(desired182, "\xff\xff\xff\xff\xff\xff", 6));
            assert(infra182 == 1 && beacon182 == 100 && pm182 == 1 && mpc182 == 1 && mask182 == 2 && mask18[7] == 0 && mask18[8] == 0x20 && mask18[9] == 0);
            mask182 = open182 = sent182 = mif182 = 0;
            if (cell182 == 4) { bt164 = 1; wanted182 = B2L_CELL_OPEN; return 0; }
            wanted182 = cell182 == 1 ? B2L_CELL_LISTEN | B2L_CELL_SEND : B2L_CELL_ASK; channel182 = 6; return 0;
        case 2:
            assert(taken182 == 2 && !open182 && (cell182 == 1 ? mask182 == 2 && sent182 > 40 : !mask182 && !sent182) && infra182 == 1 && beacon182 == 100 && pm182 == 1 && mpc182 == 1);
            return 1;                                   /* and iOS's scan is heard as ever */
        default: assert(!sta_done_err[sta_done_n - 1]); return -1;
        }
    }
    if (r134 == 1) {
        /* lists the chip takes: one that hears the networks (believed from then on), one that hears nothing */
        switch (sta_step++) {
        case 0: plan134_n = 2; plan134_dwell = 80; return 1;
        case 1:
            assert(sta_done_n == 1 && !sta_done_err[0] && plan134_listed == 1 && !plan134_whole && plan134_told == 1);
            assert(plan134_networks == 4 && !plan134_again && plan134_believed);
            plan134_n = 1; plan134_dwell = 0; plan134_silent = 1; return 1;
        case 2:
            assert(sta_done_n == 2 && !sta_done_err[1] && plan134_listed == 2 && !plan134_whole && plan134_told == 2);
            assert(!plan134_networks && !plan134_again);
            plan134_n = 0; plan134_silent = 0; return 1;     /* ... and one of every channel, as ever */
        default:
            assert(sta_done_n == 3 && !sta_done_err[2] && plan134_listed == 2 && plan134_whole == 1 && plan134_told == 2);
            return -1;
        }
    }
    if (r134 == 2) {
        /* lists that come to nothing: refused by the chip; nothing heard before any list was believed */
        switch (sta_step++) {
        case 0: plan134_n = 3; plan134_dwell = 200; plan134_refuse = 1; heard134 = sta_heard; return 1;
        case 1:     /* (5 results a scan in this model: the refused one brought none, the one of every channel did) */
            assert(sta_done_n == 1 && !sta_done_err[0] && plan134_listed == 1 && plan134_whole == 1);
            assert(plan134_told == 1 && plan134_refused_told == 1 && plan134_again == 1 && sta_heard == heard134 + 5);
            plan134_refuse = 0; plan134_silent = 1; plan134_n = 1; plan134_dwell = 80; return 1;
        case 2:
            assert(sta_done_n == 2 && !sta_done_err[1] && plan134_listed == 2 && plan134_whole == 2);
            assert(plan134_told == 2 && plan134_refused_told == 1 && plan134_again == 2 && !plan134_believed);
            assert(sta_heard == heard134 + 10 && sta_heard_resets == 2);
            return -1;
        default: assert(0); return -1;
        }
    }
    if (r134 == 3) {
        /* joins of the station side's own (flag 2), the network not there: somebody waits, then nobody does. (A
         * scan that hears the networks between them: three scans of every channel in a row that hear nothing
         * take the radio down and up, round 115.) */
        switch (sta_step++) {
        case 0: case 1:
            if (sta_step == 2) assert(sta_done_n == 1 && sta_done_err[0] == 2 && gives134_asked == 1 && plan134_whole == 1);
            gives134 = sta_step == 1;
            memcpy(ssid, "ModelNet", 8); *ssid_len = 8; memcpy(pass, "model passphrase", 16); *pass_len = 16;
            *flags = 2;
            return 2;
        case 2:
            assert(sta_done_n == 2 && sta_done_err[1] == 2 && gives134_asked == 2 && plan134_whole == 3);
            deaf134 = 0;
            return 1;
        case 3:     /* a join somebody else asks for never asks who waits */
            assert(sta_done_n == 3 && !sta_done_err[2] && plan134_whole == 4);
            deaf134 = gives134 = 1;
            memcpy(ssid, "ModelNet", 8); *ssid_len = 8; memcpy(pass, "model passphrase", 16); *pass_len = 16;
            return 2;
        case 4:
            assert(sta_done_n == 4 && sta_done_err[3] == 2 && gives134_asked == 2 && plan134_whole == 6);
            deaf134 = 0;
            return 1;
        default:
            assert(sta_done_n == 5 && !sta_done_err[4] && plan134_whole == 7 && !sta_joined && !sta_left_n);
            return -1;
        }
    }
    if (refused135) {   /* round 135: one scan asked (the firmware refuses every one in that run), then nothing more */
        if (sta_step++) { assert(sta_done_n == 1 && sta_done_err[0] == 5); return -1; }
        return 1;
    }
    if (j26_deaf && sta_step < 5) {     /* five scans: heard, three times nothing, heard */
        if (sta_step++) assert(j26_downs == (sta_step > 4));
        return 1;
    }
    if (r144 == 5) {    /* twelve scans: heard, then nothing nine times (the radio down and up after each three), heard */
        const unsigned n = sta_step++;
        quick144 = n > 0 && n < 10;             /* the chip hears nobody */
        if (n) assert(j26_downs == (n - 1) / 3);
        return n < 11 ? 1 : -1;
    }
    if (sta_only_join) {
        if (sta_step == 1 && air150 == 8) {     /* what was asked for as the link ended: the station side asks it here */
            assert(sta_left_n == 1 && !sta_done_n && !air_done_n);
            sta_step++;
            return 1;
        }
        if (sta_step++) return -1;
        memcpy(ssid, "ModelNet", 8); *ssid_len = 8; memcpy(pass, "model passphrase", 16); *pass_len = 16;
        return 2;
    }
    switch (sta_step++) {
    case 0:
        return 0;                                       /* nothing asked yet */
    case 1:
        return 1;                                       /* a scan, active, every channel */
    case 2:
        assert(sta_done_n == 1 && !sta_done_err[0] && sta_heard_resets == 1);
        memcpy(ssid, "ModelNet", 8); *ssid_len = 8; memcpy(pass, "model passphrase", 16); *pass_len = 16;
        return 2;
    case 3:     /* the leave that ended the service: the link left, flow ring 2 deleted */
        assert(sta_joined == 1 && sta_left_n == 1 && !sta_left_err[0] && j23_left && !j23_flow && j23_keys == 3);
        return 3;
    case 4:
        assert(sta_done_n == 2 && !sta_done_err[1]);
        memcpy(ssid, "OtherNet", 8); *ssid_len = 8; memcpy(pass, "other passphrase", 16); *pass_len = 16;
        return 2;
    case 5:     /* not heard; then the record's network again: the access point starts a new handshake */
        assert(sta_done_n == 3 && sta_done_err[2] == 2 && sta_joined == 1);
        j23_msg = j23_keys = j23_rekey = j23_allmulti = j23_left = j23_link = 0;
        memcpy(ssid, "ModelNet", 8); *ssid_len = 8; memcpy(pass, "model passphrase", 16); *pass_len = 16;
        return 2;
    default:
        assert(sta_joined == 2 && sta_left_n == 2 && sta_left_err[1] == 54 && !j23_flow);
        return -1;
    }
}
int b2l_wifi_sta_pending(void) { return !sta_only_join && sta_step == 3 && net_dequeues >= 6; }  /* the leave, asked while served */
void b2l_wifi_sta_done(int error) { assert(mode >= 26 && sta_done_n < 16); sta_done_err[sta_done_n++] = error; }
/* round 135: where the network a join names was last heard: this model's ModelNet on channel 36, when told so */
unsigned b2l_wifi_sta_heard_on(const uint8_t *ssid, unsigned ssid_len, uint16_t *chanspecs, unsigned most) {
    assert(mode >= 26 && sta_started && most == 4 && ssid && ssid_len == 8 && chanspecs);
    on135_asked++;
    if (!on135 || memcmp(ssid, "ModelNet", 8)) return 0;
    chanspecs[0] = plan134[2];
    return 1;
}
/* round 134: the scan just taken, its list and time; what came of a list; who waits */
unsigned b2l_wifi_sta_scan_plan(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms) {
    assert(mode >= 26 && most == 32 && plan134_n <= 3);
    plan134_asked++;
    for (unsigned c = 0; c < plan134_n; c++) chanspecs[c] = plan134[c];
    *dwell_ms = plan134_n ? plan134_dwell : 0;
    return plan134_n;
}
int b2l_wifi_sta_scan_planned(unsigned chanspecs, int refused, unsigned networks) {
    assert(mode >= 26 && chanspecs && chanspecs == plan134_n && refused == (int)plan134_refuse);
    plan134_told++; plan134_refused_told += refused != 0; plan134_networks = networks;
    const int again = refused || (!networks && !plan134_believed);
    if (!refused && networks) plan134_believed = 1;
    plan134_again += again;
    return again;
}
int b2l_wifi_sta_gives_way(void) { assert(mode >= 26 && r134 == 3); gives134_asked++; return (int)gives134; }
void b2l_wifi_sta_heard_reset(void) { assert(mode >= 26); sta_heard_resets++; }
void b2l_wifi_sta_heard_add(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel, int rssi,
    unsigned beacon, unsigned capability, const uint8_t *ies, unsigned ies_len) {
    unsigned k = 0;
    while (k < 5 && (memcmp(bssid, scan18[k].bssid, 6) || rssi != scan18[k].rssi)) k++;   /* one is heard twice */
    assert(mode >= 26 && k < 5 && ssid_len == 8 && !memcmp(ssid, "ModelNet", 8) && channel == scan18[k].channel);
    assert(rssi == scan18[k].rssi && !beacon && !capability && ies_len == 22 && !memcmp(ies, j23_rsn, 22));
    sta_heard++;
}
void b2l_wifi_sta_joined(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel, int rssi) {
    assert(mode >= 26 && net_up && !memcmp(bssid, j23_aa, 6) && ssid_len == 8 && !memcmp(ssid, "ModelNet", 8));
    unsigned k = 0;
    while (k < 5 && memcmp(bssid, scan18[k].bssid, 6)) k++;
    assert(k < 5 && channel == scan18[k].channel && rssi < 0);         /* round 131: its primary channel */
    sta_joined++;
    air_joined_ms = (unsigned)(now_us / 1000);
}
/* the loop has ended: said once a link, before en0's link goes down (iOS asks for things from that moment on) */
void b2l_wifi_sta_ending(void) { assert(mode >= 26 && net_up && air_ending_n == sta_left_n); air_ending_n++; }
void b2l_wifi_sta_left(int error) {
    assert(mode >= 26 && !net_up && sta_left_n < 4 && air_ending_n == sta_left_n + 1);
    sta_left_err[sta_left_n++] = error;
}
/* round 144: how the network joined is heard */
void b2l_wifi_sta_signal(int rssi, int noise, unsigned rate, unsigned sent, unsigned failed, unsigned heard_frames,
    const uint8_t *antennas, unsigned antennas_bytes) {
    assert(mode >= 26 && net_up && r144 == 7 && signal144 == 1 && rssi == rssi144 && noise == -91 && rate == 433000);
    /* round 175: what each antenna hears, unless this chip refuses to say */
    if (whole175) assert(!antennas && !antennas_bytes);
    else assert(antennas && antennas_bytes == 16 && antennas[0] == 1 && antennas[4] == 2 && (int8_t)antennas[8] == rssi144 && (int8_t)antennas[9] == rssi144 - 3);
    told144++; sent144 += sent; failed144 += failed; heard144 += heard_frames;
}
/* round 144: the radio's thread tells it once, as the last thing, however it ended */
static unsigned gone144;
void b2l_wifi_sta_gone(void) { assert(mode >= 26 && !net_up && !gone144++); }
/*
 * A scan asked for while the link is served. The script is the link's time: the radio's loop asks each turn whether a
 * scan is wanted. 1: too soon after the join, then (90 s after the kernel's start) one of every channel, one right
 * after it (too soon), one of a list later. 2: the firmware refuses it. 3: called off by who asked. 4: it never ends,
 * and does not end when it is called off either. 5: the network lets go while it runs. 6: frames are passing. 7:
 * b2l_wifi_air=0. 8: asked, and the link ends before the loop's next turn. 9: taken back as the radio takes it.
 */
static unsigned air_ms(void) { return (unsigned)(now_us / 1000); }
int b2l_wifi_sta_air_wanted(void) {
    assert(mode >= 26 && net_up);
    if (!air150 || !sta_joined) return 0;
    const unsigned at = air_ms(), since = at - air_joined_ms;
    if (air150 == 1) {
        if (air_steps == 0) return since >= 3000;
        if (air_steps == 1) return at >= B2L_AIR_UPTIME_MS + 2000 && since >= B2L_AIR_JOINED_MS;
        if (air_steps == 2) return air_done_n == 2 && at >= air_over_ms[1] + 500;
        return air_steps == 3 && at >= air_over_ms[1] + B2L_AIR_BETWEEN_MS + 1000;
    }
    if (air150 == 6) return !air_steps && net_dequeues >= 3000;
    if (air150 == 8) return !air_steps && net_dequeues == 1;        /* (the loop has stopped asking: the service's end) */
    if (air150 == 9) return !air_steps && at >= B2L_AIR_UPTIME_MS + 2000;
    return !air_steps && at >= B2L_AIR_UPTIME_MS + 2000 && since >= B2L_AIR_JOINED_MS;
}
int b2l_wifi_sta_air_take(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms, uint8_t ssid[32],
    unsigned *ssid_len, int *passive) {
    assert(most == 32);
    if (air150 == 9) { air_steps++; return -1; }                /* (nothing is written) */
    memset(ssid, 0, 32);
    *ssid_len = 0;
    *passive = 0;
    plan134_n = air150 == 1 && air_steps == 3 ? 2 : 0;
    *passive = plan134_n != 0;
    plan134_dwell = *dwell_ms = plan134_n ? 80 : 0;
    plan134_refuse = 0;
    for (unsigned c = 0; c < plan134_n; c++) chanspecs[c] = plan134[c];
    air_steps++;
    return (int)plan134_n;
}
void b2l_wifi_sta_air_begun(void) {
    air_begun_n++;
    air_begun_ms = air_ms();
    if (air150 == 2) host13_fault = 12;                         /* this one is refused */
    if (air150 == 3 || air150 == 4 || air150 == 5) host13_fault = 15;   /* its last event does not come */
}
int b2l_wifi_sta_air_cut(void) {
    const int cut = air150 == 3 && air_ms() >= air_begun_ms + 700;
    air_cut_said += cut != 0;
    return cut;
}
void b2l_wifi_sta_air_done(int what, unsigned networks) {
    assert(air_done_n < 8);
    air_done_what[air_done_n] = what; air_done_nets[air_done_n] = networks; air_over_ms[air_done_n++] = air_ms();
}
/* en0 while such a scan is made: nothing to send (6: a second of frames as fast as they go), then the network lets go. */
static unsigned air_dequeue(uint8_t *frame) {
    static unsigned over_at;
    if (!sta_joined) { over_at = 0; return 0; }
    if (air150 == 6 && net_dequeues < 6000 && air_ms() >= B2L_AIR_UPTIME_MS + 2000) {
        uint8_t a[42] = { 0 };
        memset(a, 0xff, 6); memcpy(a + 6, net_mac, 6); a[12] = 0x08; a[13] = 0x06;
        a[15] = 1; a[16] = 0x08; a[18] = 6; a[19] = 4; a[21] = 1; a[41] = (uint8_t)net_dequeues++;
        memcpy(frame, a, sizeof(a));
        return sizeof(a);
    }
    const unsigned wanted = air150 == 1 ? 4 : 1;
    if (net_dequeues == 1 || net_dequeues == 7000) return 0;    /* (it has let go already) */
    if (air150 == 5 ? air_begun_n && air_ms() >= air_begun_ms + 300 : air150 >= 8 ? air_ms() >= 95000 :
        air_done_n >= wanted && (over_at ? air_ms() >= over_at + 200 : !(over_at = air_ms()))) {
        net_dequeues = air150 == 6 ? 7000 : 1;
        over_at = 0;
        host13_fault = air150 == 5 || air150 == 4 ? host13_fault : 0;
        ev23(6, 0, air150 == 5 ? 4 : 3, 0);     /* (3: it says that it goes itself) */
    }
    return 0;
}
/* The station's receive buffers, posted again after each frame. */
static void rxrepost23(uint32_t value) {
    const unsigned w = tcm13(0x2f0704), r = tcm13(0x2f0714);
    assert(mode >= 23 && value == (0xff000000u | w));
    for (unsigned i = r; i != w; i = (i + 1) % 512) {
        const uint8_t *b = host_dram + 0x1000 + 32 * i;
        uint32_t request, low, high;
        memcpy(&request, b + 4, 4); memcpy(&low, b + 24, 4); memcpy(&high, b + 28, 4);
        /* (round 144: the epoch counts the posts, not the ring's places: another one after 512) */
        assert(b[0] == 0x11 && b[3] == (1 + rx_posts144++) % 253 && request >= 0x100 && request < 0x100 + RX_COUNT);
        assert((unsigned)(b[10] | b[11] << 8) == RXLEN && low == HOST13_PA + RX_BASE + 2048 * (request - 0x100) && !high);
        for (unsigned k = 0; k < nrx23_free; k++) assert(rx23_free[k] != request);
        assert(nrx23_free < 512); rx23_free[nrx23_free++] = request;
    }
    tcm11[(0x2f0714 - 0x170000) / 4] = w;
}
static void rxpost22(uint32_t value) {
    assert(mode >= 22 && value == (0xff000000u | RX_COUNT) && tcm13(0x2f0704) == RX_COUNT && !tcm13(0x2f0714) &&
        !rx22_db++);
    assert(ioctl14_db == 1 && (mode < 24 || rxbufpost24));
    for (unsigned i = 0; i < RX_COUNT; i++) {
        const uint8_t *b = host_dram + 0x1000 + 32 * i;
        uint32_t request, meta_low, meta_high, low, high;
        memcpy(&request, b + 4, 4); memcpy(&meta_low, b + 16, 4); memcpy(&meta_high, b + 20, 4);
        memcpy(&low, b + 24, 4); memcpy(&high, b + 28, 4);
        assert(b[0] == 0x11 && !b[1] && !b[2] && b[3] == (1 + i) % 253 && request == 0x100 + i);
        assert(!(b[8] | b[9]) && (unsigned)(b[10] | b[11] << 8) == RXLEN && !b[12] && !b[13] && !b[14] && !b[15]);
        assert(!meta_low && !meta_high && !high && low == HOST13_PA + RX_BASE + 2048 * i);
        for (unsigned k = 0; k < 2048; k++)     /* round 108: mode 24 fills them with 0xa5 */
            assert(host_dram[RX_BASE + 2048 * i + k] == (mode >= 24 ? 0xa5 : 0) && host_dev[RX_BASE + 2048 * i + k] == 0);
    }
    tcm11[(0x2f0714 - 0x170000) / 4] = rx22_take;
    for (unsigned i = 0; i < rx22_take; i++) rx23_free[nrx23_free++] = 0x100 + i;
    rx_posts144 = RX_COUNT;
}
static void pcie13_write(unsigned off, uint32_t value) {
    static const uint32_t rings[5][3] = { { 0x00000, 64, 40 }, { 0x01000, 512, 32 }, { 0x05000, 64, 24 },
                                          { 0x06000, 1024, 24 }, { 0x0c000, 512, 40 } };
    assert(mode >= 13 && master13_on() && r4_running);
    if (off == 0x144 && hostready13 && nap164) {        /* round 164: ready again */
        assert(value == 0x12345678 && (chip164 == BACK164 || chip164 == TOLD164));
        chip164 = AWAKE164; alive164[1] = 0;
        for (; held164; held164--) frame144(0);
        return;
    }
    if (off == 0x144) {
        /* dhd_bus_hostready: everything dhd_prot_init writes is in place, and
         * the zeroed rings reached memory. */
        assert(value == 0x12345678 && !hostready13++);
        for (unsigned r = 0; r < 5; r++) {
            assert(tcm13(0x2f0604 + 16 * r) == (rings[r][1] | rings[r][2] << 16));
            assert(tcm13(0x2f0608 + 16 * r) == HOST13_PA + rings[r][0] && !tcm13(0x2f060c + 16 * r));
        }
        assert(tcm13(0x2f0034) == 8 && tcm13(0x2f0038) == HOST13_PA + 0x11000 && !tcm13(0x2f003c));
        assert(tcm13(0x2f0054) == (mode == 24 || mode == 25 ? 0u : 0x801407u) && !tcm13(0x2f0720));
        for (unsigned i = 0; i < HOST13_SIZE; i++) assert(!host_dram[i]);
        return;
    }
    assert(off == 0x140 && hostready13);
    if (mode >= 22 && tcm13(0x2f0704) != tcm13(0x2f0714) && !rx22_db) { rxpost22(value); return; }
    if (mode >= 23 && rx22_db && tcm13(0x2f0704) != tcm13(0x2f0714)) { rxrepost23(value); return; }
    if (mode >= 23 && j23_flow && tcm13(0x2f0708) != j23_tx_r) { tx23(value); return; }
    if (db0_13 == 1) { ioctl14(value); return; }
    if (db0_13 >= 2) { iovar15(value); return; }
    assert(value == 0xff000006 && !db0_13++ && tcm13(0x2f0700) == 6);
    for (unsigned i = 0; i < 6; i++) {
        const uint8_t *item = host_dram + 40 * i;   /* what the chip reads */
        uint32_t request, low, high;
        memcpy(&request, item + 4, 4); memcpy(&low, item + 16, 4); memcpy(&high, item + 20, 4);
        assert(item[0] == (i < 2 ? 0x0b : 0x0d) && !item[1] && !item[2] && item[3] == 1 + i && request == 1 + i);
        assert((item[8] | item[9] << 8) == (i < 2 ? 0x2000 : 0x800) && !high &&
            low == HOST13_PA + (i < 2 ? 0x12000 + 0x2000 * i : EV_BASE + 0x800 * (i - 2)));
        for (unsigned b = 10; b < 16; b++) assert(!item[b]);
        for (unsigned b = 24; b < 40; b++) assert(!item[b]);
    }
    if (host13_fault == 5) return;  /* the firmware never takes them */
    tcm11[(0x2f0710 - 0x170000) / 4] = 6;
    /* One control completion with a valid xorcsum, and an event. */
    uint32_t c[6] = { 0x01000002u, 0x77, 0x00020000u, 0x11, 0x22, 0 };
    c[5] = c[0] ^ c[1] ^ c[2] ^ c[3] ^ c[4];
    memcpy(host_dram + 0x5000, c, sizeof(c)); memset(host_dev + 0x5000, 1, sizeof(c));
    static const uint32_t event[4] = { 0xe1, 0xe2, 0xe3, 0xe4 };
    memcpy(host_dram + EV_BASE, event, sizeof(event)); memset(host_dev + EV_BASE, 1, sizeof(event));
    tcm11[(0x2f0720 - 0x170000) / 4] = 1;
    mailbox13 = 0x100;
}
static uintptr_t ml_io_map_unmappable(uintptr_t pa, unsigned long size, unsigned flags) {
    if (pa == 0x13ec0000 || pa == 0x15850000) {
        assert(nap164 && maps == 11 && !(maps164 & (pa == 0x13ec0000 ? 1u : 2u)) && size == 0x4000 && flags == VM_WIMG_IO);
        maps164 |= pa == 0x13ec0000 ? 1u : 2u;
        return pa == 0x13ec0000 ? (uintptr_t)sq151 : (uintptr_t)alive164;
    }
    assert(maps < (mode >= 6 ? 11u : mode + 5) && pa == physical[maps] && size == 0x4000 && flags == VM_WIMG_IO);
    unsigned index = maps++;
    return maps == fail_map ? 0 : (uintptr_t)memory[index];
}
static void ml_io_unmap(uintptr_t va, unsigned long size) {
    unsigned successful = maps - (fail_map && fail_map <= maps ? 1 : 0);
    assert(size == 0x4000 && unmaps < successful);
    assert(va == (uintptr_t)memory[successful - ++unmaps]);
}
static unsigned region_index(uintptr_t address) {
    assert(maps == (mode >= 6 ? 11u : mode + 5) && !fail_map && !unmaps);
    for (unsigned i = 0; i < 11; i++) if (address == (uintptr_t)memory[i]) return i;
    assert(0); return 99; /* No config/BAR/ATU/SysMMU/CMU-other mappings. */
}
static void powered(unsigned index) {
    if (index < 4) return;
    assert(now_us >= 201000);
    assert(memory[0][0x71c/4] & 1);
    assert(((memory[1][0x80/4] >> 20) & 15) == 1 && (memory[1][0x84/4] & 32));
    assert(((memory[2][0x20/4] >> 8) & 15) == 1);
    if (index == 8 || (index == 9 && !(nap164 && chip164 != AWAKE164))) assert(memory[6][0xec/4] & 8); /* DBI/config accesses ignore RX idle. */
}
static int valid_link_setup(void) {
    for (unsigned i = 0; i < sizeof(b2l_wifi_cmn); i++)
        if (memory[5][i] != b2l_wifi_cmn[i]) return 0;
    for (unsigned i = 0; i < sizeof(b2l_wifi_trsv); i++)
        if (memory[5][0x30+i] != b2l_wifi_trsv[i]) return 0;
    return (memory[2][0x24/4] & 4) && (memory[2][0x20/4] & 15) == 2 &&
        (memory[2][0x28/4] & 15) == 3 && (memory[7][0x1044/4] & 2) &&
        (memory[7][0x1050/4] & 0x10fe) == (scenario == 8 ? 0x1004u : 0x100cu) &&
        memory[4][0x1d0/4] == 1 && memory[4][0x288/4] == 1 &&
        memory[4][0x28c/4] == 1 && memory[4][0x290/4] == 1 &&
        !(memory[4][0x0c/4] | memory[4][0x10/4] | memory[4][0x14/4]) &&
        memory[6][0xf8/4] == 0x70 && memory[6][0x100/4] == 0x87 &&
        memory[6][0x104/4] == 0x50 && !(memory[6][0xd0/4] & 0xc0) &&
        !(memory[8][0x04/4] & 0x141) && bme_ok() && (memory[8][0xa0/4] & 15) == 1 &&
        (memory[8][0x710/4] & 0x3f0000) == 0x10000 &&
        (memory[8][0x80c/4] & 0x1f00) == 0x100 && memory[8][0xb40/4] == 26;
}
/* Mode 11 after the TCM inventory: address 0, the R4 wrapper and all of RAM. */
static int boot11_window(uint32_t window) {
    return mode >= 11 && bank_reads == 13 &&
        (window == 0 || window == 0x18102000 || (window >= 0x170000 && window < 0x300000) ||
         (mode >= 13 && window == 0x18003000));
}
/* Round 164: the registers of the chip's sleep and of its link's rest, in the cases that ask for them. In D3hot the chip takes its power
 * state and nothing else, and nobody may touch its memory; it comes back without its configuration. 1: it was one of them. */
static int rest_register(uintptr_t address, unsigned off, uint32_t *value, int write) {
    static const uint16_t kept[] = { 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x3c, 0x80, 0xb4, 0xbc, 0xd4, 0x1b4, 0x248, 0x24c, 0x04 };
    static const uint16_t others[] = { 0, 0x34, 0x48, 0x4c, 0xac, 0x240 };
    if (!nap164 || !r4_running) return 0;
    if (address == (uintptr_t)alive164) { assert(!write && off == 4); *value = alive164[1]; return 1; }
    if (address == (uintptr_t)sq151) { assert(off < 0x160); if (write) sq151[off/4] = *value; else *value = sq151[off/4]; return 1; }
    const unsigned i = address == (uintptr_t)memory[4] ? 4 : address == (uintptr_t)memory[8] ? 8 : address == (uintptr_t)memory[9] ? 9 : address == (uintptr_t)memory[10] ? 10 : 0;
    if (i == 10) { assert(chip164 != ASLEEP164 && (chip164 != BACK164 || (write && off == 0x144) || off == 0x40)); return 0; }
    /* A chip in D3hot lets the link go to L1, and both ends' bits to L1.2: when this end hears the silence (bit 3 of the PCS's 0xec is not
     * set), and is not told to stay awake. The way back takes a while, and nothing reaches the chip before. */
    const int quiet = chip164 == ASLEEP164 && !(memory[6][0xec/4] & 8), held = memory[4][0x40/4] == 1 && !(memory[4][0xf4/4] & 1);
    if (i == 4 && (off == 0x74 || off == 0x20) && !write && chip164 == ASLEEP164) {
        const int rests = quiet && (!held || woken167 < 12 || deaf167);
        if (quiet && held && off == 0x74) woken167++;
        if (rests && !held && off == 0x74) rests167++;
        *value = off == 0x74 ? rests ? 0x40084414 : 0x40084411 : rests && (memory[8][0x158/4] & memory[9][0x2248/4] & 5) == 5 ? 1u << 23 : 0;
        return 1;
    }
    if (i == 4 && (off == 0x40 || off == 0xf4) && chip164 != AWAKE164) {
        if (write) { assert(off == 0x40 ? *value <= 1 : ((*value ^ memory[4][0xf4/4]) & ~0x11u) == 0); memory[4][off/4] = *value; if (off == 0x40) woken167 = 0; }
        else *value = memory[4][off/4];
        return 1;
    }
    if (i == 9 && quiet) { assert(held && woken167 >= 12 && !deaf167); held167++; }
    int here = (i == 4 && (off == 0x34 || off == 0x2f0)) || (i == 8 && (off == 0x70 || off == 0x98 || off == 0x150 || off == 0x158 ||
        off == 0x15c || off == 0xb44)) || (i == 8 && off == 0x80 && write);
    if (i == 9) {
        const unsigned at = off - 0x2000;
        const int general = at == 0x04 || at == 0x10 || at == 0x14 || at == 0x80;
        for (unsigned k = 0; k < sizeof(others) / 2; k++) here |= at == others[k];
        for (unsigned k = 0; k < sizeof(kept) / 2; k++) here |= at == kept[k] && (!general || chip164 != AWAKE164);
        if (!here) return 0;
        if (!write) {
            *value = chip164 == ASLEEP164 && nap164 == 3 && naps164 == 3 ? UINT32_MAX : at == 0x4c ? (memory[9][off/4] & ~3u) | (chip164 == ASLEEP164 ? 3 : 0) :
                memory[9][off/4];
            return 1;
        }
        if (at == 0x4c) {
            if ((*value & 3) == 3) {
                assert(chip164 == TOLD164 && !(memory[9][0x2004/4] & 4) && !lit148);
                chip164 = ASLEEP164; naps164++;
            } else if (chip164 == ASLEEP164 && !(nap164 == 3 && naps164 == 3)) {
                chip164 = BACK164;
                for (unsigned k = 0; k < sizeof(kept) / 2; k++) memory[9][(0x2000 + kept[k])/4] &= kept[k] == 0x04 || kept[k] == 0xb4 || kept[k] == 0xbc ? 0xffff0000u : 0;
            }
            memory[9][off/4] = *value & 0xffff;
            return 1;
        }
        assert(chip164 != ASLEEP164);
        const int half = at == 0x04 || at == 0xb4 || at == 0xbc;
        assert(!half || !(*value >> 16));
        memory[9][off/4] = half ? (memory[9][off/4] & 0xffff0000u) | *value : *value;
        return 1;
    }
    if (!here) return 0;
    assert(write || off != 0x34);
    if (!write) { *value = memory[i][off/4]; return 1; }
    memory[i][off/4] = i == 8 && off == 0x80 ? (memory[i][off/4] & 0xffff0000u) | (*value & 0xffff) : *value;
    return 1;
}
static uint32_t host_read(uintptr_t address, unsigned off) {
    uint32_t resting;
    reads144++;
    if (rest_register(address, off, &resting, 0)) return resting;
    unsigned i = region_index(address); assert(!(off & 3) && off < 0x4000); powered(i);
    int allowed = (i == 0 && off == 0x71c) ||
        (i == 1 && (off == 0x80 || off == 0x84)) ||
        (i == 2 && (off == 0x20 || off == 0x24 || off == 0x28)) ||
        (i == 3 && ((off >= 0x2030 && off <= 0x2044) || (off >= 0x3034 && off <= 0x3044))) ||
        (i == 4 && (off == 0x2c || off == 0x74 || off == 0x1d0 || off == 0x288 ||
                    off == 0x28c || off == 0x290 || off == 0xc || off == 0x10 || off == 0x14 ||
                    off == 0x18 || off == 0xf4 || off == 0x1b8 || off == 0x2c8)) ||
        (i == 5 && (off == 0x80 || off == 0x15c)) ||
        (i == 6 && (off == 0xc || off == 0xd0 || off == 0xec || off == 0x100 || off == 0x104)) ||
        (i == 7 && (off == 0x1044 || off == 0x1050)) ||
        (i == 8 && (off == 0 || off == 4 || off == 0x44 || off == 0x7c || off == 0x80 ||
                    off == 0xa0 || off == 0x710 || off == 0x80c || off == 0x8bc || off == 0xb40 ||
                    (mode >= 5 && (off == 0x0c || off == 0x18 || (off >= 0x900 && off <= 0x91c))))) ||
        (mode >= 5 && i == 9 && (off == 0x2000 || off == 0x2004 || off == 0x2008 || off == 0x202c ||
            (mode >= 6 && (off == 0x2010 || off == 0x2014 || off == 0x2080)))) ||
        (mode >= 6 && i == 10 && (off == 0 || off == 4 || off == 0xfc ||
            (mode >= 7 && memory[9][0x2080/4] == 0x18111000 && off < 0xe00) ||
            (mode >= 8 && (memory[9][0x2080/4] == 0x18102000 || memory[9][0x2080/4] == 0x18103000) &&
                (off == 0x408 || off == 0x500 || off == 0x800)) ||
            (mode >= 9 && memory[9][0x2080/4] == 0x18002000 && (off == 0x40 || off == 0x44)) ||
            (mode == 10 && memory[9][0x2080/4] >= 0x170000 &&
             memory[9][0x2080/4] <= 0x2ac000 && off < 4096) ||
            (boot11_window(memory[9][0x2080/4]) && off < 4096)));
    assert(allowed);
    if (i == 8 && (off == 0x0c || off == 0x18 || (off >= 0x900 && off <= 0x91c)))
        assert(mode >= 5 && trained && valid_link_setup());
    if (i >= 5) gen1_reads++;
    if (mode >= 5 && atu_enable_write) {
        if (i == 4 && off == 0x74 &&
            (endpoint_fault == 5 || (endpoint_fault == 6 && endpoint_reads))) return 0;
        if (i == 8 && off == 0x04 && endpoint_fault == 15 && atu[1]) return 6;
        if (i == 8 && off == 0x80 && endpoint_fault == 17) return 0x120000;
        if (mode >= 6 && chip_fault == 9 && i == 4 && off == 0x74 &&
            (memory[9][0x2004/4] & 7) == 2) return 0;
        if (mode >= 7 && erom_fault == 4 && erom_reads && i == 4 && off == 0x74) return 0;
        if (mode >= 8 && core_fault == 7 && wrapper_reads[0] && i == 4 && off == 0x74) return 0;
        if (mode >= 9 && tcm_fault == 5 && bank_reads && i == 4 && off == 0x74) return 0;
        if (mode == 10 && fw_fault == 7 && fw_reads >= 16 && i == 4 && off == 0x74) return 0;
    }
    if (i == 9) {
        assert(!(mode >= 6 && chip_fault == 9 && (memory[9][0x2004/4] & 7) == 2));
        assert(!(mode >= 7 && erom_fault == 4 && erom_reads));
        assert(!(mode >= 8 && core_fault == 7 && wrapper_reads[0]));
        assert(!(mode >= 9 && tcm_fault == 5 && bank_reads));
        assert(!(mode == 10 && fw_fault == 7 && fw_reads >= 16));
        static const unsigned expected[] = { 0x2000, 0x2004, 0x2008, 0x202c };
        if (endpoint_reads < 4) assert(off == expected[endpoint_reads++]);
        else assert(mode >= 6 && (off == 0x2004 || off == 0x2010 || off == 0x2014 || off == 0x2080));
        assert(trained && valid_link_setup() && now_us >= enabled_at + 100000);
        assert(memory[8][0x900/4] == 1 && (memory[8][0x18/4] & 0xffffff) == 0x10100);
        assert(!(memory[8][4/4] & 0x141) && bme_ok());
        assert(atu[0] == 4 && atu[1] == 0x80000000 && atu[2] == 0x14ffe000 &&
            atu[3] == 0 && atu[4] == 0x14ffefff && atu[5] == 0x01000000 && atu[6] == 0);
        if (endpoint_fault == 11) now_us += 110000;
        if (off == 0x2000 && endpoint_fault == 1) return 0x123414e4;
        if (off == 0x2000 && endpoint_fault == 2) return UINT32_MAX;
        if (off == 0x2000 && endpoint_fault == 14) return 0;
        if (off == 0x2004 && endpoint_fault == 3) return 4;
        if (off == 0x202c && endpoint_fault == 4) return 0x000014e4;
        if (off == 0x2008 && endpoint_fault == 13) return UINT32_MAX;
        return memory[i][off/4];
    }
    if (i == 10) {
        uint32_t window = memory[9][0x2080/4];
        if (boot11_window(window)) {
            assert(off < 4096 && (memory[9][0x2004/4] & 3) == 2 && atu0[1] == 0x80000000);
            assert(memory[8][0x900/4] == 1 && !(memory[8][4/4] & 0x141) && bme_ok());
            if (window == 0) { assert(off == 0); return boot_fault == 4 ? UINT32_MAX : vector0; }
            if (window == 0x18003000) { assert(off == 0xc30 && master13_on()); return mailbox13; }
            if (window == 0x18102000) {
                assert(off == 0x408 || off == 0x800 || off == 0x804);
                if (off == 0x804) {
                    if (status_stuck) { status_stuck--; return 1; }
                    return 0;
                }
                return off == 0x408 ? r4_io : r4_reset;
            }
            unsigned index = (window - 0x170000 + off) / 4;
            /* The synthetic firmware publishes its shared area on the third poll. */
            if (r4_running && index == TCM11_TOP && ++run_polls == 3 && boot_fault != 1)
                tcm11[index] = 0x2f0000;
            return tcm11[index];
        }
        if (mode == 10 && window >= 0x170000 && window <= 0x2ac000) {
            unsigned index = (window - 0x170000 + off)/4;
            assert(off < 4096 && index < sizeof(firmware_ram)/4 && index == fw_reads);
            assert(bank_reads == 13 && bank_index == 7 && fw_guards >= 2);
            assert((memory[9][0x2004/4] & 7) == 2 && atu0[1] == 0x80000000);
            fw_reads++;
            return fw_fault == 5 && fw_reads == 5 ? firmware_ram[index] ^ 1 : firmware_ram[index];
        }
        if (mode == 10 && window == 0x18102000 && bank_reads == 13) {
            static const unsigned expected[] = {0x408,0x800};
            assert(off == expected[fw_guards % 2] && wrapper_reads[1] == 3);
            fw_guards++;
            if (off == 0x408 && fw_fault == 4) return UINT32_MAX;
            if (fw_reads >= 1024) {
                if (off == 0x408 && fw_fault == 1) return 0x20;
                if (off == 0x408 && fw_fault == 2) return 1;
                if (off == 0x800 && fw_fault == 3) return 1;
            }
            return wrapper_values[1][off == 0x408 ? 0 : 2];
        }
        if (mode >= 8 && (memory[9][0x2080/4] == 0x18102000 || memory[9][0x2080/4] == 0x18103000)) {
            unsigned core = memory[9][0x2080/4] == 0x18103000 ? 0 : 1;
            static const unsigned expected[] = { 0x408, 0x500, 0x800 };
            assert(chip_reads == 3 && erom_reads == 133 && wrapper_reads[core] < 3);
            assert(off == expected[wrapper_reads[core]] && (memory[9][0x2004/4] & 7) == 2);
            assert(memory[8][0x900/4] == 1 && atu[1] == 0x80000000 && atu0[1] == 0x80000000);
            if (core == 1) assert(wrapper_reads[0] == 3);
            uint32_t value = wrapper_values[core][wrapper_reads[core]++];
            if (core_fault == 6) now_us += 110000;
            return value;
        }
        if (mode >= 9 && memory[9][0x2080/4] == 0x18002000 && (off == 0x40 || off == 0x44)) {
            assert(r4_cap_reads == 1 && (wrapper_values[1][0] & 0x23) == 0x21 && !(wrapper_values[1][2] & 1));
            assert((memory[9][0x2004/4] & 7) == 2 && atu0[1] == 0x80000000);
            if (off == 0x40) {
                if (tcm_fault == 1 && !bank_writes) return UINT32_MAX;
                if (tcm_fault == 8 && !bank_writes) return 13;
                if (tcm_fault == 7 && bank_writes == 1) return bank_index ^ 1;
                return bank_index;
            }
            assert(bank_reads < 13 && bank_index == bank_reads && bank_writes);
            uint32_t info = bank_info[bank_reads++];
            if (tcm_fault == 4) now_us += 110000;
            return (tcm_fault == 2 && bank_reads == 1) || (tcm_fault == 3 && bank_reads == 6) ? UINT32_MAX : info;
        }
        if (mode >= 8 && memory[9][0x2080/4] == 0x18002000) {
            assert(off == 4 && wrapper_reads[0] == 3 && wrapper_reads[1] == 3 && !r4_cap_reads++);
            assert((wrapper_values[1][0] & 3) == 1 && !(wrapper_values[1][2] & 1));
            assert((memory[9][0x2004/4] & 7) == 2 && atu0[1] == 0x80000000);
            return core_fault == 5 ? UINT32_MAX : tcm_fault == 9 ? 0x351584 : 0x351585;
        }
        if (mode >= 7 && memory[9][0x2080/4] == 0x18111000) {
            assert(chip_reads == 3 && off == erom_reads * 4 && off < 0xe00 && erom_reads < 896);
            assert((memory[9][0x2004/4] & 7) == 2 && memory[9][0x2010/4] == 0x14400004);
            assert(!memory[9][0x2014/4] && memory[8][0x900/4] == 1);
            assert(atu[1] == 0x80000000 && atu0[1] == 0x80000000 && atu0[0] == 0 &&
                atu0[2] == 0x14400000 && atu0[4] == 0x14400fff && atu0[5] == 0x14400000);
            if (erom_fault == 3) now_us += 110000;
            return erom[erom_reads++];
        }
        static const unsigned expected[] = { 0, 4, 0xfc };
        assert(mode >= 6 && chip_reads < 3 && off == expected[chip_reads++]);
        assert(endpoint_reads == 4 && memory[8][0x900/4] == 1);
        assert((memory[9][0x2004/4] & 7) == 2 && memory[9][0x2010/4] == 0x14400004);
        assert(!memory[9][0x2014/4] && memory[9][0x2080/4] == 0x18000000);
        assert(atu[1] == 0x80000000 && atu0[0] == 0 && atu0[1] == 0x80000000 &&
            atu0[2] == 0x14400000 && !atu0[3] && atu0[4] == 0x14400fff &&
            atu0[5] == 0x14400000 && !atu0[6]);
        if (chip_fault == 1 && !off) return UINT32_MAX;
        if (chip_fault == 2 && !off) return 0x14834376;
        if (chip_fault == 3 && off == 4) return UINT32_MAX;
        if (chip_fault == 4 && off == 0xfc) return UINT32_MAX;
        if (chip_fault == 5) now_us += 110000;
        return memory[i][off/4];
    }
    if (i == 4 && off == 0x74 && (memory[4][0x2c/4] & 1)) {
        if (!trained) link_polls++;
        if (scenario == 4) now_us += 300000; /* Preemption must not extend polling indefinitely. */
        if (scenario != 1 && scenario != 4 && link_polls >= 3 && valid_link_setup()) {
            trained = 1;
            return 0xf15411;
        }
    }
    if (i == 8 && off == 0x80 && trained && (memory[4][0x2c/4] & 1)) {
        if (scenario == 3) return UINT32_MAX;
        return (memory[8][off/4] & 0xffff) | ((scenario == 2 ? 2u : 1u) << 16) | (1u << 20);
    }
    if (i == 8 && off == 0 && scenario == 5) return UINT32_MAX;
    if (i == 8 && mode >= 5 && off >= 0x904 && off <= 0x91c) {
        if (memory[8][0x900/4] == 0) {
            assert(mode >= 6);
            return atu0[(off - 0x904)/4];
        }
        assert(memory[8][0x900/4] == 1); /* No inbound/other regions. */
        if (endpoint_fault == 12 && off == 0x908 && atu_enable_write && !fault_served++) return UINT32_MAX;
        if (endpoint_fault == 19 && off == 0x914) return UINT32_MAX;
        return atu[(off - 0x904)/4];
    }
    if (i == 7 && off == 0x1050 && invalid_profile_once) {
        invalid_profile_once = 0;
        return UINT32_MAX;
    }
    return memory[i][off/4];
}
static int wifi_serving; static uint32_t wifi_proved;     /* (the driver's own, below) */
static void host_write(uintptr_t address, unsigned off, uint32_t value) {
    writes144++; moves144 += address == (uintptr_t)memory[9] && off == 0x2080;
    if (rest_register(address, off, &value, 1)) return;
    unsigned i = region_index(address); assert(!(off & 3) && off < 0x4000); powered(i);
    uint32_t before = memory[i][off/4], mask = 0;
    if (i == 10) {
        uint32_t window = memory[9][0x2080/4];
        if (boot11_window(window)) {
            assert(off < 4096 && (memory[9][0x2004/4] & 3) == 2 && atu0[1] == 0x80000000);
            assert(memory[8][0x900/4] == 1 && !(memory[8][4/4] & 0x141) && bme_ok());
            writes++;
            if (window == 0x18003000) { pcie13_write(off, value); return; }
            if (window == 0) {
                assert(off == 0 && !r4_running && !r4_runs && boot_fault != 4);
                if (boot_fault == 3) return; /* Lost write: the readback must catch it. */
                vector0 = value;
                if (boot_fault == 5) status_stuck = 30; /* Release waits fail; the halt works. */
                return;
            }
            if (window == 0x18102000) {
                assert(off == 0x408 || off == 0x800);
                if (off == 0x800) { assert(value <= 1); r4_reset = value; }
                else { assert(value == 3 || value == 1 || value == 0x23 || value == 0x21); r4_io = value; }
                unsigned running = !r4_reset && (r4_io & 0x23) == 1;
                if (running && !r4_running) { r4_runs++; start_firmware(); }
                r4_running = running;
                return;
            }
            if (mode >= 13 && r4_running) { tcm13_write(window + off, value); return; }
            /* RAM is written only while the R4 is halted and before it has ever run. */
            assert(!r4_running && !r4_runs && !(r4_io & 2) && (r4_io & 0x20));
            tcm11[(window - 0x170000 + off) / 4] = value;
            return;
        }
        if (mode == 10 && window >= 0x170000 && window <= 0x2ac000) {
            unsigned index = (window - 0x170000 + off)/4;
            assert(off < 4096 && index < sizeof(firmware_ram)/4 && index == fw_writes);
            assert(bank_reads == 13 && bank_index == 7 && fw_guards >= 2);
            assert((memory[9][0x2004/4] & 7) == 2 && atu0[1] == 0x80000000);
            assert(!memcmp(firmware_fixture + index*4, &value, 4));
            writes++; fw_writes++;
            if (fw_fault == 6 && fw_writes == 1) now_us += 6000000;
            if (fw_writes != fw_drop_word) firmware_ram[index] = value;
            return;
        }
        assert(mode >= 9 && off == 0x40 && value < 13);
        assert(memory[9][0x2080/4] == 0x18002000 && (memory[9][0x2004/4] & 7) == 2);
        assert(r4_cap_reads == 1 && (wrapper_values[1][0] & 0x23) == 0x21 && !(wrapper_values[1][2] & 1));
        assert(atu[1] == 0x80000000 && atu0[1] == 0x80000000 && memory[8][0x900/4] == 1);
        assert(!(tcm_fault == 5 && bank_reads));
        writes++; bank_writes++;
        if (writes == drop_write || (tcm_fault == 6 && bank_reads == 13 && value == 7)) return;
        bank_index = value;
        if (tcm_fault == 11 && bank_writes == 1) now_us += 110000;
        return;
    }
    if (i == 9) {
        assert(mode >= 6 && endpoint_reads == 4 && memory[8][0x900/4] == 1 && atu[1] == 0x80000000);
        assert(off == 0x2004 || off == 0x2010 || off == 0x2014 || off == 0x2080);
        if (off == 0x2004) {
            assert(!(value >> 16) && ((value & 3) == 0 || (value & 3) == 2));
            /* S10 port, mode 13: the endpoint masters only after the root port forwards. */
            assert(!(value & 4) || (mode >= 13 && host_allocs && (memory[8][4/4] & 4)));
            assert(!((before ^ value) & 0xfff8)); /* Preserve unrelated command bits. */
            if (value & 4) bme_ever = 1;
            if (host13_fault == 6 && (value & 4)) value &= ~4u; /* it does not stick */
        }
        else assert(!(memory[9][0x2004/4] & 3) || (off == 0x2080 && wifi_serving && wifi_proved)); /* Never move a live BAR, but for a link that is served. */
        if (off == 0x2010) assert(value == 4 || value == 0x14400004);
        if (off == 0x2014) assert(value == 0);
        if (off == 0x2080) assert(value == 0x18000000 || value == 0x18001000 || (mode >= 7 && value == 0x18111000) ||
            (mode >= 8 && (value == 0x18103000 || value == 0x18102000 || value == 0x18002000)) ||
            (mode == 10 && value >= 0x170000 && value <= 0x2ac000 && !(value & 4095)) ||
            (mode >= 11 && (value == 0 || (value >= 0x170000 && value < 0x300000 && !(value & 4095)))) ||
            (mode >= 13 && value == 0x18003000));
        writes++; config_writes++;
        if (mode == 10 && bank_reads == 13 && off == 0x2080 &&
            (value == 0x18102000 || (value >= 0x170000 && value <= 0x2ac000))) {
            fw_windows++;
            if (fw_windows == fw_drop_window) return;
        }
        if (mode == 10 && fw_fault == 8 && fw_reads && off == 0x2080 && value == 0x18001000) return;
        if (mode == 10 && fw_fault == 9 && fw_reads == sizeof(firmware_ram)/4 && off == 0x2004 && !value) return;
        if (writes == drop_write) return;
        if (chip_fault == 6 && off == 0x2004 && !value && (before & 7) == 2) return;
        if (chip_fault == 7 && off == 0x2080 && value == 0x18001000) return;
        if (mode >= 7 && erom_fault == 10 && erom_reads && off == 0x2080 && value == 0x18001000) return;
        if (mode >= 7 && erom_fault == 12 && erom_reads && off == 0x2004 && !value) return;
        if (mode >= 8 && core_fault == 8 && r4_cap_reads && off == 0x2080 && value == 0x18001000) return;
        if (mode >= 8 && core_fault == 9 && r4_cap_reads && off == 0x2004 && !value) return;
        memory[i][off/4] = off == 0x2004 ? (before & 0xffff0000) | value : value;
        return;
    }
    if (i == 0 && off == 0x71c) mask = 1;
    if (i == 1 && off == 0x80) mask = 15u << 20;
    if (i == 1 && off == 0x84) mask = 32;
    if (i == 2 && off == 0x20) mask = 15u | (15u << 8);
    if (i == 2 && off == 0x24) mask = 4;
    if (i == 2 && off == 0x28) mask = 15;
    if (i == 4 && (off == 0xc || off == 0x10 || off == 0x14)) { mask = UINT32_MAX; assert(!value); }
    if (i == 4 && off == 0x18) mask = 2;
    if (i == 4 && off == 0xf4) mask = 0x11;
    if (i == 4 && off == 0x1b8) mask = 3;
    if (i == 4 && off == 0x2c8) mask = 0xfff;
    if (i == 4 && (off == 0x2c || off == 0x1d0 || off == 0x288 || off == 0x28c || off == 0x290)) mask = 1;
    if (i == 5 && off <= 0x1fc) { mask = 255; assert(value <= 255); }
    if (i == 6 && off == 0xec) mask = 8;
    if (i == 6 && (off == 0x100 || off == 0x104 || off == 0xf8)) mask = 255;
    if (i == 6 && off == 0xc) mask = 0x12;
    if (i == 6 && off == 0xd0) mask = 0xc0;
    if (i == 7 && off == 0x1044) mask = 2;
    if (i == 7 && off == 0x1050) mask = 0x10fe;
    if (i == 8) {
        if (mode >= 5 && off >= 0x904 && off <= 0x91c) {
            assert(trained && !(memory[8][4/4] & 0x145));
            if (memory[8][0x900/4] == 0) {
                assert(mode >= 6);
                static const uint32_t allowed[] = { 0, 0x80000000, 0x14400000, 0, 0x14400fff, 0x14400000, 0 };
                unsigned slot = (off - 0x904)/4;
                assert(value == allowed[slot] || (off == 0x908 && value == 0));
                writes++;
                if (chip_fault == 8 && off == 0x908 && !value && atu0[1]) return;
                if (chip_fault == 14 && off == 0x908 && value) return;
                if (writes != drop_write) atu0[slot] = value;
                return;
            }
            assert(memory[8][0x900/4] == 1);
            static const uint32_t allowed[] = { 4, 0x80000000, 0x14ffe000, 0, 0x14ffefff, 0x01000000, 0 };
            unsigned slot = (off - 0x904)/4;
            assert(value == allowed[slot] || (off == 0x908 && value == 0));
            writes++;
            if (off == 0x908 && value == 0x80000000) {
                atu_enable_write = writes;
                enabled_at = now_us;
            }
            if (writes == drop_write || (endpoint_fault == 9 && off == 0x908 && value) ||
                (endpoint_fault == 10 && off == 0x908 && !value && atu[1])) return;
            atu[slot] = value;
            return;
        }
        if (mode >= 5 && off == 0x18) mask = 0xffffff;
        if (mode >= 5 && off == 0x900) { mask = UINT32_MAX; assert(value == original_viewport || value == 1 || (mode >= 6 && value == 0)); }
        if (off == 4 || off == 0x44 || off == 0x80 || off == 0xa0) {
            assert(!(value >> 16));
            if (off == 4) {
                assert(!(value & 0x141));
                /* S10 port, mode 13: the root port forwards only with the host memory in
                 * place and the endpoint memory-only; it stops only after the endpoint. */
                if (value & 4) { assert(mode >= 13 && host_allocs && (memory[9][0x2004/4] & 7) == 2); bme_ever = 1; }
                else assert(!(memory[9][0x2004/4] & 4));
            }
            if (off == 0x44) assert(!(value & 0x8000));
            writes++;
            if (writes != drop_write) {
                memory[i][off/4] = (before & 0xffff0000) | value;
                if (off == 0x44) memory[i][off/4] |= before & 0x8000; /* W1C zero preserves PME_Status. */
            }
            return;
        }
        if (off == 0x710) mask = 0x3f0000;
        if (off == 0x80c) mask = 0x21f00;
        if (off == 0x7c) { mask = 0x383ff; assert(memory[8][0x8bc/4] & 1); }
        if (off == 0x8bc) mask = 1;
        if (off == 0xb40) { mask = UINT32_MAX; assert(value == 26); }
    }
    assert(mask && !((before ^ value) & ~mask));
    writes++;
    if (scenario == 6 && i == 4 && off == 0x2c && before == 1 && value == 0) return;
    if (scenario == 7 && i == 5 && off == 0x80 && value == 0xc1) return;
    if (writes != drop_write) {
        memory[i][off/4] = value;
        if (i == 7 && off == 0x1050 && value == 0x1d0c) {
            if (scenario == 8 || scenario == 9) memory[i][off/4] &= ~8u;
            if (scenario == 10) memory[i][off/4] &= ~4u;
            if (scenario == 11) invalid_profile_once = 1;
        }
    }
}
/* bsd/dev/b2l_shub.c: the pins the chip shares a register with, changed under one lock; it has to be GPG0's bank */
void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);
void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value) {
    if (reg == alive164 || reg == alive164 + 2) {       /* round 164: the pin the chip wakes the phone with */
        assert(nap164 && mask == 0xf0000000u && value == (reg == alive164 ? 0 : 0x10000000u));
        *reg = (*reg & ~mask) | value;
        return;
    }
    for (unsigned i = 0; i < maps; i++) {
        const uintptr_t off = (uintptr_t)reg - (uintptr_t)memory[i];
        if (off < 0x4000) {
            assert(physical[i] == 0x10430000);
            host_write((uintptr_t)memory[i], (unsigned)off, (host_read((uintptr_t)memory[i], (unsigned)off) & ~mask) | (value & mask));
            return;
        }
    }
    assert(0);
}
'''

post = r'''
static void reset(unsigned which, unsigned failure) {
    maps = unmaps = writes = drop_write = link_polls = 0;
    trained = gen1_reads = log_size = invalid_profile_once = 0;
    endpoint_reads = endpoint_fault = atu_enable_write = fault_served = 0;
    enabled_at = 0; memset(atu, 0, sizeof(atu));
    memset(atu0, 0, sizeof(atu0)); chip_reads = chip_fault = config_writes = 0;
    erom_reads = erom_fault = 0; memset(erom, 0, sizeof(erom));
    wrapper_reads[0] = wrapper_reads[1] = r4_cap_reads = core_fault = 0;
    bank_reads = bank_writes = tcm_fault = 0; bank_index = 7;
    fw_reads = fw_writes = fw_guards = fw_fault = fw_drop_word = fw_windows = fw_drop_window = 0;
    if (mode >= 10) { firmware_fixture_setup(); memset(firmware_ram, 0, sizeof(firmware_ram)); }
    for (unsigned b = 0; b < 13; b++) bank_info[b] = mode >= 10 ? (b == 4 ? 0x88c07 : 0x108c0f) : b < 5 ? 0x203 : 0xf;
    thread_starts = thread_fail = threads_released = deferred_s = 0;
    host13_fault = host_allocs = cleans = flushes = bme_ever = hostready13 = db0_13 = ioctl14_db = iovar15_db = 0; mailbox13 = 0;
    firmware_mac_mode = 0; memset(chip16, 0, sizeof(chip16)); have16 = up17 = 0;
    nposted15 = 1; posted15[0] = 2;     /* the first ioctl's answer takes buffer 1 */
    nev18 = 4; ev18[0] = 3; ev18[1] = 4; ev18[2] = 5; ev18[3] = 6; escan18 = scan18_next = escans18 = scan18_directed = 0;
    d2h_total13 = h2d_seen13 = clm19_got = clm19_chunks = clm19_loaded = country19 = 0;
    memset(mask18, 0, 16);
    rx22_db = 0; rx22_take = RX_COUNT; rxbufpost24 = 0;
    j23_link = j23_flow = j23_tx_r = j23_msg = j23_keys = j23_offers = j23_left = j23_fault = j23_rx_w = j23_tx_cw = 0;
    j23_nocmplt = 0;
    j26_silent = j26_downs = 0;
    j26_notx = j26_stuck = j26_burst = j26_lost1 = j26_gone = j26_pm = j26_joins = j26_tx_items = j26_rx_items = j26_torn = 0;
    j23_allmulti = j23_rekey = j23_arp = net_attached = net_up = net_inputs = net_dequeues = net_reports = 0;
    nrx23_free = 0; memset(j23_spa, 0, 6);
    sta_started = sta_step = sta_done_n = sta_heard = sta_heard_resets = sta_joined = sta_left_n = net_wireless = 0;
    plan134_n = plan134_dwell = plan134_refuse = plan134_silent = plan134_listed = plan134_whole = plan134_asked = 0;
    on135_asked = on135_listed = 0;
    plan134_told = plan134_refused_told = plan134_again = plan134_networks = plan134_now_silent = 0;
    gives134 = gives134_asked = deaf134 = 0; plan134_believed = 0;
    wanted182 = on182 = open182 = sent182 = mif182 = taken182 = mask182 = events182 = offered182 = 0; pm182 = mpc182 = infra182 = 1; beacon182 = 100;
    told144 = sent144 = failed144 = heard144 = asked175 = 0; memset(asked144, 0, sizeof(asked144));
    lit148 = pm148 = pm148_n = 0;
    gone144 = step144 = reads144 = writes144 = moves144 = tx_db144 = pair144 = keys144 = quick144 = mark144 = 0;
    air_steps = air_done_n = air_begun_n = air_cut_said = air_called_off = air_final = air_joined_ms = air_ending_n = 0;
    net_wireless_calls = net_wireless_early = 0;
    memset(host_cpu, 0, sizeof(host_cpu)); memset(host_dram, 0, sizeof(host_dram)); memset(host_dev, 0, sizeof(host_dev));
    wifi_host = NULL; wifi_host_pa = 0; wifi_master = 0;
    memset(tcm11, 0, sizeof(tcm11)); vector0 = 0; r4_io = 0x21; r4_reset = 0;
    r4_running = r4_runs = run_polls = status_stuck = boot_fault = nvram_fixture_bytes = 0;
    memset(wrapper_values, 0, sizeof(wrapper_values)); wrapper_values[0][0] = 1; wrapper_values[1][0] = 0x21;
    erom[0] = 0x4bf80001; erom[1] = 0x39000201; erom[2] = 0x18000005;
    erom[3] = 0x4bf83c01; erom[4] = 0x42000201; erom[5] = 0x18001005; erom[6] = 0xf;
    original_viewport = 0;
    now_us = 0; fail_map = failure; scenario = which;
    memset(memory, 0, sizeof(memory)); memset(logs, 0, sizeof(logs));
    memory[1][0x84/4] = 1;
    for (unsigned off = 0x2030; off <= 0x2044; off += 4) memory[3][off/4] = 0x200000;
    for (unsigned off = 0x3034; off <= 0x3044; off += 4) memory[3][off/4] = 0x3f0002;
    memory[4][0x74/4] = 0xf15400;
    memory[4][0x1d0/4] = memory[4][0x288/4] = memory[4][0x28c/4] = memory[4][0x290/4] = 1;
    memory[4][0xc/4] = memory[4][0x10/4] = memory[4][0x14/4] = 0x55;
    memory[4][0x18/4] = 0x12; memory[4][0xf4/4] = 0x20;
    memory[4][0x1b8/4] = 0x80; memory[4][0x2c8/4] = 0xaaaa0555;
    memory[7][0x1044/4] = 0x8040; memory[7][0x1050/4] = 0x80000101;
    if (which >= 8 && which <= 11) memory[7][0x1050/4] = which == 9 ? 0x1d82 : 0x1d02;
    memory[8][0] = 0x123416c3;
    memory[8][4/4] = 0xdead0144; /* BME, parity and SERR must be cleared before training. */
    memory[8][0x44/4] = 0xbeef8003; /* PME_Status must not be acknowledged by copying it. */
    memory[8][0x18/4] = 0xa5000000; /* Preserve the bridge latency byte. */
    memory[8][0x0c/4] = 0x00010000; /* Type-1 bridge, not endpoint BAR2 at +0x18. */
    memory[9][0x2000/4] = 0x447514e4;
    memory[9][0x2004/4] = 0x00100000;
    original_endpoint_command = 0x00100000; original_bar0 = 4;
    memory[9][0x2008/4] = 0x02800005;
    memory[9][0x202c/4] = 0x437514e4;
    memory[9][0x2010/4] = 4; memory[9][0x2080/4] = 0x18001000;
    memory[10][0] = 0x14834375; memory[10][1] = 0x48000000;
    memory[10][0xfc/4] = 0x18100000;
    if (mode >= 7) {
        memory[10][0] = 0x10054375; memory[10][1] = 0x58400009;
        memory[10][0xfc/4] = 0x18111000;
    }
    if (mode >= 8) {
        /* Only the fixed target witnesses are relevant to this MMIO fixture;
         * full table semantics are independently checked by test_wifi_erom.py. */
        memset(erom, 0, sizeof(erom));
        erom[0x44/4] = 0x4bf83e01; erom[0x48/4] = 0x0f084411; erom[0x50/4] = 0x18002005;
        erom[0x68/4] = 0x181020c5; erom[0x70/4] = 0x4bf83c01; erom[0x74/4] = 0x40084411;
        erom[0x7c/4] = 0x18003005; erom[0xa0/4] = 0x181030c5; erom[132] = 0xf;
    }
}
static void verify_quiet(void) {
    assert(!(memory[0][0x71c/4] & 1));
    assert(memory[1][0x80/4] == 0 && memory[1][0x84/4] == 1);
    assert(!memory[2][0x20/4] && !memory[2][0x24/4] && !memory[2][0x28/4]);
    assert(!(memory[4][0x2c/4] & 1));
    uint32_t original_lane = scenario >= 8 && scenario <= 11 ?
        (scenario == 9 ? 0x1d82 : 0x1d02) : 0x80000101;
    assert(memory[7][0x1044/4] == 0x8040 && memory[7][0x1050/4] == original_lane);
    assert(memory[4][0x18/4] == 0x12 && memory[4][0xf4/4] == 0x20);
    assert(memory[4][0x1b8/4] == 0x80 && memory[4][0x2c8/4] == 0xaaaa0555);
    assert(strstr(logs, "power probe restore verified"));
    if (strstr(logs, "Gen1 probe begin:"))
        assert(!(memory[4][0xc/4] | memory[4][0x10/4] | memory[4][0x14/4]));
    assert(unmaps == (mode >= 6 ? 11u : mode + 5) && link_polls <= 500 &&
        now_us < (mode >= 26 ? 240000000u : mode >= 24 ? 110000000u : mode >= 23 ? 95000000u : mode >= 22 ? 70000000u : mode >= 18 ? 60000000u : mode >= 16 ? 40000000u : mode >= 11 ? 20000000u : mode == 10 ? 7000000u :
                  1000000u));
    if (mode >= 11) assert(!r4_running && !r4_reset && r4_io == 0x21); /* Halted before power-off. */
    if (mode >= 5) {
        uint32_t expected_control = endpoint_fault == 7 || endpoint_fault == 10 ? 0x80000000 : 0;
        if (endpoint_fault == 16) expected_control = UINT32_MAX;
        assert(atu[1] == expected_control && memory[8][0x900/4] == (endpoint_fault == 8 ? UINT32_MAX : original_viewport));
        assert(memory[8][0x18/4] == 0xa5000000);
    }
    if (mode >= 6) {
        assert(atu0[1] == (chip_fault == 8 || chip_fault == 10 ? 0x80000000u : 0));
        int erom_dirty_command = mode >= 7 && (erom_fault == 4 || erom_fault == 12);
        if (mode >= 8 && (core_fault == 7 || core_fault == 9)) erom_dirty_command = 1;
        if (mode >= 9 && tcm_fault == 5) erom_dirty_command = 1;
        if (mode == 10 && (fw_fault == 7 || fw_fault == 9)) erom_dirty_command = 1;
        assert(memory[9][0x2004/4] == (original_endpoint_command | (chip_fault == 6 || chip_fault == 9 || erom_dirty_command ? 2u : 0)));
        uint32_t expected_bar = chip_fault == 6 || chip_fault == 9 || erom_dirty_command ? 0x14400004u : chip_fault == 11 ? 0 : original_bar0;
        uint32_t expected_window = chip_fault == 6 || chip_fault == 7 || chip_fault == 9 ?
            0x18000000u : chip_fault == 13 ? UINT32_MAX : 0x18001000u;
        if (mode >= 7 && (erom_fault == 4 || erom_fault == 10 || erom_fault == 12)) expected_window = 0x18111000;
        if (mode >= 8 && core_fault == 7) expected_window = 0x18103000;
        if (mode >= 8 && (core_fault == 8 || core_fault == 9)) expected_window = 0x18002000;
        if (mode >= 9 && tcm_fault == 5) expected_window = 0x18002000;
        if (mode == 10 && fw_fault == 7) expected_window = 0x170000;
        if (mode == 10 && fw_fault == 8) expected_window = 0x18102000;
        if (mode == 10 && fw_fault == 9) expected_window = 0x2ac000;
        assert(memory[9][0x2010/4] == expected_bar && memory[9][0x2014/4] == (chip_fault == 12 ? 1u : 0));
        assert(memory[9][0x2080/4] == expected_window);
    }
}
int main(void) {
    reset(0, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(strstr(logs, "Gen1 link up:") && strstr(logs, "Gen1 quiesce verified"));
    assert(link_polls == 3 && !(memory[8][4/4] & 4));
    unsigned normal_writes = writes;
    for (unsigned which = 1; which <= 5; which++) {
        reset(which, 0); b2l_wifi_diag_start(); verify_quiet();
        assert(!strstr(logs, "Gen1 link up:"));
        assert(strstr(logs, "Gen1 quiesce verified"));
        if (which == 1) assert(link_polls == 500);
        if (which == 4) assert(link_polls == 2); /* Absolute 500 ms deadline. */
    }
    reset(0, 0); memory[8][0] = 0; b2l_wifi_diag_start(); verify_quiet();
    assert(strstr(logs, "Gen1 link up:")); /* Root identity may not be programmed yet. */
    for (unsigned failure = 1; failure <= 9; failure++) {
        reset(0, failure); b2l_wifi_diag_start();
        assert(!writes && !gen1_reads && maps == failure && unmaps == failure - 1);
    }
    reset(0, 0); memory[4][0x1d0/4] = 0; b2l_wifi_diag_start();
    assert(!gen1_reads && !strstr(logs, "Gen1 probe begin:") && strstr(logs, "Gen1 probe skipped:"));
    verify_quiet();
    reset(0, 0); memory[2][0x20/4] = 2; b2l_wifi_diag_start();
    assert(!gen1_reads && strstr(logs, "Gen1 probe skipped: CLKREQ"));
    assert(memory[2][0x20/4] == 2 && !(memory[0][0x71c/4] & 1));
    assert(!(memory[1][0x84/4] & 32) && unmaps == 9);
    /* A lost write anywhere, including cleanup, must not leave power/reset or
     * root bus mastering enabled. Training requires all actual PHY values. */
    unsigned bits_diagnostic = 0, reset_diagnostic = 0, pci_diagnostic = 0;
    for (unsigned failure = 1; failure <= normal_writes; failure++) {
        reset(0, 0); drop_write = failure; b2l_wifi_diag_start(); verify_quiet();
        if (strstr(logs, "Gen1 root DBI ID=")) assert(!(memory[8][4/4] & 4));
        if (strstr(logs, "bits mismatch pa=0x13ed0000 off=0xf4 mask=0x11 before=0x20 got=0x20 want=0x11")) {
            bits_diagnostic++;
            assert(strstr(logs, "stage=phy-calibration polls=0 last_ELBI=0"));
        }
        if (strstr(logs, "reset pulse mismatch off=0x288 got=0 want=1")) {
            reset_diagnostic++;
            assert(strstr(logs, "stage=phy-calibration polls=0 last_ELBI=0"));
        }
        if (strstr(logs, "PCI control mismatch off=0x4 mask=0x147 before=0xdead0144 got=0xdead0144 want=0x2")) {
            pci_diagnostic++;
            assert(strstr(logs, "stage=root-policy polls=0 last_ELBI=0"));
        }
    }
    assert(bits_diagnostic && reset_diagnostic && pci_diagnostic);
    /* Replay the exact hardware mismatch, keeping the vendor write of 0x1d0c.
     * A different baseline, another missing bit or all-ones readback must stop. */
    reset(8, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(strstr(logs, "Gen1 link up:") && strstr(logs, "Gen1 quiesce verified"));
    assert(strstr(logs, "observed board readback before=0x1d02 wrote=0x1d0c got=0x1d04"));
    unsigned board_writes = writes;
    for (unsigned failure = 1; failure <= board_writes; failure++) {
        reset(8, 0); drop_write = failure; b2l_wifi_diag_start(); verify_quiet();
    }
    for (unsigned fault = 9; fault <= 11; fault++) {
        reset(fault, 0); b2l_wifi_diag_start(); verify_quiet();
        assert(!link_polls && !strstr(logs, "Gen1 root DBI ID="));
        assert(strstr(logs, "PHY SYSREG profile mismatch"));
        assert(strstr(logs, "stage=phy-calibration polls=0") && strstr(logs, "Gen1 quiesce verified"));
    }
    for (unsigned fault = 6; fault <= 7; fault++) {
        reset(fault, 0); b2l_wifi_diag_start();
        assert(strstr(logs, "Gen1 quiesce FAILED") && strstr(logs, "power probe restore verified"));
        assert(!(memory[0][0x71c/4] & 1) && !(memory[1][0x84/4] & 32));
        assert(!memory[2][0x20/4] && !(memory[2][0x24/4] & 4));
        assert(now_us < 1000000 && unmaps == 9 && writes < normal_writes + 20);
    }
    puts("Gen1: exact MMIO boundaries, PHY profile, reset/power ordering, no BME/ATU/endpoint access, deadline, dropped writes and quiescence passed");
    mode = 5;
    reset(8, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(endpoint_reads == 4 && strstr(logs, "endpoint identity verified: 14e4:4475 subsystem 14e4:4375 PCI revision=5 class=0x28000"));
    assert(strstr(logs, "endpoint probe end: stage=complete cleanup=verified"));
    unsigned endpoint_writes = writes;
    for (unsigned failure = 1; failure <= endpoint_writes; failure++) {
        reset(8, 0); drop_write = failure; b2l_wifi_diag_start(); verify_quiet();
        assert(endpoint_reads <= 4);
    }
    for (unsigned failure = 1; failure <= 10; failure++) {
        reset(8, failure); b2l_wifi_diag_start();
        assert(!writes && !endpoint_reads && maps == failure && unmaps == failure - 1);
    }
    for (unsigned fault = 1; fault <= 19; fault++) {
        reset(8, 0); endpoint_fault = fault;
        if (fault == 7) atu[1] = 0x80000000; /* Existing active region must not be changed. */
        if (fault == 8) memory[8][0x900/4] = UINT32_MAX; /* Unsupported unrolled ATU. */
        if (fault == 16) atu[1] = UINT32_MAX;
        if (fault == 18) memory[8][0x0c/4] = 0;
        b2l_wifi_diag_start(); verify_quiet();
        if (fault == 1 || fault == 2 || fault == 6 || fault == 11 || fault == 14) assert(endpoint_reads == 1);
        if (fault == 3) assert(endpoint_reads == 2);
        if (fault == 13) assert(endpoint_reads == 3);
        if (fault == 4 || fault == 10) assert(endpoint_reads == 4);
        if (fault == 5 || fault == 7 || fault == 8 || fault == 9 || fault == 12 || fault == 15 || fault == 16 || fault == 17 || fault == 18 || fault == 19)
            assert(!endpoint_reads);
        if (fault == 10) {
            assert(strstr(logs, "cleanup=FAILED") && strstr(logs, "Gen1 quiesce FAILED"));
            assert(writes < endpoint_writes + 20);
        } else assert(!strstr(logs, "endpoint identity verified:") && strstr(logs, "Gen1 quiesce verified"));
    }
    reset(8, 0); original_viewport = memory[8][0x900/4] = 0x80000002;
    b2l_wifi_diag_start(); verify_quiet();
    assert(endpoint_reads == 4 && strstr(logs, "endpoint identity verified:"));
    reset(8, 0); atu[0] = atu[2] = atu[3] = atu[4] = atu[5] = atu[6] = UINT32_MAX;
    b2l_wifi_diag_start(); verify_quiet();
    assert(endpoint_reads == 4 && strstr(logs, "endpoint identity verified:"));
    reset(1, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(link_polls == 500 && !endpoint_reads && !atu_enable_write);
    puts("Endpoint: exact read-only CFG0 scope, ATU1/bus guards and cleanup, link/deadline checks, all mapping/dropped-write failures passed");
    mode = 6;
    reset(8, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(chip_reads == 3 && strstr(logs, "chipcommon identity verified: chip=0x4375 revision=3 package=8 interconnect=1"));
    assert(strstr(logs, "chipcommon probe end: stage=complete cleanup=verified"));
    unsigned chip_writes = writes;
    for (unsigned failure = 1; failure <= chip_writes; failure++) {
        reset(8, 0); drop_write = failure; b2l_wifi_diag_start(); verify_quiet();
        assert(chip_reads <= 3);
    }
    for (unsigned failure = 1; failure <= 11; failure++) {
        reset(8, failure); b2l_wifi_diag_start();
        assert(!writes && !endpoint_reads && !chip_reads && maps == failure && unmaps == failure - 1);
    }
    for (unsigned fault = 1; fault <= 14; fault++) {
        reset(8, 0); chip_fault = fault;
        if (fault == 10) atu0[1] = 0x80000000;
        if (fault == 11) memory[9][0x2010/4] = 0;
        if (fault == 12) memory[9][0x2014/4] = 1;
        if (fault == 13) memory[9][0x2080/4] = UINT32_MAX;
        b2l_wifi_diag_start(); verify_quiet();
        if (fault >= 6 && fault <= 9) {
            assert(strstr(logs, "chipcommon probe end:") && strstr(logs, "cleanup=FAILED"));
            assert(strstr(logs, "Gen1 quiesce FAILED") && strstr(logs, "power probe restore verified"));
            assert(writes < chip_writes + 25);
            assert(chip_reads == (fault == 9 ? 0u : 3u));
        } else {
            assert(!strstr(logs, "chipcommon identity verified:") && strstr(logs, "Gen1 quiesce verified"));
            assert(chip_reads == (fault >= 10 ? 0u : fault == 3 ? 2u : fault == 4 ? 3u : 1u));
        }
    }
    reset(8, 0); original_endpoint_command = memory[9][0x2004/4] = 0xabcd0400;
    original_bar0 = memory[9][0x2010/4] = 0x14400004;
    original_viewport = memory[8][0x900/4] = 0x80000002;
    b2l_wifi_diag_start(); verify_quiet();
    assert(chip_reads == 3 && strstr(logs, "chipcommon identity verified:"));
    puts("Chipcommon: first-page reads, BAR0/window/command and ATU0 cleanup, no BME/RAM/chip writes, map and dropped-write failures passed");
    mode = 7;
    reset(8, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(erom_reads == 7 && strstr(logs, "EROM capture complete: words=7"));
    unsigned erom_writes = writes;
    for (unsigned failure = 1; failure <= erom_writes; failure++) {
        reset(8, 0); drop_write = failure; b2l_wifi_diag_start(); verify_quiet();
        assert(erom_reads <= 7);
    }
    for (unsigned fault = 1; fault <= 12; fault++) {
        if (fault == 11) continue;
        reset(8, 0); erom_fault = fault;
        if (fault == 1) erom[0] = UINT32_MAX;
        if (fault == 2 || fault == 9) memset(erom, 0, sizeof(erom));
        if (fault == 5) memory[10][0] = 0x10044375;
        if (fault == 6) memory[10][0xfc/4] = 0x18112000;
        if (fault == 7) {
            erom[2] = 0x1800003d; erom[3] = 0xf; /* Untagged address high. */
            erom[4] = 0x2008; erom[5] = 0xf; /* Untagged size high. */
        }
        if (fault == 8) erom[2] = UINT32_MAX;
        if (fault == 9) erom[895] = 0xf;
        b2l_wifi_diag_start(); verify_quiet();
        if (fault == 4 || fault == 10 || fault == 12) {
            assert(strstr(logs, "cleanup=FAILED") && strstr(logs, "Gen1 quiesce FAILED"));
            assert(strstr(logs, "power probe restore verified"));
        } else assert(strstr(logs, "Gen1 quiesce verified"));
        if (fault == 1 || fault == 3 || fault == 4) assert(erom_reads == 1);
        if (fault == 2 || fault == 9) assert(erom_reads == 896);
        if (fault == 5 || fault == 6) assert(!erom_reads && !strstr(logs, "EROM capture begin:"));
        if (fault == 7 || fault == 10 || fault == 12) assert(erom_reads == 7);
        if (fault == 8) assert(erom_reads == 3);
        if (fault == 7 || fault == 9 || fault == 10 || fault == 12) assert(strstr(logs, "EROM capture complete:"));
        else assert(!strstr(logs, "EROM capture complete:"));
        assert(writes < erom_writes + 4000);
    }
    puts("EROM: measured page only, 896-word/deadline bounds, data extensions vs terminators, invalid data and cleanup faults passed");
    mode = 8;
    reset(8, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(wrapper_reads[0] == 3 && wrapper_reads[1] == 3 && r4_cap_reads == 1);
    assert(strstr(logs, "core snapshot complete: wrappers=2 R4_capabilities=read"));
    unsigned core_writes = writes;
    for (unsigned failure = 1; failure <= core_writes; failure++) {
        reset(8, 0); drop_write = failure; b2l_wifi_diag_start(); verify_quiet();
        assert(wrapper_reads[0] <= 3 && wrapper_reads[1] <= 3 && r4_cap_reads <= 1);
    }
    for (unsigned fault = 1; fault <= 9; fault++) {
        reset(8, 0); core_fault = fault;
        if (fault == 1) wrapper_values[1][0] = 0;
        if (fault == 2) wrapper_values[1][0] = 3;
        if (fault == 3) wrapper_values[1][2] = 1;
        if (fault == 4) wrapper_values[0][0] = UINT32_MAX;
        b2l_wifi_diag_start(); verify_quiet();
        if (fault <= 3) {
            assert(!r4_cap_reads && strstr(logs, "core snapshot complete: wrappers=2 R4_capabilities=skipped"));
        }
        if (fault == 4 || fault == 6 || fault == 7) assert(wrapper_reads[0] == 1 && !wrapper_reads[1] && !r4_cap_reads);
        if (fault >= 7) {
            assert(strstr(logs, "cleanup=FAILED") && strstr(logs, "Gen1 quiesce FAILED"));
            assert(strstr(logs, "power probe restore verified"));
        } else assert(strstr(logs, "Gen1 quiesce verified"));
    }
    static const unsigned witness_offsets[] = { 0x44, 0x48, 0x50, 0x68, 0x70, 0x74, 0x7c, 0xa0 };
    for (unsigned i = 0; i < 8; i++) {
        reset(8, 0); erom[witness_offsets[i]/4] ^= 0x1000; b2l_wifi_diag_start(); verify_quiet();
        assert(!wrapper_reads[0] && !wrapper_reads[1] && !r4_cap_reads);
        assert(strstr(logs, "core snapshot skipped: measured EROM witnesses/count differ"));
    }
    reset(8, 0); erom[132] = 0; erom[133] = 0xf; b2l_wifi_diag_start(); verify_quiet();
    assert(erom_reads == 134 && !wrapper_reads[0] && !strstr(logs, "core snapshot begin:"));
    puts("Core state: measured EROM witnesses, fixed read-only wrappers, gated/reset R4 rejection and dropped-write/cleanup failures passed");
    mode = 9;
    reset(8, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(bank_reads == 13 && bank_writes == 14 && bank_index == 7);
    /* Five 4-KiB banks and eight 128-KiB banks cover both unit-size encodings. */
    assert(strstr(logs, "TCM inventory end: stage=complete banks=13 bytes=1069056 selector_restore=verified"));
    unsigned tcm_writes = writes;
    for (unsigned failure = 1; failure <= tcm_writes; failure++) {
        reset(8, 0); drop_write = failure; b2l_wifi_diag_start(); verify_quiet();
        assert(bank_reads <= 13 && bank_index == 7);
        assert(!strstr(logs, "selector_restore=FAILED"));
    }
    for (unsigned fault = 1; fault <= 11; fault++) {
        reset(8, 0); tcm_fault = fault;
        if (fault == 10) wrapper_values[1][0] = 1; /* Running R4: no selector access. */
        b2l_wifi_diag_start(); verify_quiet();
        if (fault == 1 || (fault >= 8 && fault <= 10)) assert(!bank_writes && !bank_reads);
        if (fault == 2) assert(bank_reads == 1 && bank_index == 7);
        if (fault == 3) assert(bank_reads == 6 && bank_index == 7);
        if (fault == 4) assert(bank_reads == 1 && bank_index == 7);
        if (fault == 5) assert(bank_reads == 1 && bank_index == 0);
        if (fault == 6) assert(bank_reads == 13 && bank_index == 12 && bank_writes == 16);
        if (fault == 7) assert(!bank_reads && bank_writes == 2 && bank_index == 7);
        if (fault == 11) assert(!bank_reads && bank_writes == 2 && bank_index == 7);
        if (fault == 5 || fault == 6) {
            assert(strstr(logs, "selector_restore=FAILED") && strstr(logs, "cleanup=FAILED"));
            assert(strstr(logs, "power probe restore verified"));
        } else assert(bank_index == 7 && strstr(logs, "Gen1 quiesce verified"));
    }
    for (unsigned i = 0; i < 8; i++) {
        reset(8, 0); erom[witness_offsets[i]/4] ^= 0x1000; b2l_wifi_diag_start(); verify_quiet();
        assert(!wrapper_reads[0] && !bank_reads && !bank_writes);
    }
    reset(8, 0); erom[132] = 0; erom[133] = 0xf; b2l_wifi_diag_start(); verify_quiet();
    assert(!wrapper_reads[0] && !bank_reads && !bank_writes);
    /* Same clock/forced-clock/reset guards also apply to the mutation mode. */
    for (unsigned fault = 1; fault <= 3; fault++) {
        reset(8, 0);
        if (fault == 1) wrapper_values[1][0] = 0;
        if (fault == 2) wrapper_values[1][0] = 0x23;
        if (fault == 3) wrapper_values[1][2] = 1;
        b2l_wifi_diag_start(); verify_quiet();
        assert(!bank_reads && !bank_writes && strstr(logs, "TCM inventory skipped:"));
    }
    puts("TCM inventory: halted measured R4, selector-only writes, bounded 13-bank sizing, both units and selector restoration/fault guards passed");
    mode = 10;
    for (unsigned fault = 1; fault <= 10; fault++) {
        reset(8, 0); firmware_fault = fault; b2l_wifi_diag_start();
        assert(!maps && !writes && strstr(logs,"firmware input absent/invalid; no MMIO access"));
    }
    reset(8, 0); b2l_wifi_diag_start(); verify_quiet();
    assert(fw_writes == sizeof(firmware_ram)/4 && fw_reads == fw_writes);
    assert(!memcmp(firmware_ram, firmware_fixture, sizeof(firmware_ram)));
    assert(strstr(logs,"firmware download complete: bytes=1297036 readback=verified R4=halted"));
    unsigned normal_windows = fw_windows;
    for (unsigned fault = 1; fault <= 10; fault++) {
        reset(8, 0); fw_fault=fault;
        if (fault == 10) bank_info[1] ^= 0x8000; /* Same size, changed raw profile. */
        b2l_wifi_diag_start(); verify_quiet();
        assert((strstr(logs,"firmware download complete:") != NULL) == (fault == 8));
        if (fault <= 3) assert(fw_reads==1024 && fw_writes==1024);
        if (fault == 4 || fault == 10) assert(!fw_reads && !fw_writes);
        if (fault == 5) assert(fw_reads==5 && fw_writes==16);
        if (fault == 6) assert(!fw_reads && fw_writes==16);
        if (fault == 7) assert(fw_reads==16 && fw_writes==16);
        if (fault >= 7 && fault <= 9) {
            assert(strstr(logs,"cleanup=FAILED") && strstr(logs,"power probe restore verified"));
        } else assert(strstr(logs,"Gen1 quiesce verified"));
    }
    const unsigned lost_words[]={1,16,17,1024,1025,160000,sizeof(firmware_ram)/4};
    for (unsigned i=0;i<sizeof(lost_words)/sizeof(lost_words[0]);i++) {
        reset(8,0);fw_drop_word=lost_words[i];b2l_wifi_diag_start();verify_quiet();
        assert(fw_reads==fw_drop_word && fw_writes >= fw_reads && fw_writes-fw_reads < 16);
        assert(!strstr(logs,"firmware download complete:") && strstr(logs,"Gen1 quiesce verified"));
    }
    const unsigned lost_windows[]={1,2,3,317,634,normal_windows};
    for (unsigned i=0;i<sizeof(lost_windows)/sizeof(lost_windows[0]);i++) {
        reset(8,0);fw_drop_window=lost_windows[i];b2l_wifi_diag_start();verify_quiet();
        assert(!strstr(logs,"firmware download complete:") && strstr(logs,"Gen1 quiesce verified"));
    }
    for (unsigned i=0;i<8;i++) {
        reset(8,0);erom[witness_offsets[i]/4]^=0x1000;b2l_wifi_diag_start();verify_quiet();
        assert(!fw_reads && !fw_writes && !bank_reads);
    }
    reset(8,0);wrapper_values[1][0]=1;b2l_wifi_diag_start();verify_quiet();
    assert(!fw_reads && !fw_writes && !bank_reads);
    reset(8,0);tcm_fault=9;b2l_wifi_diag_start();verify_quiet();
    assert(!fw_reads && !fw_writes && !bank_reads);
    puts("Firmware: authenticated reserved input, exact measured TCM scope, full synthetic image/readback, halted R4 per page, deadline/link/readback/lost-write and cleanup guards passed");
    /* S10 port, mode 11: the DHD start sequence on the synthetic firmware. */
    mode = 11;
    static const char entries[] = "boardtype=0x1234\0boardrev=0x1101\0macaddr=00:90:4c:c5:12:38";
    uint8_t good[64] = { 0 };
    memcpy(good, entries, sizeof(entries)); /* 59 bytes, then DHD's NUL padding to 64 */
    for (unsigned bad = 1; bad <= 5; bad++) {
        uint8_t nvram[64];
        memcpy(nvram, good, sizeof(nvram));
        if (bad == 1) nvram[3] = 1;          /* a control character */
        if (bad == 2) nvram[9] = '-';        /* an entry without '=' */
        if (bad == 3) nvram[62] = 'x';       /* the last word is not zero */
        if (bad == 4) nvram[60] = 'y';       /* text after the end */
        reset(8, 0);
        if (bad != 5) firmware_fixture_nvram(nvram, sizeof(nvram)); /* 5: the firmware alone */
        b2l_wifi_diag_start();
        assert(!maps && !writes && !thread_starts && strstr(logs, "firmware input absent/invalid; no MMIO access"));
        assert((strstr(logs, "private NVRAM input rejected: bytes=64") != NULL) == (bad != 5));
    }
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); thread_fail = 1; b2l_wifi_diag_start();
    assert(!maps && !writes && thread_starts == 1 && !threads_released && !deferred_s);
    assert(strstr(logs, "mode 11: thread start failed; no MMIO access"));
    const uint32_t varaddr = 0x2ffffc - sizeof(good);
    for (unsigned fault = 0; fault <= 5; fault++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        boot_fault = fault;
        b2l_wifi_diag_start(); verify_quiet();
        assert(thread_starts == 1 && threads_released == 1 && deferred_s == 360);
        assert(strstr(logs, "private NVRAM input verified: bytes=64 entries=3 boardtype=0x1234 boardrev=0x1101"));
        assert(strstr(logs, "firmware download complete: bytes=1297036 readback=verified R4=halted"));
        assert(!memcmp(tcm11, firmware_fixture, 1297036));
        assert(!memcmp((uint8_t *)tcm11 + (varaddr - 0x170000), good, sizeof(good)));
        assert(tcm11[TCM11_TOP] == (fault == 0 || fault == 2 ? 0x2f0000u : 0xffef0010u));
        assert(tcm11[(varaddr - 8 - 0x170000) / 4] == 0xfeedc0de && tcm11[(varaddr - 4 - 0x170000) / 4] == 128);
        for (unsigned b = 0; b < 128; b++)
            assert(((uint8_t *)tcm11)[varaddr - 136 - 0x170000 + b] == (uint8_t)(0xa5u ^ b));
        assert(vector0 == (fault == 3 || fault == 4 ? 0 : 0x2e211407u));
        assert(r4_runs == (fault <= 2 ? 1u : 0u));
        assert(strstr(logs, "cleanup=verified") && strstr(logs, "Gen1 quiesce verified"));
        assert(strstr(logs, "mode 11: deferred run finished"));
        if (fault <= 2) {
            assert(strstr(logs, "R4 released: firmware running"));
            assert(strstr(logs, "firmware boot end: R4 ran, halted again"));
        }
        if (fault == 0 || fault == 2) {
            assert(strstr(logs, "shared at 0x2f0000 after 2 polls: flags="));
            assert(strstr(logs, "console at 0x2f0100: buffer=0x2f1000 size=8192 index="));
            assert(strstr(logs, "console: RTE (PCIE-MSG_BUF) 17.10.157 (r) on BCM4375 r5 @ 37.4/168.0/1600.0MHz\n"));
            assert(strstr(logs, "console: 000000.007 pciedev ready\n"));
            assert(strstr(logs, "console: last line without newline\n"));
            assert(strstr(logs, "lines=4\n"));
            assert((strstr(logs, "firmware trap: type=0x100 epc=0x101") != NULL) == (fault == 2));
        }
        if (fault == 1) assert(strstr(logs, "shared area not published: last word=0xffef0010 after 100 polls"));
        if (fault == 3) assert(strstr(logs, "firmware boot stopped: reset vector before=0 got=0 want=0x2e211407"));
        if (fault == 4) assert(strstr(logs, "firmware boot stopped: reset vector before=0xffffffff"));
        if (fault >= 3) assert(!strstr(logs, "R4 released"));
        if (fault == 5) assert(strstr(logs, "R4 wrapper resetstatus stays 0x1") &&
            strstr(logs, "firmware boot end: R4 never ran, halted again"));
    }
    puts("Firmware boot: NVRAM layout guard, deferred thread, DHD NVRAM/token/seed/vector order, release and re-halt, shared/console/trap reads, read-only RAM while running passed");
    /* S10 port, mode 12: the host-side layout, read only, then 2 s more. */
    mode = 12;
    for (unsigned fault = 0; fault <= 1; fault++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        boot_fault = fault ? 1 : 0;
        b2l_wifi_diag_start(); verify_quiet();
        assert(thread_starts == 1 && threads_released == 1 && deferred_s == 360 && r4_runs == 1);
        assert(strstr(logs, "mode 12: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "firmware boot end: R4 ran, halted again"));
        if (fault) {
            /* no shared area: nothing of mode 12 is read */
            assert(strstr(logs, "shared area not published") && !strstr(logs, "rings info at"));
            continue;
        }
        assert(strstr(logs, "shared flags 0x7 (IPC revision 7): none"));
        assert(strstr(logs, "lfrag_pkts=16 max_host_rxbufs=64 dma_rxoffset=0 h2d_mb=0x2f0500 d2h_mb=0x2f0504 "
            "rings_info=0x2f0400"));
        assert(strstr(logs, "flags2=0x12"));
        assert(strstr(logs, "h2d mailbox data at 0x2f0500: 0\n") && strstr(logs, "d2h mailbox data at 0x2f0504: 0\n"));
        assert(strstr(logs, "rings info at 0x2f0400: ringmem=0x2f0600 h2d_w=0x2f0700 h2d_r=0x2f0710 "
            "d2h_w=0x2f0720 d2h_r=0x2f0730 max_tx_flowrings=40 submission=42 completion=3 vdevs=8"));
        assert(strstr(logs, "ring 0: id 0 type 1 max_item 64 item 40 bytes base 0:0"));
        assert(strstr(logs, "ring 2: id 2 type 1 max_item 64 item 24 bytes base 0:0"));
        assert(strstr(logs, "ring 4: id 4 type 3 max_item 512 item 32 bytes base 0:0"));
        assert(strstr(logs, "rings: d2h write indices at 0x2f0720: 1 0 0"));
        assert(strstr(logs, "rings: h2d read indices at 0x2f0710: 0 0 0"));
        assert(strstr(logs, "after 2 s more: shared flags 0x7\n"));
        assert(strstr(logs, "console: no new text since index"));
    }
    puts("Firmware host layout: whole shared area, ring info, common rings and indices, mailboxes, a second console read, all read only, passed");
    /* S10 port, mode 13: the host side of the rings on the synthetic firmware.
     * 1 no memory, 2 a page hole, 3 not owned RAM, 4 no hostready flag,
     * 5 the firmware never takes the buffers, 6 the endpoint will not master. */
    mode = 13;
    for (unsigned fault = 0; fault <= 6; fault++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        host13_fault = fault;
        b2l_wifi_diag_start(); verify_quiet();
        assert(thread_starts == 1 && threads_released == 1 && deferred_s == 360 && r4_runs == 1);
        assert(strstr(logs, "mode 13: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "firmware boot end: R4 ran, halted again"));
        assert(!wifi_master && !(memory[8][4/4] & 4) && !(memory[9][0x2004/4] & 4));
        assert(host_allocs == (fault == 4 ? 0u : 1u));
        if (fault == 4) {
            assert(strstr(logs, "mode 13: flags 0x7 are not IPC 7 with hostready and xorcsum") && !bme_ever);
            continue;
        }
        if (fault == 1) {
            assert(strstr(logs, "mode 13: no contiguous host memory below 4 GiB") && !bme_ever && !cleans);
            continue;
        }
        if (fault == 2 || fault == 3) {
            assert(strstr(logs, "is not contiguous owned RAM below 4 GiB; kept, not used") && !bme_ever && !cleans);
            continue;
        }
        assert(strstr(logs, "mode 13: host memory 262144 bytes at pa 0x9f000000: contiguous owned RAM"));
        assert(strstr(logs, "five common rings at pa 0x9f000000, indices zero, scratch at 0x9f011000 (8 bytes), "
            "host_cap 0x801407: written and read back"));
        assert(bme_ever);
        if (fault == 6) {
            assert(strstr(logs, "bus mastering did not come on; nothing rung; off again verified"));
            assert(!hostready13 && !db0_13 && !strstr(logs, "bus mastering off again (endpoint"));
            continue;
        }
        assert(strstr(logs, "bus mastering on: root port, then endpoint") && hostready13 == 1 && db0_13 == 1);
        assert(strstr(logs, "after hostready: control submissions read 0 of 6; completion writes 0 0 0; mailbox int 0;"));
        assert(strstr(logs, "2 ioctl-response and 4 event buffers posted, control submission write index 6, DB0 0xff000006"));
        assert(strstr(logs, "bus mastering off again (endpoint, then root port); host memory kept, never reused"));
        assert(strstr(logs, "mode 13: scratch 0 0\n") && flushes == 1 && cleans >= 2);
        if (fault == 5) {
            assert(strstr(logs, "2000 ms after the posts: control submissions read 0 of 6; completion writes 0 0 0"));
            assert(!strstr(logs, " 200 ms after the posts") && !strstr(logs, "ring 2 item 0"));
            continue;
        }
        assert(strstr(logs, " 200 ms after the posts: control submissions read 6 of 6; completion writes 1 0 0; "
            "mailbox int 0x100"));
        assert(strstr(logs, "2000 ms after the posts: control submissions read 6 of 6; completion writes 1 0 0"));
        char line[200];
        snprintf(line, sizeof(line), "ring 2 item 0: type 0x2 if 0 flags 0 epoch 1 request 0x77 status 0 ring 2; "
            "0x11 0x22 %#x 0; xor 0\n", 0x01000002u ^ 0x77u ^ 0x00020000u ^ 0x11u ^ 0x22u);
        assert(strstr(logs, line));
        assert(strstr(logs, "mode 13: event buffer 2: 0xe1 0xe2 0xe3 0xe4\n"));
    }
    puts("Firmware host rings: owned contiguous memory, DHD's ring/scratch/host_cap writes, cache cleans before each doorbell, bus mastering order and its undo, posted buffers, completions read back passed");
    /* S10 port, mode 14: one ioctl after the buffers. 5: the buffers are
     * never taken, so no ioctl; 7: the ioctl gets no answer. */
    mode = 14;
    static const unsigned faults14[] = { 0, 5, 7 };
    for (unsigned k = 0; k < 3; k++) {
        unsigned fault = faults14[k];
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        host13_fault = fault;
        b2l_wifi_diag_start(); verify_quiet();
        assert(strstr(logs, "mode 14: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "bus mastering off again (endpoint, then root port)"));
        assert(!wifi_master && !(memory[8][4/4] & 4) && !(memory[9][0x2004/4] & 4) && hostready13 == 1);
        if (fault == 5) {
            assert(strstr(logs, "mode 14: the firmware took 0 of the 6 buffers; no ioctl sent") && !ioctl14_db);
            continue;
        }
        assert(ioctl14_db == 1 && db0_13 == 2);
        assert(strstr(logs, "mode 14: ioctl WLC_GET_MAGIC sent (4 bytes in and out, input at pa 0x9f011800), "
            "write index 7, DB0 0xff000007"));
        if (fault == 7) {
            assert(strstr(logs, "2000 ms after the ioctl: control submissions read 6 of 7; completion writes 1 0 0"));
            assert(!strstr(logs, "ring 2 item 1") && !strstr(logs, "ioctl-response buffer 0"));
            continue;
        }
        assert(strstr(logs, " 200 ms after the ioctl: control submissions read 7 of 7; completion writes 3 0 0; "
            "mailbox int 0x200"));
        char line[200];
        snprintf(line, sizeof(line), "ring 2 item 1: type 0xa if 0 flags 0 epoch 2 request 0xfffe status 0 ring 2; "
            "0 0 %#x 0; xor 0\n", 0x0200000au ^ 0xfffeu ^ 0x00020000u);
        assert(strstr(logs, line));
        snprintf(line, sizeof(line), "ring 2 item 2: type 0xc if 0 flags 0 epoch 3 request 0x1 status 0 ring 2; "
            "0x10004 0 %#x 0; xor 0\n", 0x0300000cu ^ 1u ^ 0x00020000u ^ 0x10004u);
        assert(strstr(logs, line));
        assert(strstr(logs, "mode 13: ioctl-response buffer 0: 0x14e46c77 0 0 0\n"));
    }
    puts("Firmware ioctl: WLC_GET_MAGIC as dhd_fillup_ioct_reqst sends it, after the buffers only, its acknowledgement, completion and answer read back passed");
    /* S10 port, mode 15: "ver", then "cur_etheraddr". 7: the first ioctl is
     * never answered, so no iovar; 8: "ver" is never answered, so no
     * cur_etheraddr. */
    mode = 15;
    static const unsigned faults15[] = { 0, 7, 8 };
    for (unsigned k = 0; k < 3; k++) {
        unsigned fault = faults15[k];
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        host13_fault = fault;
        b2l_wifi_diag_start(); verify_quiet();
        assert(strstr(logs, "mode 15: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "bus mastering off again (endpoint, then root port)"));
        assert(!wifi_master && !(memory[8][4/4] & 4) && !(memory[9][0x2004/4] & 4));
        if (fault == 7) {
            assert(strstr(logs, "mode 15: the ioctl was not answered (read 6, completions 1); no iovars sent"));
            assert(!iovar15_db);
            continue;
        }
        assert(strstr(logs, "mode 15: completion read index 3 given back; two more ioctl-response buffers posted"));
        assert(strstr(logs, "mode 15: WLC_GET_VAR ver sent (256 bytes in and out), write index 10, DB0 0xff00000a"));
        if (fault == 8) {
            assert(strstr(logs, "mode 15: ver: no completion in 2 s") && iovar15_db == 1);
            assert(!strstr(logs, "WLC_GET_VAR cur_etheraddr"));
            continue;
        }
        assert(iovar15_db == 2 && db0_13 == 4);
        assert(strstr(logs, "mode 15: ver (status 0, 32 bytes): wl0: test version 18.41.117\n"));
        assert(strstr(logs, "mode 15: WLC_GET_VAR cur_etheraddr sent (32 bytes in and out), write index 11, DB0 0xff00000b"));
        assert(strstr(logs, "mode 15: cur_etheraddr (status 0, 6 bytes): matches the NVRAM macaddr\n"));
        assert(!strstr(logs, "00:90:4c") && !strstr(logs, "0xc54c9000"));
        assert(strstr(logs, "ring 2 item 6: type 0xc"));
    }
    puts("Firmware iovars: buffers reposted, read index given back, ver then cur_etheraddr one at a time, the MAC compared and never logged passed");
    /* S10 port, mode 16: the attachment's MAC. 0: set and read back; 9: the
     * set is never answered; 10: the chip keeps its own; /chosen absent; the
     * chip's already the attachment's. */
    mode = 16;
    static const unsigned faults16[][2] = { { 0, 0 }, { 9, 0 }, { 10, 0 }, { 0, 1 }, { 0, 2 } };
    for (unsigned k = 0; k < 5; k++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        host13_fault = faults16[k][0]; firmware_mac_mode = faults16[k][1];
        b2l_wifi_diag_start(); verify_quiet();
        assert(strstr(logs, "mode 16: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "bus mastering off again (endpoint, then root port)"));
        assert(!strstr(logs, "0x5e1cb202") && !strstr(logs, "02:b2") && !strstr(logs, "0xc54c9000"));
        if (firmware_mac_mode == 1) {
            assert(strstr(logs, "mode 16: no mac-address-wifi0 in /chosen; nothing set") && db0_13 == 4);
            continue;
        }
        if (firmware_mac_mode == 2) {
            assert(strstr(logs, "mode 16: the chip's address already is the attachment's; nothing set") && db0_13 == 4);
            continue;
        }
        assert(strstr(logs, "mode 16: the chip's address is not the attachment's; completion read index 7 given back"));
        assert(strstr(logs, "mode 16: WLC_SET_VAR cur_etheraddr sent (20 bytes in and out), write index 14, DB0 0xff00000e"));
        if (host13_fault == 9) {
            assert(strstr(logs, "mode 16: cur_etheraddr: no completion in 2 s") && db0_13 == 5);
            assert(!strstr(logs, "write index 15"));
            continue;
        }
        assert(strstr(logs, "mode 16: cur_etheraddr set: status 0\n"));
        assert(strstr(logs, "mode 16: WLC_GET_VAR cur_etheraddr sent (32 bytes in and out), write index 15, DB0 0xff00000f"));
        assert(db0_13 == 6);
        assert(strstr(logs, host13_fault == 10 ? "mode 16: cur_etheraddr read back (status 0, 6 bytes): still NOT the attachment's\n"
                                               : "mode 16: cur_etheraddr read back (status 0, 6 bytes): now the attachment's\n"));
    }
    puts("Firmware MAC: the attachment's address set when the chip's differs, read back, absent/same/unanswered cases, never logged passed");
    /* S10 port, mode 17: WLC_UP, isup, the first event. After the set (MAC
     * mode 0), with the address already right (2), and WLC_UP unanswered. */
    mode = 17;
    static const unsigned faults17[][2] = { { 0, 0 }, { 0, 2 }, { 11, 2 } };
    for (unsigned k = 0; k < 3; k++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        host13_fault = faults17[k][0]; firmware_mac_mode = faults17[k][1];
        b2l_wifi_diag_start(); verify_quiet();
        assert(strstr(logs, "mode 17: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "bus mastering off again (endpoint, then root port)"));
        assert(!strstr(logs, "0x5e1cb202") && !strstr(logs, "0xc54c9000") && !strstr(logs, "buffer 0:"));
        assert(strstr(logs, "mode 17: completion read index ") &&
            strstr(logs, "given back; two more ioctl-response buffers posted"));
        const unsigned up_item = firmware_mac_mode == 2 ? 13 : 17;
        char line[160];
        snprintf(line, sizeof(line), "mode 17: ioctl 2 (WLC_UP) sent (4 bytes in and out), write index %u, DB0 %#x",
            up_item + 1, 0xff000000u | (up_item + 1));
        assert(strstr(logs, line) && up17);
        if (host13_fault == 11) {
            assert(strstr(logs, "mode 17: WLC_UP: no completion in 2 s") && !strstr(logs, "isup sent"));
            continue;
        }
        assert(strstr(logs, "mode 17: WLC_UP: status 0\n"));
        assert(strstr(logs, "mode 17: WLC_GET_VAR isup sent (32 bytes in and out)"));
        assert(strstr(logs, "mode 17: isup (status 0, 4 bytes): 1\n"));
        assert(strstr(logs, "mode 17: event 1: 48 bytes, type 54 status 0\n"));
        assert(strstr(logs, "mode 17: 1 firmware events so far\n"));
    }
    puts("Firmware up: WLC_UP and isup one at a time, the first event by type only, no address in the log passed");
    /* S10 port, mode 18: one passive scan. With the address already right
     * (2) and after the set (0); the escan refused (12); never finished (15). */
    mode = 18;
    static const unsigned faults18[][2] = { { 0, 2 }, { 0, 0 }, { 12, 2 }, { 15, 2 }, { 16, 2 }, { 17, 2 }, { 18, 2 } };
    for (unsigned k = 0; k < 7; k++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        host13_fault = faults18[k][0]; firmware_mac_mode = faults18[k][1];
        b2l_wifi_diag_start(); verify_quiet();
        assert(strstr(logs, "mode 18: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "bus mastering off again (endpoint, then root port)"));
        assert(!strstr(logs, "ModelNet") && !strstr(logs, "aa:bb") && !strstr(logs, "0xaa2211") &&
            !strstr(logs, "0xbbaa") && !strstr(logs, "0x5e1cb202") && !strstr(logs, "0xc54c9000"));
        assert(strstr(logs, "mode 17: WLC_UP: status 0\n"));
        assert(strstr(logs, "ioctl-response buffers 7 to 12 posted again, 1 used event buffers given back\n"));
        assert(strstr(logs, "console: 000001.500 wl0: escan from xx:xx:xx:xx:xx:xx\n") && !strstr(logs, "00:90:4c"));
        assert(strstr(logs, "mode 18: clmver (status 0, 64 bytes): API: 20.0 | Data: Model.CLM 1.2 | Creation: test\n"));
        assert(strstr(logs, "mode 18: country (status 0, 12 bytes): XZ rev 7, ccode XZ\n"));
        assert(strstr(logs, "mode 18: mpc (status 0, 4 bytes): 1\n"));
        const unsigned first = firmware_mac_mode == 2 ? 22 : 26;    /* scan_ver's item */
        char line[200];
        snprintf(line, sizeof(line), "mode 18: WLC_GET_VAR scan_ver sent (32 bytes in and out), write index %u, DB0 %#x",
            first + 1, 0xff000000u | (first + 1));
        assert(strstr(logs, line));
        const unsigned v2 = host13_fault != 16;
        assert(strstr(logs, v2 ? "mode 18: scan_ver (status 0, 32 bytes): version 1, length 6, major 2; escan version 2 sent\n"
                               : "mode 18: scan_ver (status -23, 0 bytes): not given; escan version 1 sent\n"));
        assert(strstr(logs, "mode 18: event_msgs (status 0, 16 bytes): ESCAN_RESULT off\n"));
        assert(strstr(logs, "mode 18: event_msgs set with ESCAN_RESULT: status 0\n"));
        snprintf(line, sizeof(line), "mode 18: WLC_SET_VAR escan sent (%u bytes in and out), write index %u, DB0 %#x",
            v2 ? 86u : 78u, first + 7, 0xff000000u | (first + 7));
        assert(strstr(logs, line));
        if (host13_fault == 17 || host13_fault == 18) {
            assert(strstr(logs, "mode 18: escan v2 (passive, every channel, 110 ms each) set: status -26\n"));
            snprintf(line, sizeof(line), "mode 18: WLC_SET_VAR escan sent (86 bytes in and out), write index %u, DB0 %#x",
                first + 10, 0xff000000u | (first + 10));
            assert(strstr(logs, line) && escans18 == 2);
            if (host13_fault == 18) {
                assert(strstr(logs, "mode 18: escan v2 once more after 1 s: status -26\n") && !strstr(logs, "results,"));
                continue;
            }
            assert(strstr(logs, "mode 18: escan v2 once more after 1 s: status 0\n"));
        }
        if (host13_fault == 12) {
            assert(strstr(logs, "mode 18: escan v2 (passive, every channel, 110 ms each) set: status -2\n"));
            assert(!strstr(logs, "results,") && !escan18);
            continue;
        }
        if (host13_fault != 17)
            assert(strstr(logs, v2 ? "mode 18: escan v2 (passive, every channel, 110 ms each) set: status 0\n"
                                   : "mode 18: escan v1 (passive, every channel, 110 ms each) set: status 0\n"));
        assert(strstr(logs, "mode 18: result 1: channel 1 (2.4 GHz), RSSI -40 dBm\n"));
        assert(strstr(logs, "mode 18: result 2: channel 6 (2.4 GHz), RSSI -67 dBm\n"));
        assert(strstr(logs, "mode 18: result 3: channel 1 (2.4 GHz), RSSI -42 dBm, a network heard before\n"));
        assert(strstr(logs, "mode 18: result 4: channel 36 (5 GHz), RSSI -71 dBm\n"));
        assert(strstr(logs, "mode 18: result 5: channel 149 (5 GHz), RSSI -80 dBm\n"));
        assert(strstr(logs, "mode 18: channels heard: 1 6 36 149\n"));
        if (host13_fault == 15) {
            assert(strstr(logs, "mode 18: escan not finished after about 8000 ms\n"));
            assert(strstr(logs, "mode 18: 5 results, 4 networks (2 on 2.4 GHz, 2 on 5/6 GHz), RSSI -80 to -40 dBm; "
                "0 other events, 0 malformed; 5 event buffers given back\n"));
            continue;
        }
        assert(strstr(logs, "mode 18: escan finished after about 2100 ms, final status 0\n"));
        assert(strstr(logs, "mode 18: 5 results, 4 networks (2 on 2.4 GHz, 2 on 5/6 GHz), RSSI -80 to -40 dBm; "
            "0 other events, 0 malformed; 6 event buffers given back\n"));
        assert(scan18_next == 6 && nev18 == 4);
    }
    puts("Firmware scan: one passive escan, event buffers given back, results by channel and level, no name or address in the log passed");
    /* S10 port, mode 19: the CLM blob, the country, then WLC_UP and the scan.
     * With the address right (2) and after the set (0); without a blob in
     * the attachment; a chunk unanswered (19). */
    mode = 19;
    static const unsigned faults19[][3] = { { 0, 2, 1 }, { 0, 0, 1 }, { 0, 2, 0 }, { 19, 2, 1 }, { 20, 2, 1 } };
    for (unsigned k = 0; k < 5; k++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        if (faults19[k][2]) firmware_fixture_clm();
        host13_fault = faults19[k][0]; firmware_mac_mode = faults19[k][1];
        b2l_wifi_diag_start(); verify_quiet();
        assert(strstr(logs, "mode 19: deferred run finished") && strstr(logs, "cleanup=verified"));
        assert(strstr(logs, "bus mastering off again (endpoint, then root port)"));
        assert(!strstr(logs, "ModelNet") && !strstr(logs, "aa:bb") && !strstr(logs, "00:90:4c") &&
            !strstr(logs, "0x5e1cb202") && !strstr(logs, "0xc54c9000"));
        if (!faults19[k][2]) {
            assert(strstr(logs, "mode 19: no CLM blob in the attachment; none loaded\n") && !clm19_chunks);
            assert(strstr(logs, "mode 18: clmver (status 0, 64 bytes): API: 20.0 | Data: Generic.Min | Creation: test\n"));
            assert(strstr(logs, "mode 18: country (status 0, 12 bytes): #n rev 0, ccode #n\n"));
            assert(strstr(logs, "mode 18: escan v2 once more after 1 s: status -26\n"));
            continue;
        }
        assert(strstr(logs, "private CLM blob verified: bytes=29464 SHA-256 pinned\n"));
        if (host13_fault == 19) {
            assert(strstr(logs, "mode 19: clmload chunk 7 (1400 bytes at 8400, flag 0x1000): no answer\n"));
            assert(clm19_chunks == 7 && !strstr(logs, "WLC_UP"));
            continue;
        }
        assert(strstr(logs, "mode 19: CLM blob sent: 29464 bytes in 22 clmload chunks, every one status 0\n"));
        assert(clm19_chunks == 22 && clm19_loaded && clm19_got == FIXTURE_CLM_BYTES);
        assert(strstr(logs, "mode 19: clmload_status (status 0, 4 bytes): 0\n"));
        assert(strstr(logs, "mode 19: clmver now (status 0, 64 bytes): API: 20.0 | Data: Model.CLM 1.2 | Creation: test\n"));
        if (host13_fault == 20) {
            assert(strstr(logs, "mode 19: country now (status 0, 12 bytes): still #n\n"));
            assert(strstr(logs, "mode 19: country set to IT (rev -1, the CLM's default): status -2\n"));
            assert(strstr(logs, "mode 19: country set to XZ rev 11: status 0\n") && country19 == 1);
            assert(strstr(logs, "mode 19: country after the setting: XZ rev 11, ccode XZ\n"));
            assert(strstr(logs, "mode 18: country (status 0, 12 bytes): XZ rev 11, ccode XZ\n"));
        } else {
            assert(strstr(logs, "mode 19: country now (status 0, 12 bytes): a country of the CLM's (the NVRAM's ccode)\n"));
            assert(strstr(logs, "mode 19: country set to IT (rev -1, the CLM's default): status 0\n") && country19 == 2);
            assert(!strstr(logs, "XZ rev 11"));
            assert(strstr(logs, "mode 19: country after the setting: IT rev 4, ccode IT\n"));
            assert(strstr(logs, "mode 18: country (status 0, 12 bytes): IT rev 4, ccode IT\n"));
        }
        assert(strstr(logs, "mode 17: WLC_UP: status 0\n"));
        assert(strstr(logs, "mode 18: escan v2 (passive, every channel, 110 ms each) set: status 0\n"));
        assert(strstr(logs, "mode 18: 5 results, 4 networks (2 on 2.4 GHz, 2 on 5/6 GHz), RSSI -80 to -40 dBm; "
            "0 other events, 0 malformed; 6 event buffers given back\n"));
        assert(strstr(logs, "mode 18: channels heard: 1 6 36 149\n"));
        assert(d2h_total13 > 64 && h2d_seen13 > 64);    /* both rings went round */
        assert(scan18_next == 6 && nev18 == 4);
    }
    puts("Firmware CLM: the board's blob in chunks as DHD loads it, the country, then the scan, through ring wraps passed");
    /* S10 port, mode 20: mode 19, then the valid channels and a second pass. */
    mode = 20;
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    host13_fault = 0; firmware_mac_mode = 2;
    b2l_wifi_diag_start(); verify_quiet();
    assert(strstr(logs, "mode 19: deferred run finished") || strstr(logs, "mode 20: deferred run finished"));
    assert(strstr(logs, "cleanup=verified") && strstr(logs, "bus mastering off again (endpoint, then root port)"));
    assert(!strstr(logs, "ModelNet") && !strstr(logs, "aa:bb") && !strstr(logs, "00:90:4c"));
    assert(strstr(logs, "mode 19: country after the setting: IT rev 4, ccode IT\n"));
    assert(strstr(logs, "mode 20: valid channels (status 0, 88 bytes): 21 (13 on 2.4 GHz, 8 on 5 GHz): "
        "1 2 3 4 5 6 7 8 9 10 11 12 13 36 40 44 48 52 56 60 64\n"));
    assert(strstr(logs, "mode 18: 5 results, 4 networks (2 on 2.4 GHz, 2 on 5/6 GHz), RSSI -80 to -40 dBm; "
        "0 other events, 0 malformed; 6 event buffers given back\n"));
    assert(strstr(logs, "mode 20: second escan set: status 0\n"));
    assert(strstr(logs, "(final status 0): 5 results, 0 networks not heard in the first\n"));
    assert(strstr(logs, "mode 20: both passes: 4 networks (2 on 2.4 GHz, 2 on 5/6 GHz, 0 of them new in the second), "
        "RSSI -80 to -40 dBm; channels heard: 1 6 36 149\n"));
    assert(escans18 == 2 && scan18_next == 6 && nev18 == 4);
    puts("Firmware scan, mode 20: the country IT, the valid channels, two passes counted once passed");
    /* S10 port, mode 21: the capabilities, the supplicant, then an active third pass. */
    mode = 21;
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    host13_fault = 0; firmware_mac_mode = 2;
    b2l_wifi_diag_start(); verify_quiet();
    assert(strstr(logs, "cleanup=verified") && !strstr(logs, "ModelNet") && !strstr(logs, "aa:bb"));
    assert(strstr(logs, "mode 21: cap (status 0, 256 bytes): ap sta wme 802.11d 802.11h rm idsup sae word00 "));
    assert(strstr(logs, "word19 \nB2L WIFI: mode 21: cap goes on: nan nanp2p nanrange\n"));
    assert(strstr(logs, "mode 21: in-firmware supplicant: listed (idsup); sup_wpa (status 0): 1\n"));
    assert(strstr(logs, "mode 20: second escan set: status 0\n"));
    assert(strstr(logs, "mode 21: active escan (probe requests where the CLM allows them) set: status 0\n"));
    assert(strstr(logs, "(final status 0): 5 results, 0 networks not heard passively\n"));
    assert(strstr(logs, "mode 21: all three passes: 4 networks (2 on 2.4 GHz, 2 on 5/6 GHz; 4 with a name, 0 hidden), "
        "RSSI -80 to -40 dBm; channels heard: 1 6 36 149\n"));
    assert(escans18 == 3 && scan18_next == 6 && nev18 == 4);
    puts("Firmware scan, mode 21: the capabilities, the supplicant, an active pass, names never logged passed");
    /* S10 port, mode 22: the association events, wsec and wpa_auth, the receive buffers. */
    for (unsigned take = 32; take >= 16; take -= 16) {
        mode = 22;
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        host13_fault = 0; firmware_mac_mode = 2; rx22_take = take;
        b2l_wifi_diag_start(); verify_quiet();
        assert(strstr(logs, "cleanup=verified") && !strstr(logs, "ModelNet") && !strstr(logs, "aa:bb"));
        assert(strstr(logs, "mode 21: all three passes: 4 networks"));
        assert(strstr(logs, "mode 22: association events (SET_SSID JOIN AUTH DEAUTH DEAUTH_IND ASSOC REASSOC DISASSOC "
            "DISASSOC_IND LINK PSK_SUP): 0 of 11 were on; set: status 0\n"));
        assert(strstr(logs, "mode 22: event_msgs read back (status 0): 11 of the 11 association events on\n"));
        assert(strstr(logs, "mode 22: wsec (status 0): 0\n") && strstr(logs, "mode 22: wpa_auth (status 0): 0\n"));
        assert(strstr(logs, "mode 22: 32 receive buffers of 2048 bytes posted on the rx post ring, write index 32, "
            "DB0 0xff000020\n"));
        char line[160];
        snprintf(line, sizeof(line), "mode 22: the firmware took %u of the 32 receive buffers within %u ms; rx "
            "completions written 0 (none expected before a join)\n", take, take == 32 ? 100 : 1100);
        assert(strstr(logs, line));
        assert(rx22_db == 1 && mask18[0] == 0xeb && mask18[8] == 0x20 && mask18[5] == 0x40);
    }
    puts("Firmware data path, mode 22: association events on, wsec/wpa_auth read, receive buffers posted passed");
    /* S10 port, mode 23: the join, the 4-way handshake, the keys, a DHCP offer, leaving. Fault 1: message 3's
     * MIC is wrong; no keys. Then no record, and a record whose digest is wrong. Fault 4: the network hides its
     * name and answers only the directed escan, then joins; fault 5: it never answers, no join. */
    {   /* boot 95: the name verdicts on their own */
        unsigned v[4];
        const uint8_t *rec = (const uint8_t *)"ModelNet";
        wifi_name_verdicts((const uint8_t *)"modelnet", 8, rec, 8, v);
        assert(v[0] && v[1] && v[2] && v[3]);
        wifi_name_verdicts((const uint8_t *)"ModelNet ", 9, rec, 8, v);
        assert(!v[0] && !v[1] && v[2] && v[3]);
        wifi_name_verdicts((const uint8_t *)"ModelNet-5G", 11, rec, 8, v);
        assert(!v[0] && !v[1] && !v[2] && v[3]);
        wifi_name_verdicts((const uint8_t *)"Otherwise", 8, rec, 8, v);
        assert(v[0] && !v[1] && !v[2] && !v[3]);
        wifi_name_verdicts((const uint8_t *)"", 0, rec, 8, v);
        assert(!v[0] && !v[1] && !v[2] && !v[3]);
    }
    /* fault 6 (boot 96): the record spells the name in other letter case; the network's own spelling joins */
    for (unsigned fault = 0; fault <= 6; fault++) {
        mode = 23;
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        if (fault != 2) firmware_fixture_join(fault == 6 ? "MODELNET" : "ModelNet", "model passphrase");
        if (fault == 3) firmware_fault = 12;
        host13_fault = 0; firmware_mac_mode = 2; j23_fault = fault;
        b2l_pbkdf2_sha1((const uint8_t *)"model passphrase", 16, (const uint8_t *)"ModelNet", 8, 4096, j23_pmk, 32);
        b2l_wifi_diag_start();
        if (fault != 3) verify_quiet();     /* fault 3: the whole private input refused, before any MMIO */
        assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase") && !strstr(logs, "aa:bb"));
        assert(!strstr(logs, "MODELNET"));
        assert(!strstr(logs, "only ignoring letter case") == (fault != 6));
        if (fault == 3) {
            assert(!strstr(logs, "private join record verified") && !strstr(logs, "mode 2"));
            continue;
        }
        assert(strstr(logs, "cleanup=verified") && strstr(logs, "mode 22: the firmware took 32 of the 32"));
        if (fault == 2) {
            assert(strstr(logs, "mode 23: no join record in the private attachment; no join\n") && !j23_link);
            continue;
        }
        assert(strstr(logs, "private join record verified (a network to join; its name and password are never logged)\n"));
        assert(strstr(logs, "private join record: the name has only ASCII, no space at either end\n"));
        assert(!strstr(logs, "awdl"));          /* round 182: asked at each start until then; -23, and nothing else to learn */
        /* boot 95: each new network against the record's name, verdicts only */
        assert(strstr(logs, fault == 4 || fault == 5 ?
            "mode 23: network 1 (channel 1, RSSI -40 dBm, hidden) against the record's name: another length, not equal "
            "ignoring case, not equal ignoring end spaces, no similar start\n" :
            "mode 23: network 1 (channel 1, RSSI -40 dBm, named) against the record's name: same length, equal ignoring "
            "case, equal ignoring case and end spaces, a similar start\n"));
        if (fault == 4 || fault == 5) {
            assert(strstr(logs, "mode 23: directed active escan for the record's network (its name in the probe "
                "requests, never in the log) set: status 0\n") && escans18 == 4);
            assert(strstr(logs, fault == 4 ? "before; the record's network answered\n" :
                "before; the record's network did not answer\n"));
        } else {
            assert(!strstr(logs, "directed") && escans18 == 3);
        }
        if (fault == 5) {
            assert(strstr(logs, "mode 23: the network the private record names was not heard, not even asked by "
                "name; no join\n") && !j23_link && !strstr(logs, "WLC_SET_SSID"));
            continue;
        }
        assert(strstr(logs, "RSN present: group cipher 4, pairwise CCMP yes, AKM PSK yes, PSK-SHA256 no, SAE no; "
            "protected management frames off\n"));
        assert(strstr(logs, "mode 23: PMK derived from the passphrase (PBKDF2-HMAC-SHA1, 4096 rounds)"));
        assert(strstr(logs, "mode 23: wsec 0x4: status 0\n") && strstr(logs, "mode 23: wpa_auth 0x80: status 0\n"));
        assert(strstr(logs, "mode 23: wpaie (our RSN element, 22 bytes): status 0\n"));
        assert(strstr(logs, "mode 23: WLC_SET_SSID (the name, address and channel; none logged): status 0\n"));
        assert(strstr(logs, "mode 23: flow ring 2 created: status 0\n"));
        assert(strstr(logs, "mode 23: 4-way message 1 received, message 2 sent\n"));
        if (fault == 1) {
            assert(strstr(logs, "message 3's MIC does not verify: the password in the private record is not this "
                "network's\n") && j23_msg == 2 && !j23_keys && !strstr(logs, "DHCP"));
        } else {
            assert(strstr(logs, "mode 23: 4-way message 3 received, its MIC verified (the password is right); group key "
                "of 16 bytes, key id 1; message 4 sent\n") && j23_msg == 4);
            assert(strstr(logs, "mode 23: pairwise key (CCMP) set: status 0; group key (id 1, 16 bytes) set: status 0\n"));
            assert(strstr(logs, "DHCP offers 1 (no address logged): the link carries data both ways\n") && j23_offers == 1);
            assert(j23_keys == 2);
        }
        assert(strstr(logs, "mode 23: WLC_DISASSOC: status 0; link down\n") && j23_left);
    }
    puts("Firmware join, mode 23: WPA2-PSK 4-way handshake on the host, keys, a DHCP offer, leaving; nothing named passed");
    /* Boot 98, mode 24: the S9's settings (Linux brcmfmac's): 255 receive buffers in 1 MiB of host memory,
     * host_cap left as the firmware has it, rxbufpost_sz asked; the same join. */
    mode = 24;
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    firmware_fixture_join("ModelNet", "model passphrase");
    host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0;
    b2l_pbkdf2_sha1((const uint8_t *)"model passphrase", 16, (const uint8_t *)"ModelNet", 8, 4096, j23_pmk, 32);
    b2l_wifi_diag_start();
    verify_quiet();
    assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase") && !strstr(logs, "aa:bb"));
    assert(strstr(logs, "mode 13: host memory 1048576 bytes at pa 0x9f000000: contiguous owned RAM"));
    assert(strstr(logs, "host_cap left as the firmware has it (Linux brcmfmac's way, mode 24): written and read back\n"));
    assert(strstr(logs, "mode 24: rxbufpost_sz (status 0): 1670 bytes; the receive buffers are posted with 1670, as DHD "
        "does\n"));
    assert(strstr(logs, "mode 22: 255 receive buffers of 1670 bytes posted on the rx post ring, write index 255, "));
    assert(strstr(logs, "mode 22: the firmware took 255 of the 255 receive buffers within 100 ms"));
    assert(strstr(logs, "mode 24: rxbufpost_sz (status 0)") < strstr(logs, "mode 22: 255 receive buffers of 1670 bytes"));
    assert(strstr(logs, "mode 23: 4-way message 3 received, its MIC verified (the password is right)"));
    assert(strstr(logs, "DHCP offers 1 (no address logged): the link carries data both ways\n") && j23_offers == 1);
    assert(strstr(logs, "mode 23: WLC_DISASSOC: status 0; link down\n") && j23_left);
    assert(strstr(logs, "mode 24: counters after the join: version 30, 168 bytes of data, 2048 in the answer\n") ||
        strstr(logs, "mode 24: counters after the join: version 30, 168 bytes of data, "));
    assert(strstr(logs, "mode 24: counters after the join: xtlv 0x100, 128 bytes\n"));
    assert(strstr(logs, "mode 24: counters before the join: version 30, 168 bytes of data, "));
    assert(strstr(logs, "mode 24: counters before the join: xtlv 0x400, 32 bytes\n"));
    assert(strstr(logs, "mode 24: counters before the join:") < strstr(logs, "WLC_SET_SSID (the name"));
    assert(strstr(logs, "mode 24: counters after the join: xtlv 0x100 words from 0: 0 3 6 9 12 15 18 21 24 27 30 33 36 39 42 45\n"));
    assert(strstr(logs, "mode 24: counters after the join: xtlv 0x100 words from 16: 48 51 54"));
    assert(strstr(logs, "mode 24: counters after the join: xtlv 0x400, 32 bytes\n"));
    assert(strstr(logs, "mode 24: dump pktpool: pool rxlfrag: len 225 avail 0\n"));
    assert(!strstr(logs, "wsec_restrict") && !strstr(logs, "eap_restrict"));
    /* round 108: the receive buffers filled with 0xa5; what the device wrote, before and after the join */
    assert(strstr(logs, "mode 24: before the join: the device wrote into 0 of the 255 receive buffers (0 with the EAPOL "
        "type 0x888e); rx completion ring: 0 items not zero (the first at 0, type 0)\n"));
    assert(strstr(logs, "mode 24: before the join: the device wrote") < strstr(logs, "WLC_SET_SSID (the name"));
    /* round 109: a buffer a completion brought is filled again; nothing read from the buffers alone */
    assert(strstr(logs, "mode 24: after the join: the device wrote into 0 of the 255 receive buffers (0 with the EAPOL "
        "type 0x888e); rx completion ring: 2 items not zero (the first at 0, type 0x12)\n"));
    assert(strstr(logs, "mode 24: EAPOL-Key frames read from the receive buffers without a completion: 0\n"));
    assert(strstr(logs, "mode 24: after the DHCP discover: the device wrote into 0 of the 255 receive buffers (0 with "
        "the EAPOL type 0x888e); rx completion ring: 3 items not zero (the first at 0, type 0x12)\n"));
    assert(strstr(logs, "mode 24: dump pktpool: 2 lines logged, 2 held back (an address or the name), "));
    assert(strstr(logs, "mode 24: dump pcie: no answer (0, status -23,"));
    assert(!strstr(logs, "band preference"));
    /* Round 103: b2l_wifi_band=5 joins the 5 GHz network (wl0 of the RSDB chip) */
    band23 = 5;
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    firmware_fixture_join("ModelNet", "model passphrase");
    host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0;
    b2l_wifi_diag_start();
    verify_quiet();
    assert(strstr(logs, "mode 24: band preference b2l_wifi_band=5: the network chosen is on that band\n"));
    assert(strstr(logs, "mode 23: the network the private record names: channel 36 (5/6 GHz)"));
    assert(strstr(logs, "DHCP offers 1 (no address logged): the link carries data both ways\n") && j23_offers == 1);
    band23 = 0;
    /* Round 109 (boot 108): frames written into the buffers without a completion; the handshake reads them there */
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    firmware_fixture_join("ModelNet", "model passphrase");
    host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0; j23_nocmplt = 1;
    b2l_wifi_diag_start();
    verify_quiet();
    assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase"));
    assert(strstr(logs, "mode 24: EAPOL-Key frame 1 read from receive buffer 0 without a completion: the type at byte 94, "
        "no LLC/SNAP header before it; descriptor 2, key info 0x8a, body 95 bytes; written runs 12-40 82-195; bytes 12 to "
        "50 (receive status): 1c1d1e1f202122232425262728292a2b2c2d2e2f3031323334353637a5a5a5a5a5a5a5a5a5a5\n"));
    assert(strstr(logs, "mode 24: EAPOL-Key frame 2 read from receive buffer 1 without a completion: the type at byte 94, "
        "no LLC/SNAP header before it; descriptor 2, key info 0x13ca, body 151 bytes; written runs 12-40 82-251;"));
    assert(strstr(logs, "4-way messages 1 x1, 2 x1, 3 x1 (MIC failures 0), 4 x1; "));
    assert(strstr(logs, "mode 24: EAPOL-Key frames read from the receive buffers without a completion: 2\n"));
    assert(strstr(logs, "mode 24: after the join: the device wrote into 0 of the 255 receive buffers (0 with the EAPOL "
        "type 0x888e); rx completion ring: 0 items not zero (the first at 0, type 0)\n"));
    assert(strstr(logs, "DHCP offers 0 (no address logged)\n") && j23_offers == 1 && j23_msg == 4 && j23_keys == 2);
    assert(strstr(logs, "mode 24: after the DHCP discover: receive buffer 2 written at bytes 12 to 372 ("));
    assert(strstr(logs, "mode 24: after the DHCP discover: the device wrote into 1 of the 255 receive buffers (0 with "
        "the EAPOL type 0x888e); rx completion ring: 0 items not zero (the first at 0, type 0)\n"));
    j23_nocmplt = 0;
    puts("Firmware join, mode 24: the S9's settings (255 receive buffers, no host_cap, rxbufpost_sz), the same join passed");
    /* Round 110, mode 25: the link stays and en0 carries it, until the network lets go */
    mode = 25;
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    firmware_fixture_join("ModelNet", "model passphrase");
    host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0;
    b2l_wifi_diag_start();
    verify_quiet();
    assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase"));
    assert(strstr(logs, "4-way messages 1 x1, 2 x1, 3 x1 (MIC failures 0), 4 x1; "));
    assert(strstr(logs, "mode 25: allmulti 1 (multicast passes, for IPv6 and mDNS): status 0\n"));
    assert(strstr(logs, "mode 25: en0 is up: the link is iOS's now (shown as wired Ethernet)\n"));
    assert(net_attached == 1 && !memcmp(net_mac, j23_spa, 6) && !net_up && net_inputs == 1 && j23_arp == 1);
    assert(strstr(logs, "mode 25: group key message 1 received, its MIC verified; group key of 16 bytes, key id 2; "
        "message 2 sent\n"));
    assert(strstr(logs, "mode 25: group key (id 2, 16 bytes) set: status 0\n") && j23_rekey == 2 && j23_keys == 3);
    assert(strstr(logs, "mode 25: the link ended after about 0 s: the network let us go (reason 3); 2 frames received, "
        "1 sent; group keys renewed 1\n"));
    assert(net_reports == 1 && !strstr(logs, "DHCP discover") && !strstr(logs, "WLC_DISASSOC"));
    puts("Firmware join, mode 25: en0 carries the link (frames both ways, the group key renewed) until the network leaves passed");
    /* Round 111, mode 26: the radio given to iOS (a scan, joins, a leave asked while the link is served) */
    mode = 26;
    /* Round 135: as built (the kernel joins nothing by itself, a brisk bring-up); with b2l_wifi_home=1; with
     * b2l_wifi_slow=1; with values that mean nothing (as built). What iOS asks for is the same in all four. */
    unsigned given135[6] = { 0 };
    for (unsigned v135 = 0; v135 < 6; v135++) {
    home135 = v135 == 1 ? 1 : v135 == 3 ? 7 : 0;
    slow135 = v135 == 2 ? 1 : v135 == 3 ? 2 : 0;
    /* ... and, as built, with the record's network heard by the last scan on one channel: still there (4), gone (5) */
    on135 = v135 >= 4 ? v135 - 3 : 0;
    const unsigned passes135 = slow135 == 1 ? 3 : 1;
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    firmware_fixture_join("ModelNet", "model passphrase");
    host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0;
    const uint64_t began135 = now_us;
    b2l_wifi_diag_start();
    verify_quiet();
    assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase") && !strstr(logs, "OtherNet") &&
        !strstr(logs, "other passphrase"));
    {
        const char *given = strstr(logs, "mode 26: en0 is a Wi-Fi interface (link down); the radio takes iOS's requests now");
        assert(given && strstr(given, "\n"));
        const char *at = strstr(strstr(given, "requests now"), "); ");
        assert(at && at < strstr(given, "\n") && strstr(at, " ms after the kernel started\n"));
        unsigned said = 0;
        for (const char *d = at + 3; *d >= '0' && *d <= '9'; d++) said = said * 10 + (unsigned)(*d - '0');
        given135[v135] = said - (unsigned)(began135 / 1000);
        assert(!!strstr(given, "now, the private record's network asked for first (b2l_wifi_home=1); ") == (home135 == 1));
        assert(!!strstr(given, "now, and the kernel joins nothing by itself: the private record's network is iOS's to ask "
            "for (Settings); ") == (home135 != 1));
    }
    assert(!!strstr(logs, "pausing 6 s so these lines reach the disk before the R4 runs\n") == (slow135 == 1));
    assert(!!strstr(logs, "; the R4 runs now, ") == (slow135 != 1));
    assert(!!strstr(logs, "after 2 s more: shared flags") == (slow135 == 1));
    assert(!!strstr(logs, "after the layout: shared flags") == (slow135 != 1));
    assert(!!strstr(logs, "mode 20: both passes: ") == (slow135 == 1));
    assert(!!strstr(logs, "mode 21: all three passes: ") == (slow135 == 1));
    assert(!!strstr(logs, "mode 26: from here every command is waited for until its answer only (b2l_wifi_slow=1: 2 s each, "
        "three more scans and the pauses, as before round 135)\n") == (slow135 != 1));
    assert(strstr(logs, "mode 18: escan finished after about ") && strstr(logs, "mode 18: channels heard:"));
    assert(strstr(logs, "mode 22: the firmware took "));
    assert(sta_started == 1 && sta_step == 7 && net_wireless == 1 && net_attached == 1 && !net_up);
    assert(net_wireless_calls == 2 && net_wireless_early);
    assert(strstr(logs, "mode 26: en0 made before launchd (link down), so that configd gives it a network service\n"));
    /* two of the three joins are of the network heard there: one pass of one channel each, in place of the pass of
     * every channel when it is still there, before it when it is gone (and that pass brings no result) */
    assert(on135_asked == 3 && on135_listed == (on135 ? 2u : 0u));
    assert(escans18 == passes135 + 5 + (on135 == 2 ? 2u : 0u) && sta_heard == 5 * (escans18 - (on135 == 2 ? 2u : 0u)));
    assert(sta_heard_resets == 1);
    {
        const char *first = strstr(logs, "mode 26: the join's pass where the network was last heard: escan finished after ");
        assert(!!first == (on135 != 0));
        /* found there: no pass of every channel in that join; gone: one, after it */
        const char *whole = strstr(logs, "mode 26: the join's active pass: escan finished after about ");
        const char *second = strstr(logs, "mode 26: join 2 asked by iOS");
        assert(whole && second && (on135 == 1) == (whole > second));
        if (on135 == 2) assert(first < whole);
    }
    assert(strstr(logs, "mode 26: scan 1 for iOS (active): done; 4 networks (2 on 5 GHz, 4 named, 0 hidden, 2 wider than 20 MHz); "
        "answered at "));
    assert(strstr(logs, "mode 26: join 1 asked by iOS (a passphrase) at "));
    assert(strstr(logs, "mode 26: the join's active pass: escan finished after about "));
    assert(strstr(logs, "mode 25: en0 is up: the link is iOS's now (shown as Wi-Fi)\n"));
    assert(strstr(logs, "mode 25: group key (id 2, 16 bytes) set: status 0\n"));
    assert(strstr(logs, "mode 26: the link was left after about 0 s, as iOS asked; 2 frames received, 1 sent; group "
        "keys renewed 1\n"));
    assert(strstr(logs, "mode 23: WLC_DISASSOC: status 0; link down\n"));
    assert(strstr(logs, "mode 26: flow ring 2 deleted: status 0\n"));
    assert(strstr(logs, "mode 26: join 1: joined, then left as iOS asked; ended at "));
    assert(strstr(logs, "mode 26: leave 1 asked by iOS: nothing joined now\n"));
    assert(strstr(logs, "mode 26: the join's directed pass: escan finished after about "));
    assert(strstr(logs, "mode 26: join 2: not done, the network was not heard; ended at "));
    assert(strstr(logs, "mode 26: join 3: joined, then the network let us go; ended at "));
    assert(strstr(logs, "mode 25: the link ended after about 0 s: the network let us go (reason 3); "));
    assert(strstr(strstr(logs, "mode 26: join 3 asked"), "mode 26: flow ring 2 deleted: status 0\n"));
    assert(!strstr(logs, "mode 24: counters") && !strstr(logs, "mode 24: dump") && j26_pm == 2);
    assert(strstr(logs, "host_cap 0x801407: written and read back") && strstr(logs, "bytes, tid 0), write index"));
    assert(strstr(logs, "mode 26: the radio's power saving off (WLC_SET_PM 0): status 0\n"));
    assert(!strstr(logs, "no transmit completion") && !strstr(logs, "never came whole"));
    }
    home135 = slow135 = on135 = 0;
    printf("Firmware bring-up, mode 26, round 135: the radio is iOS's %u ms after the run begins (%u ms with "
        "b2l_wifi_slow=1)\n", given135[0], given135[2]);
    /* the 2 s of each command, the two pauses and the three scans the brisk bring-up leaves out */
    assert(given135[0] == given135[1] && given135[0] == given135[3] && given135[2] >= given135[0] + 50000);
    assert(given135[0] == given135[4] && given135[0] == given135[5]);
    /* Round 135: the commands come one after the other now; a bring-up scan the firmware refuses does not cost the
     * boot its Wi-Fi (the radio is iOS's all the same), as it still does with b2l_wifi_slow=1 */
    for (unsigned v135 = 0; v135 < 2; v135++) {
        slow135 = v135;
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        firmware_fixture_join("ModelNet", "model passphrase");
        host13_fault = 12; firmware_mac_mode = 2; j23_fault = 0; refused135 = 1;
        b2l_wifi_diag_start();
        verify_quiet();
        assert(!!strstr(logs, "mode 26: the bring-up's scan was refused (status -2); the radio is given to iOS without "
            "it\n") == !slow135);
        assert(!!strstr(logs, "mode 26: en0 is a Wi-Fi interface (link down); the radio takes iOS's requests now") == !slow135);
        assert(sta_started == !slow135 && sta_done_n == !slow135 && escans18 == (slow135 ? 1u : 2u));
        assert(!!strstr(logs, "mode 26: scan 1 for iOS (active): not done; 0 networks") == !slow135);
        assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase"));
    }
    slow135 = refused135 = 0; host13_fault = 0;
    puts("Firmware bring-up, mode 26, round 135: a first scan the firmware refuses, the radio given to iOS all the same: passed");
    /* Round 182: the trial of Apple's direct link, with nothing joined; then once more, another way; then iOS's own scan */
    static const char *const what182[] = { "a cell, then none", "the cell is refused", "each frame is refused", "a Bluetooth link comes", "another address" };
    for (unsigned c = 0; c < 5; c++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        firmware_fixture_join("ModelNet", "model passphrase");
        host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0; cell182 = c + 1;
        b2l_wifi_diag_start();
        bt164 = 0;
        verify_quiet();
        assert(taken182 == 2 && sta_done_n == (c == 1 ? 2u : 1u) && !wifi_cell_on && !wifi_joining && nev18 == 4);
        assert(strstr(logs, "airdrop: the firmware is to tell of action frames: status 0\n") && strstr(logs, "airdrop: a cell on channel 44 asked for: status 0\n"));
        assert(!!strstr(logs, "ms: the firmware made it, the link up; the cell's address is THE ONE ASKED FOR (status 0)\n") == (c == 0 || c == 2 || c == 3));
        assert(!!strstr(logs, "the firmware could not, the link not said; the cell's address is none (status -17)\n") == (c == 1));
        assert(!!strstr(logs, "the firmware made it, the link up; the cell's address is another (status 0)\n") == (c == 4));
        assert(!!strstr(logs, "0 ms on the channel: refused, status -2\n") == (c == 2) && !!strstr(logs, "10 ms on the channel: refused, status -2\n") == (c == 2));
        assert(!!strstr(logs, " frames (0 long), -61 dBm, here in 16 slots of 16, metric 1000, follows another\n") == (c != 2));
        assert(!!strstr(logs, "airdrop: over: 1 stations heard, 0 frames of others\n") == (c != 2) && !!strstr(logs, "airdrop: over: 0 stations heard") == (c == 2));
        assert(!!strstr(logs, "airdrop: 5 s: heard ") == (c == 0));
        assert(!!strstr(logs, "airdrop: not now: a Bluetooth link\n") == (c == 3));
        assert(!!strstr(logs, "airdrop: aibss: its own ad-hoc mode: refused (-23)\n") == (c != 0 && c != 3) && !!strstr(logs, "airdrop: interface_create: more than one station, and the form to ask for one: 0x2 0x9 (8 bytes)\n") == (c != 0 && c != 3));
        assert(strstr(logs, "airdrop: the radio is iOS's again\n") && !strstr(logs, "00:25") && !strstr(logs, "06:01"));
        printf("Firmware scan, mode 26, round 182, the trial of the direct link: %s: passed\n", what182[c]);
    }
    cell182 = 0;
    /* Round 115: one join each, with what went wrong in boot 114 */
    static const char *const what115[] = { "every completion", "no completion for data frames", "the firmware takes no more",
        "not found at first", "let go before the handshake", "an item never whole" };
    for (unsigned c = 0; c < 6; c++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        firmware_fixture_join("ModelNet", "model passphrase");
        host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0;
        sta_only_join = 1; j26_burst = 200;
        j26_notx = c == 1; j26_stuck = c == 2; j26_lost1 = c == 3; j26_gone = c == 4; j26_torn = c == 5;
        const uint64_t began = now_us;
        b2l_wifi_diag_start();
        verify_quiet();
        assert(now_us > began && sta_joined == 1 && sta_left_n == 1 && sta_left_err[0] == 54 && j23_keys == 2);
        assert(!strstr(logs, "passphrase looks wrong"));
        assert(strstr(logs, "mode 26: join 1: joined, then the network let us go; ended at "));
        if (c == 2) {
            assert(j23_arp == 0 && strstr(logs, "63 frames waiting") && strstr(logs, "the firmware has not taken them\n"));
            assert(strstr(logs, "mode 26: the link is given up after about 10 s: the firmware takes no more frames; "));
        } else {
            assert(j23_arp == 200);
        }
        assert(!!strstr(logs, "their slots are used again") == (c == 1));
        if (c == 1) assert(strstr(logs, "with 63 frames waiting (3 completed, 0 given up on before, 0 not expected)") ||
            strstr(logs, "with 63 frames waiting"));
        assert(j26_joins == (c == 3 || c == 4 ? 2u : 1u));
        assert(!!strstr(logs, "try 1 of 3 did not come through (the firmware did not find it)") == (c == 3));
        assert(!!strstr(logs, "try 1 of 3 did not come through (the network let us go)") == (c == 4));
        assert(!!strstr(logs, "an item of the tx completion ring never came whole") == (c == 5));
        printf("Firmware join, mode 26, round 115: %s: passed\n", what115[c]);
    }
    sta_only_join = 0;
    /* Round 115: three scans that hear nothing, then the radio down and up, then the networks again */
    reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
    firmware_fixture_clm();
    firmware_fixture_join("ModelNet", "model passphrase");
    host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0; j26_deaf = 1; sta_only_join = 1;
    b2l_wifi_diag_start();
    verify_quiet();
    j26_deaf = 0; sta_only_join = 0;
    assert(j26_downs == 1 && up17 && strstr(logs, "mode 26: three scans in a row heard nothing: the radio taken down and "
        "up (1 of 10): status 0, 0\n"));
    assert(strstr(logs, "mode 24: counters with nothing heard: version 30") && strstr(logs, "mode 24: dump pktpool:"));
    /* the first one heard them, the next three nobody, the one after the radio's restart again */
    assert(strstr(logs, "mode 26: scan 1 for iOS (active): done; 4 networks") && strstr(logs, "mode 26: scan 4 for iOS (active): "
        "done; 0 networks") && strstr(logs, "mode 26: scan 5 for iOS (active): done; 4 networks"));
    puts("Firmware scan, mode 26, round 115: three silent scans, the radio down and up, networks again: passed");
    /* Round 134: the channels iOS names go to the chip; a join of ours lets whoever waits go first */
    for (r134 = 1; r134 <= 3; r134++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        firmware_fixture_join("ModelNet", "model passphrase");
        host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0; deaf134 = r134 == 3;
        home135 = r134 == 3;    /* round 135: the station side has joins of its own only with b2l_wifi_home=1 */
        b2l_wifi_diag_start();
        verify_quiet();
        assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase"));
        assert(strstr(logs, "mode 26: en0 is a Wi-Fi interface (link down); the radio takes iOS's requests now"));
        if (r134 == 1) {
            assert(sta_step == 4 && plan134_asked == 3 && escans18 == 1 + 3);
            assert(strstr(logs, "mode 26: scan 1 for iOS: a list of 2 channels, 80 ms on each (0: the firmware's own): about "));
            assert(strstr(logs, "mode 26: scan 1 for iOS (active): done; 4 networks"));
            assert(strstr(logs, "mode 26: scan 2 for iOS: a list of 1 channels, 0 ms on each (0: the firmware's own): about "));
            assert(strstr(logs, "mode 26: scan 2 for iOS (active): done; 0 networks"));
            assert(!strstr(logs, "done once more on every channel") && !strstr(logs, "refused by the firmware"));
            assert(strstr(logs, "mode 26: scan 3 for iOS (active): done; 4 networks") && !strstr(logs, "scan 3 for iOS: a list"));
            /* (a list of empty channels is no reason to take the radio down and up) */
            assert(!strstr(logs, "three scans in a row heard nothing"));
        } else if (r134 == 2) {
            assert(sta_step == 3 && plan134_asked == 2 && escans18 == 1 + 4);
            assert(strstr(logs, "mode 26: scan 1 for iOS: a list of 3 channels, 200 ms on each (0: the firmware's own): about "));
            assert(strstr(strstr(logs, "mode 26: scan 1 for iOS: a list"), ", refused by the firmware; done once more on every channel\n"));
            assert(strstr(logs, "mode 26: scan 1 for iOS (active): done; 4 networks"));
            const char *second = strstr(logs, "mode 26: scan 2 for iOS: a list of 1 channels, 80 ms on each");
            assert(second && strstr(second, "; done once more on every channel\n") && !strstr(second, "refused"));
            assert(strstr(logs, "mode 26: scan 2 for iOS (active): done; 4 networks"));
        } else {
            assert(sta_step == 6 && escans18 == 1 + 7 && !plan134_told && plan134_asked == 2);
            assert(strstr(logs, "mode 26: join 1 is the station side's own and the network was not heard: the directed "
                "pass is left out, somebody waits for the radio\n"));
            assert(strstr(logs, "mode 26: join 1: not done, the network was not heard; ended at "));
            assert(!strstr(logs, "mode 26: join 2 is the station side's own") && !strstr(logs, "mode 26: join 3 is the station"));
            assert(strstr(logs, "mode 26: join 2: not done, the network was not heard; ended at "));
            assert(strstr(logs, "mode 26: join 3: not done, the network was not heard; ended at "));
            const char *first = strstr(logs, "mode 26: join 1 asked"), *second = strstr(logs, "mode 26: join 2 asked");
            const char *directed = strstr(logs, "mode 26: the join's directed pass: escan ");
            assert(first && second && directed && directed > second);      /* none in the join that gave way */
            assert(strstr(logs, "mode 26: scan 1 for iOS (active): done; 4 networks"));
            assert(strstr(logs, "mode 26: scan 2 for iOS (active): done; 4 networks"));
            assert(!strstr(logs, "three scans in a row heard nothing") && !j23_keys && !net_up);
        }
        printf("Firmware scan and join, mode 26, round 134: %s: passed\n", r134 == 1 ? "lists of channels the chip takes" :
            r134 == 2 ? "a list refused, a list not believed yet: every channel once more" :
            "a join of ours gives way after its first scan, only when somebody waits");
    }
    r134 = 0; home135 = 0;
    /* Round 144: a link that is served, one thing at a time; then the radio restarted three times */
    for (unsigned c144 = 1; c144 <= 18; c144++) {        /* 18: 9 with a chip that does not say what each antenna hears */
        heavy144 = c144 == 7 || c144 == 8; r144 = heavy144 ? c144 - 6 : c144 == 18 ? 7 : c144 > 10 ? 8 : c144 > 8 ? 7 : c144;    /* 7, 8: 1 and 2 with b2l_wifi_light=0 */
        signal144 = c144 > 8 && c144 < 11 ? c144 - 8 : c144 == 18; whole175 = c144 == 18;
        nap164 = c144 > 10 && c144 < 18 ? c144 - 10 : 0;
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        firmware_fixture_join("ModelNet", "model passphrase");
        host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0; sta_only_join = r144 != 5;
        b2l_wifi_sleep_asked = nap164 != 0; b2l_wifi_sleep_answer = 0;
        maps164 = filters164 = added164 = chip164 = naps164 = answers164 = held164 = dropped164 = second164 = sent164 = bt164 = 0; arp171 = arps171 = manners171 = 0;
        rests167 = held167 = woken167 = 0; deaf167 = nap164 == 7; wifi_link_rests = wifi_link_never = 0;
        memset(alive164, 0, sizeof(alive164)); memset(sq151, 0, sizeof(sq151));
        /* (a phone that has just started) */
        memset(&wifi_ws, 0, sizeof(wifi_ws)); memset(wifi_found, 0, sizeof(wifi_found)); wifi_alive.mapped = wifi_sq.mapped = 0;
        wifi_filtered = wifi_filter_made = wifi_link_low = wifi_arp_told = 0; wifi_doze_losses = wifi_doze_said = 0;
        if (nap164) {
            memory[9][0x2034/4] = 0x48; memory[9][0x2048/4] = 0x4803ac01; memory[9][0x204c/4] = 0;
            memory[9][0x20ac/4] = 0x00020010; memory[9][0x20bc/4] = 0x10110008; memory[9][0x2240/4] = 0x0001001e;
            memory[8][0x70/4] = 0x00420010; memory[8][0x150/4] = 0x0001001e;
        }
        b2l_wifi_diag_start();
        if (nap164 != 3) verify_quiet();        /* (a chip that is gone takes nothing back) */
        assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase"));
        assert(sta_joined == (r144 != 5) && sta_left_n == (r144 != 5) && gone144 == 1 && !strcmp(country148, "IT"));
        if (r144 == 6)
            assert(sta_left_err[0] == 5 && sta_step == 1 && strstr(logs, ": a ring access failed\n"));
        if (r144 == 3)
            assert(strstr(logs, " of those passes came 50 ms after the one before, the display off; ") && quick144 == 62 &&
                strstr(logs, "mode 26: the display is off and next to nothing passes: the radio may sleep between beacons") &&
                strstr(logs, "mode 26: the radio may have slept ") && !strstr(logs, "the chip slept ") &&
                strstr(logs, "mode 26: the chip's mailbox says 0x4\n") &&
                strstr(logs, "mode 26: the radio listens all the time again (5") &&
                strstr(logs, "mode 26: the link ended while the radio could sleep (1 of them)\n"));
        else if (r144 != 8)
            assert(!strstr(logs, "could sleep") && !pm148_n);
        if (r144 == 8) {
            printf("  the chip told %u times, asleep %u times, %u frames of other people's kept off, %u came in; answer %u\n", answers164, naps164,
                dropped164, net_inputs, b2l_wifi_sleep_answer);
            assert(b2l_wifi_sleep_answer == (nap164 == 1 || nap164 == 5 || nap164 == 7 ? 1u : nap164 == 3 ? 3u : nap164 == 6 ? 0u : 2u));
            assert(nap164 == 3 ? sta_left_err[0] == 5 && naps164 == 3 && strstr(logs, "IT DID NOT COME BACK") != NULL : !pm148 && !filters164);
            assert(nap164 == 3 || (nap164 == 2 ? arp171 == 9 && !arps171 : arp171 == 0 && arps171 >= 1)); assert(manners171 == 3);
            assert(nap164 != 2 || (answers164 == 3 && !naps164 && strstr(logs, "it does not answer that the host sleeps")));
            assert(nap164 != 4 || (naps164 >= 3 && strstr(logs, "its pin does not tell of what waits")));
            assert(nap164 != 5 || answers164 == naps164 + 1);
            /* round 167: at rest at every look, L1 for the first two and L1.2 from then on, and left as it was found */
            assert(!wifi_link_rests && !(memory[4][0x40/4] & 1));
            if (nap164 == 7) assert(wifi_link_never && naps164 >= 8 && !held167 && strstr(logs, "over a link that rests: it is now;") && strstr(logs, "its link awake, "));
            else if (nap164 != 3) assert(!wifi_link_never && (!naps164 || (held167 >= naps164 * 3 && rests167 && !wifi_found[0])));
            if (nap164 == 1) assert(wifi_found[1] == 2 && wifi_found[2] >= 4 && strstr(logs, "its link in L1, ") && strstr(logs, "its link in L1.2, "));
            if (nap164 == 1) {
                assert(naps164 >= 8 && naps164 <= 20 && dropped164 > 170 && maps164 == 3 && j23_arp >= 1 && strstr(logs, "woken by its pin; 1 frames"));
                assert(strstr(logs, "it goes and comes back: in force\n") && strstr(logs, "7 registers of its configuration were lost"));
            }
        }
        if (r144 == 4)
            assert(strstr(logs, "mode 25: pairwise key renewed by the network (1 so far): status 0\n") && step144 == 75 &&
                strstr(logs, "mode 25: a pairwise key message did not check (MIC, nonce or replay counter): ignored\n"));
        if (r144 == 5) assert(j26_downs == 3 && sta_done_n == 11 && nev18 == 4);
        static const char *const what144[] = { "a look at an idle link", "the frames of a pass, one doorbell",
            "the display off, frames for everybody", "the pairwise key renewed on a served link",
            "the radio restarted three times, no event buffer lost", "a failed ring access, the station side told",
            "how the network is heard, asked every 10 s and told when it changes", "the whole chip asleep in the dark" };
        static const char *const nap[] = { "", "", " (it does not answer)", " (it does not come back)", " (its pin stays low)",
            " (a frame together with its answer)", " (then a Bluetooth link)", " (its link does not wake)" };
        if (r144 == 7) {
            printf("  the signal asked %u times, the noise %u, the speed %u; told %u times, %u frames heard\n", asked144[0],
                asked144[1], asked144[2], told144, heard144);
            if (signal144 == 1)     /* after 5 s, then every 10 s; told at 5 s, when it changed, else after 25 s (round 175) */
                assert(asked144[0] >= 10 && asked144[0] <= 11 && told144 >= 4 && told144 <= 5 && asked144[1] == told144 && asked144[2] == told144 &&
                    asked175 == (whole175 ? 1 : told144) && heard144 >= 45 && heard144 <= 49 && !failed144);
            else
                assert(asked144[0] == 1 && !told144 && !asked144[1] && strstr(logs, "it is not asked again on this link\n"));
            assert(mark144);
        }
        printf("Firmware join, mode 26, round 144: %s%s%s: passed\n", what144[r144 - 1], heavy144 ? " (b2l_wifi_light=0)" : nap[nap164],
            signal144 == 2 ? " (a chip that does not answer)" : whole175 ? " (each antenna: refused)" : "");
    }
    r144 = heavy144 = signal144 = nap164 = whole175 = 0; sta_only_join = 0;
    /* A scan asked for while the network is joined (b2l_wifi_air.h) */
    static const char *const whatair[] = { "", "too soon, every channel, too soon again, a list", "refused by the firmware",
        "called off by who asked", "one that never ends", "the network lets go while it runs", "frames passing",
        "b2l_wifi_air=0", "asked as the link ends: made when it has", "taken back as the radio takes it" };
    for (air150 = 1; air150 <= 9; air150++) {
        reset(8, 0); firmware_fixture_nvram(good, sizeof(good)); nvram_fixture_bytes = sizeof(good);
        firmware_fixture_clm();
        firmware_fixture_join("ModelNet", "model passphrase");
        host13_fault = 0; firmware_mac_mode = 2; j23_fault = 0;
        sta_only_join = 1;
        b2l_wifi_diag_start();
        verify_quiet();
        assert(!strstr(logs, "ModelNet") && !strstr(logs, "model passphrase"));
        /* whatever came of it the link was served until the network let go, and one scan heard it for the join */
        assert(sta_joined == 1 && sta_left_n == 1 && sta_left_err[0] == 54 && j23_keys == 2 && !j23_flow);
        assert(strstr(logs, "mode 26: join 1: joined, then the network let us go; ended at "));
        const unsigned scans = escans18 - 2;    /* (the bring-up's and the join's are not these) */
        if (air150 == 1) {
            assert(air_done_n == 4 && air_begun_n == 2 && scans == 2 && plan134_listed == 1 && !air_called_off);
            assert(air_done_what[0] == B2L_AIR_SOON && air_done_what[2] == B2L_AIR_SOON);
            assert(air_done_what[1] == B2L_AIR_GO && air_done_nets[1] == 4 && air_done_what[3] == B2L_AIR_GO);
            assert(air_over_ms[0] < 90000 && air_over_ms[1] >= 92000 && air_over_ms[1] < 94000 && sta_heard == 5 * 4);
            assert(strstr(logs, "mode 26: scan 1 with the network joined: done after ") && strstr(logs, "0 channels "
                "asked, 0 is all): 5 results, 4 networks (2 on 5 GHz)\n"));
            assert(strstr(logs, "mode 26: scan 2 with the network joined: done after ") && strstr(logs, " 6 channels asked, 0 is all): "));
        } else if (air150 == 2) {
            assert(air_done_n == 1 && air_done_what[0] == B2L_AIR_REFUSED && scans == 1 && sta_heard == 5 * 2);
            assert(strstr(logs, "mode 26: a scan with the network joined: refused, status -2\n"));
        } else if (air150 == 3) {
            assert(air_done_n == 1 && air_done_what[0] == B2L_AIR_CUT && air_called_off == 1 && air_cut_said == 1);
            assert(air_over_ms[0] - wifi_air.rules.began < 1000 && air_done_nets[0] == 4);
        } else if (air150 == 4) {
            assert(air_done_n == 1 && air_done_what[0] == B2L_AIR_CUT && air_called_off == 1);
            const unsigned took = air_over_ms[0] - wifi_air.rules.began;
            assert(took >= B2L_AIR_MOST_MS + B2L_AIR_CALLED_OFF_MS && took < B2L_AIR_MOST_MS + B2L_AIR_CALLED_OFF_MS + 200);
        } else if (air150 == 5) {
            assert(air_done_n == 1 && air_done_what[0] == B2L_AIR_GONE && air_called_off == 1);
            assert(wifi_air.rules.losses == 1 && !wifi_air.rules.off);
        } else if (air150 == 6) {
            assert(air_done_n == 1 && air_done_what[0] == B2L_AIR_BUSY && !scans && !air_begun_n);
        } else if (air150 == 7) {
            assert(air_done_n == 1 && air_done_what[0] == B2L_AIR_OFF && !scans && !air_begun_n);
        } else if (air150 == 8) {
            /* left to the station side, which knows when the link has gone (tests/test_wifi_sta.py) */
            assert(!air_done_n && !air_steps && !air_begun_n && scans == 1 && sta_done_n == 1 && !sta_done_err[0]);
            assert(sta_step == 3);
        } else {
            assert(air_steps == 1 && !air_done_n && !air_begun_n && !scans);
        }
        assert(!wifi_air.running && wifi_air.rules.losses == (air150 == 5));
        printf("Firmware scan, mode 26, with the network joined: %s: passed\n", whatair[air150]);
    }
    air150 = 0; sta_only_join = 0;
    puts("Firmware join, mode 26: iOS's scan, joins and leave; flow ring 2 deleted and made again between links passed");
}
'''

with tempfile.TemporaryDirectory(prefix='b2l-wifi-gen1-') as temporary:
    path = Path(temporary) / 'gen1.c'
    binary = Path(temporary) / 'gen1-test'
    path.write_text(pre + source + post)
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + [
        '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
        '-fno-omit-frame-pointer', '-I', str(repo / 'xnu-overlay/osfmk/arm64'), '-I', str(repo / 'tests'),
        '-I', str(repo / 'xnu-overlay/bsd/net'),
        str(path), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
