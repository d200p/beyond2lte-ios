#!/usr/bin/env python3
"""What the video block is asked to take and how fast it is to run (bsd/dev/mfc/hakios.mfc_stream.h's limits of round 177, b2l_mfc_rate.h):
real parameter sets of 1080p, 1440p and 4K, eight bits and ten, against what they must cost; then the two headers broken on purpose."""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
MFC = ROOT / "xnu-overlay/bsd/dev/mfc"
HEADERS = {n: (MFC / n).read_text(encoding="utf-8") for n in ("hakios.mfc_stream.h", "b2l_mfc_rate.h")}
MUTANTS = [
    ("ten bits taken whatever the driver says", "hakios.mfc_stream.h", "!(most->wide && s->codec", "!(s->codec"),
    ("H.264 of ten bits taken", "hakios.mfc_stream.h", "most->wide && s->codec == MFC_STREAM_HEVC && ", "most->wide && "),
    ("a ten-bit frame counted as one of eight", "hakios.mfc_stream.h", "return (plane0 + plane1) << (mfc_stream_wide(s) ? 1 : 0);", "return plane0 + plane1;"),
    ("a 4K stream buffer of a whole raw picture", "hakios.mfc_stream.h", "raw > MFC_STREAM_LARGE * 3ull / 2 ? raw / 2 : raw", "raw"),
    ("a 1080p one of half", "hakios.mfc_stream.h", "raw > MFC_STREAM_LARGE * 3ull / 2 ? raw / 2 : raw", "raw / 2"),
    ("more frames than there are places", "hakios.mfc_stream.h", "(most->places != 0 && mfc_session_frames(s) * mfc_stream_places(s, most->place_bytes) > most->places)", "0"),
    ("frames kept for the player beyond the memory", "hakios.mfc_stream.h", "if (frames_ram < least || many > few + (frames_ram - least) / each) {", "if (0) {"),
    ("twenty 4K frames kept", "hakios.mfc_stream.h", "uint64_t many = MFC_CLIENT_RECENT_BYTES / each;", "uint64_t many = 20;"),
    ("ten bits as quick as eight", "b2l_mfc_rate.h", "blocks = blocks * 4 / 3;", ";"),
    ("encoding as quick as decoding", "b2l_mfc_rate.h", "blocks *= 2;", ";"),
    ("a film of unknown speed taken for a slow one", "b2l_mfc_rate.h", "picture > 16384 ? 60 : 30", "30"),
    ("the bits not looked at", "b2l_mfc_rate.h", "l->bits > B2L_MFC_BITS_MOST * khz / B2L_MFC_KHZ_MOST", "0"),
    ("the driver's own time forgotten", "b2l_mfc_rate.h", "picture * fps * 1000000 / (1000000 - own)", "picture * fps + 0 * own"),
]


def run(tmp, texts, quiet):
    for name, text in texts.items():
        (tmp / name).write_text(text, encoding="utf-8", newline="\n")
    exe = tmp / "rate_test"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-value", "-Wno-unused-parameter", "-Wno-unused-but-set-variable",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", str(tmp), str(ROOT / "tests/mfc/rate_test.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=quiet).returncode


with tempfile.TemporaryDirectory() as tmp:
    if run(Path(tmp), HEADERS, False) != 0:
        sys.exit("the block's limits and its clock: the test failed")
    for what, where, old, new in MUTANTS:
        assert HEADERS[where].count(old) == 1, (what, HEADERS[where].count(old))
        if run(Path(tmp), {**HEADERS, where: HEADERS[where].replace(old, new)}, True) == 0:
            sys.exit(f"not caught: {what}")
print(f"the video block's limits and its clock, and {len(MUTANTS)} variants broken on purpose caught: PASS")
