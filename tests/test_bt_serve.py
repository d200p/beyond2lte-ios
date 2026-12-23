#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The Bluetooth worker (xnu-overlay/iokit/Kernel/arm/B2LBluetooth.cpp, h4Serve) between a pretended UART and a
pretended bluetoothd, round 144.

The function is taken from the source as it is and compiled with stubs. The chip sends events and data packets, cut
where the 1 ms polls cut them. Checked: every byte arrives once and in order; when bluetoothd's socket has no room, or
the kernel no mbuf, nothing is lost and the UART is not read until the bytes are taken (RTS holds the chip); a
bluetoothd that ends and comes back while a data packet is arriving gets its first byte at the start of a packet, and
an event cut in two comes to it whole.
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
worker = driver[driver.index("/* S10 port, round 136: the links' lives"):driver.index('bool\nB2LBluetooth::hciTest(uint32_t rate)')]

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
#include "b2l_iap2_trace.h"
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
#define CTL_FLAG_REG_SOCK_STREAM 4
#define PE_parse_boot_argn(name, value, size) ((void)(value), 0)
#define bzero(p, n) memset((p), 0, (n))
extern "C" int b2l_net_car_spoken(void) { return 0; }   /* bsd/dev/b2l_net.c: no car in this test */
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
static void wr(volatile uint8_t *, unsigned, uint32_t) { assert(!"nothing is sent here"); }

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
struct B2LBluetooth {
	volatile uint8_t *uart;
	bool publishEntry(const uint8_t *, bool) { return true; }
	void h4Serve(void);
};
static void IOSleep(unsigned ms);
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
static void IOSleep(unsigned ms)
{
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
	for (unsigned i = 0; i < 60; i++) {
		packet(2, 339 + i);             /* data of many polls' length */
		packet(4, 20 + 3 * i);          /* an event, often cut by a poll */
		packet(2, 7);
		packet(4, 200);
	}
	bt_unit = 1;
	static uint8_t here[1];
	B2LBluetooth b = { here };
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
    for arguments, what in (([], 'a data packet'), (['event'], 'an event')):
        run = subprocess.run([str(binary)] + arguments, capture_output=True, text=True)
        assert run.returncode == 0 and run.stdout.rstrip().endswith('ok'), run.stdout + run.stderr
        print('Bluetooth worker, bluetoothd back while', what, 'arrives:', run.stdout.rstrip())
