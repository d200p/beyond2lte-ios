#!/usr/bin/env python3
"""Round 137: the three work interval operations iOS's libsystem_kernel makes and Apple's published kernel lacks (patch 0088).

The code of the patch runs here between a caller laid out as libsystem_kernel's (what it does with the instance is read
from iOS 27.2.1) and a made-up thread."""
from pathlib import Path
import re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
name = "0088-b2l-work-interval-turns.patch"
assert name in (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")
files = re.split(r"^--- a/", (ROOT / "patches" / name).read_text(encoding="utf-8"), flags=re.M)[1:]
added = {f.split("\n")[0]: "\n".join(l[1:] for l in f.split("\n") if l.startswith("+") and not l.startswith("+++")) for f in files}
sysfile, kern = added["bsd/kern/sys_work_interval.c"], added["osfmk/kern/work_interval.c"]
cases = sysfile[sysfile.index("\tcase B2L_WORK_INTERVAL_OPERATION_START:"):]
code = sysfile[:sysfile.index("\tcase B2L_WORK_INTERVAL_OPERATION_START:")]
assert re.findall(r"case B2L_WORK_INTERVAL_OPERATION_(\w+):", cases) == ["START", "UPDATE", "FINISH"]
assert "return b2l_work_interval_turn(operation, uap->work_interval_id, uap->arg, uap->len);" in cases
# Apple's own notify has an assertion about thread groups, and this kernel is built with assertions
assert "kern_work_interval_notify(" not in code
TEST = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t addr_of_the_test;     /* macOS's own headers have a user_addr_t */
#define user_addr_t addr_of_the_test
#undef USER_ADDR_NULL
#define USER_ADDR_NULL ((user_addr_t)0)
#define os_atomic_inc(p, m) (__c11_atomic_fetch_add((p), 1, __ATOMIC_RELAXED) + 1)
struct work_interval { uint64_t wi_id, wi_creator_uniqueid; int wi_creator_pidversion; };
typedef struct thread { struct work_interval *th_work_interval; } *thread_t;
typedef struct task { uint64_t unique; int version; } *task_t;
static struct task program = { 77, 3 }, other = { 78, 3 };
static task_t running = &program;
static struct work_interval joined = { 41, 77, 3 };
static struct thread self = { &joined };
static thread_t current_thread(void) { return &self; }
static task_t current_task(void) { return running; }
static uint64_t get_task_uniqueid(task_t t) { return t->unique; }
static int get_task_version(task_t t) { return t->version; }
static int copyin(user_addr_t a, void *k, size_t n) { if (a < 4096) return EFAULT; memcpy(k, (const void *)a, n); return 0; }
static int copyout(const void *k, user_addr_t a, size_t n) { if (a < 4096) return EFAULT; memcpy((void *)a, k, n); return 0; }
""" + kern + "\n" + code + r"""
/* libsystem_kernel's side: work_interval_instance_t as its accessors read and write it, 0x60 bytes */
static unsigned calls;
static int ctl(uint32_t op, uint8_t *i, size_t len) { uint64_t id; memcpy(&id, i, 8); calls++; return b2l_work_interval_turn(op, id, (user_addr_t)i, len); }
static uint64_t word(const uint8_t *i, unsigned at) { uint64_t v; memcpy(&v, i + at, 8); return v; }
static void set(uint8_t *i, unsigned at, uint64_t v) { memcpy(i + at, &v, 8); }
static int start(uint8_t *i) { return ctl(6, i, 0x60); }
static int update(uint8_t *i) { return word(i, 8) == 0 ? 0 : ctl(7, i, 0x60); }
static int finish(uint8_t *i) { return word(i, 8) == 0 ? 0 : ctl(8, i, 0x60); }
int main(void) {
 uint8_t i[0x60] = { 0 }, before[0x60];
 set(i, 0, 41); set(i, 0x10, 1000); set(i, 0x20, 3000); set(i, 0x30, 0x10000003);
 memcpy(before, i, sizeof(i));
 /* a cycle: the start gives it a number and touches nothing else, so that the finish is really made */
 assert(start(i) == 0 && word(i, 8) != 0);
 const uint64_t first = word(i, 8);
 set(before, 8, first); assert(memcmp(i, before, sizeof(i)) == 0);
 assert(update(i) == 0); set(i, 0x18, 2000); assert(finish(i) == 0 && calls == 3);
 assert(start(i) == 0 && word(i, 8) != first && word(i, 8) != 0);
 /* no turn that did not start, no short or missing instance */
 set(i, 8, 0); assert(ctl(7, i, 0x60) == EINVAL && ctl(8, i, 0x60) == EINVAL);
 assert(ctl(6, i, 0x5f) == EINVAL && b2l_work_interval_turn(6, 41, 0, 0x60) == EINVAL && b2l_work_interval_turn(6, 0, (user_addr_t)i, 0x60) == EINVAL);
 assert(b2l_work_interval_turn(6, 41, 8, 0x60) == EFAULT && word(i, 8) == 0);
 /* only a thread that joined that interval, in the process that made it */
 self.th_work_interval = NULL; assert(start(i) == EINVAL); self.th_work_interval = &joined;
 set(i, 0, 42); assert(start(i) == EINVAL); set(i, 0, 41);
 running = &other; assert(start(i) == EINVAL); running = &program;
 joined.wi_creator_pidversion = 4; assert(start(i) == EINVAL && word(i, 8) == 0); joined.wi_creator_pidversion = 3;
 assert(start(i) == 0);
 puts("work interval turns: PASS");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    source, exe = Path(d) / "t.c", Path(d) / ("t.exe" if sys.platform == "win32" else "t")
    source.write_text(TEST, encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-fno-sanitize-recover=all",
                    str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
