#!/usr/bin/env python3
"""The vibration motor (round 136): the rules (Scion's two tests, tests/haptic/), then bsd/dev/b2l_haptic.c whole, its
thread included, on a made-up phone (tests/haptic/driver_test.c). The driver is then broken on purpose, one line at a
time: each broken one has to fail. The battery driver's side of the bus is checked as text."""
from pathlib import Path
import re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV, TESTS = ROOT / "xnu-overlay/bsd/dev", ROOT / "tests/haptic"
FLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-builtin-macro-redefined", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all"]
driver = (DEV / "b2l_haptic.c").read_text(encoding="utf-8")
assert "SPDX-License-Identifier: MIT-0" in driver[:60]
BARRIER = '__asm__ volatile("dsb oshst" ::: "memory");'
assert driver.count(BARRIER) == 1
driver = re.sub(r"^#include <.*>\n", "", driver, flags=re.M).replace('#include "haptic/', '#include "').replace(BARRIER, "host_wrote(base, off);")
driver = re.sub(r"^extern (vm_offset_t ml_io_map|int b2l_max77705_top_(read|write)|void b2l_haptics_retract|void b2l_pins_rmw)\(.*\);\n", "", driver, flags=re.M)
driver = driver.replace("void b2l_haptic_init(void);\nint b2l_haptic_mode(void);\nvoid b2l_haptic_audio_restarts(void);\nvoid b2l_haptic_quiesce(void);\n",
                        "static void b2l_haptic_init(void);\nstatic int b2l_haptic_mode(void);\nstatic void b2l_haptic_audio_restarts(void);\nstatic void b2l_haptic_quiesce(void);\n")
driver = re.sub(r"\bprintf\(", "driver_said(", driver)
assert driver.count("\tfor (;;) {\n") == 1 and driver.count(" __attribute__((noreturn))") == 1
driver = driver.replace(" __attribute__((noreturn))", "")
driver = driver.replace("\tfor (;;) {\n", "\twhile (!thread_over) {\n")
MUTANTS = [
    ("the boost left on after a run", "\treg_put(pwm, PWM_TCON, reg_get(pwm, PWM_TCON) & ~(TCON1_START | TCON1_RELOAD));\n\tboost(false);\n\t(void)motor_bits",
     "\treg_put(pwm, PWM_TCON, reg_get(pwm, PWM_TCON) & ~(TCON1_START | TCON1_RELOAD));\n\t(void)motor_bits"),
    ("the chip left enabled after a run", "\t(void)motor_bits(MAX77705_HAPTIC_MCONFIG, MAX77705_HAPTIC_ENABLE, 0);\n", ""),
    ("a run that goes on though the chip did not answer", "\t\tpwm_duty(0);\n\t\treg_put(pwm, PWM_TCON, reg_get(pwm, PWM_TCON) & ~(TCON1_START | TCON1_RELOAD));\n\t\tboost(false);\n\t\tmotor_on = false;\n", ""),
    ("the boost an output before it is low", "\tboost(false);\n\tb2l_pins_rmw(", "\tb2l_pins_rmw("),
    ("the boost's level not written again once its pin is an output", "1u << (4 * BOOST_PIN));\n\tboost(false);\n", "1u << (4 * BOOST_PIN));\n"),
    ("the pin's neighbours cleared", "(reg_get(gpio, GPP3) & ~(0xfu << (4 * TOUT1_PIN)))", "0"),
    ("the shared bank changed without the lock", "\tb2l_pins_rmw((volatile uint32_t *)(gpio + GPG1 + 4), 1u << BOOST_PIN, high ? 1u << BOOST_PIN : 0);",
     "\treg_put(gpio, GPG1 + 4, (reg_get(gpio, GPG1 + 4) & ~(1u << BOOST_PIN)) | (high ? 1u << BOOST_PIN : 0));"),
    ("another timer stopped", "tcon = (reg_get(pwm, PWM_TCON) & ~TCON1_START) | TCON1_UPDATE", "tcon = TCON1_UPDATE"),
    ("the PWM's clock not opened", "\treg_put(cmu, CMU_GATE_PWM, reg_get(cmu, CMU_GATE_PWM) | CMU_GATE_ON);\n", ""),
    ("the S9's gate", "#define CMU_GATE_PWM            0x2020", "#define CMU_GATE_PWM            0x2044"),
    ("the timer's divider left", "\treg_put(pwm, PWM_TCFG1, reg_get(pwm, PWM_TCFG1) & ~(0xfu << 4));\n", ""),
    ("the prescaler not counted", "OSC_HZ / ((tcfg0 & 0xff) + 1)", "OSC_HZ"),
    ("a dry run that drives the motor", "strength != 0 && mode == 1 && !stopped", "strength != 0 && !stopped"),
    ("set up again at every step", "\t\t\tmotor_tried = true;\n", ""),
    ("the motor after the phone went off", "mode == 1 && !stopped", "mode == 1"),
    ("the announcement taken back again and again", "\t\t\tretracted = true;\n", ""),
    ("a write that ends nothing", "if (b2l_shape_put(&shape, &max77705_haptic_limits, now_us(), samples, (size_t)(bytes / 2))) {", "if (true) {"),
    ("the cut asked for not kept", "st.run_ms = max77705_haptic_run_ms(v);", "st.run_ms = 0;"),
]


