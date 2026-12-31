#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The Bluetooth worker (xnu-overlay/iokit/Kernel/arm/B2LBluetooth.cpp, h4Serve) between a pretended UART and a
pretended bluetoothd, round 144.

The function is taken from the source as it is and compiled with stubs. The chip sends events and data packets, cut
where the 1 ms polls cut them. Checked: every byte arrives once and in order; when bluetoothd's socket has no room, or
the kernel no mbuf, nothing is lost and the UART is not read until the bytes are taken (RTS holds the chip); a
bluetoothd that ends and comes back while a data packet is arriving gets its first byte at the start of a packet, and
an event cut in two comes to it whole.

Round 149: and the other way. iOS's commands go to the chip a byte at a time; its Low Energy scans are rewritten in the
ring (b2l_bt_lescan.h) also across the ring's end and when a command comes in two writes, the others pass untouched,
and the chip's answers come back under iOS's names between other events.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
CORE = ROOT / 'xnu-overlay/iokit/Kernel/arm'
driver = (CORE / 'B2LBluetooth.cpp').read_text(encoding='utf-8')
parser = driver[driver.index('struct bt_h4 {'):driver.index('/* Broadcom Write_BD_ADDR (0xfc01')]
worker = driver[driver.index("/* S10 port, round 136: the links' lives"):driver.index('bool\nB2LBluetooth::hciTest(uint32_t rate, bool faster)')]

