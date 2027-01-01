/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: /dev/b2l-mfc-enc0 and 1, between bsd/dev/b2l_mfc_enc.c and the encoder library
 * (userspace/b2l-vtenc-hw.c): H.264, and since round 177 HEVC, by the phone's video codec block. A client opens the first of the two that is free
 * (EBUSY: taken; ENXIO: the block could not be started, or what it encodes is not right; ENOENT: no such block here), and
 * without either its pictures are the software encoder's. The pictures are IOSurfaces of two planes, 8-bit 4:2:0, read where
 * they are (one whose rows do not suit the block is copied first); the bytes are copied out as the firmware writes them
 * (Annex B). Since round 179 HEVC of ten bits too: its pictures are 'x420' or 'xf20'.
 */
#ifndef B2L_MFC_ENC_DEV_H
#define B2L_MFC_ENC_DEV_H
#include <stdint.h>
#include <sys/ioccom.h>

#define B2L_MFC_ENC_NODE        "b2l-mfc-enc"           /* and the number */
#define B2L_MFC_ENC_CLIENTS     2u
#define B2L_MFC_ENC_ABI         0x27000101u
#define B2L_MFC_ENC_HEADER_MAX  256u

struct b2l_mfc_enc_open {
	uint32_t abi;                   /* in: B2L_MFC_ENC_ABI */
	uint32_t surface;               /* in: a picture like those that come */
	uint32_t width, height;         /* in: the picture shown */
	uint32_t bitrate, fps;          /* in: bits a second; pictures a second, 0: 30 */
	uint32_t profile, level;        /* in: 1 main, 2 high, 3 constrained baseline, or B2L_MFC_ENC_HEVC; 40 for level 4.0, 0: the least that will do */
	uint32_t constant;              /* in: 1: the rate is a limit */
	uint32_t primaries, transfer, matrix;   /* in: the colours, in the standard's numbers; 0: not said */
	uint32_t header_bytes;          /* out: */
	uint32_t stream_room;           /* out: the most bytes one picture may be */
	uint8_t header[B2L_MFC_ENC_HEADER_MAX]; /* out: (HEVC: VPS,) SPS and PPS, Annex B */
};
#define B2L_MFC_ENC_HEVC        0x100u          /* a profile: HEVC's Main (a kernel from before it answers EINVAL) */
#define B2L_MFC_ENC_HEVC10      0x101u          /* Main 10 (the same) */

struct b2l_mfc_enc_frame {
	uint64_t stream;                /* in: where the bytes go: stream_room of them */
	uint32_t surface;               /* in */
	uint32_t key;                   /* in: 1: a key picture */
	uint32_t ms;                    /* in: since the picture before; 0: not known */
	uint32_t bitrate;               /* in: from here on; 0: as it was */
	uint32_t bytes;                 /* out */
	uint32_t is_key;                /* out: it is one (an IDR picture) */
	uint32_t error_code;            /* out: the firmware's */
};

/*
 * OPEN: EINVAL (not a picture for the block), ENXIO (the surface will not do; HEVC: the block does not encode it here), ENOMEM,
 * EBADMSG and others (the firmware does not take it), EBUSY (a session is open; HEVC: not tested yet, and not now), EIO (the block is dead).
 * FRAME: any error (ENXIO: no session, or a surface of another format or too small): the session is over, the client closes
 * it and the pictures from this one on are the software encoder's.
 */
#define B2L_MFC_ENC_OPEN        _IOWR('M', 0x40, struct b2l_mfc_enc_open)
#define B2L_MFC_ENC_FRAME       _IOWR('M', 0x41, struct b2l_mfc_enc_frame)
#define B2L_MFC_ENC_CLOSE       _IO('M', 0x42)
#endif
