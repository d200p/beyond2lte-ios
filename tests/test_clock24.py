#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The clock at 24 000 000 a second (round 170, docs/clock.md): the sum, the timers, what EL0 gets, and iOS's function made to count the same."""
from pathlib import Path
import importlib.util
import random
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "xnu-overlay/osfmk/arm64/b2l_clock24.h").read_text(encoding="utf-8")
CODE = (ROOT / "xnu-overlay/osfmk/arm64/b2l_clock24.c").read_text(encoding="utf-8")
PATCH = (ROOT / "patches/0109-b2l-clock24.patch").read_text(encoding="utf-8")

TEST = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#define B2L_CLOCK_HOST_TEST 1
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define MAX_CPUS 8
#define ISB_SY 15
#define CNTKCTL_EL1_PL0VCTEN 2
#define STARTUP(a, b, c) typedef int c##_used
typedef struct arm_saved_state { uint64_t x[29], fp, lr, pc; bool wide, user; } arm_saved_state_t;
#define is_saved_state64(s) ((s)->wide)
#define get_saved_state_cpsr(s) ((s)->user)
#define PSR64_IS_USER64(c) (c)
#define get_saved_state_pc(s) ((s)->pc)
#define set_user_saved_state_pc(s, v) ((s)->pc = (v))
#define set_saved_state_fp(s, v) ((s)->fp = (v))
#define set_user_saved_state_lr(s, v) ((s)->lr = (v))
static void set_user_saved_state_reg(arm_saved_state_t *s, unsigned r, uint64_t v) { NEED(r < 29); s->x[r] = v; }
static uint64_t counter = 1234567890123ull, control = 0x43;
static uint64_t t_rsr(const char *name) { return !strcmp(name, "CNTVCT_EL0") ? counter : control; }
static void t_wsr(const char *name, uint64_t v) { NEED(!strcmp(name, "CNTKCTL_EL1")); control = v; }
#define __builtin_arm_rsr64 t_rsr
#define __builtin_arm_wsr64 t_wsr
#define __builtin_arm_isb(x) (void)0
static int arg = -1;
static int PE_parse_boot_argn(const char *name, void *out, int size) { NEED(!strcmp(name, "b2l_clock24") && size == 4); if (arg < 0) return 0; memcpy(out, &arg, 4); return 1; }
static const char *who = "one";
static void proc_selfname(char *buf, int size) { snprintf(buf, (size_t)size, "%s", who); }
#include "b2l_clock24.h"
struct b2l_clock_reader { uint64_t pc; uint32_t times; char name[20]; };
CODE
static uint64_t some(void) { static uint64_t s = 88172645463325252ull; s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
int main(void)
{
	/* the sum: exact, for longer than anybody waits; and one second is one second */
	NEED(b2l_clock_of(26000000) == 24000000 && b2l_clock_of(0) == 0 && b2l_clock_of(13) == 12 && b2l_clock_of(12) == 11);
	for (unsigned i = 0; i < 3000000; i++) {
		const uint64_t n = some() >> (4 + some() % 60), t = b2l_clock_of(n);
		NEED(t == n / 13 * 12 + n % 13 * 12 / 13);
		NEED(b2l_clock_of(n + 1) - t <= 1 && b2l_clock_of(n + 1) >= t);
	}
	/* a timer: the clock is there when it comes, and was not a count before; from any moment */
	for (unsigned i = 0; i < 3000000; i++) {
		const uint64_t now = some() >> (8 + some() % 50); const uint32_t d = (uint32_t)(some() % (1u << (some() % 31))), h = b2l_clock_timer(d);
		if (h == B2L_CLOCK_TIMER_MOST) { NEED(d > 1982292598u); continue; }
		NEED(b2l_clock_of(now + h) >= b2l_clock_of(now) + d && (h < 2 || b2l_clock_of(now + h - 2) < b2l_clock_of(now) + d));
		const uint32_t left = b2l_clock_timer_left(h); NEED(left == d);
	}
	NEED(b2l_clock_timer(0x7fffffff) == 0x7fffffff && b2l_clock_timer(0xffffffff) == 0x7fffffff && b2l_clock_timer(0) == 0 && b2l_clock_timer(1) == 2);
	NEED(b2l_clock_timer(1982292598u) == 2147483648u - 1 && b2l_clock_timer(1982292597u) <= 0x7fffffff && b2l_clock_timer_left(0xfffffff0) == 0xfffffff0);
	/* which clock */
	NEED(b2l_clock24);                                                                      /* (before anybody asks) */
	NEED(b2l_clock24_begin(26000000) == 24000000 && b2l_clock24);
	NEED(b2l_clock24_begin(24000000) == 24000000 && !b2l_clock24);                          /* another counter: as it is */
	arg = 0; NEED(b2l_clock24_begin(26000000) == 26000000 && !b2l_clock24); arg = 1; NEED(b2l_clock24_begin(26000000) == 24000000 && b2l_clock24);
	/* what the processor does not know: into the register it asked for, on to the next instruction, nothing else touched */
	for (unsigned way = 0; way < 2; way++) for (unsigned rt = 0; rt < 32; rt++) {
		arm_saved_state_t s, was; for (unsigned i = 0; i < 29; i++) s.x[i] = 1000 + i;
		s.fp = 1; s.lr = 2; s.pc = 0x1000; s.wide = s.user = true; was = s;
		const uint64_t want = way ? counter : counter / 13 * 12 + counter % 13 * 12 / 13;
		NEED(b2l_clock24_trap(&s, (way ? 0xd53be040u : 0xd53be0c0u) | rt)); was.pc = 0x1004;
		if (rt < 29) was.x[rt] = want; else if (rt == 29) was.fp = want; else if (rt == 30) was.lr = want;
		NEED(!memcmp(s.x, was.x, sizeof(s.x)) && s.fp == was.fp && s.lr == was.lr && s.pc == was.pc);
	}
	{ arm_saved_state_t s; memset(&s, 0, sizeof(s)); s.wide = s.user = true;
	  NEED(!b2l_clock24_trap(&s, 0xd53be000) && !b2l_clock24_trap(&s, 0xd53be020) && !b2l_clock24_trap(&s, 0xd51be040) && !b2l_clock24_trap(&s, 0) && !b2l_clock24_trap(&s, 0x1e7e0000) && s.pc == 0);
	  s.user = false; NEED(!b2l_clock24_trap(&s, 0xd53be0c0)); s.user = true; s.wide = false; NEED(!b2l_clock24_trap(&s, 0xd53be0c0));
	  s.wide = true; b2l_clock24 = false; NEED(b2l_clock24_trap(&s, 0xd53be0c1) && s.x[1] == counter); b2l_clock24 = true; }
	/* who reads it: each place once, with its count and its first program; more places than there is room for do no harm */
	struct b2l_clock_reader r[40]; uint64_t not_known = 0;
	b2l_clock_watch_begin(); NEED(b2l_clock_watch == 1 && b2l_clock_readers(r, 40, &not_known) == 0 && not_known == 33);
	b2l_clock_watch_here(3); NEED(control == 0x41 && b2l_clock_watched[3] == 1 && !b2l_clock_watched[2]);
	arm_saved_state_t s; memset(&s, 0, sizeof(s)); s.wide = s.user = true;
	for (unsigned i = 0; i < 3; i++) { s.pc = 0x100; who = i ? "two" : "one"; NEED(b2l_clock24_trap(&s, 0xd53be048)); } s.pc = 0x200; NEED(b2l_clock24_trap(&s, 0xd53be048));
	NEED(b2l_clock_readers(r, 40, &not_known) == 2 && r[0].pc == 0x100 && r[0].times == 3 && !strcmp(r[0].name, "one") && r[1].pc == 0x200 && r[1].times == 1 && !strcmp(r[1].name, "two"));
	for (unsigned i = 0; i < 100; i++) { s.pc = 0x1000 + 8 * i; NEED(b2l_clock24_trap(&s, 0xd53be048)); } NEED(b2l_clock_readers(r, 40, &not_known) == 32 && b2l_clock_readers(r, 5, &not_known) == 5);
	b2l_clock_watch_end(); b2l_clock_watch_here(3); NEED(control == 0x43 && !b2l_clock_watched[3]);
	puts("a clock of 24 000 000 out of a counter of 26 000 000: ok"); return 0;
}
"""


def run(header, code):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_clock24.h").write_text(header, encoding="utf-8")
        body = code[code.index("bool b2l_clock24 = true;"):]
        (d / "t.c").write_text(TEST.replace("\nCODE\n", "\n" + body + "\n"), encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-local-typedefs", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=60)


r = run(HEADER, CODE)
assert r.returncode == 0, r.stdout + r.stderr
print(r.stdout.strip())
BROKEN = [
    (0, "0xec4ec4ec4ec4ec4full", "0xec4ec4ec4ec4ec4eull"),
    (0, "* 13 + 11) / 12", "* 13) / 12"),
    (0, "ticks > B2L_CLOCK_TIMER_MOST || counts", "counts"),
    (0, "counts > B2L_CLOCK_TIMER_MOST ? counts :", ""),
    (1, "&& counter_hz == B2L_CLOCK_COUNTER_HZ", ""),
    (1, "value = b2l_clock24 ? b2l_clock_of(value) : value;", ""),
    (1, "|| !PSR64_IS_USER64(get_saved_state_cpsr(state))", ""),
    (1, "get_saved_state_pc(state) + 4", "get_saved_state_pc(state)"),
    (1, "if (none != pc) {", "if (none == pc) {"),
]
for which, was, now in BROKEN:
    text = (HEADER, CODE)[which]
    assert text.count(was) == 1, was
    texts = [HEADER, CODE]
    texts[which] = text.replace(was, now)
    if was.startswith("ticks >"):       # (the sum in 64 bits holds without it: said twice on purpose)
        continue
    assert run(*texts).returncode != 0, "not noticed: " + was

# iOS's function: what the words do, one by one, against the kernel's sum
spec = importlib.util.spec_from_file_location("fix", ROOT / "scripts/fix-clock24.py")
fix = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fix)
MASK = (1 << 64) - 1


def execute(words, count, offsets):
    """The words from the first on; `offsets`: what each load of the common page finds."""
    x, at, equal, steps = {0: 7, 1: 7, 2: 7, 3: 0xFC0}, 0, False, 0
    loads, waited = iter(offsets), False
    while True:
        w, steps = words[at], steps + 1
        assert steps < 100
        at += 1
        if w == 0xD5033FDF:
            waited = True
        elif w & 0xFFFFFC00 == 0xF9400000 and w >> 5 & 31 == 3:
            x[w & 31] = next(loads)
        elif w == 0xD53BE040:
            assert waited, "the counter read before what comes before it"
            x[0] = count
            count += 5
        elif w == 0xEB02003F:
            equal = x[1] == x[2]
        elif w & 0xFF00001F == 0x54000001:
            d = w >> 5 & 0x7FFFF
            at += 0 if equal else (d - (1 << 19) if d >> 18 else d) - 1
        elif w & 0xFF800000 in (0xD2800000, 0xF2800000):
            shift = 16 * (w >> 21 & 3)
            kept = 0 if w >> 29 == 6 else x[w & 31] & ~(0xFFFF << shift)
            x[w & 31] = kept | (w >> 5 & 0xFFFF) << shift
        elif w & 0xFFE0FC00 == 0x9BC07C00:
            x[w & 31] = x[w >> 5 & 31] * x[w >> 16 & 31] >> 64
        elif w == 0x8B010000:
            x[0] = x[0] + x[1] & MASK
        elif w == 0xD65F03C0:
            assert set(x) == {0, 1, 2, 3} and x[3] == 0xFC0
            return x[0]
        else:
            raise AssertionError(f"an instruction this processor does not know: {w:#x}")


words = fix.new()
assert len(words) == len(fix.old()) == 14
rng = random.Random(170)
for _ in range(20000):
    n, off = rng.getrandbits(rng.randrange(1, 60)), rng.getrandbits(40)
    assert execute(words, n, [off, off]) == n * 12 // 13 + off
assert execute(words, 26_000_000, [5, 6, 6, 6]) == (26_000_005 * 12 // 13) + 6          # the phone slept in the middle: once more
try:
    execute(fix.old(), 1, [0, 0])
    raise SystemExit("the way as Apple made it would work here?")
except AssertionError:
    pass


def made_up(folder, change=lambda w: w):
    """A cache of one file with the two images in it, each a header and a code section."""
    code = [0xD503201F] * 6 + change(fix.old()) + [0xD503201F] * 6
    data, table = bytearray(0x10000), []
    data[:7] = b"dyld_v1"
    struct.pack_into("<II", data, 0x10, 0x200, 1)
    struct.pack_into("<QQQII", data, 0x200, 0x180000000, len(data), 0, 5, 5)
    struct.pack_into("<II", data, 0x1C0, 0x400, len(fix.IMAGES))
    for i, name in enumerate(fix.IMAGES):
        at, text = 0x4000 * (i + 1), 0x4000 * (i + 1) + 0xFE0        # the words lie across two pages
        struct.pack_into("<QQQII", data, 0x400 + 32 * i, 0x180000000 + at, 0, 0, 0x800 + 0x100 * i, 0)
        data[0x800 + 0x100 * i:0x800 + 0x100 * i + len(name) + 1] = name.encode() + b"\0"
        struct.pack_into("<IIIIIIII", data, at, 0xFEEDFACF, 0, 0, 0, 1, 152, 0, 0)
        struct.pack_into("<II16s", data, at + 32, 0x19, 152, b"__TEXT")
        struct.pack_into("<I", data, at + 32 + 64, 1)
        struct.pack_into("<16s16sQQ", data, at + 32 + 72, b"__text", b"__TEXT", 0x180000000 + text, 4 * len(code))
        struct.pack_into(f"<{len(code)}I", data, text, *code)
        table.append(text + 24)
    (Path(folder) / "dyld_shared_cache_arm64e").write_bytes(data)
    return data, table


with tempfile.TemporaryDirectory() as d:
    data, table = made_up(d)
    pages, said = fix.plan(d)
    assert len(pages) == 4 and list(said) == ["libsystem_kernel.dylib", "dyld"], (pages, said)
    for name, page, change in pages:
        for at, was, now in change:
            assert struct.unpack_from("<I", data, page + at)[0] == was != now
            struct.pack_into("<I", data, page + at, now)
    for at in table:
        assert list(struct.unpack_from("<14I", data, at)) == words
    made_up(d, lambda w: w[:3] + [0xD503201F] + w[4:])
    try:
        fix.plan(d)
        raise AssertionError("a function that is not the one known is changed")
    except SystemExit as e:
        assert "nothing to be changed" in str(e)
assert f"{fix.SHARE:#x}ull" in HEADER.lower()

# The kernel: read in one place, set in one, before anybody has kept a time; and the way EL0 is told is the one that is made or answered
added = "".join(line[1:] + "\n" for line in PATCH.splitlines() if line.startswith("+") and not line.startswith("+++"))
assert added.count("b2l_clock_of(count)") == 1 and added.count("b2l_clock_timer(dec_value)") == 1 and added.count("b2l_clock_timer_left(dec)") == 1
assert added.count("return USER_TIMEBASE_NOSPEC;") == 1 and added.count("if (b2l_clock24_trap(state, instr)) {") == 2
assert "b2l_clock24_begin((uint32_t)counter_hz)" in added and "osfmk/arm64/b2l_clock24.c optional b2l" in added
assert "bool b2l_clock24 = true;" in CODE
# what counts the counter itself is left with it
IDLE = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LCPU.cpp").read_text(encoding="utf-8")
assert "B2L_IDLE_HZ == B2L_COUNTER_HZ" in IDLE and "now-lastLog>=B2L_COUNTER_HZ" not in IDLE
assert "hertz > 23999990.0 && hertz < 24000010.0" in (ROOT / "userspace/hakios-audio/b2l_clock26.h").read_text(encoding="utf-8")
assert "patches/0109-b2l-clock24.patch" in (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")
assert "python3 tests/test_clock24.py" in (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")
print("iOS's function counts the same")
