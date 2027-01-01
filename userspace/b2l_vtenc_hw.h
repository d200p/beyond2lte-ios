/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 151: pictures to the phone's video codec block (b2l-vtenc-hw.c), for the object in front of iOS's plain
 * H.264 encoder (b2l-vtenc-car.c), and since round 177 of its HEVC one. The parts without CoreFoundation are here, for
 * tests/test_vtenc_hw.py and tests/test_vtenc_hevc.py. */
#ifndef B2L_VTENC_HW_H
#define B2L_VTENC_HW_H
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CMTime.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct b2l_hw;

/* What the client asked for, as the plain encoder keeps it: *value one more reference, or NULL. 0: done. */
typedef int (*b2l_hw_property)(void *from, CFStringRef key, void *value);

/*
 * A session of the block for these pictures; `picture` is the first of them (a CVPixelBuffer), `ask` answers for the
 * client's settings. NULL: not for the block, `why` says it: the plain encoder takes them.
 */
struct b2l_hw *b2l_hw_open(void *session, int width, int height, void *picture, b2l_hw_property ask, void *from, char *why, size_t room)
    __attribute__((visibility("hidden")));
/* The same for HEVC (Main, and since round 179 Main 10 of pictures of ten bits): films. Whatever is a photograph, or asks for more, is iOS's
 * encoder's. */
struct b2l_hw *b2l_hw_open_hevc(void *session, int width, int height, void *picture, b2l_hw_property ask, void *from, char *why, size_t room)
    __attribute__((visibility("hidden")));
/*
 * A picture in, its bytes given to the session; `again`: a setting may have changed, they are read again. 0: done. B2L_HW_NOT: not taken, `why` says it: the caller closes this and
 * gives this picture and the next to the plain encoder. Anything else: VideoToolbox's error, the picture is lost.
 */
#define B2L_HW_NOT 1
int b2l_hw_frame(struct b2l_hw *hw, void *frame, void *picture, CMTime time, CMTime duration, const void *options, uint32_t *flags,
    bool again, char *why, size_t room) __attribute__((visibility("hidden")));
void b2l_hw_close(struct b2l_hw *hw) __attribute__((visibility("hidden")));

/* ---- H.264's bytes ---- */

/* The next unit in Annex B bytes from *at on: its place in *from, its length returned, 0 after the last one. */
static inline uint32_t
b2l_nal_next(const uint8_t *s, uint32_t bytes, uint32_t *at, uint32_t *from)
{
	uint32_t i = *at, end;

	while (i + 3 < bytes && !(s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1)) {
		i++;
	}
	if (i + 3 >= bytes) {
		*at = bytes;
		return 0;
	}
	*from = i + 3;
	for (end = *from; end < bytes; end++) {
		if (end + 2 < bytes && s[end] == 0 && s[end + 1] == 0 && s[end + 2] <= 1) {
			break;
		}
	}
	*at = end;
	while (end > *from && s[end - 1] == 0) {        /* zeros between two units are nobody's */
		end--;
	}
	return end - *from;
}

/* A picture's units as a film has them, a length of four bytes before each; the header's (7, 8) and the mark between
 * pictures (9) are not in the pictures there. The bytes needed; written when `to` is there. 0: no picture in it. */
static inline uint32_t
b2l_nal_lengths(const uint8_t *s, uint32_t bytes, uint8_t *to)
{
	uint32_t at = 0, from = 0, n, all = 0, pictures = 0;

	while ((n = b2l_nal_next(s, bytes, &at, &from)) != 0) {
		const uint32_t type = s[from] & 31;

		if (type >= 7 && type <= 9) {
			continue;
		}
		pictures += type >= 1 && type <= 5;
		if (to != NULL) {
			to[all] = (uint8_t)(n >> 24);
			to[all + 1] = (uint8_t)(n >> 16);
			to[all + 2] = (uint8_t)(n >> 8);
			to[all + 3] = (uint8_t)n;
			memcpy(to + all + 4, s + from, n);
		}
		all += 4 + n;
	}
	return pictures != 0 ? all : 0;
}

