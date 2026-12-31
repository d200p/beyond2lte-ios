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
driver, n = re.subn(r"^extern (vm_offset_t ml_io_map|void delay|void b2l_sha256|void b2l_pins_rmw|void b2l_pins_low|int b2l_s2mpb02_\w+|bool b2l_rate_camera)\(.*\);.*\n", "", driver, flags=re.M)
assert n == 8, n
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
SCENES = ["whole", "front", "tele", "ultra", "switch", "domain-off", "domain-stays", "domain-stuck", "refused-stuck", "left-on", "left-on-idle", "rail-late", "buck-half",
          "buck-other", "no-lens", "no-rom", "bad-rom", "other-slot", "tried-once", "other-kernel", "tried-twice", "empty", "damaged", "off", "absent", "wrong-id", "held",
          "rail-other", "rail-fails", "sysmmu-refuses", "no-frames", "domain-dead", "monitor-refuses", "no-memory", "panel-off", "no-chip", "tele-dies", "tele-hiccup",
          "no-tele-table", "dma-stuck", "fails-then-hangs", "hiccup", "slow-copy", "black", "goes-off", "goes-off-busy", "goes-off-starting", "slack", "fast-beat",
          "round", "base-on", "base-other", "base-fails", "by-hand", "hard-tried", "hard-gone", "hard-mute", "hard-breaks",
          "all", "all-other-slot", "all-old", "all-none", "all-off", "all-no-memory", "all-fails", "all-lost", "all-goes-off",
          "iris-gone", "iris-off", "iris-stuck", "iris-test", "iris-low", "iris-still", "iris-mute", "iris-dead",
          "steady-off", "steady-loose", "steady-mute", "harmed", "harmed-dma", "harmed-all", "sixty", "sixty-off"]
