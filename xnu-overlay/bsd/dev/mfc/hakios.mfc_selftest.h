// SPDX-License-Identifier: MIT-0
/*
 * drivers/media/mfc/hakios.mfc_selftest.h: the streams the Exynos video codec block's drivers decode to test themselves
 * and the block before anything of a client's goes to it: one for each codec they take. Shared by the 16.5 line's
 * driver (hakios.exynos_mfc.c: H.264), the iOS 27 line's (the fork's bsd/dev/starlte_mfc_dec.c: both) and the host test
 * (tools/mfc-stream-test.sh, which checks the tables below against the bytes).
 *
 * Each stream: six frames of 176 x 144, 8-bit 4:2:0, ffmpeg's own test pattern (testsrc2), no B pictures, one slice a
 * picture, the parameter sets once at the start:
 *   H.264  baseline, x264            hakios.exynos_mfc_test.h  (decoded right on phones on both lines)
 *   HEVC   Main, x265 (16x16 CTUs)   hakios.mfc_hevc_test.h    (NOT decoded on a phone yet)
 * `units` are the offsets of the access units (the first is 0 and has the parameter sets; one more entry: the stream's
 * size); `crc` is each frame's CRC-32 as ffmpeg decodes it: over the rows of luma, then the rows of interleaved chroma.
 * tools/mfc-selftest-stream.py makes such a stream and prints both tables. H.264's offsets are those the 16.5 driver
 * has always used: one byte after the start code's leading zero byte, which is left at the end of the unit before.
 *
 * S10 port, round 177: a third stream, HEVC of ten bits a sample (b2l_mfc_hevc10_test.h, not Scion's), of the same size and length.
 */
#ifndef HAKIOS_MFC_SELFTEST_H
#define HAKIOS_MFC_SELFTEST_H

#include <stdint.h>

#define MFC_SELFTEST_FRAMES     6u
#define MFC_SELFTEST_WIDTH      176u
#define MFC_SELFTEST_HEIGHT     144u

static const uint8_t mfc_selftest_h264[] = {
#include "hakios.exynos_mfc_test.h"
};
static const uint32_t mfc_selftest_h264_units[MFC_SELFTEST_FRAMES + 1] = { 0, 2629, 3245, 4002, 4640, 5258, sizeof(mfc_selftest_h264) };
static const uint32_t mfc_selftest_h264_crc[MFC_SELFTEST_FRAMES] = { 0xd1ffb670, 0xc0a84809, 0x4c045182, 0xbbd7939f, 0x82230b84, 0xcd52fb70 };

static const uint8_t mfc_selftest_hevc[] = {
#include "hakios.mfc_hevc_test.h"
};
static const uint32_t mfc_selftest_hevc_units[MFC_SELFTEST_FRAMES + 1] = { 0, 1895, 2375, 2992, 3461, 3997, sizeof(mfc_selftest_hevc) };
static const uint32_t mfc_selftest_hevc_crc[MFC_SELFTEST_FRAMES] = { 0x9312274d, 0xa17b91bb, 0x4b061988, 0x9c853e8d, 0xd08feb97, 0x08348a73 };

static const uint8_t mfc_selftest_hevc10[] = {
#include "b2l_mfc_hevc10_test.h"
};
static const uint32_t mfc_selftest_hevc10_units[MFC_SELFTEST_FRAMES + 1] = { 0, 956, 1286, 1634, 2013, 2420, sizeof(mfc_selftest_hevc10) };
static const uint32_t mfc_selftest_hevc10_crc[MFC_SELFTEST_FRAMES] = { 0xcfbf48c6, 0x693e867c, 0x7c97afec, 0x29c756b7, 0x2baf0915, 0x9674bf99 };

struct mfc_selftest {
	const char *name;
	const uint8_t *stream;
	const uint32_t *units;          /* MFC_SELFTEST_FRAMES + 1 */
	const uint32_t *crc;            /* MFC_SELFTEST_FRAMES */
};

#define MFC_SELFTESTS           3u
#define MFC_SELFTEST_HEVC10     2u

/* codec: 0 H.264, 1 HEVC (hakios.mfc_stream.h's MFC_STREAM_H264, MFC_STREAM_HEVC), 2 HEVC of ten bits a sample */
static inline struct mfc_selftest
mfc_selftest_of(uint32_t codec)
{
	const struct mfc_selftest h264 = { "H.264", mfc_selftest_h264, mfc_selftest_h264_units, mfc_selftest_h264_crc };
	const struct mfc_selftest hevc = { "HEVC", mfc_selftest_hevc, mfc_selftest_hevc_units, mfc_selftest_hevc_crc };

	const struct mfc_selftest hevc10 = { "HEVC 10-bit", mfc_selftest_hevc10, mfc_selftest_hevc10_units, mfc_selftest_hevc10_crc };

	return codec == MFC_SELFTEST_HEVC10 ? hevc10 : codec == 1 ? hevc : h264;
}

/*
 * The parameter sets at the start of a test stream: the bytes before the first NAL unit that is not one (H.264: SPS 7,
 * PPS 8; HEVC: VPS 32, SPS 33, PPS 34). 0: none found, which is a build error.
 */
static inline uint32_t
mfc_selftest_header_bytes(uint32_t codec)
{
	const struct mfc_selftest t = mfc_selftest_of(codec);

	for (uint32_t i = 0; i + 4 < t.units[1]; i++) {
		if (t.stream[i] == 0 && t.stream[i + 1] == 0 && t.stream[i + 2] == 1) {
			const uint32_t type = codec != 0 ? (t.stream[i + 3] >> 1) & 0x3f : t.stream[i + 3] & 0x1f;

			if (codec != 0 ? type < 32 || type > 34 : type != 7 && type != 8) {
				return i > 0 && t.stream[i - 1] == 0 ? i - 1 : i;
			}
		}
	}
	return 0;
}

#endif /* HAKIOS_MFC_SELFTEST_H */
