// SPDX-License-Identifier: MIT-0
/*
 * drivers/media/mfc/hakios.mfc_dev.h: /dev/hakios-mfc on the iOS 27 line, between the fork's bsd/dev/starlte_mfc.c
 * and starlte_mfc_dec.c and the decoder library in videocodecd (tools/ios27/video/mfc27.c). The device is there from boot
 * when the kernel's one switch is on (boot-arg mfc=1, or by default when the root has the library: docs/ios27/VIDEO.md);
 * the block is switched on, its firmware started and tested when the device is first opened (that open takes about a
 * second; ENXIO when the block could not be started, and then for every later open until the next boot). One client at a
 * time; a second open is EBUSY and that client's video stays in software. An ioctl that fails gives nothing back but its
 * errno.
 *
 * Frames are the client's: IOSurfaces its pixel-buffer pool makes with the property HAKIOS_MFC_FRAME_KEY, which the
 * fork's IOSurface service backs with memory the block can address (physically contiguous, below 4 GB). The block
 * decodes straight into them; nothing is copied. The kernel checks every surface it is handed (that it is such a frame,
 * its planes where and as large as the session needs) and holds on to it for as long as the block may write to it or
 * read from it, whatever the client does with its own reference.
 *
 * S10 port, round 136 (Scion-Project/scion-kernel at b5d1759, MIT-0): the same interface, with the kernel's side in
 * bsd/dev/b2l_mfc.c and b2l_mfc_dec.c and the library in userspace/mfc27. Any surface of two planes of 8-bit 4:2:0 will
 * do here, whatever pages it has (mfc/b2l_sysmmu.h): HAKIOS_MFC_FRAME_KEY says nothing to this kernel.
 *
 * The 16.5 line's interface (userland/src/hakios.mfc.h) also copied frames out; this one does not, so it is not that
 * struct with a flag but its own.
 */
#ifndef HAKIOS_MFC_DEV_H
#define HAKIOS_MFC_DEV_H

#include <stdint.h>
#include <sys/ioccom.h>

#define HAKIOS_MFC_DEV          "/dev/hakios-mfc"
#define HAKIOS_MFC_ABI          0x27000002u     /* S10 port, round 177: `depth` and `recent`, and the pictures a second in `flags` */
#define HAKIOS_MFC_FRAME_KEY    "HakiosMFCFrame"        /* IOSurface property (any value): a frame the block decodes into */
#define HAKIOS_MFC_CODEC_H264   0u
#define HAKIOS_MFC_CODEC_HEVC   1u      /* a kernel from before HEVC answers EINVAL: that stream is software's */

struct hakios_mfc27_open {
	uint32_t abi;           /* in: HAKIOS_MFC_ABI */
	uint32_t codec;         /* in: HAKIOS_MFC_CODEC_H264 or _HEVC (hakios.mfc_stream.h's MFC_STREAM_H264, _HEVC) */
	uint64_t header;        /* in: the parameter sets, Annex B */
	uint32_t header_bytes;  /* in */
	uint32_t verdict;       /* out: enum mfc_verdict; not 0: the stream is left to software, there is no session, and the rest is not filled (the ioctl itself is 0) */
	uint32_t width, height; /* out: the picture shown */
	uint32_t stride;        /* out: a frame's bytes a row, both planes */
	uint32_t rows;          /* out: the luma rows a frame must have for the block's writes to stay inside it */
	uint32_t plane0, plane1;/* out: the bytes the block may write to each plane */
	uint32_t slots;         /* out: the frames the block may hold at once */
	uint32_t stream_room;   /* out: the most bytes one access unit may be */
	uint32_t depth;         /* out: bits a sample of the frames: 8 ('420v', '420f'), or 10 ('x420', 'xf20') */
	uint32_t recent;        /* out: how many of the frames it has shown the client is to keep a little longer */
};