def build(tmp, source, *include):
    exe = tmp / "haptic_test"
    subprocess.run(["cc", *FLAGS, *(x for i in include for x in ("-I", str(i))), str(source), "-o", str(exe)], check=True)
    return exe


def run(tmp, text, quiet):
    (tmp / "driver.h").write_text(text, encoding="utf-8", newline="\n")
    return subprocess.run([str(build(tmp, TESTS / "driver_test.c", tmp, DEV / "haptic", ROOT / "tests/mfc"))], capture_output=quiet).returncode


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for name in ("haptic_request_test.c", "max77705_haptic_test.c", "shape_test.c"):
        if subprocess.run([str(build(tmp, TESTS / name, DEV / "haptic"))]).returncode != 0:
            sys.exit(f"{name} failed")
    # the shape broken on purpose: its own test has to notice each
    shape = (DEV / "haptic/b2l_haptic_shape.h").read_text(encoding="utf-8")
    SHAPES = [
        ("no window kept for the holes of a low note", "#define B2L_SHAPE_HOLD          3u", "#define B2L_SHAPE_HOLD          1u"),
        ("felt at once, so that a late cycle leaves a hole", "#define B2L_SHAPE_LEAD          4u", "#define B2L_SHAPE_LEAD          1u"),
        ("the tail felt", "if (level * B2L_SHAPE_FAINT < s->top) {", "if (false) {"),
        ("held back for ever", "\tif (now >= s->brake_until) {\n\t\ts->last = 0;\n\t}\n", ""),
        ("never held back", "s->brake_until = now + (", "s->brake_until = 0 * ("),
        ("held back for as long as it ran", "(now - s->since) * 6 / 10", "(now - s->since) * 100"),
        ("more windows than there are", "if (next - at < B2L_SHAPE_WINDOWS - B2L_SHAPE_HOLD) {", "if (true) {"),
        ("an old window taken for this one", "== w && s->level", "!= 0 && s->level"),
        ("silence stepped through", "__atomic_load_n(&s->loud, __ATOMIC_ACQUIRE)", "__atomic_load_n(&s->next, __ATOMIC_ACQUIRE)"),
        ("the last tap as loud after a rest", "at - s->stepped < 512 ? at - s->stepped : 512", "1"),
    ]
    (tmp / "broken").mkdir()
    for what, old, new in SHAPES:
        assert shape.count(old) == 1, (shape.count(old), old)
        (tmp / "broken/b2l_haptic_shape.h").write_text(shape.replace(old, new), encoding="utf-8", newline="\n")
        assert subprocess.run([str(build(tmp, TESTS / "shape_test.c", tmp / "broken", DEV / "haptic"))], capture_output=True).returncode != 0, f"not caught: {what}"
    if run(tmp, driver, False) != 0:
        sys.exit("the motor's driver failed")
    for what, old, new in MUTANTS:
        assert driver.count(old) == 1, (driver.count(old), old)
        assert run(tmp, driver.replace(old, new), True) != 0, f"not caught: {what}"

# the battery driver's side: the two registers and no other, on its work loop, never while the phone goes off
battery = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LBattery.cpp").read_text(encoding="utf-8")
model = (ROOT / "xnu-overlay/iokit/Kernel/arm/b2l_battery_model.h").read_text(encoding="utf-8")
chip = (DEV / "haptic/hakios.max77705_haptic.h").read_text(encoding="utf-8")
for ours, theirs in (("B2L_MAX77705_TOP_ADDR", "MAX77705_HAPTIC_TOP"), ("B2L_MAX77705_TOP_MAINCTRL1", "MAX77705_HAPTIC_MAINCTRL1"),
                     ("B2L_MAX77705_TOP_MCONFIG", "MAX77705_HAPTIC_MCONFIG")):
    a, b = (re.search(rf"#define {n}\s+(0x[0-9a-f]+)", t)[1] for n, t in ((ours, model), (theirs, chip)))
    assert int(a, 16) == int(b, 16), (ours, a, b)
assert "if (reg != B2L_MAX77705_TOP_MAINCTRL1 && reg != B2L_MAX77705_TOP_MCONFIG) return kIOReturnNotPermitted;\n\treturn loop->runAction(&B2LBattery::motorGate," in battery
assert "if (me->halting || me->i2c == NULL) return kIOReturnNotReady;" in battery
assert battery.index("loop->addEventSource(timer)") < battery.index("\tgB2LBatteryBus = this;")
power = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LPower.cpp").read_text(encoding="utf-8")
assert power.index("\t\tb2l_haptic_quiesce();") < power.index("\t\tb2l_battery_halt_begin();")
print(f"vibration motor: the rules, the driver whole on a made-up phone, and {len(MUTANTS) + len(SHAPES)} variants broken on purpose caught: PASS")
