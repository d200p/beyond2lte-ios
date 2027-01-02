#!/usr/bin/env python3
"""The video codec block's driver, its three files whole, against a made-up phone (tests/mfc/driver_test.c says what is made
up, tests/mfc/encoder_test.h what of it encodes).

The files are compiled as they are, but for the kernel's headers (tests/mfc/fakekernel.h in their place) and the five
places where they speak to the hardware: reading and writing a register (twice), writing a cache line back, the monitor's
call. Then the driver is broken on purpose, one line at a time: each broken one has to fail.
"""
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import os, re, shutil, subprocess, sys, tempfile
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
	memset(wanted, 0, sizeof(wanted)); rate_now = rate_changes = 0; worked_at = 0;
	regs = pmu = cmu_top = cmu_mfc = sysreg = mmu[0] = mmu[1] = NULL; gates_known = translating = kept_known = top_known = reachable = false; starts = 0;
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
	memset(&B, 0, sizeof(B)); memset(&S, 0, sizeof(S)); block_state = BLOCK_OFF; memset(codec_state, 0, sizeof(codec_state));
	memset(codec_rows, 0, sizeof(codec_rows)); recent_most = 20; dead = opened = hevc_off = false; memset(slot_frame, 0, sizeof(slot_frame)); slot_has = 0; regions = 0;
	elsewhere = sessions_said = frames_total = users = alone = 0; offered = asleep = stays = woken = false;
}
"""
encoder = (DEV / "b2l_mfc_enc.c").read_text(encoding="utf-8") + """
void test_reset_encoder(void);
void test_reset_encoder(void) { memset(places, 0, sizeof(places)); tested = UNTESTED; testing = false; sessions_said = 0; memset(&beside, 0, sizeof(beside)); memset(hevc_tested, 0, sizeof(hevc_tested)); hevc_testing = false; }
"""
BLOCK, DECODER, ENCODER = "block", "decoder", "encoder"
MUTANTS = [
    ("the tables' changes left in the CPU's cache", BLOCK, "\t\t\tb2l_mfc_out((const void *)((uintptr_t)word", "\t\t\tif (0) b2l_mfc_out((const void *)((uintptr_t)word"),
    ("the SysMMUs not told of changes", BLOCK, "\t\twr(mmu[i], B2L_SYSMMU_FLUSH_ALL, 1);\n", ""),
    ("a SysMMU not looked at again", BLOCK, "if (rd(mmu[i], B2L_SYSMMU_CTRL) != B2L_SYSMMU_ON || ", "if ("),
    ("the monitor's answer not looked at", BLOCK, "if ((uint32_t)answer != 0) {", "if (0) {"),
    ("the clocks not asked for", BLOCK, "on ? gate_found[i] | QCH_REQ : gate_found[i]", "gate_found[i]"),
    ("the power gone and nobody told the monitor", BLOCK, "answer = (uint32_t)monitor(MONITOR_DOMAIN, 0, MONITOR_MFC, MONITOR_GROUP);", "answer = 0;"),
    ("the power gone under a processor that runs", BLOCK, "\t\twr(regs, RISC_ON, 0);\n\t\tdelay(100);\n", ""),
    ("the power gone and the SysMMUs open", BLOCK, "\t\tdelay(100);\n\t\tb2l_mfc_shut();\n", ""),
    ("the monitor's no to the power's end not heard", BLOCK, "\tif (answer == 0) {\n", "\tif (1) {\n"),
    ("what the domain forgets not put back", BLOCK, "\t\twr(cmu_mfc, kept_at[i], kept[i]);\n", ""),
    ("SYSREG's word not put back", BLOCK, "\t\twr(sysreg, SYSREG_MFC_DRCG, kept[KEPT_CMU]);\n", ""),
    ("the last firmware's notes left there", BLOCK, "\t\tbzero(window, MFC_FW_ROOM + MFC_FW_DEV_CONTEXT);\n", ""),
    ("the rate never asked for", BLOCK, "\t(void)b2l_rate_video(true); ", "\t"),
    ("its voltage left up without power", BLOCK, "\t\t\t(void)b2l_rate_video(false);\n", ""),
    ("the first gates forgotten", BLOCK, "\t\t\twr(cmu_top, TOP_GATE_MFC, top_found[0]);\n", ""),
    ("a register of a domain that is off", BLOCK, "\treachable = false;\n\tanswer", "\tanswer"),
    ("no power for whoever has it", DECODER, "\t} else if (users != 0) {\n\t\talone = 0;\n", "\t} else if (0) {\n"),
    ("off at the first look", DECODER, "} else if (++alone >= 2) {", "} else if (++alone >= 1) {"),
    ("not started again", DECODER, "asleep && (block_state == BLOCK_FIRMWARE", "0 && (block_state == BLOCK_FIRMWARE"),
    ("no mark before it comes back", DECODER, "if (first && mark_write(B2L_MFC_MARK_TRYING) != 0) {", "if (0) {"),
    ("a mark at every film", DECODER, "\t\t\twoken = true;\n", ""),
    ("asked again though it does not go off", DECODER, "\t\tstays = !asleep;\n", ""),
    ("the slot's bytes not checked", BLOCK, "if (memcmp(want, have, sizeof(have)) != 0) {", "if (0) {"),
    ("the last owner's pixels over the picture", DECODER, "\tb2l_mfc_out(h.frame.memory, h.frame.bytes);\n\tif (!drain) {\n\t\tload_follow", "\tif (!drain) {\n\t\tload_follow"),
    ("a picture the CPU does not see", DECODER, "\t\tb2l_mfc_out(h.frame.memory, h.frame.bytes);\n\t\tif (e == 0) {", "\t\tif (e == 0) {"),
    ("ten bits without their test", DECODER, "if (o->verdict == MFC_TAKE && test == MFC_SELFTEST_HEVC10) {", "if (0) {"),
    ("ten bits in frames of eight", DECODER, "S.wide ? f->format != FORMAT_X420 && f->format != FORMAT_XF20 : ", ""),
    ("a large frame in one place", DECODER, "\tregions &= ~region_bits(region, bytes);\n", "\tregions &= ~(1ull << region);\n"),
    ("the next frame over a large one", DECODER, "\t\t\tregions |= region_bits(i, bytes);\n", "\t\t\tregions |= 1ull << i;\n"),
    ("the clock left up after a large film", DECODER, "\tb2l_mfc_wants(0, 0);\n", ""),
    ("the clock not told the film's pictures a second", DECODER, "\tload.fps = fps != 0 ? fps : load.fps;\n", ""),
    ("a film that stands still at the highest voltage", DECODER, "\t\tb2l_mfc_paused();\n", ""),
    ("no clock after the pause", BLOCK, "\tif (rate_now == 0) {\n\t\trate_follow(); ", "\tif (0) {\n\t\trate_follow(); "),
    ("ten bits though switched off", DECODER, "\tmost.wide = ten != 0;\n", "\tmost.wide = true;\n"),
    ("a frame's place never empty again", DECODER, "\tregion_take(h->region, h->frame.bytes);\n", ""),
    ("the stream left in the CPU's cache", DECODER, "\tb2l_mfc_out(stream_at(), bytes + MFC_STREAM_PAD);\n", ""),
    ("no mark before the first touch", DECODER, "\t\tint e = mark_write(B2L_MFC_MARK_TRYING);\n", "\t\tint e = 0;\n"),
    ("frames of a dead block given back", DECODER, "if ((slot_has & (1u << i)) && !dead) {", "if (slot_has & (1u << i)) {"),
    ("the clocks stopped under the other client", DECODER, "if (--users == 0 && !dead) {", "if (--users >= 0 && !dead) {".replace(">= 0", "+ 1 != 0")),
    ("the page after a picture left there", BLOCK, "\tif (!there) {\n\t\ttake(at, B2L_SYSMMU_PAGE);\n", "\tif (!there) {\n"),
    ("HEVC without its test", ENCODER, "test = hevc_testing = true;", "hevc_tested[which] = RIGHT;"),
    ("HEVC tried while a car's picture is encoded", ENCODER, "if (places[i].open && for_a_car(&places[i])) {", "if (0) {"),
    ("HEVC tried over the other client's place", ENCODER, "e = self_test(true, ten, p, &beside);", "e = self_test(true, ten, &places[0], &places[1]);"),
    ("a car's picture asks for a clock", ENCODER, "\tif (!for_a_car(p)) {\n\t\tb2l_mfc_worked();", "\tif (1) {\n\t\tb2l_mfc_wants(1 + place_no(p), 400000);\n\t\tb2l_mfc_worked();"),
    ("a large film's clock never given back", ENCODER, "\t\tb2l_mfc_wants(1 + place_no(p), 0);\n", ""),
    ("HEVC that is wrong let through", ENCODER, "hevc_tested[which] = e == 0 ? RIGHT : WRONG;", "hevc_tested[which] = RIGHT;"),
    ("ten bits known by eight's test", ENCODER, "return o->profile == B2L_MFC_ENC_HEVC ? MAIN : o->profile == B2L_MFC_ENC_HEVC10 ? MAIN10 : HEVCS;", "return o->profile == B2L_MFC_ENC_HEVC || o->profile == B2L_MFC_ENC_HEVC10 ? MAIN : HEVCS;"),
    ("ten bits tested as eight", ENCODER, "e = self_test(true, ten, p, &beside);", "e = self_test(true, false, p, &beside);"),
    ("a header of eight bits let through as ten", ENCODER, "|| mfc_stream_wide(&probe) != ten) {", ") {"),
    ("ten bits looked at as eight", ENCODER, "(ten ? wrong_by_ten : wrong_by)", "(ten && n > 9 ? wrong_by_ten : wrong_by)"),
    ("a picture of eight bits read as ten", ENCODER, "ten ? f->format != FORMAT_X420 && f->format != FORMAT_XF20 : ", ""),
    ("half of a sample after the last one", ENCODER, "s->height, rows, bytes);", "s->height, rows, 1);"),
    ("ten bits though they are switched off", ENCODER, "hevc == 0 || ten == 0 ? WRONG : UNTESTED;", "hevc == 0 ? WRONG : UNTESTED;"),
    ("no page after a picture", ENCODER, "\t(void)b2l_mfc_tail((uint32_t)region, f.bytes, true);\n", ""),
    ("a picture left in the CPU's cache", ENCODER, "\tb2l_mfc_out(f.memory, f.bytes);", "\t//"),
    ("the stream read from the CPU's cache", ENCODER, "\tb2l_mfc_out(stream, r.bytes);           /* the block", "\t/* the block"),
    ("the firmware's notes not cleared in RAM", ENCODER, "\tb2l_mfc_out(*seen, bytes);", "\t//"),
    ("no mark around the first try", ENCODER, "if (test && !b2l_try_begin(MARK)) {", "if (0) {"),
    ("tested at every open", ENCODER, "test = testing = tested == UNTESTED;", "test = testing = true;"),
    ("a wrong picture let through", ENCODER, "right += wrong <= TEST_ERROR_MAX;", "right++;"),
    ("a key picture that did not come let through", ENCODER, "if (kind != (key ? 5u : 1u) || ", "if ("),
    ("a surface kept after its picture", ENCODER, "\tb2l_mfc_frame_done(f.hold);\n\tif (e != 0) {", "\tif (e != 0) {"),
    ("a surface left where the block reads", ENCODER, "\t\tb2l_mfc_region_take((uint32_t)region, f.bytes);\n", ""),
    ("a dead block's memory given back", ENCODER, "\tif (!b2l_mfc_is_dead()) {\n\t\tif (p->codec != NULL) {", "\tif (1) {\n\t\tif (p->codec != NULL) {"),
    ("planes a row short", ENCODER, "f->y_room < (uint64_t)f->y_stride * (height - 1) + row ||", ""),
    ("rows of the other plane read as luma", ENCODER, "f->y_room >= (uint64_t)f->y_stride * rows && ", ""),
    ("no last row under a copy", ENCODER, "memcpy(to, to - to_stride, across);", ";"),
    ("a copy left in the CPU's cache", ENCODER, "\tb2l_mfc_out(p->copy_at, ", "\t(void)("),
    ("a copy never given back", ENCODER, "\t\tif (p->copy != NULL) {\n\t\t\tb2l_mfc_region_take", "\t\tif (0) {\n\t\t\tb2l_mfc_region_take"),
]
FLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-builtin-macro-redefined", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all", "-DARM64_BOARD_CONFIG_B2L=1"]


def run(tmp, texts, quiet):
    for name, text in texts.items():
        text = re.sub(r"^#include <.*>\n", "", text, flags=re.M).replace('#include "mfc/', '#include "').replace('#include "b2l_try.h"', '#include "../b2l_try.h"')
        (tmp / f"{name}.c").write_text('#include "fakekernel.h"\n' + text, encoding="utf-8", newline="\n")
    exe = tmp / "driver_test"
    subprocess.run(["cc", *FLAGS, "-I", str(tmp), "-I", str(TESTS), "-I", str(DEV / "mfc"), str(TESTS / "driver_test.c"), str(tmp / "block.c"),
                    str(tmp / "decoder.c"), str(tmp / "encoder.c"), "-o", str(exe)], check=True)
    try:
        return subprocess.run([str(exe)], capture_output=quiet, timeout=90 if quiet else 600).returncode
    except subprocess.TimeoutExpired:           # a broken one may wait for ever for what it broke: that is noticed too (the whole one takes seconds)
        return 1


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "sys").mkdir()
    (tmp / "sys/ioccom.h").write_text("#undef _IO\n#undef _IOWR\n#define _IO(g, n) (0x20000000u | (uint32_t)(g) << 8 | (n))\n"
                                      "#define _IOWR(g, n, t) (0xc0000000u | (uint32_t)sizeof(t) << 16 | (uint32_t)(g) << 8 | (n))\n")
    if run(tmp, {"block": block, "decoder": decoder, "encoder": encoder}, False) != 0:
        sys.exit("the video driver's test failed")

    def broken(n):
        what, where, old, new = MUTANTS[n]
        texts = {"block": block, "decoder": decoder, "encoder": encoder}
        texts[where] = swap(texts[where], [(old, new)])
        place = tmp / f"m{n}"
        shutil.copytree(tmp / "sys", place / "sys")
        return None if run(place, texts, True) != 0 else what
    # "n/of" (or B2L_MFC_PART): one variant in so many (on GitHub's Macs all of them did not end in a quarter of an hour, builds 168 and 169)
    part, parts = (int(x) for x in (sys.argv[1:] or [os.environ.get("B2L_MFC_PART", "1/1")])[0].split("/"))
    assert 1 <= part <= parts
    some = range(part - 1, len(MUTANTS), parts)
    with ThreadPoolExecutor(max_workers=4) as pool:         # each in a folder of its own: they do not depend on each other
        missed = [what for what in pool.map(broken, some) if what is not None]
    assert not missed, f"not caught: {missed}"
print(f"video driver: whole against a made-up phone, and {len(some)} variants of {len(MUTANTS)} broken on purpose caught: PASS")
