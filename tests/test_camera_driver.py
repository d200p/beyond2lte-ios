#!/usr/bin/env python3
"""The cameras (round 144): bsd/dev/b2l_camera.c whole against a made-up phone (tests/camera/phone_test.c), in one process a
scene. The driver is then broken on purpose, one line at a time: each broken one has to fail in the scene named. What the
kernel's other files must say to each other is checked as text."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os, re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV, KERNEL = ROOT / "xnu-overlay/bsd/dev", ROOT / "xnu-overlay/iokit/Kernel/arm"
FLAGS = ["-std=gnu11", "-DARM64_BOARD_CONFIG_B2L=1", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
         "-Wno-missing-field-initializers", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
driver = (DEV / "b2l_camera.c").read_text(encoding="utf-8")
assert "SPDX-License-Identifier: APSL-2.0" in driver[:60]
driver = re.sub(r"^#include <.*>\n", "", driver, flags=re.M).replace('#include "mfc/', '#include "').replace('#include "camera/', '#include "')
driver, n = re.subn(r"^extern (vm_offset_t ml_io_map|void delay|void b2l_sha256|void b2l_pins_rmw|int b2l_s2mpb02_\w+)\(.*\);.*\n", "", driver, flags=re.M)
assert n == 6, n
for real, made in (("\treturn *(volatile uint32_t *)(base + off);\n", "\treturn host_reg_get((uint64_t)base + off);\n"),
                   ("\t__builtin_arm_dsb(15);\n\t*(volatile uint32_t *)(base + off) = value;\n\t__builtin_arm_dsb(15);\n", "\thost_reg_put((uint64_t)base + off, value);\n")):
    assert driver.count(real) == 1, real
    driver = driver.replace(real, made)
driver, n = re.subn(r"\tregister uint64_t x0 .*?\treturn x0;\n", "\treturn host_monitor(function, first, second, third);\n", driver, flags=re.S)
assert n == 1
# the video block's declarations, which are the memory's too, made the test's own
header = (DEV / "mfc/b2l_mfc.h").read_text(encoding="utf-8")
for line in ("void b2l_mfc_out(const void *memory, uint32_t bytes);", "void *b2l_mfc_memory(uint32_t bytes, uint8_t **memory);",
             "void b2l_mfc_memory_free(void *descriptor);", "uint64_t b2l_mfc_memory_pa(void *descriptor, uint32_t at);"):
    assert header.count(line) == 1, line
driver = driver.replace('#include "b2l_mfc.h"\n', "")
SCENES = ["whole", "front", "tele", "ultra", "switch", "domain-off", "rail-on", "no-lens", "other-slot", "tried-once", "other-kernel", "tried-twice",
          "empty", "damaged", "off", "absent", "wrong-id", "held", "rail-other", "rail-fails", "sysmmu-refuses", "no-frames", "domain-dead",
          "monitor-refuses", "no-memory", "panel-off", "no-chip", "tele-dies", "no-tele-table", "dma-stuck", "goes-off", "goes-off-busy"]
MUTANTS = [
    ("sensors while iOS starts", "whole", "if (now_ns() - made_at < START_AFTER_MS * NSEC_PER_MSEC) {", "if (now_ns() - made_at < 0 * START_AFTER_MS) {"),
    ("a frame not taken out of the caches", "whole", "\tb2l_mfc_out(frame, B2L_CAM_FRAME(s));", "\t//"),
    ("a new exposure said too early", "whole", "h.exposure_lines = e.lines;", "h.exposure_lines = cam.exposures.q[cam.exposures.count - 1].lines + 0 * e.lines;"),
    ("the bus's clock left as found", "whole", "\tbits(cmu_top, TOP_BUS_DIV, 0xf, 0);\n", ""),
    ("the clocks not put back", "whole", "\t\tclocks_back();\n", ""),
    ("a supply left on", "whole", "B2L_CAM_RAIL_ON) != 0) {", "B2L_CAM_RAIL_ON) != 0 || rail == B2L_CAM_RAIL_LINK) {") ,
    ("somebody else's supply switched off", "rail-on", "\t\t\treturn true;\n\t\t}\n\t\tsay(\"%s: supply %u is on at another", "\t\t\tcam.rails_mine |= 1u << rail;\n\t\t\treturn true;\n\t\t}\n\t\tsay(\"%s: supply %u is on at another"),
    ("a supply's voltage changed under somebody", "rail-other", "if (buck ? (was & B2L_CAM_BUCK_ON) != 0 : (was & B2L_CAM_RAIL_ON) != 0) {", "if (buck ? (was & B2L_CAM_BUCK_ON) != 0 : (was & B2L_CAM_RAIL_ON) == 0x100) {"),
    ("the wrong camera taken for the right one", "wrong-id", "answer != BUS_OK || (id[0] << 8 | id[1]) != s->id", "answer != BUS_OK"),
    ("the DMA started though the SysMMU did not take its table", "sysmmu-refuses", "if (rd(sysmmu, B2L_SYSMMU_CTRL) != B2L_SYSMMU_ON || rd(sysmmu, B2L_SYSMMU_BASE) != base) {", "if (rd(sysmmu, B2L_SYSMMU_BASE) != base) {"),
    ("the tables left in the caches", "whole", "\tb2l_mfc_out(tables, B2L_CAM_TABLE_BYTES);\n\treturn true;", "\treturn true;"),
    ("memory given back under the DMA", "dma-stuck", "if (ring_memory != NULL && idle && !halting) {", "if (ring_memory != NULL && !halting) {"),
    ("a DMA that did not stop started again", "dma-stuck", "return broken ? 0 : can;", "return can;"),
    ("the domain touched with the panel's off", "panel-off", "if ((rd(pmu, PMU_PANEL_STATUS) & 1) == 0) {\n\t\tsay(\"the panel's power domain is off, and", "if (false) {\n\t\tsay(\"the panel's power domain is off, and"),
    ("the domain's own power not looked at", "domain-off", "if ((rd(pmu, PMU_DOMAIN_STATUS) & 1) == 0) {", "if (false) {"),
    ("the monitor's refusal not heard", "monitor-refuses", "if ((uint32_t)answer != 0) {", "if (false) {"),
    ("a third try", "tried-twice", "if (next == '\\0') {", "if (next == 'x') {"),
    ("no mark before the hardware", "whole", "\t\t\tmark_write(which, next);\n", ""),
    ("a stop in good order that leaves the mark", "absent", "\tif (!marked[which] && !halting) {", "\tif (false) {"),
    ("tried without end", "absent", "\tstop(\"it did not start\");\n\tfailures[which]++;", "\tstop(\"it did not start\");"),
    ("no end to the wait for a frame", "no-frames", "if (now > until) {", "if (now > until + 5 * NSEC_PER_SEC) {"),
    ("on with nobody there", "whole", "if (now_ns() - cam.read_at > UNREAD_MS * NSEC_PER_MSEC) {", "if (false) {"),
    ("the slots counted from 0 whatever is seen", "other-slot", "fresh = alone ? all & ~cam.written : 0;", "fresh = 0 & all;"),
    ("the lens thrown to its rest", "whole", "\twhile (cam.lens_at > 0 && lens_go(", "\twhile (false && lens_go("),
    ("two cameras at once", "switch", "\t\tstop(\"another camera is asked for\");\n", "\t\tbzero(&cam, sizeof(cam));\n"),
    ("a telephoto that failed is offered again", "tele-dies", "(i == B2L_CAM_WIDE || i == B2L_CAM_FRONT ? FAILURES_MOST : 1)", "(i == B2L_CAM_WIDE || i == B2L_CAM_FRONT ? FAILURES_MOST : 9)"),
    ("asleep as the phone goes off", "goes-off", "if (us < 200 || halting) {", "if (us < 200) {"),
    ("switched on again as the phone goes off", "goes-off", "if (!halting && (cam.s != NULL || start(wanted))) {", "if (cam.s != NULL || start(wanted)) {"),
    ("a phone that waits for its camera", "goes-off-busy", "for (unsigned ms = 0; ms < 150; ms++) {", "for (unsigned ms = 0; ms < 1500; ms++) {"),
    ("a damaged table sent", "damaged", "if (digest[i] != b2l_cam_slot_image.sha256[i]) {", "if (digest[0] != digest[0] + 0 * i) {"),
    ("an app given the camera", "whole", "\t\treturn EPERM;\n", ""),
]


def build(folder, text, *more):
    folder.mkdir()
    (folder / "driver.h").write_text(text, encoding="utf-8", newline="\n")
    exe = folder / "camera_test"
    subprocess.run(["cc", *FLAGS, *more, *(x for i in (folder, DEV / "camera", DEV / "mfc", KERNEL, ROOT / "tests/mfc") for x in ("-I", str(i))),
                    str(ROOT / "tests/camera/phone_test.c"), "-o", str(exe)], check=True)
    return exe


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    good = build(tmp / "good", driver)

    def scene(name):
        return name, subprocess.run([str(good), name], capture_output=True, text=True, errors="replace")

    def broken(number):
        what, where, old, new = MUTANTS[number]
        assert driver.count(old) == 1, (what, driver.count(old))
        exe = build(tmp / f"m{number}", driver.replace(old, new), "-Wno-error", "-w")
        try:
            return what, subprocess.run([str(exe), where], capture_output=True, timeout=120).returncode
        except subprocess.TimeoutExpired:
            return what, -1

    with ThreadPoolExecutor(max(2, min(8, os.cpu_count() or 2))) as pool:
        failed = [name for name, r in pool.map(scene, SCENES) if r.returncode != 0 and (print(name, r.stdout[-5000:], r.stderr[-3000:]) or True)]
        if failed:
            sys.exit(f"failed: {', '.join(failed)}")
        missed = [what for what, code in pool.map(broken, range(len(MUTANTS))) if code == 0]
        assert not missed, f"not caught: {missed}"

# the power chip and the shared pins: one bus lock, one pins lock, for the light, Bluetooth and the cameras
torch = (KERNEL / "B2LTorch.cpp").read_text(encoding="utf-8")
assert "extern \"C\" int\nb2l_s2mpb02_write(uint8_t reg, uint8_t value)" in torch and "b2l_pb02_camera_may(reg, value, ctrl, volts)" in torch
assert not re.search(r"\bwr\((bank|gpio[01]), ", torch), "a pin bank of the light's written without the lock"
bluetooth = (KERNEL / "B2LBluetooth.cpp").read_text(encoding="utf-8")
assert not re.search(r"wrl?\([^;]*bank \+ PIN_(CON|DAT)", bluetooth), "a pin bank of Bluetooth's written without the lock"
power = (KERNEL / "B2LPower.cpp").read_text(encoding="utf-8")
assert power.count("\tb2l_camera_quiesce();\n") == 1
assert "\n+bsd/dev/b2l_camera.c optional b2l\n" in (ROOT / "patches/0092-b2l-cameras.patch").read_text(encoding="utf-8")
assert "patches/0092-b2l-cameras.patch" in (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")
print(f"cameras: the driver whole on a made-up phone in {len(SCENES)} scenes, and {len(MUTANTS)} variants broken on purpose caught: PASS")
