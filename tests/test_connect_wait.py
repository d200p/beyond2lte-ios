#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 149, patch 0096: CarPlay's call to the car, made before the phone has an address on the car's network.

Boot 158: found at 205.0 s, called at 205.134 (ENETUNREACH), address at 205.714, and AirPlay stayed with the dead call until
235 s; the car's own call at 228 s was not listened to. The kernel's own function, out of the patch, with a network whose
address comes after a while: airplayd's call goes through as soon as it is there; one that is refused for another reason, one
of another program, over IPv6 or not of a stream comes back at once; without any address it ends after five seconds with the
first answer; and a socket that is being closed, or a signal, is not kept waiting.
"""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
patch = (ROOT / 'patches/0096-b2l-connect-before-address.patch').read_text(encoding='utf-8')
prepare = (ROOT / 'scripts/prepare-xnu.sh').read_text(encoding='utf-8')
assert prepare.index('patches/0095-') < prepare.index('patches/0096-b2l-connect-before-address.patch') < prepare.index('patches/0100-')
assert not [l for l in patch.splitlines() if l.startswith('-') and not l.startswith('---')]
added = [l[1:] for l in patch.splitlines() if l.startswith('+') and not l.startswith('+++')]
code = added[added.index('static int b2l_connect_channel;'):]
code = '\n'.join(code[:code.index('}') + 1])
assert '_Static_assert(B2L_CONNECT_WAIT_NAME == MAXCOMLEN + 1' in patch
assert patch.count('error = b2l_connect_again(so, sa, error);') == 1
PROGRAM = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_connect_wait.h"
enum { OK = 0, MY_EPERM = 1, MY_EINTR = 4, MY_EWOULDBLOCK = 35, MY_EINPROGRESS = 36, MY_ECONNREFUSED = 61 };
#undef ENETUNREACH
#undef EADDRNOTAVAIL
#undef EWOULDBLOCK
#define ENETUNREACH 51
#define EADDRNOTAVAIL 49
#define EWOULDBLOCK 35
#define MAXCOMLEN 16
#define PSOCK 24
#define PCATCH 0x100
#define SS_DRAINING 0x4000
struct sockaddr { unsigned char sa_len, sa_family; };
typedef struct sockaddr *sockaddr_ref_t;
struct socket { int so_type, so_state; };
static int hz = 100;
static const char *program;
static unsigned now, address_at, calls, sleeps, lines, signal_at, closed_at; static int before, after;
static struct socket s;
static char said[300];
static void proc_selfname(char *b, int n) { snprintf(b, (size_t)n, "%s", program); }
static int answer(void) { return now >= address_at ? after : before; }
static int connectit(struct socket *so, sockaddr_ref_t a) { assert(so == &s && a); calls++; return answer(); }
static int tsleep(const void *ch, int pri, const char *w, int ticks) {
 assert(ch && pri == (PSOCK | PCATCH) && *w && ticks == 5); sleeps++; now += 50;
 if (closed_at && now >= closed_at) s.so_state |= SS_DRAINING;
 return signal_at && now >= signal_at ? MY_EINTR : EWOULDBLOCK;
}
#define printf(...) (lines++, snprintf(said, sizeof(said), __VA_ARGS__))
""" + code + r"""
#undef printf
static char names[17];
static int run(const char *who, int family, int type, int first, unsigned at, int then) {
 struct sockaddr a = { 16, (unsigned char)family }; snprintf(names, sizeof(names), "%s", who); program = names; before = first; address_at = at; after = then;
 now = calls = sleeps = lines = 0; s = (struct socket){ type, 0 }; return b2l_connect_again(&s, &a, answer());
}
int main(void) {
 /* boot 158: the address 580 ms after the call */
 assert(run("airplayd", 2, 1, 51, 580, MY_EINPROGRESS) == MY_EINPROGRESS && now == 600 && calls == 12 && lines == 1);
 assert(strstr(said, "(error 51)") && strstr(said, "for 600 ms, now 36"));
 /* the address there and the route a moment later */
 assert(run("airplayd", 2, 1, 49, 100, OK) == OK && now == 100 && lines == 1);
 /* an answer of the car's comes back as it is */
 assert(run("airplayd", 2, 1, 51, 200, MY_ECONNREFUSED) == MY_ECONNREFUSED && now == 200);
 /* a call that went well, or failed for something else, is not touched */
 assert(run("airplayd", 2, 1, MY_EINPROGRESS, 9999, 0) == MY_EINPROGRESS && !sleeps && !lines);
 assert(run("airplayd", 2, 1, MY_ECONNREFUSED, 9999, 0) == MY_ECONNREFUSED && !sleeps);
 assert(run("airplayd", 2, 1, OK, 9999, 0) == OK && !sleeps);
 /* nobody else waits, nor another kind of socket */
 const char *others[] = { "", "airplay", "airplaydd", "airplayd2", "mediaserverd", "Airplayd" };
 for (int i = 0; i < 6; i++) assert(run(others[i], 2, 1, 51, 100, 0) == 51 && !sleeps && !lines);
 assert(run("airplayd", 30, 1, 51, 100, 0) == 51 && !sleeps); assert(run("airplayd", 2, 2, 51, 100, 0) == 51 && !sleeps);
 /* no address ever: five seconds and no more */
 assert(run("airplayd", 2, 1, 51, 1000000, 0) == 51 && now == 5000 && calls == 100 && lines == 1);
 /* a signal, and a socket another thread closes */
 signal_at = 150; assert(run("airplayd", 2, 1, 51, 9999, 0) == 51 && now == 150 && calls == 2); signal_at = 0;
 closed_at = 250; assert(run("airplayd", 2, 1, 51, 9999, 0) == 51 && now == 250 && calls == 4); closed_at = 0;
 assert(b2l_connect_again(&s, NULL, 51) == 51);
 puts("a call to the car before there is an address: waits for it PASS"); return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    c = pathlib.Path(td, 't.c')
    c.write_text(PROGRAM, encoding='utf-8')
    subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable', '-Wno-unused-const-variable',
                    '-I', str(ROOT / 'xnu-overlay/bsd/net'), str(c), '-o', str(c.with_suffix(''))], check=True)
    subprocess.run([str(c.with_suffix(''))], check=True)
