#!/usr/bin/env python3
"""The satellite receiver's side of the sensor hub: which calls may go to the hub and in which form (b2l_gnss_model.h),
and bsd/dev/b2l_shub.c whole with ssp/b2l_shub_gnss.h on tests/ssp/driver_test.c's made-up hub: one program, nothing
before it asks, nothing of a position in the kernel's log, the search ended when the program goes, and the sensors
unharmed when the receiver brings the hub down. Broken on purpose, one line at a time, each has to be caught."""
from pathlib import Path
import re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV, TESTS = ROOT / "xnu-overlay/bsd/dev", ROOT / "tests/ssp"
FLAGS = ["-std=gnu11", "-DARM64_BOARD_CONFIG_B2L=1", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-builtin-macro-redefined", "-Wno-unused-function",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]

MODEL = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_gnss_model.h"
static int ok(uint16_t id, const void *d, size_t n) { return b2l_gnss_check(id, d, n, UINT64_MAX) == B2L_GNSS_GOOD; }
int main(void)
{
	static struct b2l_gnss_queue q;
	uint8_t long_one[1100] = { 0 }, back[2000];
	/* the ones Scion's bring-up sends, as it sends them */
	assert(ok(0x1C, "\1", 1) && ok(0x1C, "\0", 1) && ok(0x34, "\x11\1", 2) && ok(0x1E, "\1\0x", 3));
	assert(ok(0x401, "\x26\0enable_log_to_host_LOG_INFO_Overwrite\0", 41) && ok(0x401, "\x0f\0disable_indoor\0", 18));
	assert(ok(0x401, "\x0b\0gnss_start\0", 14) && ok(0x401, "\x0a\0gnss_stop\0", 13));
	assert(b2l_gnss_check(0x2B, (const uint8_t *)"\1\x97\xff\xff\xff\xff", 6, 1500) == B2L_GNSS_GOOD);
	assert(b2l_gnss_check(0x2B, (const uint8_t *)"\1\x97\xff\xff\xff\xff", 6, 1499) == B2L_GNSS_SOON);
	/* lengths the hub would assert on */
	assert(!ok(0x401, "\x0a\0gnss_start\0", 14) && !ok(0x401, "\x0b\0gnss_start\1", 14) && !ok(0x401, "\x0b\0gnss_star\0\0", 14));
	assert(!ok(0x401, "\x0c\0gnss_start\0\0", 15) && !ok(0x401, "\1\0\0\0", 4) && !ok(0x401, "", 0) && !ok(0x401, "\0\0\0", 3));
	long_one[0] = 998 & 255; long_one[1] = 998 >> 8;
	assert(ok(0x1E, long_one, 1000) && !ok(0x1E, long_one, 999));
	long_one[0]++;
	assert(!ok(0x1E, long_one, 1001) && !ok(0x1E, "\0\0", 2));
	/* every other call, whatever its bytes: memory, start of a program, the sensors' own, 0x1D */
	for (unsigned id = 0; id < 0x10000; id++) {
		if (id == 0x1C || id == 0x1E || id == 0x34 || id == 0x2B || id == 0x401) continue;
		assert(b2l_gnss_check((uint16_t)id, long_one, 1000, UINT64_MAX) == B2L_GNSS_UNKNOWN);
	}
	/* the queue: records whole or not at all, across its end */
	memset(long_one, 7, sizeof(long_one));
	unsigned in = 0;
	while (b2l_gnss_record(&q, 'R', 0, 0x19, long_one, 1000, NULL, 0)) in++;
	assert(in == 65 && q.lost == 1 && b2l_gnss_waits(&q) == 65 * 1006);
	for (unsigned r = 0; r < 500; r++) {
		assert(b2l_gnss_take(&q, back, 1006) == 1006 && back[0] == 'R' && back[4] == 0xe8 && back[5] == 3 && back[6] == 7 && back[1005] == 7);
		assert(b2l_gnss_record(&q, 'R', 0, 0x19, long_one, 10, long_one, 990));
	}
	while (b2l_gnss_take(&q, back, 2000) == 2000) { }
	assert(b2l_gnss_waits(&q) == 0 && b2l_gnss_take(&q, back, 1) == 0);
	puts("the receiver's calls and the queue: ok");
	return 0;
}
'''


def once(text, old, new):
    assert text.count(old) == 1, (old, text.count(old))
    return text.replace(old, new)


def merged_driver():
    driver = (DEV / "b2l_shub.c").read_text(encoding="utf-8")
    driver = once(driver, '#include "ssp/b2l_shub_gnss.h"\n', (DEV / "ssp/b2l_shub_gnss.h").read_text(encoding="utf-8"))
    driver = re.sub(r"^#include <.*>\n", "", driver, flags=re.M).replace('#include "mfc/', '#include "').replace('#include "ssp/', '#include "')
    driver = re.sub(r"^extern (vm_offset_t ml_io_map|void delay|void IOSleep|void b2l_sha256|void b2l_hid_sensors_publish|void b2l_hid_sensor|int b2l_hub_supply|int b2l_locationd_end)\(.*\);\n", "", driver, flags=re.M)
    for name in ("b2l_pins_rmw", "b2l_shub_init", "b2l_shub_screen", "b2l_shub_interval", "b2l_shub_quiesce"):
        driver = re.sub(rf"^void {name}\(", f"static void {name}(", driver, flags=re.M)
        driver = re.sub(rf"^void\n{name}\(", f"static void\n{name}(", driver, flags=re.M)
    driver = once(driver, "\treturn *(volatile uint32_t *)(base + off);\n", "\treturn host_reg_get((uint64_t)base + off);\n")
    driver = once(driver, '\t*(volatile uint32_t *)(base + off) = value;\n\t__asm__ volatile("dsb oshst" ::: "memory");\n', "\thost_reg_put((uint64_t)base + off, value);\n")
    return once(driver, "              1000000u\n", "              200u\n")


def made_up_hub():
    """driver_test.c with the receiver's scenes: a second device, writes, the hub's answers to the receiver's calls"""
    hub = (TESTS / "driver_test.c").read_text(encoding="utf-8")
    hub = once(hub, 'static const char *scene;\n', 'static const char *scene;\nstatic int mutex_held;\n')
    hub = once(hub, '} else CHECK(false, "RPC %x in the %s", id,', '} else if (!hub.app || !gnss_rpc_in(id, d, n)) CHECK(false, "RPC %x in the %s", id,')
    hub = once(hub, "static void hub_packet(void)\n", '#include "gnss_scenes_hub.h"\nstatic void hub_packet(void)\n')
    hub = once(hub, "now >= next_step && !lock_held)", "now >= next_step && !lock_held && !mutex_held)")
    hub = once(hub, 'strcmp(name, "b2l_gnss") == 0 ? 0 : -1;', 'strcmp(name, "b2l_gnss") == 0 ? arg_gnss : -1;')
    hub = once(hub, "{ (void)major; device = t; return 9; }", "{ (void)major; if (device) { gnss_device = t; return 10; } device = t; return 9; }")
    hub = once(hub, "CHECK(dev == makedev(9, 0) &&", "CHECK(dev == makedev(gnss_device ? 10 : 9, 0) &&")
    hub = once(hub, '\tsnprintf(node, sizeof(node), "%s", fmt);\n', '\tif (gnss_device) { CHECK(strcmp(fmt, "hakios-gnss") == 0, "the second device"); return node; }\n\tsnprintf(node, sizeof(node), "%s", fmt);\n')
    hub = once(hub, '(void)what; (void)ts; CHECK(', '(void)what; if (ts) { CHECK(((struct timespec *)ts)->tv_nsec == 100000000, "the wait"); return EWOULDBLOCK; } CHECK(')
    hub = once(hub, "memcpy(u->to, from, (size_t)n); u->left -= n; return 0; }", "if (uio_out) memcpy((void *)(uintptr_t)from, u->to, (size_t)n); else memcpy(u->to, from, (size_t)n); u->to += n; u->left -= n; return 0; }")
    hub = once(hub, "static long long uio_resid(", "static bool uio_out;\nstatic void uio_setresid(struct uio *u, long long n) { u->left = n; }\nstatic long long uio_resid(")
    hub = once(hub, "static uint64_t uses_then;\nstatic void steps(void)\n{\n\tif (thread_body == NULL) return;\n",
               '#define AFTER_(ms) do { next_step = now + (uint64_t)(ms) * 1000000; return; } while (0)\n#include "gnss_scenes_program.h"\n'
               "static uint64_t uses_then;\nstatic void steps(void)\n{\n\tif (thread_body == NULL) return;\n\tif (gnss_scene()) { gnss_steps(); return; }\n")
    hub = once(hub, "\tthread_body(NULL, 0);\n\tCHECK(thread_ended", "\tif (gnss_scene()) next_step = 39000000000ull;\n\tthread_body(NULL, 0);\n\tCHECK(thread_ended")
    hub = once(hub, "\tnext_step = 39000000000ull;\n\tb2l_shub_init();\n", r'''	next_step = 39000000000ull;
	if (gnss_scene() && !SCENE("gnss-none")) {       /* round 151: with no boot argument at all */
		struct b2l_gnss_slot *g = (struct b2l_gnss_slot *)(uintptr_t)&b2l_gnss_slot_image;
		if (!SCENE("gnss-empty")) {
			g->count = 2; g->length = 1516;
			g->piece[0].address = 0x5fdf0; g->piece[0].length = 16;
			g->piece[1].address = 0x78000; g->piece[1].offset = 16; g->piece[1].length = 1500;
			for (unsigned i = 0; i < 1516; i++) g->data[i] = (uint8_t)i;
			b2l_sha256(g->data, 1516, g->sha256);
			if (SCENE("gnss-damaged")) g->data[900] ^= 4;
		}
	} else arg_gnss = 0;
	b2l_shub_init();
''')
    hub = once(hub, '\t} else CHECK(false, "no such scene: %s", scene);\n', '\t} else if (gnss_scene()) gnss_checks();\n\telse CHECK(false, "no such scene: %s", scene);\n')
    scenes = (TESTS / "gnss_scenes.h").read_text(encoding="utf-8")
    head, tail = scenes.split("/* ---- the program's side ---- */\n")
    return hub, head, tail


SCENES = ["gnss", "gnss-falls", "gnss-empty", "gnss-damaged", "gnss-none", "whole", "exception"]
MUTANTS = [
    ("any program opens it", "gnss", "\tif (strcmp(name, GNSS_PROGRAM) != 0) {\n", "\tif (false) {\n"),
    ("a \"not yet\" that looks like success", "gnss", "\t\tuio_setresid(uio, n);\n", ""),
    ("two openers", "gnss", "\t} else if (gnss_is_open) {\n", "\t} else if (false) {\n"),
    ("asked before the hub has settled", "gnss", "gnss_live_at == 0 || now < gnss_live_at + B2L_GNSS_SETTLE_MS", "gnss_live_at == 0"),
    ("a call the hub falls over", "gnss", "\t\tdefault:\n\t\t\tsay(\"the satellites: a call", "\t\tdefault:\n\t\t\tbreak;\n\t\t\tsay(\"the satellites: a call"),
    ("the hub's text in the kernel's log", "gnss", "\treturn id == SHUB_RPC_LOG || id == SHUB_RPC_LOG2;\n", "\treturn false;\n"),
    ("a second call over the first", "gnss", "\tif (gnss_busy || gnss_left) {\n", "\tif (false) {\n"),
    ("the search goes on without the program", "gnss", "\tgnss_left = gnss_used && !gnss_over && gnss_live_at != 0;\n", ""),
    ("the sensors pay for the receiver", "gnss-falls", "\t\t\t\tcontinue;       /* the satellite receiver", "\t\t\t\t;       /* the satellite receiver"),
    ("asked again after it brought the hub down", "gnss-falls", "\tgnss_over = gnss_used;\n", ""),
    ("a damaged slot given", "gnss-damaged", "whole = whole && have[i] == b2l_gnss_slot_image.sha256[i];", "(void)have;"),
    ("on although its boot argument is 0", "gnss-none", "\tPE_parse_boot_argn(\"b2l_gnss\", &on, sizeof(on));\n", ""),
    ("waits for a call the hub's thread never hears of", "gnss", "\t\tgnss_turn();\n", ""),
]

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "model.c").write_text(MODEL, encoding="utf-8", newline="\n")
    subprocess.run(["cc", *FLAGS, "-I", str(DEV / "ssp"), str(tmp / "model.c"), "-o", str(tmp / "model")], check=True)
    subprocess.run([str(tmp / "model")], check=True)
    driver = merged_driver()
    hub, head, tail = made_up_hub()

    def build(name, text, *more):
        folder = tmp / name
        folder.mkdir()
        for file, content in (("driver.h", text), ("hub_test.c", hub), ("gnss_scenes_hub.h", head), ("gnss_scenes_program.h", tail)):
            (folder / file).write_text(content, encoding="utf-8", newline="\n")
        exe = folder / "gnss_test"
        subprocess.run(["cc", *FLAGS, *more, *(x for i in (folder, DEV / "ssp", DEV / "mfc", ROOT / "tests/mfc") for x in ("-I", str(i))),
                        str(folder / "hub_test.c"), "-o", str(exe)], check=True)
        return exe

    good = build("good", driver)
    for scene in SCENES:
        r = subprocess.run([str(good), scene], capture_output=True, text=True, errors="replace")
        if r.returncode != 0:
            print(r.stdout[-6000:], r.stderr[-3000:])
            sys.exit(f"failed: {scene}")
        print(r.stdout.strip().splitlines()[-1])
    for i, (what, where, old, new) in enumerate(MUTANTS):
        exe = build(f"m{i}", once(driver, old, new), "-Wno-error")
        try:
            code = subprocess.run([str(exe), where], capture_output=True, timeout=60).returncode
        except subprocess.TimeoutExpired:
            code = -1
        assert code != 0, f"not caught: {what}"
print(f"the satellite receiver's pipe: {len(SCENES)} scenes, {len(MUTANTS)} variants broken on purpose caught: PASS")
