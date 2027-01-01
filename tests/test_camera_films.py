#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Films in HDR, what goes with them (userspace/camera27/camera_films.h): whether the processor keeps up, and the photographs taken meanwhile.

The measure of the first five seconds: said once, one slow picture does not decide it, the first ones do not count. A photograph's colours made over
from sRGB into what the graph wants: each against the sums done the long way, in eight and in ten bits, in its own place too; white, black, greys
and sizes that are not even. Then that the table, the profile, the stream and the Camera app speak of the same format.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from test_camera_isp import FAKES  # noqa: E402
CAMERA = ROOT / "userspace/camera27"
TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "camera_films.h"
#define fabs(a) __builtin_fabs(a)
#define sqrt(a) __builtin_sqrt(a)
static double power(double a, double b) { return a <= 0 ? 0 : t_exp(t_log(a) * b); }

static void gate_checks(void) {
	struct gate g = { 0, 0 }; uint32_t mean = 0; int said = 0, when = 0;
	for (int i = 1; i <= 1000; i++) { const int r = gate_passed(&g, i <= 15 ? 90000 : i == 60 ? 200000 : 20000, &mean); if (r) { assert(r == 1); said++; when = i; } }
	assert(said == 1 && when == 165 && mean == 21200);              /* waking up and one that was late: still good */
	memset(&g, 0, sizeof g); said = 0; for (int i = 1; i <= 1000; i++) { const int r = gate_passed(&g, 28001, &mean); if (r) { assert(r == 2 && mean == 28001); said++; } } assert(said == 1);
	memset(&g, 0, sizeof g); said = 0; for (int i = 1; i <= 165; i++) said += gate_passed(&g, 28000, &mean); assert(said == 1);
	assert(GATE_MOST_US < 1000000 / 30 * 0.9);
}

