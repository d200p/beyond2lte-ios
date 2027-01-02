#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: the processors' clocks with the display on. B2LMali::clusterBoost as it is in the kernel, on a made-up phone whose
work takes longer when a clock is lower. Held to: a phone somebody reads on is at the lowest clocks within a second; a finger and
a picture that begins bring it back at once, not at the next look, also when they come while the thread is on its way
to sleep; each cluster goes up for work of its own; nothing flaps; and heat, a lost sensor and the boot arguments still rule."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
s = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def cut(start, end):
    a = s.index(start)
    return s[a:s.index(end, a) + len(end)]


table = cut("static const struct {\n\tconst char *name;\n\tuint32_t domain, boot_khz", "\n};\n")
steps = cut("static const uint32_t b2l_big_steps[]", "sizeof(b2l_big_steps[0]))\n")
touch = cut("static IOLock *gB2LBoostLock;", "/*\n * The CPUs run fast only under load").rsplit("/*", 1)[0]
boost = cut("void\nB2LMali::clusterBoost()", "\n}\n")
assert boost.count("for (;;) {") == 1
boost = boost.replace("for (;;) {", "while (acpmReady) {")          # (a scene ends)
defines = "\n".join(l for l in s.splitlines() if l.startswith(("#define B2L_CPU_", "#define B2L_MIF_STILL_AFTER_MS", "#define B2L_RT_IDLE_MS"))
                    and "B2L_CPU_CLUSTERS" not in l)