/* would this surface do as a frame of the open session? (0 with `why` filled; ENXIO: no session) */
struct hakios_mfc27_check {
	uint32_t surface;       /* in: IOSurface id */
	uint32_t why;           /* out: HAKIOS_MFC_WHY_* */
};
#define HAKIOS_MFC_WHY_OK       0u
#define HAKIOS_MFC_WHY_ABSENT   1u      /* no surface of that id */
#define HAKIOS_MFC_WHY_KIND     2u      /* not made with HAKIOS_MFC_FRAME_KEY, or not two planes of 4:2:0 of the session's depth */
#define HAKIOS_MFC_WHY_MEMORY   3u      /* its memory is not one piece below 4 GB */
#define HAKIOS_MFC_WHY_SHAPE    4u      /* its rows are not the session's stride, or a plane is too small or not 256-byte aligned */

struct hakios_mfc27_decode {
	uint64_t stream;        /* in: one access unit, Annex B */
	uint32_t bytes;         /* in; 0 with HAKIOS_MFC_DRAIN */
	uint32_t tag;           /* in: comes back with the frame */
	uint32_t surface;       /* in: IOSurface id of the frame to decode into */
	uint32_t flags;         /* in: HAKIOS_MFC_SYNC, HAKIOS_MFC_DRAIN, HAKIOS_MFC_FPS() */
	int32_t slot;           /* out: the slot the surface took; -1: it was not taken, and is the client's to use again */
	int32_t shown_slot;     /* out: the slot of the frame to show; -1 with `shown`: a frame whose memory is gone, to drop */
	uint32_t shown;         /* out: a frame is to be shown */
	uint32_t shown_tag;     /* out */
	uint32_t shown_damaged; /* out: it is not a sound picture: drop it */
	uint32_t held;          /* out: the slots the block still holds: their surfaces are not to be given to anyone */
	uint32_t finished;      /* out: drained */
	uint32_t error_code;    /* out: the firmware's, for the log */
};
#define HAKIOS_MFC_SYNC         1u      /* the access unit is a sync frame: H.264 an IDR picture; HEVC an IDR, BLA or CRA picture (hakios.mfc_nal.h) */
#define HAKIOS_MFC_DRAIN        2u
#define HAKIOS_MFC_FPS(n)       ((uint32_t)((n) > 255 ? 255 : (n)) << 8)        /* the film's pictures a second, by which the block's clock is chosen; 0: not known */
#define HAKIOS_MFC_FPS_OF(f)    (((f) >> 8) & 255u)

/*
 * HAKIOS_MFC27_OPEN's errors: EINVAL (the abi, the codec, a header the reader cannot read or over 4096 bytes), EBUSY (a
 * session is open), EBADMSG and others (the reader took the stream and the firmware did not: software), EIO (the block
 * is dead: it answered what the protocol does not have, or nothing, and is not used again until the next boot).
 *
 * HAKIOS_MFC27_DECODE's errors: EBADMSG the firmware refuses the access unit, EFBIG the access unit is larger than
 * stream_room (after either the session goes on, the surface is the client's to use again, and frames until the next
 * sync frame come back damaged); ENXIO the surface will not do (see HAKIOS_MFC27_CHECK) or the session is over; EBUSY
 * the block still holds that surface; ESTALE the stream changed size (only a close is left); EIO the block showed a
 * frame that is not the session's (only a close is left), or is dead.
 */
#define HAKIOS_MFC27_OPEN       _IOWR('M', 0x20, struct hakios_mfc27_open)
#define HAKIOS_MFC27_CHECK      _IOWR('M', 0x21, struct hakios_mfc27_check)
#define HAKIOS_MFC27_DECODE     _IOWR('M', 0x22, struct hakios_mfc27_decode)
#define HAKIOS_MFC27_CLOSE      _IO('M', 0x23)          /* the session, not the device: another may be opened */

#endif /* HAKIOS_MFC_DEV_H */
