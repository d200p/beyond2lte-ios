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
driver, n = re.subn(r"^extern (vm_offset_t ml_io_map|void delay|void IOSleep|void b2l_sha256|void b2l_hid_sensors_publish|void b2l_hid_sensor|int b2l_hub_supply|int b2l_locationd_end)\(.*\);\n", "", driver, flags=re.M)
assert n == 8, n
for name in ("b2l_pins_rmw", "b2l_shub_init", "b2l_shub_screen", "b2l_shub_panel", "b2l_shub_interval", "b2l_shub_quiesce"):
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
          "falls-often", "no-times", "told-once", "told-twice"]
MUTANTS = [
    ("the bus's clocks not opened", "whole", "reg_put(cmu, gates[i], reg_get(cmu, gates[i]) | CMU_GATE_ON);", "(void)0;"),
    ("a shut gate not noticed", "gate-shut", "if ((reg_get(cmu, gates[i]) & CMU_GATE_ON) != CMU_GATE_ON) {", "if (false) {"),
    ("another driver's pins written over", "whole", "want = (was & ~mask) | (value & mask);", "want = value & mask;"),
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
    ("no mark before the hub is touched", "whole", "\t\tmark_write(B2L_SHUB_MARK_PATH, mark);\n", ""),
    ("the hub left on when it does not work", "mute", "\t\thub_off();\n\t\tif (!marked) {", "\t\tif (!marked) {"),
    ("services for sensors the hub has not", "no-mag", "\t\t\t\tgiven &= have;\n", ""),
    ("services made at every start", "silence", "\t\t\t\tpublished = true;\n", ""),
    ("a silent hub not noticed", "silence", "now_ms() - accel_at_ms > SILENT_MS", "now_ms() - accel_at_ms > 1000000"),
    ("the hub's exception not heard", "exception", "hub_fell = hub_fell || id == SHUB_RPC_EXCEPTION;", ""),
    ("events nobody asked for", "whole", "\t\tdue = interval_us[sensor] != 0;", "\t\tdue = true;"),
    ("the sensors on in the dark", "whole", "const bool dark = off != 0 && now >= off + WAKE_SETTLE_MS;", "const bool dark = false && off != 0 && now >= off + WAKE_SETTLE_MS;"),
    ("add in the place of change", "whole", "period[i] != 0 ? SSP_CHANGE_DELAY : SSP_SENSOR_ADD", "SSP_SENSOR_ADD"),
    ("a wake-up for every sample", "whole", "\tlck_mtx_unlock(&turn_lock);\n\treturn error != 0 ? error : uiomove(", "\tturn_told = 0;\n\tlck_mtx_unlock(&turn_lock);\n\treturn error != 0 ? error : uiomove("),
    ("the hub on after the phone went off", "whole", "\tif (gpio0 != 0) {\n\t\thub_off();\n\t}\n", ""),
    ("the hub's thread goes on after the phone went off", "whole", "\tstopped = true;\n", ""),
    ("the hub's supply not looked at", "cold", "\tsupply_check();\n", ""),
    ("the supply looked at with the chip let go", "cold", "\tsupply_check();\n\tIOSleep(NSTDBY_LOW_MS);\n\tpin_set(gpio0 + GPG0, PIN_NSTDBY, true);", "\tIOSleep(NSTDBY_LOW_MS);\n\tpin_set(gpio0 + GPG0, PIN_NSTDBY, true);\n\tsupply_check();"),
    ("the supply switched against the argument", "cold-left", "b2l_hub_supply(supply != 0, &was, &is)", "b2l_hub_supply(1, &was, &is)"),
    ("given up for the whole boot after three starts", "rail-late", "if (rests++ >= RESTS_MOST) {", "if (true) {"),
    ("tried for ever", "mute", "if (rests++ >= RESTS_MOST) {", "if (rests++ >= 1000) {"),
    ("good hours not counted", "falls-often", "\t\t\t\tfailed = rests = 0;\n", ""),
    ("the time of the reading", "whole", "b2l_shub_taken(now_ns, hub_ns, taken_ns[sensor])", "now_ns"),
    ("the hub's time believed as it is", "whole", "b2l_shub_taken(now_ns, hub_ns, taken_ns[sensor])", "hub_ns"),
    ("the lamp left as it was after the call", "whole", "\t\t\tproximity_off();\n\t\t}\n\t}\n\tlook_ms", "\t\t}\n\t}\n\tlook_ms"),
    ("a stale ear after a fall", "silence", "\t\t\trun(&marked);\n\t\t\tproximity_off();\n", "\t\t\trun(&marked);\n"),
    ("the hub put to sleep during a call", "whole", "dark && interval_us[B2L_SENSOR_PROXIMITY] == 0;", "dark;"),
    ("iOS told of a hub that does not run", "mute", "\ttell_motion(false);\n\tthread_terminate(", "\tthread_terminate("),
    ("locationd told against the argument", "swap", "(int)(sensors | (motion & 3) << 8)", "(int)(sensors | 0x300)"),
    ("locationd told during the boot", "whole", "|| now < TELL_AT_MS) {", ") {"),
    ("locationd ended without its mark", "whole", "\tmark_write(B2L_MOTION_MARK_PATH, mark);\n", ""),
    ("locationd ended before the library is due", "whole", "\tlocationd_due = true;\n", ""),
    ("locationd ended again and again", "whole", "\ttold_at = now;\n", ""),
    ("a third try with locationd", "told-twice", "b2l_shub_mark_next(mark_read(B2L_MOTION_MARK_PATH))", "'S'"),
    ("the time sent once", "whole", "\t\t\ttimed = now;\n\t\t\tsend_time();\n", "\t\t\ttimed = now;\n"),
]


