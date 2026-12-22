// SPDX-License-Identifier: MIT-0
/*
 * drivers/media/mfc/hakios.mfc_nal.h: what one access unit is to a decode session on the Exynos video codec block, read
 * from its NAL units' first bytes: a sync frame or not, and whether the block should be given it at all. Plain C, no
 * allocation; used by the decoder library in videocodecd (tools/ios27/video/mfc27.c), the phone test's tool
 * (tools/ios27/video/mfc27test.m) and the host test (tools/mfc-stream-test.sh). Facts of the two standards (ITU-T H.264
 * table 7-1, H.265 table 7-1); nothing of anybody's code.
 *
 * H.264: a sync frame is an IDR picture (nal_unit_type 5). Nothing is ever withheld.
 *
 * HEVC: a sync frame is an IRAP picture: IDR (19, 20), BLA (16 to 18) or CRA (21). After an IDR picture nothing
 * earlier is referenced. A CRA or BLA picture may be followed, in decode order, by leading pictures that are shown
 * before it; of those the RASL ones (8, 9) reference pictures from before it. When decoding starts at that picture
 * (a new session, a seek) or what came before it is not sound (an error since the last sync frame), those RASL pictures
 * cannot be decoded right: the standard has a decoder drop them (H.265 8.1.3: NoRaslOutputFlag), and so they are
 * withheld from the block here, by the one who knows a session has just begun, until the first picture that is not a
 * leading one. RADL pictures (6, 7) reference nothing from before and are decoded as usual.
 *
 * A seek. VideoToolbox does not tell a decoder that a player has sought: the next sample is simply a sync frame from
 * somewhere else in the film, in the same session. When that sync frame is a CRA picture its RASL pictures follow
 * (a player decodes them and does not show them), and given to the block they would be decoded from the wrong
 * pictures, flagged, and with them everything up to the next sync frame dropped. So the gate is also told each
 * picture's presentation time (mfc_au_gate_stamp): every picture before an IRAP picture in decoding order is before
 * it in output order, so in a stream that goes on a sync frame's time is later than every time seen, and not by much.
 * A sync frame at or before a time already seen, more than MFC_AU_JOIN_US after it, or with no time at all, is taken
 * for a new start.
 */
#ifndef HAKIOS_MFC_NAL_H
#define HAKIOS_MFC_NAL_H

#include <stdbool.h>
#include <stdint.h>

#define MFC_NAL_H264            0u      /* hakios.mfc_stream.h's MFC_STREAM_H264 and hakios.mfc_dev.h's codec */
#define MFC_NAL_HEVC            1u

#define MFC_AU_PICTURE          1u      /* the access unit has a coded slice */
#define MFC_AU_SYNC             2u      /* ... of a sync frame (H.264 IDR; HEVC IDR, BLA or CRA) */
#define MFC_AU_OPEN             4u      /* ... of a CRA or BLA picture: RASL pictures may follow */
#define MFC_AU_RASL             8u      /* ... of a RASL picture */
#define MFC_AU_LEADING          16u     /* ... of a leading picture (RASL or RADL) */

/* One NAL unit's part of its access unit's MFC_AU_* (first: the NAL unit's first byte; H.264 has one header byte, HEVC two) */
static inline uint32_t
mfc_nal_flags(uint32_t codec, uint8_t first)
{
	uint32_t type;

	if (codec == MFC_NAL_H264) {
		type = first & 0x1f;
		return type == 5 ? MFC_AU_PICTURE | MFC_AU_SYNC : type >= 1 && type <= 4 ? MFC_AU_PICTURE : 0;
	}
	type = (first >> 1) & 0x3f;
	if (type > 31) {
		return 0;                       /* parameter sets, SEI, delimiters: not a slice */
	}
	if (type >= 22) {
		return 0;                       /* reserved IRAP and non-IRAP slice types: none is in a stream the reader takes */
	}
	if (type == 19 || type == 20) {
		return MFC_AU_PICTURE | MFC_AU_SYNC;
	}
	if (type >= 16) {
		return MFC_AU_PICTURE | MFC_AU_SYNC | MFC_AU_OPEN;
	}
	if (type == 8 || type == 9) {
		return MFC_AU_PICTURE | MFC_AU_LEADING | MFC_AU_RASL;
	}
	if (type == 6 || type == 7) {
		return MFC_AU_PICTURE | MFC_AU_LEADING;
	}
	return type <= 9 ? MFC_AU_PICTURE : 0;  /* 0 to 5: trailing and sub-layer pictures; 10 to 15: reserved */
}

#define MFC_AU_JOIN_US          1000000 /* a sync frame up to this long after the latest picture seen goes on from it */

/* What a session's client keeps between access units to know which RASL pictures to withhold. */
struct mfc_au_gate {
	int64_t latest_us;      /* the latest presentation time of a picture given, when `timed` */
	bool timed;
	bool fresh;             /* nothing decoded since the session (re)started, or since a seek */
	bool unsound;           /* an error, or a dropped or damaged frame, since the last sync frame */
	bool no_rasl;           /* RASL pictures are withheld until the next picture that is not a leading one */
};

static inline void
mfc_au_gate_start(struct mfc_au_gate *g)
{
	g->fresh = true;
	g->unsound = false;
	g->no_rasl = false;
	g->timed = false;
	g->latest_us = 0;
}

/*
 * The presentation time of the access unit about to be given to mfc_au_gate_take (known: it has one; us: microseconds).
 * Call before it, for every access unit. A client with no times to give (the kernel's own tests) does not call it.
 */
static inline void
mfc_au_gate_stamp(struct mfc_au_gate *g, uint32_t au, bool known, int64_t us)
{
	if (!(au & MFC_AU_PICTURE)) {
		return;
	}
	if ((au & MFC_AU_SYNC) && g->timed && (!known || us <= g->latest_us || us - g->latest_us > MFC_AU_JOIN_US)) {
		g->fresh = true;                /* not where the stream left off: a seek */
		g->timed = false;
	}
	if (known && (!g->timed || us > g->latest_us)) {
		g->latest_us = us;
		g->timed = true;
	}
}

/* a frame came back dropped or damaged, or an access unit was refused */
static inline void
mfc_au_gate_fault(struct mfc_au_gate *g)
{
	g->unsound = true;
}

/*
 * The access unit with flags `au` is next in decode order: true when the block is to be given it, false when it is a
 * RASL picture to drop (give VideoToolbox a dropped frame for it). Call once for each access unit, in order.
 */
static inline bool
mfc_au_gate_take(struct mfc_au_gate *g, uint32_t au)
{
	if (!(au & MFC_AU_PICTURE)) {
		return true;
	}
	if (au & MFC_AU_SYNC) {
		g->no_rasl = (au & MFC_AU_OPEN) && (g->fresh || g->unsound);
		g->fresh = false;
		g->unsound = false;
		return true;
	}
	if (au & MFC_AU_RASL) {
		return !g->no_rasl;
	}
	if (!(au & MFC_AU_LEADING)) {
		g->no_rasl = false;
	}
	g->fresh = false;
	return true;
}

#endif /* HAKIOS_MFC_NAL_H */
