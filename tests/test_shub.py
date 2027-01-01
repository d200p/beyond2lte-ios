#!/usr/bin/env python3
"""The sensor hub (round 136): bsd/dev/b2l_shub.c whole, its thread included, against a made-up BCM47752
(tests/ssp/driver_test.c), in one process a scene. The driver is then broken on purpose, one line at a time: each broken
one has to fail in the scene named. What the kernel's other files must say to each other is checked as text."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os, re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV, TESTS = ROOT / "xnu-overlay/bsd/dev", ROOT / "tests/ssp"
FLAGS = ["-std=gnu11", "-DARM64_BOARD_CONFIG_B2L=1", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-builtin-macro-redefined", "-Wno-unused-function",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
driver = (DEV / "b2l_shub.c").read_text(encoding="utf-8")
assert "SPDX-License-Identifier: APSL-2.0" in driver[:60]
driver = re.sub(r"^#include <.*>\n", "", driver, flags=re.M).replace('#include "mfc/', '#include "').replace('#include "ssp/', '#include "')
driver, n = re.subn(r"^extern (vm_offset_t ml_io_map|void delay|void IOSleep|void b2l_sha256|void b2l_hid_sensors_publish|void b2l_hid_sensor|int b2l_hub_supply|int b2l_locationd_end|uint64_t b2l_home_screen_seconds)\(.*\);\n", "", driver, flags=re.M)
assert n == 9, n
for name in ("b2l_pins_rmw", "b2l_shub_init", "b2l_shub_screen", "b2l_shub_interval", "b2l_shub_shake", "b2l_shub_quiesce"):
    driver, n = re.subn(rf"^void {name}\(", f"static void {name}(", driver, flags=re.M)
    driver, m = re.subn(rf"^void\n{name}\(", f"static void\n{name}(", driver, flags=re.M)
    assert n + m == 2, name
for real, made in (("\treturn *(volatile uint32_t *)(base + off);\n", "\treturn host_reg_get((uint64_t)base + off);\n"),
                   ('\t*(volatile uint32_t *)(base + off) = value;\n\t__asm__ volatile("dsb oshst" ::: "memory");\n', "\thost_reg_put((uint64_t)base + off, value);\n")):
    assert driver.count(real) == 1, real
    driver = driver.replace(real, made)
assert driver.count("#define LOCK_TRIES              1000000u\n") == 1
driver = driver.replace("              1000000u\n", "              200u\n")       # a made-up lock is not worth a million questions
SCENES = ["whole", "swap", "silence", "exception", "no-mag", "stuck-lock", "light", "off", "empty", "damaged", "tried-once", "tried-twice",
          "other-kernel", "gate-shut", "mute", "not-sensors", "bus-stuck", "falls-silent", "cold", "cold-left", "pmic-silent", "rail-late",
          "falls-often", "no-times", "told-once", "told-twice", "cold-mute", "home-late", "told-falls", "told-late", "off-in-start", "off-between", "deaf", "looked-at", "pin-dead",
          "early", "early-first", "early-later", "early-often", "early-mute", "early-never", "early-twice", "early-off",
          "raise", "raise-looks", "raise-one", "raise-pick", "raise-none", "raise-arg"]
MUTANTS = [
    ("told early by a kernel that has not tried the old way", "early-first", "    mark_read(B2L_MOTION_MARK_PATH) != B2L_SHUB_MARK_DONE) {", "    false) {"),
    ("told early with no mark on the disk", "early", "\tmark_write(B2L_EARLY_MARK_PATH, mark);\n", ""),
    ("the apps told before the hub is there", "early", "? 0x10 : 0) | 0x200);", "? 0x10 : 0) | 0x300);"),
    ("ended at the fourth minute though it knows", "early", "\tif (early_told && __atomic_load_n(&with_library", "\tif (false && __atomic_load_n(&with_library"),
    ("not ended though it had no library", "early-later", "\tif (early_told && __atomic_load_n(&with_library, __ATOMIC_RELAXED) != 0) {", "\tif (early_told) {"),
    ("a locationd that falls and falls, and told early again", "early-often", "well = starts <= EARLY_STARTS_MOST && all_there;", "well = all_there;"),
    ("sensors that did not come, and told early again", "early-mute", "well = starts <= EARLY_STARTS_MOST && all_there;", "well = starts <= EARLY_STARTS_MOST;"),
    ("never, forgotten", "early-never", "if (mark == B2L_SHUB_MARK_NEVER || (mark", "if ((mark"),
    ("b2l_motion_early=0 not heard", "early-off", "if (early != 1 || (motion", "if ((motion"),
    ("the early mark left open", "early", "\t\tmark_write(B2L_EARLY_MARK_PATH, well", "\t\tif (false) mark_write(B2L_EARLY_MARK_PATH, well"),
    ("a start after the rest without its mark", "mute", "if (again && !stopped) {", "if (false) {"),
    ("the bus's clocks not opened", "whole", "reg_put(cmu, gates[i], reg_get(cmu, gates[i]) | CMU_GATE_ON);", "(void)0;"),
    ("a shut gate not noticed", "gate-shut", "if ((reg_get(cmu, gates[i]) & CMU_GATE_ON) != CMU_GATE_ON) {", "if (false) {"),
    ("another driver's pins written over", "whole", "(reg_get((vm_offset_t)reg, 0) & ~mask) | (value & mask));", "value & mask);"),
    ("a pin without the lock", "whole", "held = lck_spin_try_lock(&pins_lock);", "held = 2; lock_held = 0;"),
    ("the lock waited for without end", "stuck-lock", "tries < LOCK_TRIES && !held", "!held && (tries < 9000u || (exit(1), true))"),
    ("standby an output before it is low", "whole", "\tpin_set(bank, pin, high);\n\tpin_field(bank, PIN_CON, pin, 1);", "\tpin_field(bank, PIN_CON, pin, 1);\n\tpin_set(bank, pin, true);\n\tpin_set(bank, pin, high);"),
    ("the hub not woken for a transfer", "whole", "\tpin_set(gpio0 + GPG4, PIN_MCU_REQ, true);\n", ""),
    ("no wait after the hub's power", "whole", "\tIOSleep(AFTER_POWER_MS);\n", ""),
    ("SPI mode 0", "whole", "reg_put(spi, CH_CFG, CH_CPOL | CH_CPHA);", "reg_put(spi, CH_CFG, 0);"),
    ("what the hub did not take is lost", "whole", "\t\tmemmove(pending, pending + taken, left - taken);\n\t\tleft -= taken;", "\t\tleft = 0;"),
    ("the bytes that come back with a write not read", "whole", "\t\tif (nread > 0) {\n", "\t\tif (nread > 5) {\n"),
    ("a new number for a packet sent again", "whole", "\t\ttl.tx_rel = rel;\n", "\t\ttl.tx_rel = (uint8_t)(rel + t);\n"),
    ("the hub's reliable packets not acknowledged", "whole", "\t\towe(SHUB_F_RELIABLE_ACK, rel);\n\t} else if", "\t} else if"),
    ("the program started though a write failed", "whole", "for (int t = 0; t < RELIABLE_TRIES && !taken && !stopped; t++) {", "for (int t = 0; t < 1 && !taken && !stopped; t++) {"),
    ("a damaged program sent", "damaged", "same = same && have[i] == b2l_shub_slot_image.sha256[i];", "same = same && have[0] == have[0] + 0 * i;"),
    ("a third try", "tried-twice", "\tif (mark == '\\0') {\n\t\tsay(\"TWO", "\tif (mark == 'x') {\n\t\tsay(\"TWO"),
    ("no mark before the hub is touched", "whole", "\t\tmark_write(B2L_SHUB_MARK_PATH, mark);\n\t\tcmu = ", "\t\tcmu = "),
    ("the hub left on when it does not work", "mute", "\t\thub_off();\n\t\tconst bool again", "\t\tconst bool again"),
    ("services for sensors the hub has not", "no-mag", "\t\t\t\tgiven &= have;\n", ""),
    ("services made at every start", "silence", "\t\t\t\tpublished = true;\n", ""),
    ("the hub's silence, when nobody listened", "home-late", "\t\taccel_at_ms += now_ms() - away;\n", "\t\t(void)away;\n"),
    ("a silent hub not noticed", "silence", "now_ms() - accel_at_ms > SILENT_MS", "now_ms() - accel_at_ms > 1000000"),
    ("the hub's exception not heard", "exception", "hub_fell = hub_fell || id == SHUB_RPC_EXCEPTION;", ""),
    ("events nobody asked for", "whole", "\t\tdue = interval_us[sensor] != 0;", "\t\tdue = true;"),
    ("a jolt nobody hears of (until round 179)", "whole", "sensor == B2L_SENSOR_ACCEL && shake_asked && b2l_shub_jolt(v)", "false"),
    ("gravity taken for a jolt", "whole", "shake_asked && b2l_shub_jolt(v)", "shake_asked"),
    ("a jolt told after iOS wants no more", "whole", "shake_asked = on != 0 && shake != 0;", "shake_asked = shake_asked || on != 0;"),
    ("the sensors on in the dark", "whole", "const bool dark = off != 0 && now >= off + WAKE_SETTLE_MS;", "const bool dark = false && off != 0 && now >= off + WAKE_SETTLE_MS;"),
    ("add in the place of change", "whole", "period[i] != 0 ? SSP_CHANGE_DELAY : SSP_SENSOR_ADD", "SSP_SENSOR_ADD"),
    ("a wake-up for every sample", "whole", "\tlck_mtx_unlock(&turn_lock);\n\treturn error != 0 ? error : uiomove(", "\tturn_told = 0;\n\tlck_mtx_unlock(&turn_lock);\n\treturn error != 0 ? error : uiomove("),
    ("the hub on after the phone went off", "whole", "\tif (gpio0 != 0) {\n\t\thub_off();\n\t}\n", ""),
    ("the hub's thread goes on after the phone went off", "whole", "\tstopped = true;\n", ""),
    ("the hub's supply not looked at", "cold", "\tif (!supply_check()) {", "\tif (false && !supply_check()) {"),
    ("the supply looked at with the chip let go", "cold", "\tif (!supply_check()) {", "\tpin_set(gpio0 + GPG0, PIN_NSTDBY, true);\n\tif (!supply_check()) {"),
    ("the supply switched against the argument", "cold-left", "b2l_hub_supply(supply != 0 ? B2L_HUB_SUPPLY_WANTED : B2L_HUB_SUPPLY_LOOK, &was, &is)", "b2l_hub_supply(B2L_HUB_SUPPLY_WANTED, &was, &is)"),
    ("the bus's pins high before the supply", "cold", "\tif (!supply_check()) {", "\tpins_drive();\n\tif (!supply_check()) {"),
    ("a chip without its supply started", "cold-left", "\treturn !off;\n", "\treturn true;\n"),
    ("a refusal taken for silence", "rail-late", "off = answer == B2L_HUB_SUPPLY_OFF || answer == B2L_HUB_SUPPLY_REFUSED;", "off = answer == B2L_HUB_SUPPLY_OFF;"),
    ("an earlier answer forgotten when the PMIC is silent", "rail-late", "\tif (answer != B2L_HUB_SUPPLY_FAILED) {\n", "\tif (true) {\n"),
    ("a silent PMIC taken for a supply that is off", "pmic-silent", "\treturn !off;\n", "\treturn !off && answer != B2L_HUB_SUPPLY_FAILED;\n"),
    ("the supply left on for a hub given up", "cold-mute", "\t\t\tsupply_back();\n", ""),
    ("the supply taken from under the pins", "cold-mute", "\tpins_park();\n\tanswer = b2l", "\tanswer = b2l"),
    ("another's supply switched off", "mute", "if (!supply_ours || stopped) {", "if (stopped) {"),
    ("standby left though the phone goes off", "off-in-start", "\tif (stopped) {\n\t\treturn false;\n\t}\n\tpin_set(gpio0 + GPG0, PIN_NSTDBY, true);", "\tpin_set(gpio0 + GPG0, PIN_NSTDBY, true);"),
    ("the phone goes off just before standby is left", "off-between", "\tif (stopped) {\n\t\thub_off();\n\t\treturn false;\n\t}\n", ""),
    ("given up for the whole boot after three starts", "rail-late", "if (rests++ >= RESTS_MOST) {", "if (true) {"),
    ("tried for ever", "mute", "if (rests++ >= RESTS_MOST) {", "if (rests++ >= 1000) {"),
    ("good hours not counted", "falls-often", "\t\t\t\tfailed = rests = 0;\n", ""),
    ("the time of the reading", "looked-at", "b2l_shub_taken(now_ns, hub_ns, taken_ns[sensor])", "now_ns"),
    ("the hub's time believed as it is", "whole", "b2l_shub_taken(now_ns, hub_ns, taken_ns[sensor])", "hub_ns"),
    ("the lamp left as it was after the call", "whole", "\t\t\tproximity_off();\n\t\t}\n\t}\n", "\t\t}\n\t}\n"),
    ("a stale ear after a fall", "silence", "\t\t\trun(&marked);\n\t\t\tproximity_off();\n", "\t\t\trun(&marked);\n"),
    ("the hub put to sleep during a call", "whole", "dark && interval_us[B2L_SENSOR_PROXIMITY] == 0;", "dark;"),
    ("iOS told of a hub that does not run", "falls-silent", "\ttell_motion(false);\n\twhile (", "\twhile ("),
    ("iOS told before the hub has started", "whole", "\tif (kernel_thread_start(hub_thread,", "\ttell_motion(true);\n\tif (kernel_thread_start(hub_thread,"),
    ("locationd told against the argument", "swap", "(int)(sensors | counted | (motion & 3) << 8)", "(int)(sensors | counted | 0x300)"),
    ("locationd told during the boot", "whole", "if (b2l_home_screen_seconds() < TELL_HOME_S) {", "if (false) {"),
    ("locationd told by the phone's clock", "home-late", "if (b2l_home_screen_seconds() < TELL_HOME_S) {", "if (now < 265000) {"),
    ("the mark open while the hub rests", "told-falls", "\t\tIOSleep(500);\n\t\ttell_lasted();\n\t}\n}\n", "\t\tIOSleep(500);\n\t}\n}\n"),
    ("the mark left open by a hub given up", "told-late", "\twhile (told_at != 0 && !stopped) {\n", "\twhile (false) {\n"),
    ("the mark closed at once", "told-late", "now_ms() < told_at + TELL_LASTS_MS) {", "false) {"),
    ("locationd ended without its mark", "whole", "\tmark_write(B2L_MOTION_MARK_PATH, mark);\n", ""),
    ("locationd ended before the library is due", "whole", "\tlocationd_due = true;\n\tsay(", "\tsay("),
    ("told early, and the library not given", "early", "\tlocationd_due = true;\n}\n", "}\n"),
    ("locationd ended again and again", "whole", "\tdone = true;\n", ""),
    ("its mark never closed", "whole", "\ttold_at = now;\n", ""),
    ("a third try with locationd", "told-twice", "b2l_shub_mark_next(mark_read(B2L_MOTION_MARK_PATH))", "'S'"),
    ("the steps not told", "whole", "\t\tsteps_tell(now_ms());\n", ""),
    ("a walk not told", "whole", "\t\tif (b2l_moving_steps(&moving, steps, took, now)) {\n", "\t\tif (false) {\n"),
    ("the end of a walk not told", "whole", "b2l_moving_ended(&moving, now)", "false"),
    ("iOS not told that steps are counted", "whole", "(int)(sensors | counted |", "(int)(sensors |"),
    ("a prototype's board", "whole", "#define AP_REVISION             26", "#define AP_REVISION             1"),
    ("the light's numbers not sent", "whole", "\tif (!same) {\n\t\tuint8_t out[28];", "\tif (false) {\n\t\tuint8_t out[28];"),
    ("the light's numbers sent whatever they are", "light", "\tif (!same) {\n\t\tuint8_t out[28];", "\tif (true) {\n\t\tuint8_t out[28];"),
    ("the lamp without its limits", "whole", "\t\tif (i == B2L_SENSOR_PROXIMITY && period[i] == 0) {", "\t\tif (false) {"),
    ("what it learned not given back", "silence", "\tcal_back();\n\tpanel_told = 0;", "\tpanel_told = 0;"),
    ("what it learned not read from the disk", "told-once", "\tcal_load();\n", ""),
    ("what it learned written each time", "whole", "\tcal_after_ms = now + B2L_SHUB_CAL_EVERY_MS;\n", ""),
    ("the panel's brightness not told", "whole", "\t\t\tpanel_tell();\n", ""),
    ("the panel's brightness told all the time", "whole", "\tif (is == panel_told) {", "\tif (is == 1) {"),
    ("the panel not told again after a fall", "silence", "\tcal_back();\n\tpanel_told = 0;", "\tcal_back();"),
    ("a hub that answers nothing left as it is", "deaf", "++ssp.unheard > UNHEARD_MOST", "++ssp.unheard > 1000"),
    ("the display lit and the thread asleep", "swap", "\t\tscreen_came = true;\n\t\tcall_thread();\n\t}\n}\n", "\t}\n}\n"),
    ("the display lit and the thread asleep, the line only looked at", "looked-at", "\tthread_wakeup((event_t)&screen_came);\n", ""),
    ("looked at all night as before", "whole", "\t\tif (dark && line_tells() && !gnss_listens()) {", "\t\tif (false) {"),
    ("the steps told late in the dark", "whole", "\tif (walk.waiting != 0 && walk.first_ms + B2L_STEPS_TELL_MS < at) {", "\tif (false) {"),
    ("the dark rest with a line that never tells", "pin-dead", "\treturn by_pin != 0 && b2l_wake_pin_tells(WAKE_HOST_REQ);\n", "\treturn true;\n"),
    ("the line's interrupt taken away by a new start", "silence", "\tif (((reg_get(alive, GPA1 + PIN_CON) >> (4 * PIN_HOST_REQ)) & 0xf) != 0xf) {", "\tif (true) {"),
    ("no old reading while the sensor starts", "whole", "\t\tif (light_late(now)) {", "\t\tif (false) {"),
    ("the light only when it differs", "whole", "due = interval_us[sensor] != 0 || shub_hid_als_due(", "due = shub_hid_als_due("),
    ("raise to wake without its switch", "raise", "b2l_raise_wants(&lift, raise_asked, dark, now_ms())", "b2l_raise_wants(&lift, true, dark, now_ms())"),
    ("the gestures asked for again only when the rest is over", "raise", "\tat = b2l_raise_next(&lift, raise_asked, now, at);\n", ""),
    ("the display lit and the thread at the wire", "raise", "\t\tb2l_wake_pin_kick(WAKE_HOST_REQ);\n", ""),
    ("the switch heard only when the rest is over", "raise", "\tlift_changed = true;\n\tcall_thread(); ", "\t"),
    ("a raise that leaves the programs asleep", "raise", "\tb2l_sleep_end(\"the phone was raised\");\n", ""),
    ("the gestures not asked for again after a fall", "raise", "\tb2l_raise_forget(&lift);\n", ""),
    ("a raise nobody is told of", "raise", "\twakeup(&raise_number);\n", ""),
    ("one raise told twice", "raise", "\t\traise_told = raise_number;\n\t}\n\t*number", "\t}\n\t*number"),
    ("the pose not looked at", "raise", "\tif (sensor == B2L_SENSOR_ACCEL && lift.pose_ms != 0) {\n\t\ton_pose(v, ms);\n\t}\n", ""),
    ("the accelerometer slow for the pose", "raise", "(asked == 0 || asked > B2L_RAISE_POSE_MS) ? B2L_RAISE_POSE_MS : asked", "asked == 0 ? 1000u : asked"),
    ("Settings has the switch for a hub without the gesture", "raise-none", "\t\t\t\traise_can = lift.may != 0;\n", ""),
    ("Settings has the switch for a hub given up", "mute", "\traise_can = false;\n", ""),
    ("a gesture against the argument", "raise-one", "raise_kinds & 1u << kind : 0", "1u << kind : 0"),
    ("the time sent once", "whole", "\t\t\ttimed = now;\n\t\t\tsend_time();\n", "\t\t\ttimed = now;\n"),
]


def build(folder, text, *more):
    folder.mkdir()
    (folder / "driver.h").write_text(text, encoding="utf-8", newline="\n")
    exe = folder / "shub_test"
    subprocess.run(["cc", *FLAGS, *more, *(x for i in (folder, TESTS, DEV / "ssp", DEV / "mfc", ROOT / "tests/mfc") for x in ("-I", str(i))),
                    str(TESTS / "driver_test.c"), "-o", str(exe)], check=True)
    return exe


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    good = build(tmp / "good", driver)

    def scene(name):
        return name, subprocess.run([str(good), name], capture_output=True, text=True, errors="replace")

    def broken(number):
        what, where, old, new = MUTANTS[number]
        assert driver.count(old) == 1, (what, driver.count(old))
        exe = build(tmp / f"m{number}", driver.replace(old, new), "-Wno-error")
        try:
            return what, subprocess.run([str(exe), where], capture_output=True, timeout=60).returncode
        except subprocess.TimeoutExpired:
            return what, -1

    with ThreadPoolExecutor(max(2, min(8, os.cpu_count() or 2))) as pool:
        failed = [name for name, r in pool.map(scene, SCENES) if r.returncode != 0 and (print(r.stdout[-6000:], r.stderr[-3000:]) or True)]
        if failed:
            sys.exit(f"failed: {', '.join(failed)}")
        missed = [what for what, code in pool.map(broken, range(len(MUTANTS))) if code == 0]
        assert not missed, f"not caught: {missed}"

# the same sensors in the same order in the driver and in the HID services
hid = (ROOT / "xnu-overlay/iokit/Kernel/arm/hid/B2LHIDSensors.h").read_text(encoding="utf-8")
table = re.findall(r'\{ "[a-z ]+", (0x[0-9A-F]+), (0x[0-9A-F]+), kIOHIDEventType(\w+), \d+ \}', hid)
assert [t[2] for t in table] == ["Accelerometer", "Gyro", "Compass", "AtmosphericPressure", "AmbientLightSensor", "Proximity", "VendorDefined"]
model = (DEV / "ssp/b2l_shub_model.h").read_text(encoding="utf-8")
assert "enum { B2L_SENSOR_ACCEL, B2L_SENSOR_GYRO, B2L_SENSOR_COMPASS, B2L_SENSOR_PRESSURE, B2L_SENSOR_LIGHT, B2L_SENSOR_PROXIMITY, B2L_SENSOR_STEPS, B2L_SENSORS };" in model
# the shared pin banks: the amplifiers' bus and the Wi-Fi chip's power go through the hub's lock
audio = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LAudio.h").read_text(encoding="utf-8")
assert not re.search(r"b2l_aud_wr\(p1, (bank|B2L_AUD_GPH0)", audio), "a write of a shared pin bank outside the lock"
wifi = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text(encoding="utf-8")
assert "region->physical == WIFI_PINS_PERIC0) {\n        b2l_pins_rmw(" in wifi
power = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LPower.cpp").read_text(encoding="utf-8")
assert "\t\tb2l_shub_quiesce();\n" in power
# whose life the driver waits for, and whom it ends: launchd's own SpringBoard and locationd, on a made-up list of processes
sandbox = (ROOT / "xnu-overlay/bsd/kern/b2l_sandbox.c").read_text(encoding="utf-8")
first, last = "static uint64_t\nb2l_sandbox_seconds_lived(", "static void\nb2l_sandbox_process_exit("
PROCESSES = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#undef SIGKILL
#define SIGKILL 9
#define NSEC_PER_SEC 1000000000ull
enum { PROC_RETURNED, PROC_RETURNED_DONE }; enum { PROC_ALLPROCLIST = 1 };
struct stats { uint64_t ps_start; };
typedef struct proc { int ppid; const char *name; struct stats *p_stats; int killed; } *proc_t;
static uint64_t now; static uint64_t mach_absolute_time(void) { return now; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static int proc_ppid(proc_t p) { return p->ppid; }
static const char *proc_best_name(proc_t p) { return p->name; }
static void psignal(proc_t p, int s) { assert(s == SIGKILL); p->killed++; }
static struct proc list[6]; static int processes;
#undef __DECONST
#define __DECONST(t, v) ((t)(__UINTPTR_TYPE__)(v))
static int waited_for;                  /* processes proc_find() was asked for, and may have waited for */
static void proc_iterate(int flags, int (*each)(proc_t, void *), void *arg, int (*filter)(proc_t, void *), void *filterarg)
{ assert(flags == PROC_ALLPROCLIST && filter && filterarg); for (int i = 0; i < processes; i++) if (filter(&list[i], filterarg)) { waited_for++; if (each(&list[i], arg) == PROC_RETURNED_DONE) return; } }
#include "part.h"
int main(void)
{
	struct stats early = { 20 * NSEC_PER_SEC }, late = { 200 * NSEC_PER_SEC };
	now = 300 * NSEC_PER_SEC;
	assert(b2l_home_screen_seconds() == 0 && b2l_locationd_end() == 0);     /* nobody */
	list[0] = (struct proc){ 1, "SpringBoardX", &early, 0 }; list[1] = (struct proc){ 7, "SpringBoard", &early, 0 };
	list[2] = (struct proc){ 7, "locationd", &early, 0 }; list[3] = (struct proc){ 1, "locationdX", &early, 0 }; processes = 4;
	assert(b2l_home_screen_seconds() == 0 && b2l_locationd_end() == 0 && !waited_for);      /* the same names, not launchd's; other names */
	list[4] = (struct proc){ 1, "SpringBoard", &late, 0 }; list[5] = (struct proc){ 1, "locationd", &early, 0 }; processes = 6;
	assert(b2l_home_screen_seconds() == 100 && b2l_locationd_end() == 1 && list[5].killed == 1 && !list[2].killed && !list[3].killed && !list[4].killed);
	list[4].p_stats = 0;
	assert(b2l_home_screen_seconds() == 0);                                 /* its start is not known: as if it were not there */
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "part.h").write_text(sandbox[sandbox.index(first):sandbox.index(last)], encoding="utf-8")
    (tmp / "processes.c").write_text(PROCESSES, encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(tmp), str(tmp / "processes.c"), "-o", str(tmp / "processes")], check=True)
    subprocess.run([str(tmp / "processes")], check=True)
# the library: in backboardd only, on the device the driver makes
library = (ROOT / "userspace/b2l-orientation.c").read_text(encoding="utf-8")
assert '"/dev/hakios-orientation"' in library and '"hakios-orientation"' in driver and '"/usr/libexec/backboardd"' in library
assert "userspace/b2l-orientation.c" in (ROOT / "scripts/build-gpu-library.py").read_text(encoding="utf-8")
print(f"sensor hub: the driver whole on a made-up hub in {len(SCENES)} scenes, and {len(MUTANTS)} variants broken on purpose caught: PASS")
