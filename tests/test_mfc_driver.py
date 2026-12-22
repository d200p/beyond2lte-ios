#!/usr/bin/env python3
"""The video codec block's driver, both files whole, against a made-up phone (tests/mfc/driver_test.c says what is made up).

The two files are compiled as they are, but for the kernel's headers (tests/mfc/fakekernel.h in their place) and the five
places where they speak to the hardware: reading and writing a register (twice), writing a cache line back, the monitor's
call. Then the driver is broken on purpose, one line at a time: each broken one has to fail.
"""
from pathlib import Path
import re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV = ROOT / "xnu-overlay/bsd/dev"
TESTS = ROOT / "tests/mfc"


def swap(text, pairs):
    for old, new in pairs:
        assert text.count(old) == 1, (text.count(old), old)
        text = text.replace(old, new)
    return text


def monitor_replaced(text):
    out, n = re.subn(r"(static uint64_t\nmonitor\(uint64_t function, uint64_t first, uint64_t second, uint64_t third\)\n\{\n).*?\n\}\n",
                     r"\1\treturn host_monitor(function, first, second, third);\n}\n", text, flags=re.S)
    assert n == 1
    return out


block = (DEV / "b2l_mfc.c").read_text(encoding="utf-8")
decoder = (DEV / "b2l_mfc_dec.c").read_text(encoding="utf-8")
# the call itself, which the test cannot run: the function and its three arguments where the monitor looks for them
assert all(f'register uint64_t x{n} __asm__("x{n}") = {a};' in block for n, a in enumerate(("function", "first", "second", "third")))
assert "hakios.mfc_pool" not in decoder and "SPDX-License-Identifier: MIT-0" in block[:60] and "SPDX-License-Identifier: MIT-0" in decoder[:60]
block = monitor_replaced(swap(block, [
    ("return *(volatile uint32_t *)((uintptr_t)b + off);", "return host_rd(b, off);"),
    ("*(volatile uint32_t *)((uintptr_t)b + off) = v;", "host_wr(b, off, v);"),
    ('__asm__ volatile ("dc civac, %0" : : "r" (at) : "memory");', "host_line_out(at);"),
    ('section("__DATA,__b2l_mfcfw")', 'aligned(16)'),
])) + """
void test_reset_block(void);
void test_reset_block(void)
{
	regs = pmu = cmu_top = cmu_mfc = mmu[0] = mmu[1] = NULL; gates_known = translating = false;
	window = NULL; tables = NULL; window_memory = tables_memory = NULL; memset(&block, 0, sizeof(block));
}
"""
decoder = swap(decoder, [
    ("return *(volatile uint32_t *)((uintptr_t)B.regs + reg);", "return host_rd(B.regs, reg);"),
    ("*(volatile uint32_t *)((uintptr_t)B.regs + reg) = value;", "host_wr(B.regs, reg, value);"),
]) + """
void test_reset_decoder(void);
void test_reset_decoder(void)
{
	memset(&B, 0, sizeof(B)); memset(&S, 0, sizeof(S)); block_state = BLOCK_OFF; codec_state[0] = codec_state[1] = CODEC_UNTESTED;
	codec_rows[0] = codec_rows[1] = 0; dead = opened = hevc_off = false; memset(slot_frame, 0, sizeof(slot_frame)); slot_has = 0; regions = 0;
	elsewhere = sessions_said = frames_total = 0;
}
"""
BLOCK, DECODER = "block", "decoder"
MUTANTS = [
    ("the tables' changes left in the CPU's cache", BLOCK, "\t\t\tb2l_mfc_out((const void *)((uintptr_t)word", "\t\t\tif (0) b2l_mfc_out((const void *)((uintptr_t)word"),
    ("the SysMMUs not told of changes", BLOCK, "\t\twr(mmu[i], B2L_SYSMMU_FLUSH_ALL, 1);\n", ""),
    ("a SysMMU not looked at again", BLOCK, "if (rd(mmu[i], B2L_SYSMMU_CTRL) != B2L_SYSMMU_ON || ", "if ("),
    ("the monitor's answer not looked at", BLOCK, "if ((uint32_t)answer != 0) {", "if (0) {"),
    ("the clocks not asked for", BLOCK, "on ? gate_found[i] | QCH_REQ : gate_found[i]", "gate_found[i]"),
    ("the slot's bytes not checked", BLOCK, "if (memcmp(want, have, sizeof(have)) != 0) {", "if (0) {"),
    ("the last owner's pixels over the picture", DECODER, "\tb2l_mfc_out(h.frame.memory, h.frame.bytes);\n\te = mfc_session_frame", "\te = mfc_session_frame"),
    ("a picture the CPU does not see", DECODER, "\t\tb2l_mfc_out(h.frame.memory, h.frame.bytes);\n\t\tif (e == 0) {", "\t\tif (e == 0) {"),
    ("a frame's place never empty again", DECODER, "\tregion_take(h->region, h->frame.bytes);\n", ""),
    ("the stream left in the CPU's cache", DECODER, "\tb2l_mfc_out(stream_at(), bytes + MFC_STREAM_PAD);\n", ""),
    ("no mark before the first touch", DECODER, "\t\tint e = mark_write(B2L_MFC_MARK_TRYING);\n", "\t\tint e = 0;\n"),
    ("frames of a dead block given back", DECODER, "if ((slot_has & (1u << i)) && !dead) {", "if (slot_has & (1u << i)) {"),
]
FLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-builtin-macro-redefined", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all", "-DARM64_BOARD_CONFIG_B2L=1"]


def run(tmp, texts, quiet):
    for name, text in texts.items():
        text = re.sub(r"^#include <.*>\n", "", text, flags=re.M).replace('#include "mfc/', '#include "')
        (tmp / f"{name}.c").write_text('#include "fakekernel.h"\n' + text, encoding="utf-8", newline="\n")
    exe = tmp / "driver_test"
    subprocess.run(["cc", *FLAGS, "-I", str(tmp), "-I", str(TESTS), "-I", str(DEV / "mfc"), str(TESTS / "driver_test.c"), str(tmp / "block.c"),
                    str(tmp / "decoder.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=quiet).returncode


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "sys").mkdir()
    (tmp / "sys/ioccom.h").write_text("#undef _IO\n#undef _IOWR\n#define _IO(g, n) (0x20000000u | (uint32_t)(g) << 8 | (n))\n"
                                      "#define _IOWR(g, n, t) (0xc0000000u | (uint32_t)sizeof(t) << 16 | (uint32_t)(g) << 8 | (n))\n")
    if run(tmp, {"block": block, "decoder": decoder}, False) != 0:
        sys.exit("the video driver's test failed")
    for what, where, old, new in MUTANTS:
        texts = {"block": block, "decoder": decoder}
        texts[where] = swap(texts[where], [(old, new)])
        assert run(tmp, texts, True) != 0, f"not caught: {what}"
print(f"video driver: whole against a made-up phone, and {len(MUTANTS)} variants broken on purpose caught: PASS")