BEFORE = r'''
#include <cassert>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_bt_traffic.h"
#include "b2l_bt_links.h"
#include "b2l_bt_lescan.h"
#include "b2l_bt_rest.h"
#include "b2l_sleep.h"
#undef ENOBUFS
#undef ENOMEM
#undef EINVAL
#undef ENOTSUP
#undef strlcpy
#undef bzero
#define ENOMEM 12
#define EINVAL 22
#define ENOTSUP 45
#define ENOBUFS 55
#define U_FSTAT 0x18u
#define U_TXH 0x20u
#define U_RXH 0x24u
#define UFSTAT_TXFULL (1u << 24)
#define UFSTAT_RXFULL (1u << 8)
#define BT_CTL_NAME "control"
#define BT_LOG_CTL_NAME "log"
#define BT_TX_RING 16384u
#define BT_REST_POLL_MS 30u
#define BT_REST_WAIT_MS 250u
#define BT_HOST_WAKE 19u
#define BT_GPG2 0xc0u
#define PIN_DAT 4u
#define CTL_FLAG_REG_SOCK_STREAM 4
#define PE_parse_boot_argn(name, value, size) ((void)(value), 0)
#define bzero(p, n) memset((p), 0, (n))
typedef int kern_errno;
#define errno_t kern_errno
typedef void *kern_ctl_ref;
struct kern_ctl_reg {
	char ctl_name[96];
	unsigned ctl_flags, ctl_sendsize, ctl_recvsize;
	int ctl_connect, ctl_disconnect, ctl_send, ctl_setopt, ctl_getopt;
};
enum { bt_ctl_connect, bt_ctl_disconnect, bt_ctl_send, bt_ctl_setopt, bt_ctl_getopt, bt_log_ctl_connect,
	bt_log_ctl_disconnect, bt_log_ctl_send };
static int bt_ctl_here;
static errno_t ctl_register(struct kern_ctl_reg *, kern_ctl_ref *out) { *out = &bt_ctl_here; return 0; }
static void copy_name(char *d, const char *s, size_t n) { size_t i = 0; for (; s[i] && i + 1 < n; i++) d[i] = s[i]; d[i] = 0; }
#define strlcpy copy_name
typedef int IOLock;
static int one_lock;
static IOLock *IOLockAlloc(void) { return &one_lock; }
static void IOLockLock(IOLock *l) { assert(!*l); *l = 1; }
static void IOLockUnlock(IOLock *l) { assert(*l); *l = 0; }
static uint64_t now_ns;
static uint64_t mach_absolute_time(void) { return now_ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static unsigned said_kept;
static void b2l_diag_record(const char *f, ...) { said_kept += strstr(f, "kept, the chip waits") != NULL; }
static const uint8_t bt_addr[6] = { 2, 0, 0, 0, 0, 2 };
static kern_ctl_ref bt_ctl, bt_log_ctl;
static IOLock *bt_lock;
static uint8_t bt_tx[BT_TX_RING];
static uint32_t bt_tx_head, bt_tx_tail;
static volatile uint32_t bt_unit, bt_rx_drop, bt_session;
static int bt_vsc_answer = 1;

/* the chip: bytes come at up to 92 in a pass (115200 baud, 1 ms); 256 in its FIFO, more is held back by RTS */
static uint8_t wire[1 << 16];
static unsigned wire_len, wire_at, fifo_at;     /* made; arrived in the FIFO; read from it */
static uint32_t rd(volatile uint8_t *, unsigned off)
{
	if (off == U_FSTAT) {
		const unsigned n = wire_at - fifo_at;
		return n >= 256 ? UFSTAT_RXFULL : n;
	}
	assert(off == U_RXH && fifo_at < wire_at);
	return wire[fifo_at++];
}
static uint8_t sent_[4096];
static unsigned sent_len, scan_mode;
static void wr(volatile uint8_t *, unsigned off, uint32_t b)
{
	assert(scan_mode && off == U_TXH && b < 256 && sent_len < sizeof(sent_));
	sent_[sent_len++] = (uint8_t)b;
}

/* bluetoothd, twice */
static uint8_t got_[3][1 << 16];
static unsigned got_len[3];
static int refuse;
static unsigned refusals;
static errno_t ctl_enqueuedata(kern_ctl_ref c, uint32_t unit, void *data, size_t len, uint32_t flags)
{
	assert(c == bt_ctl && unit >= 1 && unit <= 2 && len && !flags);
	if (unit != bt_unit) return EINVAL;
	if (refuse) { refusals++; return refuse; }
	memcpy(got_[unit] + got_len[unit], data, len);
	got_len[unit] += (unsigned)len;
	return 0;
}
static unsigned display_off, drew, pins;
extern "C" int b2l_fb_display_is_off(void) { return (int)display_off; }
extern "C" int b2l_dark_drew_lately(void) { return (int)drew; }
static void IODelay(unsigned) {}
static unsigned asleep_, ended_;                /* round 177: the phone's sleep */
extern "C" bool b2l_sleeping(void) { return asleep_ != 0; }
extern "C" void b2l_sleep_end(const char *) { ended_ += asleep_; asleep_ = 0; }
static uint8_t bank[256];
static void b2l_pins_rmw(volatile uint32_t *reg, uint32_t clear, uint32_t set)
{
	assert((volatile uint8_t *)reg == bank + 0xc4 && clear == 1);
	pins = pins << 1 | set;         /* what BT_WAKE did, the last in bit 0 */
}
struct B2LBluetooth {
	volatile uint8_t *uart, *peri0;
	void wakePin(bool up);
	bool publishEntry(const uint8_t *, bool) { return true; }
	void h4Serve(void);
};
static void IOSleep(unsigned ms);
static unsigned waits, raised_;
/* round 171: the chip's pin is high as long as there is something to read; a command or the display ends the wait too */
static bool b2l_wake_pin_wait(unsigned pin, uint32_t ms)
{
	assert(pin == BT_HOST_WAKE && ms == BT_REST_WAIT_MS && display_off);
	waits++;
	for (uint32_t t = 0; t < ms; t += 10) {
		IOSleep(10);
		if (wire_at != fifo_at) { raised_++; return true; }
		if (bt_tx_head != bt_tx_tail || !display_off) break;
	}
	return false;
}
'''

