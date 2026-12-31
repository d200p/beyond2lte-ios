#!/usr/bin/env python3
"""An H.264 session with the video block says the same words in the same order as before HEVC came into the encoder (round 177): CarPlay's
picture goes this way. Then an HEVC session's own words and levels; then the header broken on purpose."""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
MFC = ROOT / "xnu-overlay/bsd/dev/mfc"
HEADER = (MFC / "b2l_mfc_enc.h").read_text(encoding="utf-8")
MUTANTS = [
    ("HEVC's settings for H.264 too", "\tif (s->hevc) {\n\t\tmfc_enc_write_hevc(s, io);\n\t} else {", "\tmfc_enc_write_hevc(s, io);\n\tif (!s->hevc) {"),
    ("H.264's bits for HEVC", "\tif (!s->hevc) {\n\t\tio->wr(io->ctx, MFC_R_E_ASPECT_RATIO, 0);", "\tio->wr(io->ctx, MFC_R_E_H264_OPTIONS, 0);\n\tif (!s->hevc) {\n\t\tio->wr(io->ctx, MFC_R_E_ASPECT_RATIO, 0);"),
    ("two words of H.264's changed places", "\t\tio->wr(io->ctx, MFC_R_E_ASPECT_RATIO, 0);\n\t\tio->wr(io->ctx, MFC_R_E_EXTENDED_SAR, 0);\n",
     "\t\tio->wr(io->ctx, MFC_R_E_EXTENDED_SAR, 0);\n\t\tio->wr(io->ctx, MFC_R_E_ASPECT_RATIO, 0);\n"),
    ("HEVC's notes as large as H.264's", "set->hevc ? MFC_ENC_CONTEXT_HEVC : MFC_ENC_CONTEXT", "MFC_ENC_CONTEXT"),
    ("H.264's notes as small as HEVC's", "set->hevc ? MFC_ENC_CONTEXT_HEVC : MFC_ENC_CONTEXT", "MFC_ENC_CONTEXT_HEVC"),
    ("HEVC's motion counted as H.264's", "\tif (set->hevc) {        /* counted", "\tif (0) {        /* counted"),
    ("two references", "0x8050D211", "0x8050D215"),
    ("the high tier for every film", "for (*tier = 0; *tier < 2; ++*tier) {", "for (*tier = 1; *tier < 2; ++*tier) {"),
    ("a CRA picture no key", "type >= 16 && type <= 21 ? 5 : 1", "type >= 16 && type <= 20 ? 5 : 1"),
]


def run(tmp, text, quiet):
    (tmp / "b2l_mfc_enc.h").write_text(text, encoding="utf-8", newline="\n")
    exe = tmp / "enc_writes_test"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-variable", "-Wno-unused-function",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", str(tmp), "-I", str(MFC),
                    str(ROOT / "tests/mfc/enc_writes_test.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=quiet).returncode


with tempfile.TemporaryDirectory() as tmp:
    if run(Path(tmp), HEADER, False) != 0:
        sys.exit("the encoder's words: the test failed")
    for what, old, new in MUTANTS:
        assert HEADER.count(old) == 1, (what, HEADER.count(old))
        if run(Path(tmp), HEADER.replace(old, new), True) == 0:
            sys.exit(f"not caught: {what}")
print(f"the encoder's words: H.264's as before, HEVC's as they should be, and {len(MUTANTS)} variants broken on purpose caught: PASS")