static double lin(double v) { return v <= 0.04045 ? v / 12.92 : power((v + 0.055) / 1.055, 2.4); }
static double clip(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static double hlg(double l) { const double e = power(l * 0.203, 1 / 1.2); return e <= 1 / 12.0 ? sqrt(3 * e) : 0.17883277 * log(12 * e - 0.28466892) + 0.55991073; }
static double gam(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * power(l, 1 / 2.4) - 0.055; }
/* (the matrices' inverses, from the standards' primaries, by themselves: what comes out is taken back to sRGB) */
static void back(const double o[3], bool p3, double out[3]) {
	static const double from[2][3][3] = { { { 1.6605, -0.5876, -0.0728 }, { -0.1246, 1.1329, -0.0083 }, { -0.0182, -0.1006, 1.1187 } }, { { 1.2249, -0.2247, 0 }, { -0.0420, 1.0419, 0 }, { -0.0197, -0.0786, 1.0979 } } };
	for (int c = 0; c < 3; c++) out[c] = from[p3][c][0] * o[0] + from[p3][c][1] * o[1] + from[p3][c][2] * o[2];
}

static void one(struct still_colours *s, int which, bool ten, int r, int g, int b) {
	const double y = 0.299 * r + 0.587 * g + 0.114 * b; const int Y = (int)(y + 0.5), U = (int)(128 + (b - y) / 1.772 + 0.5), V = (int)(128 + (r - y) / 1.402 + 0.5);
	uint8_t a[2] = { (uint8_t)Y, (uint8_t)Y }, uv[2] = { (uint8_t)(U > 255 ? 255 : U), (uint8_t)(V > 255 ? 255 : V) }; uint16_t o0[2], o1[2], ouv[2]; uint8_t p0[2], p1[2], puv[2];
	double got[3], rgb[3], light[3], was[3], want[3];
	still_colours_rows(s, a, a, uv, ten ? (void *)o0 : p0, ten ? (void *)o1 : p1, ten ? (void *)ouv : puv, 2, ten);
	if (ten) { assert(o0[0] == o0[1] && o1[0] == o0[0] && !(o0[0] & 63) && !(ouv[0] & 63) && !(ouv[1] & 63)); got[0] = (o0[0] >> 6) / 1023.0; got[1] = ((ouv[0] >> 6) - 512) / 1023.0; got[2] = ((ouv[1] >> 6) - 512) / 1023.0; }
	else { assert(p0[0] == p0[1] && p1[0] == p0[0]); got[0] = p0[0] / 255.0; got[1] = (puv[0] - 128) / 255.0; got[2] = (puv[1] - 128) / 255.0; }
	const double kr = which == 6 ? 0.2627 : which == 5 ? 0.2126 : 0.299, kb = which == 6 ? 0.0593 : which == 5 ? 0.0722 : 0.114;
	rgb[0] = clip(got[0] + 2 * (1 - kr) * got[2]); rgb[2] = clip(got[0] + 2 * (1 - kb) * got[1]); rgb[1] = clip((got[0] - kr * rgb[0] - kb * rgb[2]) / (1 - kr - kb));
	/* the same light as the photograph's own, taken back: each part within a step of eight bits and a half where it is drawn with that curve */
	was[0] = Y + 1.402 * (uv[1] - 128); was[1] = Y - 0.344136 * (uv[0] - 128) - 0.714136 * (uv[1] - 128); was[2] = Y + 1.772 * (uv[0] - 128);
	const bool p3 = which != 6 && which != 13; double to[3];
	static const double into[2][3][3] = { { { 0.6274, 0.3293, 0.0433 }, { 0.0691, 0.9195, 0.0114 }, { 0.0164, 0.0880, 0.8956 } }, { { 0.8225, 0.1775, 0 }, { 0.0332, 0.9668, 0 }, { 0.0171, 0.0724, 0.9105 } } };
	for (int c = 0; c < 3; c++) want[c] = lin(clip(((int)(was[c] + 300.5) - 300) / 255.0));              /* (as bytes: half a step near black is a lot of HLG) */
	for (int c = 0; c < 3; c++) { to[c] = into[p3][c][0] * want[0] + into[p3][c][1] * want[1] + into[p3][c][2] * want[2]; light[c] = which == 3 ? gam(to[c]) : hlg(to[c]); }
	for (int c = 0; c < 3; c++) assert(fabs(rgb[c] - light[c]) < (ten ? 0.006 : 0.014));
	double b3[3]; back(to, p3, b3); for (int c = 0; c < 3; c++) assert(fabs(b3[c] - want[c]) < 0.002);         /* the two sets of numbers are each other's inverse */
}

int main(void) {
	gate_checks();
	static struct still_colours s; static const int kinds[] = { 3, 5, 6, 7, 13 };
	assert(!still_colours_other(0) && !still_colours_other(1) && !still_colours_other(2) && !still_colours_other(4) && !still_colours_other(8) && !still_colours_other(-1));
	for (int k = 0; k < 5; k++) {
		assert(still_colours_other(kinds[k])); still_colours_make(&s, kinds[k]);
		for (int i = 1; i <= 4096; i++) assert(s.code[i] >= s.code[i - 1]);
		for (int ten = 0; ten < 2; ten++) for (int r = 0; r <= 255; r += 17) for (int g = 0; g <= 255; g += 17) for (int b = 0; b <= 255; b += 17) one(&s, kinds[k], ten, r, g, b);
		const uint8_t w[2] = { 255, 255 }, none[2] = { 0, 0 }, grey[2] = { 128, 128 }; uint16_t y0[2], y1[2], uv[2];
		still_colours_rows(&s, w, w, grey, y0, y1, uv, 2, true); assert(fabs((y0[0] >> 6) - (kinds[k] == 3 ? 1023.0 : 767.0)) <= 1 && fabs((uv[0] >> 6) - 512.0) <= 1 && fabs((uv[1] >> 6) - 512.0) <= 1);
		still_colours_rows(&s, none, none, grey, y0, y1, uv, 2, true); assert(y0[0] == 0 && uv[0] == 512 << 6 && uv[1] == 512 << 6);
		/* in its own place, an odd width, and nothing beyond */
		uint8_t a[40], b[40], c[40], oa[40], ob[40], oc[40];
		for (int i = 0; i < 40; i++) { a[i] = (uint8_t)(i * 6); b[i] = (uint8_t)(255 - i * 5); c[i] = (uint8_t)(100 + i); }
		memset(oa, 0xee, 40); memset(ob, 0xee, 40); memset(oc, 0xee, 40); still_colours_rows(&s, a, b, c, oa, ob, oc, 31, false); for (int i = 31; i < 40; i++) assert(oa[i] == 0xee && ob[i] == 0xee && (i == 31 || oc[i] == 0xee));
		uint16_t ta[40], tb[40], tc[40]; memset(ta, 0xee, 80); memset(tb, 0xee, 80); memset(tc, 0xee, 80); still_colours_rows(&s, a, b, c, ta, tb, tc, 31, true);
		for (int i = 31; i < 40; i++) assert(ta[i] == 0xeeee && tb[i] == 0xeeee && (i == 31 || tc[i] == 0xeeee));
		still_colours_rows(&s, a, b, c, a, b, c, 31, false); assert(!memcmp(a, oa, 31) && !memcmp(b, ob, 31) && !memcmp(c, oc, 32));
		still_colours_rows(&s, a, a, c, a, a, c, 31, false);            /* (the last of an odd number of rows) */
	}
	puts("measured once, and the photographs' colours are the same light in every kind"); return 0;
}
'''
BROKEN = [
    ("the first pictures counted", "if (++g->pictures <= GATE_FIRST) {", "if (++g->pictures <= 1) {"),
    ("said at every picture from then on", "if (g->pictures >= GATE_FIRST + GATE_COUNTED) {\n\t\treturn 0;", "if (g->pictures > GATE_FIRST + GATE_COUNTED) {\n\t\treturn 1;"),
    ("slow taken for quick", "? 1 : 2;", "? 2 : 1;"),
    ("P3's numbers for BT.2020", "s->m[i / 3][i % 3] = into[p3]", "s->m[i / 3][i % 3] = into[p3 ? 1 : 1]"),
    ("BT.601's brightness for all", "which == COLOURS_P3_HLG_709 ? 1 : which == COLOURS_2020_HLG ? 2 : 0", "0"),
    ("white at HLG's top", "powf(l * 0.203f, 1 / 1.2f)", "powf(l, 1 / 1.2f)"),
    ("the low bits filled", "(uint16_t)(out[k] << 6);", "(uint16_t)(out[k] << 6 | 1);"),
    ("past an odd width", "if (at < width && ten) {", "if (ten) {"),
]


def agree():
    """the four places that name the format"""
    read = {n: (CAMERA / n).read_text(encoding="utf-8") for n in ("camera_formats.c", "camera27.c", "camera_device.c", "camera_films.h", "camera_outputs.c", "camera_colour.c")}
    photo = set(re.findall(r'\{ (\d), "Photo \(cut profile\)", (\d+), (\d+), 30, false', read["camera_formats.c"]))
    hdr = set(re.findall(r'\{ (\d), "Video-HDR \(cut profile\)", (\d+), (\d+), FILMS_HDR_FPS, false, 0, 0, 0 \}', read["camera_formats.c"]))
    assert hdr == photo and len(hdr) == 4, (hdr, photo)
    assert int(re.search(r"#define FILMS_HDR_FPS\s+(\d+)", read["camera_films.h"]).group(1)) not in {int(n) for n in re.findall(r'", \d+, \d+, (\d+), (?:true|false)', read["camera_formats.c"])}
    profile = read["camera27.c"]
    piece = profile[profile.index("if ((hakios_camera_hdr() >>"):]
    piece = piece[:piece.index("CFRelease(hdr);")]
    for what in ('CFSTR("Video-HDR")', 'CFSTR("1080p30HDR")', 'CFSTR("MaxFrameRate"), FILMS_HDR_FPS', 'CFSTR("MaxFrameRateOverride"), 30', 'CFSTR("PixelFormatType"), 0x78343230', "1920", "1080", "steady_offered()"):
        assert what in piece, what
    device = read["camera_device.c"]
    for what in ("hakios_camera_numbers(films_spaces, ", "hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, true)", "hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, false)", "hakios_camera_refused(HAKIOS_CAMERA_TRY_HDR)",
                 'scion_boot_arg_number("cam_hdr_film", 1)', 'scion_boot_arg_number("b2l_mfc_enc_ten", 1)', "s->hdr_chosen ? s->colour_space : 0"):
        assert what in device, what
    # a graph without HDR is told what it always was
    assert "hakios_camera_still_colours = SRGB_601;" in read["camera_colour.c"] and read["camera_formats.c"].count("only_tenbit(f);") == 1
    assert ": 0x34323066 /* '420f' */;" in read["camera_outputs.c"]


if __name__ == "__main__":
    agree()
    header = (CAMERA / "camera_films.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "math.h").write_text(FAKES["math.h"])
        (tmp / "t.c").write_text(TEST, encoding="utf-8")

        def build(text):
            (tmp / "camera_films.h").write_text(text, encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fno-math-errno", "-fsanitize=address,undefined", "-I", str(tmp), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
            return subprocess.run([str(tmp / "t")], check=False, capture_output=True, text=True)

        whole = build(header)
        assert whole.returncode == 0, whole.stdout + whole.stderr
        print(whole.stdout, end="")
        for what, old, new in BROKEN:
            assert header.count(old) == 1, (what, header.count(old))
            assert build(header.replace(old, new)).returncode != 0, f"not caught: {what}"
        print(f"{len(BROKEN)} variants broken on purpose caught: PASS")