/* The header (one SPS, one PPS) as a film's description has it ("avcC", ISO/IEC 14496-15). Its bytes, 0: not a header. */
static inline uint32_t
b2l_avcc(const uint8_t *s, uint32_t bytes, uint8_t *to, uint32_t room)
{
	uint32_t at = 0, from = 0, n, sps = 0, sps_bytes = 0, pps = 0, pps_bytes = 0, k = 0;
	bool high;

	while ((n = b2l_nal_next(s, bytes, &at, &from)) != 0) {
		if ((s[from] & 31) == 7) {
			sps = from;
			sps_bytes = n;
		} else if ((s[from] & 31) == 8) {
			pps = from;
			pps_bytes = n;
		}
	}
	high = sps_bytes >= 4 && s[sps + 1] == 100;
	if (sps_bytes < 4 || pps_bytes < 2 || sps_bytes > 0xffff || pps_bytes > 0xffff || 11 + sps_bytes + pps_bytes + (high ? 4 : 0) > room) {
		return 0;
	}
	to[k++] = 1;
	to[k++] = s[sps + 1];           /* profile, constraints, level */
	to[k++] = s[sps + 2];
	to[k++] = s[sps + 3];
	to[k++] = 0xff;                 /* lengths of four bytes */
	to[k++] = 0xe1;                 /* one SPS */
	to[k++] = (uint8_t)(sps_bytes >> 8);
	to[k++] = (uint8_t)sps_bytes;
	memcpy(to + k, s + sps, sps_bytes);
	k += sps_bytes;
	to[k++] = 1;
	to[k++] = (uint8_t)(pps_bytes >> 8);
	to[k++] = (uint8_t)pps_bytes;
	memcpy(to + k, s + pps, pps_bytes);
	k += pps_bytes;
	if (high) {
		to[k++] = 0xfd;         /* 4:2:0, 8 bits, 8 bits, no extension */
		to[k++] = 0xf8;
		to[k++] = 0xf8;
		to[k++] = 0;
	}
	return k;
}

/* ---- HEVC's ---- */

/* A picture's units as b2l_nal_lengths() has H.264's: without the header's (VPS, SPS, PPS: 32 to 34) and the mark (35). */
static inline uint32_t
b2l_hevc_lengths(const uint8_t *s, uint32_t bytes, uint8_t *to)
{
	uint32_t at = 0, from = 0, n, all = 0, pictures = 0;

	while ((n = b2l_nal_next(s, bytes, &at, &from)) != 0) {
		const uint32_t type = s[from] >> 1 & 63;

		if (type >= 32 && type <= 35) {
			continue;
		}
		pictures += type < 32;
		if (to != NULL) {
			to[all] = (uint8_t)(n >> 24);
			to[all + 1] = (uint8_t)(n >> 16);
			to[all + 2] = (uint8_t)(n >> 8);
			to[all + 3] = (uint8_t)n;
			memcpy(to + all + 4, s + from, n);
		}
		all += 4 + n;
	}
	return pictures != 0 ? all : 0;
}

/*
 * The header (one VPS, one SPS, one PPS) as a film's description has it ("hvcC", ISO/IEC 14496-15). The profile, the tier and the
 * level are twelve bytes of the SPS, less the ones put in so that nothing looks like a start code. 4:2:0, of ten bits in Main 10 and
 * of eight in Main: what the block was asked for. Its bytes, 0: not a header.
 */
static inline uint32_t
b2l_hvcc(const uint8_t *s, uint32_t bytes, uint8_t *to, uint32_t room)
{
	uint32_t at = 0, from = 0, n, unit[3] = { 0, 0, 0 }, unit_bytes[3] = { 0, 0, 0 }, k = 0, zeros = 0, have = 0;
	uint8_t ptl[13];

	while ((n = b2l_nal_next(s, bytes, &at, &from)) != 0) {
		const uint32_t type = s[from] >> 1 & 63;

		if (type >= 32 && type <= 34) {
			unit[type - 32] = from;
			unit_bytes[type - 32] = n;
		}
	}
	for (uint32_t i = 2; i < unit_bytes[1] && have < sizeof(ptl); i++) {    /* the VPS's number and the layers, then the twelve */
		const uint8_t b = s[unit[1] + i];

		if (zeros >= 2 && b == 3) {
			zeros = 0;
			continue;
		}
		zeros = b == 0 ? zeros + 1 : 0;
		ptl[have++] = b;
	}
	if (have != sizeof(ptl) || (ptl[0] >> 1 & 7) != 0 || unit_bytes[0] < 3 || unit_bytes[2] < 3 || unit_bytes[0] > 0xffff || unit_bytes[1] > 0xffff ||
	    unit_bytes[2] > 0xffff || 23 + 15 + unit_bytes[0] + unit_bytes[1] + unit_bytes[2] > room) {
		return 0;
	}
	to[k++] = 1;
	memcpy(to + k, ptl + 1, 12);    /* profile, what it is compatible with, constraints, level */
	k += 12;
	to[k++] = 0xf0;                 /* nothing said of slices, nor of decoding side by side */
	to[k++] = 0;
	to[k++] = 0xfc;
	to[k++] = 0xfd;                 /* 4:2:0, and the bits over eight twice */
	to[k++] = (ptl[1] & 31) == 2 ? 0xfa : 0xf8;
	to[k++] = (ptl[1] & 31) == 2 ? 0xfa : 0xf8;
	to[k++] = 0;                    /* pictures a second: not said */
	to[k++] = 0;
	to[k++] = (uint8_t)(1 << 3 | (ptl[0] & 1) << 2 | 3);    /* one layer, may they nest, lengths of four bytes */
	to[k++] = 3;
	for (uint32_t i = 0; i < 3; i++) {
		to[k++] = (uint8_t)(0x80 | (32 + i));   /* all of them are here */
		to[k++] = 0;
		to[k++] = 1;
		to[k++] = (uint8_t)(unit_bytes[i] >> 8);
		to[k++] = (uint8_t)unit_bytes[i];
		memcpy(to + k, s + unit[i], unit_bytes[i]);
		k += unit_bytes[i];
	}
	return k;
}

