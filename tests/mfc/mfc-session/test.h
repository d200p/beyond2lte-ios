// SPDX-License-Identifier: MIT-0
/*
 * tools/mfc-session/test.h: what the parts of tools/mfc_session_test.c share: the count of checks, the made-up stream,
 * the model firmware's state and the few of its functions the tests look through (model.c), a session set up over a
 * made-up header (tools/mfc_session_test.c), the client that holds frames as the decoder library does (frames.c).
 */
#ifndef MFC_SESSION_TEST_H
#define MFC_SESSION_TEST_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hakios.mfc_session.h"

extern unsigned long checks, failed;
extern const char *current;
/* S10 port: a header broken on purpose is caught by its first failure; the rest of the run says nothing more. */
#ifdef TEST_STOP_AT_FIRST
#define TEST_FAILED_ONE() exit(1)
#else
#define TEST_FAILED_ONE() ((void)0)
#endif
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; if (failed < 40) { printf("FAIL %s:%d [%s]: %s: ", __FILE__, __LINE__, current, #cond); printf(__VA_ARGS__); printf("\n"); } TEST_FAILED_ONE(); } } while (0)

uint32_t rnd(uint32_t n);

/* ---- the made-up stream ---- */

#define HDR_MAGIC       0x3144484du     /* "MHD1" */
#define AU_MAGIC        0x3155414du     /* "MAU1" */

struct hdr {
	uint32_t magic, width, height, crop_l, crop_r, crop_t, crop_b, dpb, reorder, refs, extra0, extra1, scratch, mv_count, refuse, ten;      /* ten: bits a sample (round 177) */
};

enum { AU_IDR, AU_REF, AU_NONREF };
#define AU_REFUSED      1u      /* the firmware answers ERR */
#define AU_CONCEALED    2u      /* decoded with a flag: the picture is not what it should be */
#define AU_HANG         4u      /* no answer */
#define AU_RESIZE       8u      /* the stream changes size here */
#define AU_FLAG_SHOWN   16u     /* flagged when shown (the display half of ERROR_CODE) */
#define AU_ODD          32u     /* an answer the protocol does not have */
#define AU_DROP_UNSHOWN 64u     /* with AU_REFUSED: the firmware forgets what it decoded and has not shown */
#define AU_WARN_ONLY    128u    /* decoded with a warning code (160 and up) and a sound picture */

struct au {
	uint32_t magic, type, poc, flags;
};

/* ---- the model firmware (model.c) ---- */

#define WINDOW_BASE     0xce108000u
#define WINDOW_BYTES    (16u << 20)
#define FRAMES_BASE     0x90000000u
#define FRAME_STEP      0x01000000u
#define NFRAMES         48

struct picture {
	bool live, ref, shown, clean, flag_shown;
	uint32_t slot, y, uv, tag, poc, epoch, tick;
};

struct model {
	uint32_t reg[0x10000 / 4];
	uint8_t *window;                        /* the session's part of the block's memory */
	uint8_t *plane0[NFRAMES], *plane1[NFRAMES];
	uint32_t plane0_bytes, plane1_bytes;    /* what the test allocated for each frame */
	bool pending_cmd;
	uint32_t answer, error;
	/* the instance */
	bool open, header, buffers, finished;
	struct hdr hdr;
	uint32_t num_dpb, epoch, tick;
	struct picture pic[64];
	struct picture late;                    /* a picture forgotten at an error, to be shown late if the test asks */
	bool late_armed, show_late;
	/* options */
	bool used_reports_unshown;
	bool delay_counts;                      /* SEQ_HEADER came with D_DEC_OPTIONS bit 3: */
	uint32_t delay;                         /* D_DISPLAY_DELAY then: the pictures that may wait instead of the stream's reorder depth */
	bool lie_shown_uv, lie_shown_y;         /* report a shown plane that is no frame's */
	uint32_t lie_shown_at;                  /* not 0: report the shown picture at this frame's planes (frame_y of it) instead */
	/* what the host did wrong, by the model's rules */
	uint32_t violations;
	char why[200];
	/* counts */
	uint32_t n_cmds, n_decoded, n_shown;
};

extern struct model M;
extern bool close_refused, close_silent;
extern bool start_decode_order;         /* start() asks for mfc_session_decode_order() */
extern uint32_t start_codec;            /* the codec start() opens, and the model expects: MFC_STREAM_H264 (0, the default) or MFC_STREAM_HEVC */
extern uint32_t rows_of;                /* start() asks for rows of a multiple of this, and the model expects them */
extern char said[400];
extern const struct mfc_io io;

int frame_at(uint32_t y);
uint32_t frame_y(int f);
uint32_t frame_uv(int f);
bool frame_is(int f, uint32_t size0, uint32_t size1, uint32_t tag, bool clean);

/* ---- a session set up over a made-up header (tools/mfc_session_test.c) ---- */

void model_reset(void);
struct hdr header_of(uint32_t width, uint32_t height, uint32_t dpb, uint32_t reorder, uint32_t refs);
struct mfc_stream_info probe_of(const struct hdr *h);
void put_stream(const struct mfc_session *s, const void *p, size_t bytes);
int start(struct mfc_session *s, const struct hdr *h, uint64_t cpb);

/* ---- the client, and the tests over frames (frames.c) ---- */

#define HOLD_MAX 6      /* the frames the decoder library keeps after it emits them */

struct client {
	int slot_frame[32];             /* the frame under each slot, -1 none */
	int hold[NFRAMES];              /* > 0: emitted, kept for that many more calls */
	bool busy[NFRAMES];             /* under a slot */
	uint32_t nframes;
	/* what came out */
	uint32_t out[4096];             /* by tag: times shown clean */
	uint32_t dropped[4096];         /* by tag: times shown damaged */
	uint32_t n_out, n_dropped, n_refused;
};

void client_init(struct client *c, const struct mfc_session *s);
int client_step(struct client *c, struct mfc_session *s, const struct au *au, uint32_t tag, const uint8_t *must_be_sound, bool *finished);
void test_streams(void);
void test_given_up(void);
void test_late_same_address(void);

#endif