up = cut("\nB2LMali::coresUp()\n", "\n}\n")
assert up.index("coresOn = true;") < up.index("b2l_cpu_picture_begins();") and s.count("coresOn = true;") == 1
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_acpm.h"
#include "b2l_cores.h"
#define NSEC_PER_MSEC 1000000ull
#define kMillisecondScale 1000000ull
#define THREAD_UNINT 0
#define NSEC_PER_SEC 1000000000ull
DEFINES
TABLE
#define B2L_CPU_CLUSTERS (sizeof(b2l_cpu_clusters) / sizeof(b2l_cpu_clusters[0]))
STEPS
struct IOLock { int held; };
static uint64_t t = 1000 * NSEC_PER_SEC, stop_at;
static void pass_time(uint64_t to);
static uint64_t mach_absolute_time() { return t; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *ns) { *ns = a; }
static void clock_interval_to_deadline(uint32_t n, uint64_t unit, uint64_t *d) { *d = t + n * unit; }
static IOLock the_lock; static bool woken;
static IOLock *IOLockAlloc() { return &the_lock; }
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = 1; }
static void IOLockUnlock(IOLock *l) { if (l != nullptr) { assert(l->held); l->held = 0; } }
static void IOLockWakeup(IOLock *l, void *, bool) { assert(l->held); woken = true; }
static void IOLockSleepDeadline(IOLock *l, void *, uint64_t until, int)
{
	assert(l->held); l->held = 0; woken = false;
	while (!woken && t < until) { pass_time(until < t + 100000 ? until : t + 100000); }
	l->held = 1;
}
static void IOSleep(unsigned) { assert(false); }
static int arg_calm = 1, arg_boost = 1, arg_car = 1, arg_top = 0;       /* (the scenes from before round 175 without its clocks) */
static bool PE_parse_boot_argn(const char *n, int *v, int) { *v = !strcmp(n, "b2l_cpu_calm") ? arg_calm : !strcmp(n, "b2l_cpu_car") ? arg_car : !strcmp(n, "b2l_cpu_top") ? arg_top : (assert(!strcmp(n, "b2l_cpu_boost")), arg_boost); return true; }
static char said[600]; static bool line_seen;
#define b2l_diag_record(...) ((void)snprintf(said, sizeof(said), __VA_ARGS__), line_seen = line_seen || strstr(said, " s, at the lowest with the display on 99%, at the fastest 0 0%, weak 0") != nullptr)
static uint64_t gB2LChainEndNS, gB2LDarkScreenNS, gB2LDarkDrewAt;
static int dark; static int b2l_fb_display_is_off() { return dark; }
static int saving; static int b2l_low_power() { return saving; }        /* round 171: Low Power Mode */
static int weak; static int b2l_battery_weak() { return weak; } static int cell = 2500; static bool b2l_battery_temperature_centi(int *to) { *to = cell; return true; }     /* round 175 */
static bool films; static bool b2l_camera_streams() { return films; }
static bool gB2LVideoOn, film_is; static bool b2l_mfc_heavy() { return film_is; } static uint32_t b2l_mfc_encoded_ms_ago() { return 5000; }      /* round 177: tests/test_mem_ease.py */
static void b2l_cores_want(bool) {}
static bool big_away; static bool b2l_cores_big_away() { return big_away; }         /* round 183: their block has no power */
static uint32_t b2l_report_apart(uint32_t v) { return v; }
static uint64_t drawn_at; static uint32_t b2l_fb_still_ms();
static unsigned b2l_cpu_load_each(uint64_t *busy, uint64_t *idle, unsigned slots);
struct B2LMali {
	bool acpmReady = true, tmuReady = true, panelSleeps = false; volatile bool coresOn = false; IOLock *runtimeLock = nullptr;
	static uint64_t nowNS() { static uint64_t last; static unsigned same; same = last == t ? same + 1 : 0; last = t; assert(same < 10000); return t; }  /* (a thread that never sleeps) */
	void lockRuntime() {} void memoryClock() {} void blockRests() {} void sleepMemory(bool) {} void displayLook(bool still) { assert(still == slow); } bool slow = false; void stillMemory(bool r) { slow = r; } void memoryLook(bool may) { assert(!may || (!films && !gB2LVideoOn)); mays += may; } unsigned mays = 0;
	void readTemperatures(int *to);
	bool setCluster(unsigned cluster, uint32_t khz);
	void clusterBoost();
} m;
TOUCH
/* ---- the phone */
static struct { uint64_t at; void (*look)(); } checks[24]; static unsigned check_count, checked;
static uint32_t khz[3] = { 1053000, 1222000, 1378000 };
static unsigned changes;
static double need[8];                          /* of each processor's time, at its cluster's boot rate */
static uint64_t busy_ns[8], idle_ns[8];
static int heat = 40;
static uint32_t still_ms() { return t - drawn_at < 100000000 ? 0 : (uint32_t)((t - drawn_at - 100000000) / 1000000) + 1; }
static uint32_t b2l_fb_still_ms() { return still_ms(); }
static unsigned cl(unsigned cpu) { return cpu < 4 ? 0 : cpu < 6 ? 1 : 2; }
static unsigned b2l_cpu_load_each(uint64_t *busy, uint64_t *idle, unsigned slots) { assert(slots >= 8); memcpy(busy, busy_ns, sizeof(busy_ns)); memcpy(idle, idle_ns, sizeof(idle_ns)); return 8; }
void B2LMali::readTemperatures(int *to) { for (int i = 0; i < B2L_TMU_COUNT; i++) { to[i] = heat; } }
static struct { uint64_t at; int what; } next = { ~0ull, 0 };   /* 1 a finger, 2 a picture begins */
static uint64_t gpu_until, came_at, answered_after;
static void event()
{
	if (next.what == 1) { b2l_cpu_touch_boost(); came_at = t; next.at = ~0ull; }
	else { drawn_at = t + 3000000; gpu_until = t + 3000000 + B2L_RT_IDLE_MS * 1000000ull; if (!m.coresOn) { m.coresOn = true; b2l_cpu_picture_begins(); came_at = t; } next.at = next.what == 3 ? t + 16666667 : ~0ull; }
}
static void pass_time(uint64_t to)
{
	static bool inside;
	if (!inside && next.at <= to && !the_lock.held) { inside = true; if (next.at > t) { pass_time(next.at); } event(); inside = false; if (woken) { return; } }
	const uint64_t d = to > t ? to - t : 0;
	for (unsigned c = 0; c < 8; c++) {
		static const uint32_t boot[3] = { 1053000, 1222000, 1378000 };
		double part = need[c] * boot[cl(c)] / khz[cl(c)]; part = part > 1 ? 1 : part;
		busy_ns[c] += (uint64_t)(d * part); idle_ns[c] += d - (uint64_t)(d * part);
	}
	t += d;
	while (checked < check_count && t >= checks[checked].at && !inside) { inside = true; checks[checked++].look(); inside = false; }
	if (m.coresOn && t >= gpu_until) { m.coresOn = false; }
	if (t >= stop_at) { m.acpmReady = false; }
}
static int on_the_way;                          /* the picture begins right while the last clock goes down */
bool B2LMali::setCluster(unsigned cluster, uint32_t k)
{
	pass_time(t + 180000);
	if (!acpmReady) { return false; }
	if (on_the_way && cluster == 2 && k == 520000) { on_the_way = 0; next = { t, 2 }; pass_time(t + 1000); }
	assert(!(cluster == 2 && big_away));
	khz[cluster] = k; changes++;
	if (cluster == 2 && k >= 1378000 && came_at != 0) { answered_after = t - came_at; came_at = 0; }
	return true;
}
static void idle_phone() { for (double &n : need) { n = 0.02; } next = { ~0ull, 0 }; }
static bool lowest() { return khz[0] == 442000 && khz[1] == 377000 && khz[2] == 520000; }
static bool boots() { return khz[0] == 1053000 && khz[1] == 1222000 && khz[2] == 1378000; }
/* The thread for so many ms, from its beginning. */
static void run(unsigned ms)
{
	stop_at = t + ms * 1000000ull; m.acpmReady = true; changes = 0;
	m.clusterBoost();
}
static void fresh() { idle_phone(); m.coresOn = false; gB2LTouchedUntil = 0; khz[0] = 1053000; khz[1] = 1222000; khz[2] = 1378000; drawn_at = t; heat = 40; came_at = answered_after = 0; gB2LCpusCalm = false; woken = false; }
static uint64_t b2l_when(unsigned ms) { return t + ms * 1000000ull; }
SCENES
int main()
{
	scenes();
	printf("the clusters' clocks with the display on: ok\n");
	return 0;
}
'''
# The scenes: what happens when, and what the clocks are to be then. The thread's sleep is where the made-up phone's time passes, so a
# scene is looked at from there.
SCENES = r'''
static void at(unsigned ms, void (*look)()) { assert(check_count < sizeof(checks) / sizeof(checks[0])); checks[check_count++] = { b2l_when(ms), look }; }
static void scene(unsigned ms) { checked = 0; run(ms); assert(checked == check_count); check_count = 0; }
static void scenes()
{
	/* somebody reads: at the lowest a second after the last picture, memory slow, and nothing moves for a minute */
	fresh();
	at(500, [] { assert(boots() && !gB2LCpusCalm); });
	at(1300, [] { assert(lowest() && gB2LCpusCalm && m.slow); });
	at(60000, [] { assert(lowest() && changes == 3); });
	/* a finger: the two faster ones up before the next look could come, the little one at its boot rate */
	at(60001, [] { next = { t + 30000000, 1 }; });
	at(60080, [] { assert(khz[2] == 2080000 && khz[1] == 2002000 && khz[0] == 1053000 && answered_after < 1000000); });
	at(61500, [] { assert(khz[2] == 2080000); });
	at(63200, [] { assert(lowest()); });
	/* a picture that begins by itself */
	at(63300, [] { next = { t + 40000000, 2 }; });
	at(63360, [] { assert(boots() && answered_after != 0 && answered_after < 1000000 && !gB2LCpusCalm); });
	at(65000, [] { assert(lowest()); });
	scene(65100);

	/* the big ones' block without power: their clock is not asked for, the others' are, and theirs is once they are back */
	fresh();
	at(500, [] { big_away = true; });
	at(1500, [] { assert(khz[0] == 442000 && khz[1] == 377000 && khz[2] == 1378000); big_away = false; });
	at(2200, [] { assert(lowest()); });
	scene(2300);

	/* it begins while the last clock goes down: seen before the thread sleeps */
	fresh();
	on_the_way = 1;
	at(700, [] { assert(boots()); });
	at(950, [] { assert(on_the_way == 0 && answered_after != 0 && answered_after < 2000000); });
	scene(3000);

	/* work under a still picture: a program that wants a processor for itself gets it, counted as at the boot rate */
	fresh();
	at(2000, [] { assert(lowest()); need[6] = 0.95; });
	at(2350, [] { assert(khz[2] == 2080000 && khz[0] == 1053000 && khz[1] == 1222000); });
	at(4000, [] { assert(khz[2] == 2080000); need[6] = 0.02; });
	at(6500, [] { assert(lowest()); need[6] = 0.45; });     /* half a processor: the boot rates, and not the highest */
	at(6900, [] { assert(boots()); });
	at(12000, [] { assert(boots()); });
	scene(12100);
	/* a little work stays where it is: neither too much for the lowest clocks nor going up and down */
	fresh();
	need[1] = 0.2; need[6] = 0.2;
	at(30000, [] { assert(lowest() && changes == 3); });
	scene(30100);

	/* pictures all the time and nobody's finger: music with its waves. The boot rates, never lower, and no change at all */
	fresh();
	need[6] = 0.2; need[4] = 0.09; next = { t, 3 };
	at(20000, [] { assert(boots() && changes == 0 && !gB2LCpusCalm); });
	/* and more of it: the whole phone over its mark. The large one goes up, the others have no part in it */
	at(20001, [] { need[6] = need[7] = 0.62; });
	at(21000, [] { assert(khz[2] == 2080000 && khz[1] == 1222000 && khz[0] == 1053000); });
	/* work of the daemons beside it: the little ones, all four */
	at(21001, [] { need[6] = need[7] = 0.02; need[4] = 0.02; for (int i = 0; i < 4; i++) { need[i] = 0.5; } });
	at(23500, [] { assert(khz[2] == 1378000 && khz[1] == 1222000 && khz[0] == 1586000); });
	/* all of them, an application that starts */
	at(23501, [] { need[4] = need[6] = 0.6; });
	at(24000, [] { assert(khz[2] == 2080000 && khz[1] == 2002000 && khz[0] == 1586000); });
	scene(24100);

	/* a camera's pictures come while the screen stands still: the memory stays as fast as it is */
	fresh(); films = true;
	at(2000, [] { assert(!m.slow); films = false; });
	at(3000, [] { assert(m.slow); });
	scene(3100);

	/* Low Power Mode: all of them wanted, a finger, and the two larger kinds stay where the boot chain had them */
	fresh();
	saving = 1; next = { t, 3 };
	for (double &n : need) { n = 0.6; }
	at(2000, [] { assert(khz[2] == 1378000 && khz[1] == 1222000 && khz[0] == 1586000); next.what = 1; next.at = t + 1000000; });
	at(2100, [] { assert(khz[2] == 1378000 && khz[1] == 1222000); });
	at(3000, [] { saving = 0; });
	at(3300, [] { assert(khz[2] == 2080000 && khz[1] == 2002000); });
	scene(3400);

	/* hot: no boost for anybody, and the lowest all the same when nothing moves */
	fresh();
	heat = 95; need[6] = 0.9; next = { t, 3 };
	at(5000, [] { assert(boots()); next.what = 2; need[6] = 0.02; });
	at(7000, [] { assert(lowest()); });
	scene(7100);
	/* by argument */
	fresh();
	arg_calm = 0;
	at(5000, [] { assert(boots() && changes == 0 && m.slow); });
	scene(5500);
	arg_calm = 1; fresh(); arg_boost = 0;
	at(5000, [] { assert(boots() && changes == 0 && !m.slow); });
	scene(5002);
	arg_boost = 1;
	assert(line_seen);

	/* round 174: the phone's display dark and a car's drawn (boot 187): the whole phone over its mark all the time, the large ones with
	 * next to nothing. Each kind goes up for a processor of its own that is full, and comes back soon. */
	fresh();
	dark = 1; gB2LChainEndNS = ~0ull;
	for (int i = 0; i < 4; i++) { need[i] = 0.62; }
	need[4] = need[5] = 0.3; need[6] = need[7] = 0.3;
	at(5000, [] { assert(khz[2] == 1378000 && khz[1] == 1222000 && khz[0] == 1053000); });
	at(5001, [] { need[6] = 0.95; });
	at(5600, [] { assert(khz[2] == 2080000 && khz[1] == 1222000); });
	at(7000, [] { assert(khz[2] == 2080000); need[6] = 0.1; });
	at(7900, [] { assert(khz[2] == 1378000); gB2LChainEndNS = 0; idle_phone(); });
	at(16000, [] { assert(khz[2] == 520000 && khz[0] == 442000); });        /* nothing drawn any more: at standby */
	scene(16100);
	fresh();
	arg_car = 0; gB2LChainEndNS = ~0ull;
	for (int i = 0; i < 4; i++) { need[i] = 0.62; }
	need[4] = need[5] = 0.3; need[6] = need[7] = 0.3;
	at(5000, [] { assert(khz[2] == 2080000); });                            /* as before, by argument */
	scene(5100);
	arg_car = 1; dark = 0; gB2LChainEndNS = 0;

	/* round 175: the fastest clocks, for a busy processor of the cluster's own, cool, and not for a finger alone */
	fresh();
	arg_top = 1; heat = 40;
	at(2000, [] { assert(lowest()); next = { t + 1000000, 1 }; });
	at(2200, [] { assert(khz[1] == 2002000 && khz[2] == 2080000); });          /* a finger alone: as fast as ever, no more */
	at(5000, [] { assert(lowest()); need[4] = 0.95; });
	at(5600, [] { assert(khz[1] == 2314000 && khz[0] == 1053000 && khz[2] == 1378000); need[1] = 0.95; });
	at(6200, [] { assert(khz[1] == 2314000 && khz[0] == 1950000); cell = 3950; });
	at(9000, [] { assert(khz[1] == 2002000 && khz[0] == 1586000); cell = 3850; });
	at(12000, [] { assert(khz[1] == 2002000); cell = 3700; });                /* (cooler, not yet cool) */
	at(15000, [] { assert(khz[1] == 2314000 && khz[0] == 1950000); heat = 77; });
	at(18000, [] { assert(khz[1] == 2002000 && khz[0] == 1586000); heat = 60; });
	at(21000, [] { assert(khz[1] == 2314000); weak = 1; });
	at(21600, [] { assert(khz[1] == 1222000 && khz[0] == 1586000); weak = 2; });
	at(22200, [] { assert(khz[1] == 1222000 && khz[0] == 1053000); need[6] = 0.95; });
	at(23000, [] { assert(khz[2] == 1378000); weak = 0; });
	at(23600, [] { assert(khz[2] == 2080000 && khz[1] == 2314000 && khz[0] == 1950000); saving = 1; });
	at(24200, [] { assert(khz[2] == 1378000 && khz[1] == 1222000 && khz[0] == 1586000); saving = 0; });
	scene(24300);
	arg_top = 0; cell = 2500;

	/* how long ago the last touch was, for the radio */
	gB2LTouchedUntil = 0; assert(b2l_touched_ms_ago() == UINT32_MAX);
	if (gB2LBoostLock == nullptr) { gB2LBoostLock = IOLockAlloc(); }
	b2l_cpu_touch_boost(); assert(b2l_touched_ms_ago() == 0);
	t += 12345 * 1000000ull; assert(b2l_touched_ms_ago() == 12345);
}
'''
BROKEN = (
    (" && !(i == B2L_CPU_CLUSTERS - 1 && b2l_cores_big_away())", ""),
    (" && !b2l_camera_streams();", ";"),
    ("dark, b2l_low_power(), b2l_battery_weak());\n\t\t\t\t}", "dark, 0, b2l_battery_weak());\n\t\t\t\t}"),
    ("dark, b2l_low_power(), b2l_battery_weak());\n\t\t\t\t}", "dark, b2l_low_power(), 0);\n\t\t\t\t}"),
    ("b2l_acpm_raised(&its, i == 0,", "b2l_acpm_raised(&its, 0,"),
    ("b2l_acpm_raised(&its, i == 0, one[i].boosted,", "b2l_acpm_raised(&its, i == 0, some[i].boosted || touched,"),
    ("cool = b2l_acpm_cool(cool, blind ? -1 : hottest, cell);", "cool = 1;"),
    ("&& !(calm.on && coresOn)", ""),
    ("	__atomic_store_n(&gB2LCpusCalm, calm.on != 0, __ATOMIC_RELAXED);\n", "	(void)0;\n"),
    ("load.boosted && !forCar, some[i].boosted,", "load.boosted && !forCar, 1,"),
    ("load.boosted && !forCar, ", "load.boosted, "),
    ("forCar ? car[i].boosted : one[i].boosted);", "one[i].boosted);"),
    ("const uint32_t its = calm.on ? b2l_acpm_at_boot(busiest[i], rates[i], b2l_cpu_clusters[i].boot_khz) : busiest[i];", "const uint32_t its = busiest[i];"),
    ("!dark && !touched && !coresOn &&\n", "!dark && !touched &&\n"),
    ("want = b2l_cpu_clusters[i].standby_khz;\n\t\t\t\t}\n\t\t\t}", "want = b2l_cpu_clusters[i].boot_khz;\n\t\t\t\t}\n\t\t\t}"),
)
with tempfile.TemporaryDirectory() as d:
    def go(name, change=None):
        text = boost
        if change:
            assert text.count(change[0]) == 1, change
            text = text.replace(*change)
        c, exe = Path(d) / (name + ".cpp"), Path(d) / name
        c.write_text(SRC.replace("DEFINES", defines).replace("TABLE", table).replace("STEPS", steps).replace("TOUCH\n", touch + "\nBOOST\n", 1)
                     .replace("BOOST\n", "", 1).replace("SCENES", SCENES + "\n" + text), encoding="utf-8")
        subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-missing-field-initializers", "-Werror",
                        "-fsanitize=address,undefined", "-I", str(ARM), str(c), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)], capture_output=change is not None).returncode
    assert go("whole") == 0
    for n, b in enumerate(BROKEN):
        assert go("broken%d" % n, b) != 0, b
print("the clusters: %d variants broken on purpose are noticed" % len(BROKEN))
