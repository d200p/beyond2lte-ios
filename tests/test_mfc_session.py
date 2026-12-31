#!/usr/bin/env python3
"""A decode session with the video codec block's firmware (bsd/dev/mfc/hakios.mfc_session.h) against Scion's model of it.

The test and the model are Scion's (tests/mfc, MIT-0; what the model is, and is not, is at the top of
mfc_session_test.c), run here with rows of 16 bytes as theirs and of 64 as this phone needs them. Then the header is
broken on purpose, one rule at a time: each broken one has to fail. Scion's own script breaks it in 60 ways; here are
the ones this port changed or leans on most.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
HEADERS = ROOT / "xnu-overlay/bsd/dev/mfc"
TESTS = ROOT / "tests/mfc"
session = (HEADERS / "hakios.mfc_session.h").read_text(encoding="utf-8")
for name in ("hakios.mfc_session.h", "hakios.mfc_stream.h", "hakios.mfc_check.h", "hakios.mfc_fw.h", "hakios.mfc_dev.h", "hakios.mfc_nal.h",
             "hakios.mfc_selftest.h", "hakios.exynos_mfc_test.h", "hakios.mfc_hevc_test.h"):
    assert "SPDX-License-Identifier: MIT-0" in (HEADERS / name).read_text(encoding="utf-8")[:200], name
MUTANTS = [
    ("rows always of 16", "s->row_align != 0 ? s->row_align : 16u", "16u"),
    ("the firmware told of rows of 16", "io->wr(io->ctx, MFC_R_D_FIRST_STRIDE, s->stride);", "io->wr(io->ctx, MFC_R_D_FIRST_STRIDE, (s->width + 15) & ~15u);"),
    ("least sizes of rows of 16 kept for longer ones (854x480)", "return (uint32_t)(((uint64_t)least * stride + own - 1) / own);", "return (void)own, (void)stride, least;"),
    ("rows of any length", "if (align < 16 || align > 256 || (align & (align - 1)) != 0) {", "if (align < 16 || align > 256) {"),
    ("frames the block holds offered for the next picture", "io->wr(io->ctx, MFC_R_D_AVAILABLE_LOWER, 1u << slot);",
     "io->wr(io->ctx, MFC_R_D_AVAILABLE_LOWER, s->used | (1u << slot));"),
    ("codec buffers that do not fit taken", "if (codec_bytes > mfc_session_room_left(s)) {", "if (0) {"),
    ("a held frame given again", "\t\t\treturn EBUSY;\n", "\t\t\tbreak;\n"),
    ("a picture shown from another picture's memory goes out", "\t\t    r->shown_tag != s->slot_tag[at];", "\t\t    false;"),
    ("a size change not noticed", "\tif ((status >> 4) & 3) {", "\tif (0) {"),
    ("ten bits asked for as eight and two", "#define MFC_PIXELS_P010         (1u << 4)", "#define MFC_PIXELS_P010         (1u << 1)"),
    ("rows of ten bits as long as of eight", "s->wide ? 2 * (uint32_t)MFC_ROUND_UP(s->width, 16) : s->width;", "s->width;"),
    ("the firmware not asked how many bits it sees", "if (s->wide && MFC_PROFILE_DEPTHS(", "if (0 && MFC_PROFILE_DEPTHS("),
    ("decoding order: the wrong option bit", "#define MFC_DEC_OPTION_DELAY    (1u << 3)", "#define MFC_DEC_OPTION_DELAY    (1u << 4)"),
]


def run(headers, tmp, quiet, *more):
    exe = tmp / "mfc_session_test"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    *more, "-I", str(headers), "-I", str(TESTS), str(TESTS / "mfc_session_test.c"), str(TESTS / "mfc-session/model.c"),
                    str(TESTS / "mfc-session/frames.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=quiet).returncode


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    if run(HEADERS, tmp, False) != 0:
        sys.exit("the session's test failed")

    def missed(number):
        what, old, new = MUTANTS[number]
        assert session.count(old) == 1, (what, session.count(old))
        broken = tmp / f"b{number}"
        broken.mkdir()
        for name in ("hakios.mfc_stream.h", "hakios.mfc_check.h"):
            (broken / name).write_bytes((HEADERS / name).read_bytes())
        (broken / "hakios.mfc_session.h").write_text(session.replace(old, new), encoding="utf-8", newline="\n")
        return what if run(broken, broken, True, "-DTEST_STOP_AT_FIRST") == 0 else None

    # Side by side, and each only as far as its first failure: one after the other and whole, they took 767 s of
    # round 145's build.
    with ThreadPoolExecutor(max(2, min(4, os.cpu_count() or 2))) as pool:
        left = [what for what in pool.map(missed, range(len(MUTANTS))) if what]
    assert not left, f"not caught: {left}"
print(f"video session: rows of 16 and of 64, and {len(MUTANTS)} variants broken on purpose caught: PASS")