MUTANTS = [
    ("sixty a second for the next program too", "sixty", "\twhole_wanted = false;\n\tfast_wanted = false;\n", "\twhole_wanted = false;\n"),
    ("thirty after a photograph", "sixty", "whole ? &whole_sensor : viewfinder_of(which);", "whole ? &whole_sensor : &b2l_cam_sensors[which];"),
    ("sixty from a sensor that cannot", "sixty", "return fast_wanted && (fasts & 1u << which) != 0 && b2l_cam_fast_of(&fast_sensor, which) ? &fast_sensor : &b2l_cam_sensors[which];",
     "(void)b2l_cam_fast_of(&fast_sensor, which);\n\treturn fast_wanted ? &fast_sensor : &b2l_cam_sensors[which];"),
    ("a frame as long as before", "sixty", "from.gain, fast_wanted ? 0 : from.frame)", "from.gain, from.frame)"),
    ("sixty that nobody may have", "sixty-off", "for (uint32_t i = 1; fast != 0 && i < B2L_CAM_COUNT; i++) {", "for (uint32_t i = 1; i < B2L_CAM_COUNT; i++) {"),
    ("a frame with an error given", "harmed", "(errors != 0 || harmed) && cam.bad_row < BAD_ROW_MOST;", "harmed && cam.bad_row < BAD_ROW_MOST;"),
    ("a frame the DMA complained of given", "harmed-dma", "(errors != 0 || harmed) && cam.bad_row < BAD_ROW_MOST;", "errors != 0 && cam.bad_row < BAD_ROW_MOST;"),
    ("a lens dark for its errors", "harmed-all", "(errors != 0 || harmed) && cam.bad_row < BAD_ROW_MOST;", "errors != 0 || harmed;"),
    ("the telephoto's window left in the middle", "tele", "!sensor_list(s->after_mode) || !shift_apply()) {", "!sensor_list(s->after_mode)) {"),
    ("a lens's shade with a wrong sum kept", "bad-rom", "if (ok && is == want && vnode_open(", "if (ok && vnode_open("),
    ("a lens's shade read each time", "other-kernel", "\t\t\ttries[n] = 2;           /* it is there */\n\t\t\tcontinue;\n", ""),
    ("an exposure of lines there are not", "whole", "\tstruct b2l_cam_exposure e = b2l_cam_exposure_fit(cam.s, cam.gain_most, lines, gain, frame);\n", "\tstruct b2l_cam_exposure e = b2l_cam_exposure_fit(cam.s, cam.gain_most, lines, gain, frame);\n\te.lines = lines > 16 && lines < 9000 ? lines : e.lines;\n"),
    ("a shortage of memory counted as a failure", "no-memory", "\tif (!memory_take(&b2l_cam_sensors[which], false)) {\n\t\treturn EAGAIN;", "\tif (!memory_take(&b2l_cam_sensors[which], false)) {\n\t\treturn failed(which);"),
    ("the slots' memory kept though nothing is begun", "tried-twice", "\t\trings_back(true);\n", ""),
    ("slots the SysMMU was never told of", "whole", "\tif (r->mapped) {\n", "\tif (r->memory != NULL) {\n"),
    ("a bus faster than its chips", "by-hand", "\twhile (now_ns() < until) {\n", "\twhile (now_ns() < until && ns > 1000) {\n"),
    ("a sleep for every rest of a bus", "by-hand", "\tconst uint64_t until = now_ns() + ns;\n", "\tconst uint64_t until = 0;\n\n\tdelay((int)(ns / 1000 + 1));\n"),
    ("a controller's clocks left on", "whole", "\t\thard_clocks_back(n, cam.hard_was);\n", ""),
    ("a controller read before its clock", "whole", "\tbits(cmu_peric1, HARD_BUS_GATE(n), GATE_ON, GATE_ON);\n", ""),
    ("no mark before the controllers", "hard-tried", "\tif (!b2l_try_begin(HARD_MARK_PATH)) {", "\tif (false) {"),
    ("a controller from another clock", "whole", "\tbits(cmu_peric1, HARD_USER(n), 1u << 4, 0);\n", ""),
    ("a controller that keeps the bus", "whole", "\t(void)hard_bus(false);\n\tif (proven && idle) {", "\tif (proven && idle) {"),
    ("a burst as one message", "whole", "i < op->count && bytes < HARD_MOST; i++", "i < op->count && bytes < sizeof(out) - 1 + 0 * HARD_MOST && i < 9; i += 2"),
    ("a controller that reaches nobody kept", "hard-mute", "\t\t(void)hard_bus(false);\n\t\tanswer = sensor_get", "\t\tanswer = sensor_get"),
    ("one that stopped used again", "hard-breaks", "\t\t\thard_bad[s->scl / 2] = true;    /* (the next try is by hand) */\n", ""),
    ("one that does not take its settings used", "hard-gone", "hard_bad[n] = (conf[n] & I2C_AUTO) == 0 || (rd(hard_blocks[n], I2C_FS3) >> 16 & 0xff) != HARD_FS_DIV;", "hard_bad[n] = false;"),
    ("sensors while iOS starts", "whole", "if (now_ns() - made_at < START_AFTER_MS * NSEC_PER_MSEC) {", "if (now_ns() - made_at < 0 * START_AFTER_MS) {"),
    ("a frame not taken out of the caches", "whole", "\tb2l_mfc_out(frame, B2L_CAM_FRAME(s));", "\t//"),
    ("a new exposure said too early", "whole", "h.exposure_lines = e.lines;", "h.exposure_lines = cam.exposures.q[cam.exposures.count - 1].lines + 0 * e.lines;"),
    ("the bus fast without its voltage", "whole", "\tif (!b2l_rate_camera(true)) {\n", "\tif (false) {\n"),
    ("the voltage left up", "whole", "\t(void)b2l_rate_camera(false);\n", ""),
    ("the bus's clock left as found", "whole", "\tbits(cmu_top, TOP_BUS_DIV, 0xf, 0);\n", ""),
    ("the clocks not put back", "whole", "\t\tclocks_back();\n", ""),
    ("a supply left on", "whole", "if ((cam.rails_mine & (1u << rail)) == 0) {", "if ((cam.rails_mine & (1u << rail)) == 0 || rail == B2L_CAM_RAIL_LINK) {"),
    ("a supply found on left on", "rail-late", "\t\tif (found == B2L_CAM_FOUND_ON) {\n", "\t\tif (found == B2L_CAM_FOUND_ON) {\n\t\t\tcam.rails_mine &= ~(1u << rail);\n"),
    ("the supplies a restart left on not looked for", "left-on", "\t\treturn EIO;\n\t}\n\tif (!swept) {\n", "\t\treturn EIO;\n\t}\n\tif (false) {\n"),
    ("nor when no camera is opened", "left-on-idle", "\t\tthread_call_enter_delayed(sweep_call, at);\n", ""),
    ("BUCK2 told its voltage while half on", "buck-half", "\t\tif (!chip_put(r.chip, r.reg, was & (uint8_t)~on)) {\n\t\t\treturn false;\n\t\t}\n", ""),
    ("a supply's voltage changed under somebody", "rail-other", "if (found == B2L_CAM_FOUND_OTHER) {", "if (false) {"),
    ("the wrong camera taken for the right one", "wrong-id", "answer != BUS_OK || (id[0] << 8 | id[1]) != s->id", "answer != BUS_OK"),
    ("the DMA started though the SysMMU did not take its table", "sysmmu-refuses", "if (rd(sysmmu, B2L_SYSMMU_CTRL) != B2L_SYSMMU_ON || rd(sysmmu, B2L_SYSMMU_BASE) != base) {", "if (rd(sysmmu, B2L_SYSMMU_BASE) != base) {"),
    ("the tables left in the caches", "whole", "\tb2l_mfc_out(tables, B2L_CAM_TABLE_BYTES);\n\tr->mapped = true;", "\tr->mapped = true;"),
    ("memory given back under the DMA", "dma-stuck", "\trings_back(idle && !halting);\n", "\trings_back(!halting);\n"),
    ("a DMA that did not stop started again", "dma-stuck", "return broken ? 0 : can;", "return can;"),
    ("the domain touched with the panel's off", "panel-off", "if ((rd(pmu, PMU_PANEL_STATUS) & 1) == 0) {\n\t\tif (!dark_told) {", "if (false) {\n\t\tif (!dark_told) {"),
    ("the domain's own power not looked at", "domain-off", "if ((rd(pmu, PMU_DOMAIN_STATUS) & 1) == 0) {", "if (false) {"),
    ("the monitor's refusal not heard", "monitor-refuses", "if ((uint32_t)answer != 0) {\n\t\t\tdomain_refused();", "if (false) {\n\t\t\tdomain_refused();"),
    ("the domain left on", "domain-off", "\t\tdomain_down();\n", ""),
    ("the domain taken from under the monitor's no", "domain-stays", "if ((uint32_t)answer != 0) {\n\t\tsay(\"the monitor does not let", "if (false) {\n\t\tsay(\"the monitor does not let"),
    ("a domain nobody opened taken for one found on", "refused-stuck", "\t\tbroken = true;\n\t\tsay(\"the cameras' power domain neither", "\t\tsay(\"the cameras' power domain neither"),
    ("the pins of the supplies touched though the other chip does not answer", "no-chip", " && map_all() && b2l_s2mpb02_read(B2L_CAM_BUCK_CTRL, &supply) == 0) {", " && map_all()) {"),
    ("a domain that did not go off left half off", "domain-stuck", "\tbits(pmu, PMU_DOMAIN_CONFIG, 1, 1);\n\tanswer = monitor(MONITOR_DOMAIN, 1, MONITOR_THIS, MONITOR_GROUP);\n\tbroken", "\tbroken"),
    ("the domain's registers at the bus's rate", "domain-off", "\t\tbits(cmu, CMU_BUSP_DIV, 7, 1);\n", ""),
    ("a third try", "tried-twice", "if (next == '\\0') {", "if (next == 'x') {"),
    ("no mark before the hardware", "whole", "\tmark_write(which, next);\n", ""),
    ("no mark before the hardware goes off", "whole", "\tif (proven) {\n\t\t(void)mark_begin(which);\n\t}\n", ""),
    ("a stop in good order that leaves the mark", "absent", "\tif (!halting) {\n\t\tmark_end(", "\tif (false) {\n\t\tmark_end("),
    ("a start that failed taken for a good one", "absent", "mark_end(which, proven && idle);", "mark_end(which, true);"),
    ("a start of no time taken for a good one", "fails-then-hangs", "mark_end(which, proven && idle);", "mark_end(which, idle && s != NULL && clean && which != 0 && cam.s == NULL && failures[which] == 0);"),
    ("tried without end", "absent", "\tfailures[which]++;\n\treturn (lenses_now()", "\treturn (lenses_now()"),
    ("the first fault the last", "absent", "return (lenses_now() & 1u << which) != 0 ? EAGAIN : EIO;", "return EIO;"),
    ("a frame with a part of a newer one given", "slow-copy", "\t\tuio_setresid(uio, asked);\n\t\terror = EAGAIN;\n", ""),
    ("EAGAIN though bytes have gone, which read() makes a success", "slow-copy", "\t\tuio_setresid(uio, asked);\n", ""),
    ("frames longer than are waited for", "front", "h.frame_lines_max = b2l_cam_frame_most(s);", "h.frame_lines_max = 0xffff;"),
    ("a stream not waited for as long as its first frame", "front", "ms < STREAM_ON_MS + frame_ms() && !halting", "ms < STREAM_ON_MS && !halting"),
    ("another black level in the log", "black", "cam.s->link, black,", "cam.s->link, B2L_CAM_BLACK,"),
    ("a program nobody knows given the camera", "whole", "if (error != 0 || strncmp(", "if (error == 0 && strncmp("),
    ("no end to the wait for a frame", "no-frames", "if (now > until || halting) {", "if (now > until + 5 * NSEC_PER_SEC) {"),
    ("on with nobody there", "whole", "if (now_ns() - cam.read_at > UNREAD_MS * NSEC_PER_MSEC) {", "if (false) {"),
    ("the slots counted from 0 whatever is seen", "other-slot", "fresh = alone ? all & ~cam.written : 0;", "fresh = 0 & all;"),
    ("the lens thrown to its rest", "whole", "\twhile (cam.lens_at > 0 && lens_go(", "\twhile (false && lens_go("),
    ("a memory of nothing taken for the module's white", "bad-rom", "\t\twhite_known[cam.which] = b2l_cam_white_measured(rom);\n", "\t\twhite_known[cam.which] = (struct b2l_cam_white){ 1957, 2354 };\n"),
    ("the module's white read again and again", "whole", "white_known[cam.which].red != 0 || tries[cam.which] >= 3", "false"),
    ("another module's white", "tele", "\th.module_red = white_known[cam.which].red;\n", "\th.module_red = white_known[B2L_CAM_WIDE].red;\n"),
    ("the ultra-wide's looked for on the lens's bus", "ultra", "struct wires bus = { pins[1], { s->white_bank, s->white_bank }, { s->white_scl, s->white_sda }", "struct wires bus = { pins[1], { s->white_bank, s->white_bank }, { 6, 7 }"),
    ("a memory of nothing taken for the lens's places", "bad-rom", "\t\tif (answer == BUS_OK) {\n\t\t\tknown[cam.which] = b2l_cam_lens_measured(rom, cam.which == B2L_CAM_WIDE);\n", "\t\tif (answer == BUS_OK) {\n\t\t\tknown[cam.which] = (struct b2l_cam_lens_places){ 194, 391 };\n"),
    ("the lens's places read with every stream", "whole", "known[cam.which].far == 0 && tries[cam.which] < 3", "true"),
    ("two cameras at once", "switch", "\t\tstop(\"another camera is asked for\");\n", "\t\tbzero(&cam, sizeof(cam));\n"),
    ("a telephoto that failed is offered again", "tele-dies", "|| gave[i] ? FAILURES_MOST : 1)", "|| gave[i] ? FAILURES_MOST : 9)"),
    ("a telephoto that worked lost with one fault", "tele-hiccup", "|| gave[i] ? FAILURES_MOST : 1)", "? FAILURES_MOST : 1)"),
    ("asleep as the phone goes off", "goes-off", "if (us >= 200 && !halting) {", "if (us >= 200) {"),
    ("switched on again as the phone goes off", "goes-off", "\tif (!halting) {\n\t\terror = cam.s", "\tif (true) {\n\t\terror = cam.s"),
    ("a start cut short counted as a failure", "goes-off-starting", "\tif (halting) {\n\t\tstop(\"the phone goes off\");\n\t\treturn EIO;\n\t}\n", ""),
    ("a start that goes on as the phone goes off", "goes-off-starting", "\tif (halting && us > AWAKE_MOST_US) {", "\tif (us > AWAKE_MOST_US && false) {"),
    ("a phone that waits for its camera", "goes-off-busy", "for (unsigned ms = 0; ms < LOCK_WAIT_MS; ms++) {", "for (unsigned ms = 0; ms < 5 * LOCK_WAIT_MS; ms++) {"),
    ("a damaged table sent", "damaged", "if (digest[i] != b2l_cam_slot_image.sha256[i]) {", "if (digest[0] != digest[0] + 0 * i) {"),
    ("what the phone keeps on not switched on", "whole", "\tbases_up();\n\tbzero(&cam, sizeof(cam));\n\tcam.s = viewfinder_of(which);\n", "\tbzero(&cam, sizeof(cam));\n\tcam.s = &b2l_cam_sensors[which];\n"),
    ("BUCK1 on before its voltage", "whole", "\t\tif (!told) {\n\t\t\tok = chip_put(1, b->volts, b->want);\n\t\t}\n", ""),
    ("the buck-boost on at any voltage", "base-other", "ok = (told ? volts : b->want) <= b->most && chip_put(", "ok = chip_put("),
    ("a sleeper woken at the frame's end", "slack", "#define FRAME_EARLY_US          3000u", "#define FRAME_EARLY_US          1000u"),
    ("the last frame given again", "fast-beat", "b2l_cam_next_began((after & DMA_FRAME_BEGAN) != 0, pointer, cam.last, lately);", "(after & DMA_FRAME_BEGAN) != 0;"),
    ("a frame whose end was waited for called late", "slack", "\t\twaited = true;\n", ""),
    ("a frame reckoned by a pointer that has been round", "round", "const bool lately = now < cam.ended_at + 3 * frame,", "const bool lately = true,"),
    ("one time for two frames", "fast-beat", "cam.ended_at = b2l_cam_beat(cam.ended_at, now, frame);", "cam.ended_at += now > cam.ended_at ? (now - cam.ended_at) / frame * frame : 0;"),
    ("nothing said of what a dead sensor lives on", "absent", "\t\texplain_power(\"did not start\");\n", ""),
    ("a wire's level told once and for all", "whole", "\t\tb2l_pins_low((volatile uint32_t *)(w->block + w->bank[line]), w->pin[line]);\n",
     "\t\tb2l_pins_rmw((volatile uint32_t *)(w->block + w->bank[line] + PIN_CON), 0xfu << (4 * w->pin[line]), 1u << (4 * w->pin[line]));\n"),
    ("the iris's processor let go into its loader", "whole", "\tb2l_pins_rmw((volatile uint32_t *)(boot + PIN_CON), 0xf, 1);\n", ""),
    ("the iris told before it is ready", "iris-test", "tries < 10 && *status != 1 && !halting", "tries < 1 && *status != 1 && !halting"),
    ("the iris's supplies left on", "whole", "\tiris_down();\n\t(void)hard_bus(false);\n", "\t(void)hard_bus(false);\n"),
    ("frames of a moving iris said to stand", "whole", "h.aperture = b2l_cam_iris_of(&cam.iris, s, &e, ended);", "h.aperture = cam.iris.now;"),
    ("the exposure changed though the iris did not move", "iris-stuck", "a != cam.iris.now && !iris_go(a, b != 0) ? EIO :", "a != cam.iris.now && !iris_go(a, b != 0) && b == 0 ? EIO :"),
    ("the iris's sensor at 0 taken for one that does not say", "iris-low", "at[0] >= 0 && at[1] >= 0 && at[2] >= 0", "at[0] > 0 && at[1] > 0 && at[2] > 0"),
    ("an iris that does not move used", "iris-still", "\tiris_wanted = moves == 3 && !still;\n", ""),
    ("the iris's test leaves its bus's supply on", "iris-test", "\t(void)rail_off(B2L_CAM_RAIL_IO);\n\tiris_seen", "\tiris_seen"),
    ("the lens said to be where it was told to go last", "whole", "b2l_cam_lens_of(&cam.lens_moves, s, &e, ended)", "cam.lens_at * 2"),
    ("the iris tried without the lens motor's supply", "iris-test", "\tif (rail_on(B2L_CAM_RAIL_WIDE_LENS) && rail_on(", "\tif (rail_on("),
    ("the iris forgotten between two streams", "whole", "\tiris_last = tenths;\n", ""),
    ("the lens held while the blades move", "whole", "ok && moving != 0 && i < 20; i++", "ok && (moving = 0) != 0 && i < 20; i++"),
    ("a lens held by a memory of nothing", "bad-rom", "\t\tif (steady_writes == 0) {\n", "\t\tif (steady_writes == 0 && (steady_writes = 1) == 0) {\n"),
    ("the focus not told to who holds the lens", "whole", "lens_go(a >> 1) ? 0 : EIO;\n\t\tsteady_focus();\n", "lens_go(a >> 1) ? 0 : EIO;\n"),
    ("the processor put out while it holds", "whole", "\tsteady_end();\n\tpin_out", "\tpin_out"),
    ("a lens that does not follow used", "steady-loose", "\tsteady_wanted = ok && result == 0;\n", ""),
    ("a test that never ends waited for", "steady-mute", "steady_wanted = ok && result == 0;", "steady_wanted = result != 1;"),
    ("held though it is switched off", "steady-off", "|| !steady_wanted || !steady_measured()", "|| !steady_measured()"),
    ("an app given the camera", "whole", "\t\treturn EPERM;\n", ""),
    ("every pixel into the viewfinder's memory", "all", "wr(dma, DMA_ADDRESS(i), B2L_CAM_DMA_AT(cam.whole) + i * B2L_CAM_DMA_PLACE(cam.whole));", "wr(dma, DMA_ADDRESS(i), B2L_CAM_DMA_AT(false) + i * B2L_CAM_DMA_PLACE(false));"),
    ("the other mode's lines for this one's", "all", "expose(b2l_cam_lines_as(e.lines, was, cam.s), e.gain, 0)", "expose(e.lines, e.gain, was == 0)"),
    ("the photograph's exposure left to the viewfinder", "all", "expose(cam.back_to.lines, cam.back_to.gain, fast_wanted ? 0 : cam.back_to.frame)", "expose(b2l_cam_lines_as(e.lines, was, cam.s), e.gain, 0)"),
    ("a whole mode's lines left for the next stream", "all", "\t\tif (!cam.whole) {\n\t\t\tlast_exposure", "\t\tif (true) {\n\t\t\tlast_exposure"),
    ("some of the pixels left with an exposure of their own", "all", "(alike.reg == 0 || sensor_put(alike.reg, alike.value, alike.bytes))", "alike.reg != 1"),
    ("the lines still read twice in the viewfinder", "all", "ok && !whole && i < 2 && w->back[i].reg != 0", "false && w->back[i].reg != 0"),
    ("the slots not filled again", "all-other-slot", "\t\t*(uint64_t *)(void *)last = FILL;\n", "\t\t*(uint64_t *)(void *)last = cam.whole || cam.sequence == 0 ? FILL : 0;\n"),
    ("a mode that does not work asked for at every photograph", "all-fails", "\t\t\texplain(whole ? \"every pixel asked for\" : \"back to the viewfinder\");\n\t\t\twhole_bad[which] = true;\n", ""),
    ("frames that stop held against the sensor", "all-lost", "\t\t\tif (whole) {\n\t\t\t\twhole_bad", "\t\t\tif (false) {\n\t\t\t\twhole_bad"),
    ("the larger memory kept", "all", "\tfor (unsigned i = 0; i < 2; i++) {\n\t\tif (rings[i].memory", "\tfor (unsigned i = 0; i < 1; i++) {\n\t\tif (rings[i].memory"),
    ("no mark before the other mode", "all", "\t\tif (!mark_begin(mark)) {", "\t\tif (false) {"),
]