AFTER = r'''
static unsigned starts[8192], packets;  /* where each packet begins on the wire */
static void packet(uint8_t type, unsigned length)
{
	starts[packets++] = wire_len;
	uint8_t *p = wire + wire_len;
	p[0] = type;
	unsigned head;
	if (type == 4) { p[1] = 0x3e; p[2] = (uint8_t)length; head = 3; }               /* an LE meta event */
	else { p[1] = 0x0b; p[2] = 0x20; p[3] = (uint8_t)length; p[4] = (uint8_t)(length >> 8); head = 5; }
	for (unsigned i = 0; i < length; i++) p[head + i] = (uint8_t)(packets * 7 + i);
	wire_len += head + length;
	assert(wire_len < sizeof(wire));
}
static bool begins_a_packet(unsigned at)
{
	for (unsigned i = 0; i < packets; i++) if (starts[i] == at) return true;
	return false;
}
static unsigned pass_, held_at, left_at, back_from;
static bool cut_event;
static void done(void)
{
	/* the first bluetoothd: from the wire's first byte, nothing lost and nothing twice, whatever was refused */
	assert(got_len[1] > 3000 && !memcmp(got_[1], wire, got_len[1]));
	assert(refusals >= 60 && said_kept == 3);
	/* the second: from the start of a packet on, to the end */
	const unsigned from = wire_len - got_len[2];
	assert(got_len[2] > 3000 && !memcmp(got_[2], wire + from, got_len[2]) && begins_a_packet(from));
	assert(from >= back_from && from - back_from < 1100);
	printf("%u bytes, %u refusals, the second bluetoothd from byte %u: ", wire_len, refusals, from);
}
static unsigned waited, before;
/* round 149: what iOS writes, what the chip must get and answer, what iOS must hear */
static void write_(const uint8_t *q, unsigned n) { for (unsigned i = 0; i < n; i++) bt_tx[bt_tx_head++ % BT_TX_RING] = q[i]; }
static const uint8_t mask_[] = { 1, 1, 0x20, 8, 0xff, 0xaf, 1, 0xfe, 0xc7, 0xff, 0xff, 0xff }, other[] = { 1, 3, 0x0c, 0 },
	set_[] = { 1, 0x37, 0xfe, 12, 1, 0, 1, 1, 1, 1, 64, 0, 48, 0, 0x1e, 0 }, on_[] = { 1, 0x29, 0xfe, 9, 1, 1, 1, 0, 1, 0, 0, 0, 0 };
static const uint8_t chip_gets[] = { 1, 1, 0x20, 8, 0xff, 0xbf, 1, 0xfe, 0xc7, 0xff, 0xff, 0xff, 1, 3, 0x0c, 0,
	1, 0x41, 0x20, 8, 1, 0, 1, 1, 64, 0, 48, 0, 1, 0x42, 0x20, 6, 1, 1, 0, 0, 0, 0 };
static const uint8_t chip_says[] = { 4, 0x0e, 4, 1, 1, 0x20, 0, 4, 0x0e, 4, 1, 3, 0x0c, 0, 4, 0x0e, 4, 1, 0x41, 0x20, 0,
	4, 0x3e, 3, 0x0d, 1, 9, 4, 0x0e, 4, 1, 0x42, 0x20, 0, 4, 0x3e, 3, 0x0d, 1, 7 };
static const uint8_t ios_hears[] = { 4, 0x0e, 4, 1, 1, 0x20, 0, 4, 0x0e, 4, 1, 3, 0x0c, 0,
	4, 0x0e, 13, 1, 0x37, 0xfe, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0x3e, 3, 0x0d, 1, 9,
	4, 0x0e, 13, 1, 0x29, 0xfe, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0x3e, 3, 0x0d, 1, 7 };
static void scan_pass(void)
{
	wire_at = wire_len;
	if (pass_ == 3) { write_(mask_, sizeof(mask_)); write_(other, sizeof(other)); write_(set_, 2); }
	if (pass_ == 9) { assert(sent_len == 16); write_(set_ + 2, sizeof(set_) - 2); write_(on_, 7); }  /* the rest of it */
	if (pass_ == 15) { assert(sent_len == 28); write_(on_ + 7, sizeof(on_) - 7); }
	if (pass_ == 20) {
		assert(sent_len == sizeof(chip_gets) && !memcmp(sent_, chip_gets, sent_len));
		memcpy(wire, chip_says, sizeof(chip_says));
		wire_len = sizeof(chip_says);
	}
	if (pass_ == 30) {
		assert(got_len[1] == sizeof(ios_hears) && !memcmp(got_[1], ios_hears, got_len[1]));
		assert(bt_lescan.asked == 1 && bt_lescan.done == 1 && !bt_lescan.refused);
		write_(set_, 9);                /* a command never finished: held, and at last let go */
	}
	if (pass_ == 100) assert(sent_len == sizeof(chip_gets));
	if (pass_ == 160) { assert(sent_len == sizeof(chip_gets) + 9); puts("ok"); exit(0); }
}
/* round 164: the display goes off, the chip rests, and nobody in iOS hears of it */
static unsigned answered_, own_, step_, step_at;
static void rest_pass(void)
{
	static const uint8_t dark[] = { 1, 0x27, 0xfc, 12, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 1, 0x42, 0x20, 6, 0, 0, 0, 0, 0, 0,
		1, 0x41, 0x20, 8, 1, 0, 1, 1, 0xe0, 1, 48, 0, 1, 0x42, 0x20, 6, 1, 1, 0, 0, 0, 0 },
	    light[] = { 1, 0x42, 0x20, 6, 0, 0, 0, 0, 0, 0, 1, 0x41, 0x20, 8, 1, 0, 1, 1, 64, 0, 48, 0, 1, 0x42, 0x20, 6, 1, 1, 0, 0, 0, 0 };
	static unsigned heard;
	/* the chip answers each command as soon as it is whole */
	while (sent_len >= answered_ + 4 && sent_len >= answered_ + 4 + sent_[answered_ + 3]) {
		const uint8_t e[] = { 4, 0x0e, 4, 1, sent_[answered_ + 1], sent_[answered_ + 2], 0 };
		assert(pins % 2);                                       /* it is awake */
		memcpy(wire + wire_len, e, 7);
		wire_len += 7;
		answered_ += 4u + sent_[answered_ + 3];
	}
	wire_at = wire_len;
	const unsigned ms = (unsigned)(now_ns / 1000000);
	switch (step_) {
	case 0: write_(set_, sizeof(set_)); write_(on_, sizeof(on_)); break;
	case 1: if (ms < 500) return; heard = got_len[1]; own_ = sent_len; assert(own_ == 22 && heard); display_off = 1; drew = 1; break;
	case 2: if (ms < 9000) return; assert(sent_len == own_); drew = 0; b2l_bt_rest_asked = 0; break;   /* a car's screen */
	case 3: if (ms < 18000) return; assert(sent_len == own_); b2l_bt_rest_asked = 1; break;            /* not asked for */
	case 4: if (ms < 24000) return; assert(sent_len == own_ + sizeof(dark) && !memcmp(sent_ + own_, dark, sizeof(dark)) && pins == 2); break;
	case 5: if (ms < 40000) return; assert(b2l_bt_rest_answer == B2L_BT_IN_FORCE && pins == 0xaa);     /* down, up to ask, thrice */
		assert(sent_len == own_ + sizeof(dark) + 12); own_ = sent_len; display_off = 0; break;
	case 6: if (ms < 40200) return; assert(sent_len == own_ + sizeof(light) && !memcmp(sent_ + own_, light, sizeof(light)) && pins == 0x155);
		display_off = 1; own_ = sent_len; break;
	case 7: if (ms < 48000) return; assert(sent_len == own_ + 32 && !(pins % 2) && !raised_); {      /* round 171: a device calls */
		static const uint8_t calls[] = { 4, 0x04, 10, 1, 2, 3, 4, 5, 6, 4, 2, 0x5a, 1 };
		memcpy(wire + wire_len, calls, sizeof(calls)); wire_len += sizeof(calls); wire_at = wire_len; break; }
	case 8: if (ms < 48020) return; assert(raised_ == 1 && got_len[1] == heard + 13); heard += 13; asleep_ = 1; {   /* two looks later it is with iOS */
		static const uint8_t nearby[] = { 4, 0x3e, 4, 2, 1, 2, 3 };     /* round 177: the programs stand still: who is nearby is not kept for them */
		memcpy(wire + wire_len, nearby, sizeof(nearby)); wire_len += sizeof(nearby); wire_at = wire_len; break; }
	case 9: if (ms < 48400) return; assert(got_len[1] == heard && fifo_at == wire_at && asleep_ && !ended_); {    /* a call ends it, and is there */
		static const uint8_t calls[] = { 4, 0x04, 10, 1, 2, 3, 4, 5, 6, 4, 2, 0x5a, 1 };
		memcpy(wire + wire_len, calls, sizeof(calls)); wire_len += sizeof(calls); wire_at = wire_len; break; }
	case 10: if (ms < 48800) return; assert(got_len[1] == heard + 13 && !asleep_ && ended_ == 1); heard += 13; break;
	case 11: if (ms < 50000) return; bt_links.link[2].used = 1; break;
	case 12: if (ms < 50300) return; assert(sent_len == own_ + 64 && pins % 2 && b2l_bt_linked() == 1 && got_len[1] == heard);
		assert(waits > 30 && raised_ != 0); puts("ok"); exit(0);
	}
	step_++;
	step_at = pass_;
}
static void IOSleep(unsigned ms)
{
	if (scan_mode == 2) { now_ns += ms * 1000000ull; pass_++; rest_pass(); return; }
	if (scan_mode) { now_ns += ms * 1000000ull; pass_++; scan_pass(); return; }
	now_ns += ms * 1000000ull;
	pass_++;
	/* RTS: the FIFO takes what it has room for */
	const unsigned room = 256 - (wire_at - fifo_at), more = ms * 92 < room ? ms * 92 : room;
	wire_at = wire_at + more < wire_len ? wire_at + more : wire_len;
	/* three times the socket is full, or the kernel has no mbuf, for 20 passes: nothing is read meanwhile */
	const unsigned p = pass_ % 40;
	if (p == 10 && pass_ < 120) { refuse = pass_ < 60 ? ENOBUFS : pass_ < 90 ? ENOMEM : ENOBUFS; held_at = 0; before = refusals; }
	if (refuse && refusals > before && !held_at) held_at = fifo_at;
	if (p == 32) refuse = 0;
	if (p == 31 && pass_ < 120) assert(refuse && fifo_at == held_at && wire_at - fifo_at == 256);
	/* the first bluetoothd ends in the middle of a packet, of data or (cut_event) an event; 30 ms later the next */
	if (pass_ >= 150 && !left_at && fifo_at < wire_at) {
		unsigned k = 0;
		while (k + 1 < packets && starts[k + 1] <= fifo_at) k++;
		if (fifo_at > starts[k] + 6 && (wire[starts[k]] == 4) == cut_event) { left_at = pass_; bt_unit = 0; }
	}
	if (left_at && !bt_unit && pass_ >= left_at + 30) {
		unsigned k = 0;
		while (k + 1 < packets && starts[k + 1] <= fifo_at) k++;
		if (fifo_at > starts[k] + 6 && (wire[starts[k]] == 4) == cut_event) { back_from = starts[k]; bt_unit = 2; }
	}
	if (fifo_at == wire_len && ++waited > 20) {
		done();
		puts("ok");
		exit(0);
	}
	assert(pass_ < 5000);
}
int main(int argc, char **)
{
	cut_event = argc > 1;
	if (argc > 2) {         /* round 149: the ring's end falls inside a command */
		scan_mode = argc > 3 ? 2 : 1;
		b2l_bt_rest_asked = 1;
		pins = 1;
		bt_tx_head = bt_tx_tail = BT_TX_RING - 19;
		bt_unit = 1;
		static uint8_t there[1];
		B2LBluetooth c = { there, bank };
		c.h4Serve();
	}
	for (unsigned i = 0; i < 60; i++) {
		packet(2, 339 + i);             /* data of many polls' length */
		packet(4, 20 + 3 * i);          /* an event, often cut by a poll */
		packet(2, 7);
		packet(4, 200);
	}
	bt_unit = 1;
	static uint8_t here[1];
	B2LBluetooth b = { here, bank };
	b.h4Serve();
	return 1;
}
'''

with tempfile.TemporaryDirectory(prefix='b2l-bt-serve-') as temporary:
    root = pathlib.Path(temporary)
    source, binary = root / 'serve.cpp', root / 'serve-test'
    source.write_text(BEFORE + parser + worker + AFTER, encoding='utf-8')
    subprocess.run(shlex.split(os.environ.get('CXX', 'clang++')) +
                   ['-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                    '-I', str(CORE), '-fsanitize=address,undefined', str(source), '-o', str(binary)], check=True)
    for arguments, what in (([], 'a data packet'), (['event'], 'an event'), (['scan', '1'], 'iOS scans and nothing else'),
                            (['scan', '1', 'rest'], 'the chip rests in the dark')):
        run = subprocess.run([str(binary)] + arguments, capture_output=True, text=True)
        assert run.returncode == 0 and run.stdout.rstrip().endswith('ok'), run.stdout + run.stderr
        print('Bluetooth worker, bluetoothd back while', what, 'arrives:', run.stdout.rstrip())