def build(folder, text, *more):
    folder.mkdir()
    (folder / "driver.h").write_text(text, encoding="utf-8", newline="\n")
    exe = folder / "shub_test"
    subprocess.run(["cc", *FLAGS, *more, *(x for i in (folder, DEV / "ssp", DEV / "mfc", ROOT / "tests/mfc") for x in ("-I", str(i))),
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
assert [t[2] for t in table] == ["Accelerometer", "Gyro", "Compass", "AtmosphericPressure", "AmbientLightSensor", "Proximity"]
model = (DEV / "ssp/b2l_shub_model.h").read_text(encoding="utf-8")
assert "enum { B2L_SENSOR_ACCEL, B2L_SENSOR_GYRO, B2L_SENSOR_COMPASS, B2L_SENSOR_PRESSURE, B2L_SENSOR_LIGHT, B2L_SENSOR_PROXIMITY, B2L_SENSORS };" in model
# the shared pin banks: the amplifiers' bus and the Wi-Fi chip's power go through the hub's lock
audio = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LAudio.h").read_text(encoding="utf-8")
assert not re.search(r"b2l_aud_wr\(p1, (bank|B2L_AUD_GPH0)", audio), "a write of a shared pin bank outside the lock"
wifi = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text(encoding="utf-8")
assert "region->physical == WIFI_PINS_PERIC0) {\n        b2l_pins_rmw(" in wifi
power = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LPower.cpp").read_text(encoding="utf-8")
assert "\t\tb2l_shub_quiesce();\n" in power
# the library: in backboardd only, on the device the driver makes
library = (ROOT / "userspace/b2l-orientation.c").read_text(encoding="utf-8")
assert '"/dev/hakios-orientation"' in library and '"hakios-orientation"' in driver and '"/usr/libexec/backboardd"' in library
assert "userspace/b2l-orientation.c" in (ROOT / "scripts/build-gpu-library.py").read_text(encoding="utf-8")
print(f"sensor hub: the driver whole on a made-up hub in {len(SCENES)} scenes, and {len(MUTANTS)} variants broken on purpose caught: PASS")