# "2/3": the second third of the broken variants, for the Macs that need more than a quarter of an hour for all of them
PART, PARTS = (int(x) for x in (sys.argv[1] if len(sys.argv) > 1 else "1/1").split("/"))


def build(folder, text, *more):
    folder.mkdir()
    (folder / "driver.h").write_text(text, encoding="utf-8", newline="\n")
    exe = folder / "camera_test"
    subprocess.run(["cc", *FLAGS, *more, *(x for i in (folder, DEV, DEV / "camera", DEV / "mfc", KERNEL, ROOT / "tests/mfc") for x in ("-I", str(i))),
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
            return what, subprocess.run([str(exe), where], capture_output=True, timeout=25).returncode     # (one waits for ever: caught)
        except subprocess.TimeoutExpired:
            return what, -1

    with ThreadPoolExecutor(max(2, min(8, os.cpu_count() or 2))) as pool:
        failed = [name for name, r in pool.map(scene, SCENES) if r.returncode != 0 and (print(name, r.stdout[-5000:], r.stderr[-3000:]) or True)]
        if failed:
            sys.exit(f"failed: {', '.join(failed)}")
        missed = [what for what, code in pool.map(broken, range(PART - 1, len(MUTANTS), PARTS)) if code == 0]
        assert not missed, f"not caught: {missed}"

# the power chip and the shared pins: one bus lock, one pins lock, for the light, Bluetooth and the cameras
torch = (KERNEL / "B2LTorch.cpp").read_text(encoding="utf-8")
assert "extern \"C\" int\nb2l_s2mpb02_write(uint8_t reg, uint8_t value)" in torch and "b2l_pb02_camera_may(reg, value, ctrl, volts)" in torch
assert not re.search(r"\bwr\((bank|gpio[01]), ", torch), "a pin bank of the light's written without the lock"
bluetooth = (KERNEL / "B2LBluetooth.cpp").read_text(encoding="utf-8")
assert not re.search(r"wrl?\([^;]*bank \+ PIN_(CON|DAT)", bluetooth), "a pin bank of Bluetooth's written without the lock"
power = (KERNEL / "B2LPower.cpp").read_text(encoding="utf-8")
# (a panic comes there too, with the interrupts off: the cameras' registers are then left alone)
assert re.search(r"\tif \(first && ml_get_interrupts_enabled\(\)\) \{\n(\t\t.*\n)*?\t\tb2l_camera_quiesce\(\);\n\t\}\n", power) and power.count("b2l_camera_quiesce();") == 1
# the library: a worker that ends says that its stream does not run, by whichever door it goes out
library = (ROOT / "userspace/camera27/camera_device.c").read_text(encoding="utf-8")
worker = library[library.index("\nworker(void *context)\n"):library.index("\n}\n", library.index("\nworker(void *context)\n"))]
assert worker.count("return NULL;") == 2 == len(re.findall(r"\tworker_ends\(s\);[^\n]*\n(?:\t(?:close|say)\([^\n]*\n)*\t+return NULL;", worker))
assert "\n+bsd/dev/b2l_camera.c optional b2l\n" in (ROOT / "patches/0092-b2l-cameras.patch").read_text(encoding="utf-8")
assert "patches/0092-b2l-cameras.patch" in (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")
print(f"cameras: the driver whole on a made-up phone in {len(SCENES)} scenes, and {len(MUTANTS)} variants broken on purpose caught: PASS")