/*
 * Is it what these pictures are that is asked for: Main of eight bits ("HEVC_Main_AutoLevel", "HEVC_Main_4_1", or nothing), Main 10 of ten,
 * by its name ("HEVC_Main10_AutoLevel")? Not a still's, 4:2:2, nor ten bits out of eight.
 */
static inline bool
b2l_hw_hevc_main(const char *name, bool ten)
{
	return ten ? strncmp(name, "HEVC_Main10_", 12) == 0 : name[0] == 0 || strncmp(name, "HEVC_Main_", 10) == 0;
}

#define B2L_HW_X420     0x78343230u     /* the pictures of ten bits the block takes: 64 to 940 */
#define B2L_HW_XF20     0x78663230u     /* 0 to 1023 */

/* ---- the client's settings as the block's ---- */

/* the profile in VideoToolbox's name of it ("H264_High_4_1", "H264_Main_AutoLevel"): the block's number */
static inline uint32_t
b2l_hw_profile(const char *name)
{
	return strstr(name, "High") != NULL ? 2 : strstr(name, "Baseline") != NULL ? 3 : 1;
}

/* its level: 41 for "..._4_1", 0 for AutoLevel */
static inline uint32_t
b2l_hw_level(const char *name)
{
	const size_t n = strlen(name);

	return n > 4 && name[n - 4] == '_' && name[n - 2] == '_' && name[n - 3] >= '1' && name[n - 3] <= '6' && name[n - 1] >= '0' && name[n - 1] <= '9' ?
	    (uint32_t)(name[n - 3] - '0') * 10 + (uint32_t)(name[n - 1] - '0') : 0;
}

/*
 * The rate: the average the client gives, under the tightest of its limits (bits a second) by a twentieth, as a limit is of
 * any second and not of their mean; a limit alone: nine tenths of it; neither: an eighth of a bit a pixel.
 */
static inline uint32_t
b2l_hw_rate(double average, double limit, uint32_t width, uint32_t height, double fps)
{
	double rate = average > 0 ? average : limit > 0 ? limit * 0.9 : (double)width * height * (fps > 0 ? fps : 30) / 8;

	if (limit > 0 && rate > limit * 0.95) {
		rate = limit * 0.95;
	}
	return rate < 64000 ? 64000 : rate > 100000000 ? 100000000 : (uint32_t)rate;
}

/* the colours' numbers in H.264 for CoreVideo's names; 0: another, or none */
static inline uint32_t
b2l_hw_colour(int which, const char *name)
{
	static const struct { const char *name; uint8_t number[3]; } known[] = {        /* primaries, transfer, matrix */
		{ "ITU_R_709_2", { 1, 1, 1 } }, { "SMPTE_C", { 6, 0, 0 } }, { "EBU_3213", { 5, 0, 0 } }, { "P3_D65", { 12, 0, 0 } },
		{ "ITU_R_2020", { 9, 1, 9 } }, { "ITU_R_601_4", { 0, 0, 6 } }, { "SMPTE_240M_1995", { 0, 7, 7 } }, { "IEC_sRGB", { 0, 13, 0 } },
		{ "ITU_R_2100_HLG", { 0, 18, 0 } }, { "SMPTE_ST_2084_PQ", { 0, 16, 0 } },
	};

	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		if (strcmp(name, known[i].name) == 0) {
			return known[i].number[which];
		}
	}
	return 0;
}
#endif
