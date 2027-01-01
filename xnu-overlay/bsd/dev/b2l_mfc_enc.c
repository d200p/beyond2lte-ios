/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 151: the Exynos 9820's video codec block as an H.264 encoder: /dev/b2l-mfc-enc0 and 1
 * (mfc/b2l_mfc_enc_dev.h). CarPlay's picture and the camera's films were encoded by the processor: two and a half to three
 * cores of it for the car's 1920 x 640, 84 degrees and 1.4 to 1.8 A out of the battery; a film kept 14 pictures a second of
 * its 30. This block is made for it.
 *
 * The block is the decoder's (b2l_mfc_dec.c): its lock, its start, its tables. A session here is one more instance of the
 * same firmware, with memory of its own at a place of its own (mfc/b2l_sysmmu.h, B2L_MFC_ENC_AT), given when it opens and
 * taken back when it closes. The commands are mfc/b2l_mfc_enc.h's.
 *
 * Nobody's port encodes with this block, and none of this could be tried before the build. So before the first client of a
 * boot gets a session, the block proves itself: eight small pictures drawn here are encoded, what comes out is decoded again
 * by the block's own decoder (whose own test has passed, against what ffmpeg decodes), and every picture has to be the one
 * that was drawn, within what 2 Mbit/s cost it; the key pictures have to be the two that were asked for. Anything else, and
 * the open is ENXIO for the rest of the boot: everything is encoded by the processor, as before. A mark on the disk
 * (b2l_try.h) keeps a block that brings the phone down in this test from doing it more than twice.
 *
 * What can go wrong later ends that session only (the client goes on with the processor); a block that does not answer is
 * stopped for the rest of the boot, as with the decoder.
 *
 * Round 177: HEVC the same way, for the camera's films and an app's: a test of its own with a mark of its own before the first of
 * them, and what is wrong with it leaves H.264 as it is. Films too large or too quick for the block's least clock ask for a faster one
 * (b2l_mfc_rate.h); a car's picture never does, and nothing is tried while there is one.
 *
 * Round 179: HEVC of ten bits a sample, for films in HDR, of pictures as P010 up to 1080 rows. A third test and a third mark, for the
 * first of them alone: wrong, and the other two are as they were.
 *
 * b2l_mfc_enc=0: no device; b2l_mfc_enc_hevc=0: no HEVC; b2l_mfc_enc_ten=0: none of ten bits. Log lines: "B2L MFC: encoder".
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <arm64/b2l_diag.h>
#include "b2l_try.h"
#include "mfc/b2l_mfc.h"
#include "mfc/b2l_sysmmu.h"
#include "mfc/hakios.mfc_stream.h"
#include "mfc/hakios.mfc_session.h"
#include "mfc/b2l_mfc_enc.h"
#include "mfc/b2l_mfc_enc_dev.h"
#include "mfc/b2l_mfc_rate.h"

#define say(...)                b2l_diag_record("B2L MFC: encoder" __VA_ARGS__)

#define MARK                    "/usr/local/lib/.b2l-mfc-enc"
#define MARK_HEVC               "/usr/local/lib/.b2l-mfc-enc-hevc"
#define MARK_TEN                "/usr/local/lib/.b2l-mfc-enc-ten"
#define FORMAT_420V             0x34323076u
#define FORMAT_420F             0x34323066u
#define FORMAT_X420             0x78343230u     /* ten bits, 64 to 940 */
#define FORMAT_XF20             0x78663230u     /* and 0 to 1023 */
#define SESSIONS_SAID           40u

/* one place's worth: a session, and the memory at its place */
struct place {
	struct mfc_enc e;
	void *first, *codec;            /* the notes and the stream buffer; the firmware's buffers after them */
	uint8_t *first_at;
	uint32_t first_bytes, codec_bytes;
	bool open;                      /* a client has the device */
	char who[20];
	void *copy;                     /* a picture's copy, for those the block cannot read where they are */
	uint8_t *copy_at;
	uint32_t copy_region;
	uint32_t pictures, keys, copied;
	uint64_t bytes, ns, since;
};
static struct place places[B2L_MFC_ENC_CLIENTS];
static struct place beside;             /* the second half of a client's place, for HEVC's test, whose decoder needs one too */
static uint32_t beside_of;
_Static_assert(B2L_MFC_ENC_CLIENTS == B2L_MFC_ENC_PLACES, "a place for each client");
enum { UNTESTED, RIGHT, WRONG };
static int tested;                      /* under the lock; only forwards */
static bool testing;                    /* somebody is writing the mark or testing: others wait for the next open */
enum { MAIN, MAIN10, HEVCS };
static int hevc_tested[HEVCS];          /* the same two for HEVC of eight bits and of ten, each tested before its first session */
static bool hevc_testing;
static uint32_t sessions_said;

/* ---- memory at a place ---- */

static uint32_t place_no(const struct place *p) { return p == &beside ? beside_of : (uint32_t)(p - places); }
static uint32_t place_from(const struct place *p) { return p == &beside ? B2L_MFC_ENC_BYTES / 2 : 0; }

static uint32_t
place_at(const struct place *p)
{
	return B2L_MFC_ENC_AT + place_no(p) * B2L_MFC_ENC_BYTES + place_from(p);
}

/* the block's address `at` as the kernel sees it: only the first memory of a place is looked at */
static uint8_t *
seen_at(const struct place *p, uint32_t at)
{
	return p->first_at + (at - place_at(p));
}

static void
enc_clear(void *ctx, uint32_t at, uint32_t bytes)
{
	const struct place *p = ctx;

	if (at >= place_at(p) && at - place_at(p) <= p->first_bytes && bytes <= p->first_bytes - (at - place_at(p))) {
		bzero(seen_at(p, at), bytes);
		b2l_mfc_out(seen_at(p, at), bytes);
	}
}

static uint32_t enc_rd(void *ctx __unused, uint32_t reg) { return b2l_mfc_io()->rd(NULL, reg); }
static void enc_wr(void *ctx __unused, uint32_t reg, uint32_t value) { b2l_mfc_io()->wr(NULL, reg, value); }
static uint32_t enc_answer(void *ctx __unused, uint32_t ms, bool patient, uint32_t *error) { return b2l_mfc_io()->answer(NULL, ms, patient, error); }
/* CarPlay's own: it keeps the clock and the turns it has always had */
static bool for_a_car(const struct place *p) { return strncmp(p->who, "airplayd", sizeof(p->who)) == 0; }
static void enc_say(void *ctx __unused, const char *text) { say(": %s\n", text); }

static struct mfc_io
io_of(struct place *p)
{
	return (struct mfc_io){ .ctx = p, .rd = enc_rd, .wr = enc_wr, .answer = enc_answer, .clear = enc_clear, .say = enc_say };
}

/* wired memory at the place, `at` bytes into it; NULL: none */
static void *
place_memory(struct place *p, uint32_t at, uint32_t bytes, uint8_t **seen)
{
	void *memory;

	at += place_from(p);
	if (bytes > B2L_MFC_ENC_BYTES || at > B2L_MFC_ENC_BYTES - bytes || (memory = b2l_mfc_memory(bytes, seen)) == NULL) {
		return NULL;
	}
	if (b2l_mfc_place(place_no(p), at, memory, bytes) != 0) {
		b2l_mfc_memory_free(memory);
		return NULL;
	}
	b2l_mfc_out(*seen, bytes);      /* its zeros to RAM, and nothing of it left in the caches */
	return memory;
}

/* a picture's copy, with a page to read ahead into */
static uint32_t
copy_bytes(const struct place *p)
{
	return (uint32_t)round_page(p->e.set.y_stride * MFC_ROUND_UP(p->e.set.height, 16) * 3 / 2 + B2L_SYSMMU_PAGE);
}

/* a session over: the instance closed and its memory given back, or both kept for good when the block will not let go */
static void
place_end(struct place *p, const char *when)
{
	const struct mfc_io io = io_of(p);

	if (mfc_enc_close(&p->e, &io) != 0) {
		b2l_mfc_dead(when);
	}
	if (!b2l_mfc_is_dead()) {
		if (p->codec != NULL) {
			b2l_mfc_unplace(place_no(p), place_from(p) + p->first_bytes, p->codec_bytes);
			b2l_mfc_memory_free(p->codec);
		}
		if (p->first != NULL) {
			b2l_mfc_unplace(place_no(p), place_from(p), p->first_bytes);
			b2l_mfc_memory_free(p->first);
		}
		if (p->copy != NULL) {
			b2l_mfc_region_take(p->copy_region, copy_bytes(p));
			b2l_mfc_memory_free(p->copy);
		}
	}
	p->first = p->codec = p->copy = NULL;
	p->copy_at = NULL;
	p->first_at = NULL;
	p->first_bytes = p->codec_bytes = 0;
	bzero(&p->e, sizeof(p->e));
	if (p != &beside) {
		b2l_mfc_wants(1 + place_no(p), 0);
	}
}

/* a session with settled settings; its header is at the start of the stream buffer, where the kernel can read it */
static int
place_start(struct place *p, const struct mfc_enc_settings *set, const char *when)
{
	const struct mfc_io io = io_of(p);
	uint8_t *seen;
	int e;

	p->first_bytes = (uint32_t)round_page(mfc_enc_open_bytes(set));
	p->first = place_memory(p, 0, p->first_bytes, &p->first_at);
	if (p->first == NULL) {
		p->first_bytes = 0;
		return ENOMEM;
	}
	e = mfc_enc_open(&p->e, &io, set, place_at(p));
	if (e == 0) {
		p->codec_bytes = (uint32_t)round_page(p->e.codec_bytes);
		p->codec = place_memory(p, p->first_bytes, p->codec_bytes, &seen);
		e = p->codec == NULL ? ENOMEM : mfc_enc_buffers(&p->e, &io, place_at(p) + p->first_bytes);
	}
	if (e == 0) {
		b2l_mfc_out(seen_at(p, p->e.stream_at), p->e.header_bytes);
	} else {
		say(": %s: %ux%u at %u bit/s, level %u: not started: errno %d, error %#x (header %u, %u pictures kept, scratch %u)\n", when,
		    set->width, set->height, set->bitrate, set->level, e, io.rd(NULL, MFC_R_ERROR_CODE), p->e.header_bytes, p->e.dpb, p->e.scratch);
		place_end(p, when);
	}
	return e;
}

/* ---- the block proves itself ---- */

#define TEST_W          320u
#define TEST_H          192u
#define TEST_PICTURES   8u
#define TEST_KEY        5u              /* besides the first: this one is asked for */
#define TEST_FRAMES     (MFC_SESSION_MAX_DPB + 2)
#define TEST_ERROR_MAX  60u             /* the mean of the squares, luma: 30 dB. 2 Mbit/s for these is far more than needed. */
#define TEST_BYTES(ten) ((uint32_t)round_page(TEST_W * TEST_H * 3 / 2 * ((ten) ? 2 : 1)))

/* picture `n`: a slope that moves, a bright box that moves the other way */
static uint8_t
drawn_luma(uint32_t n, uint32_t x, uint32_t y)
{
	const uint32_t t = (x + 3 * n + y / 2) & 127;

	if (x - (200 - 9 * n) < 48 && y - 60 < 48) {
		return 210;
	}
	return (uint8_t)(40 + 2 * (t < 64 ? t : 127 - t));
}

static uint8_t
drawn_chroma(uint32_t n, uint32_t x, uint32_t y)
{
	return (uint8_t)((x & 1) ? 150 - y / 4 : 100 + x / 8 + n);
}

/* the same of ten bits: what eight cannot say goes with it, a slope of its own in the lowest two */
static uint32_t
drawn_ten(uint8_t eight, uint32_t x)
{
	return 4u * eight + (x >> 3 & 3);
}

struct test_frame {
	void *descriptor;
	uint8_t *memory;
	int region, slot;
};

static void
draw_ten(uint16_t *memory, uint32_t n)
{
	for (uint32_t y = 0; y < TEST_H * 3 / 2; y++) {
		for (uint32_t x = 0; x < TEST_W; x++) {
			const uint8_t eight = y < TEST_H ? drawn_luma(n, x, y) : drawn_chroma(n, x, y - TEST_H);

			memory[y * TEST_W + x] = (uint16_t)(drawn_ten(eight, x) << 6);
		}
	}
}

static void
draw(uint8_t *memory, uint32_t n)
{
	for (uint32_t y = 0; y < TEST_H; y++) {
		for (uint32_t x = 0; x < TEST_W; x++) {
			memory[y * TEST_W + x] = drawn_luma(n, x, y);
		}
	}
	for (uint32_t y = 0; y < TEST_H / 2; y++) {
		for (uint32_t x = 0; x < TEST_W; x++) {
			memory[TEST_W * TEST_H + y * TEST_W + x] = drawn_chroma(n, x, y);
		}
	}
}

/* the mean of the squares of what is wrong with a decoded picture, luma and chroma */
static uint32_t
wrong_by(const uint8_t *luma, const uint8_t *chroma, uint32_t stride, uint32_t n)
{
	uint64_t sum = 0;

	for (uint32_t y = 0; y < TEST_H; y++) {
		for (uint32_t x = 0; x < TEST_W; x++) {
			const int d = (int)luma[y * stride + x] - drawn_luma(n, x, y);

			sum += (uint64_t)(d * d);
		}
	}
	for (uint32_t y = 0; y < TEST_H / 2; y++) {
		for (uint32_t x = 0; x < TEST_W; x++) {
			const int d = (int)chroma[y * stride + x] - drawn_chroma(n, x, y);

			sum += (uint64_t)(d * d);
		}
	}
	return (uint32_t)(sum / (TEST_W * TEST_H * 3 / 2));
}

/* of ten bits, in eight's measure: sixteen of these squares are one of those */
static uint32_t
wrong_by_ten(const uint8_t *luma, const uint8_t *chroma, uint32_t stride, uint32_t n)
{
	uint64_t sum = 0;

	for (uint32_t y = 0; y < TEST_H * 3 / 2; y++) {
		const uint16_t *row = (const uint16_t *)(const void *)(y < TEST_H ? luma + y * stride : chroma + (y - TEST_H) * stride);

		for (uint32_t x = 0; x < TEST_W; x++) {
			const uint8_t eight = y < TEST_H ? drawn_luma(n, x, y) : drawn_chroma(n, x, y - TEST_H);
			const int d = (int)(row[x] >> 6) - (int)drawn_ten(eight, x);

			sum += (uint64_t)(d * d);
		}
	}
	return (uint32_t)((sum + 15) / 16 / (TEST_W * TEST_H * 3 / 2));
}

/*
 * One place encodes, another lends its addresses to a decoder of its own (the client's, if there is one, goes on with its
 * session: they are different instances). 0: right; ENOMEM: not known; else wrong.
 */
static int
self_test(bool hevc, bool ten, struct place *enc, struct place *dec)
{
	const uint32_t codec = hevc ? MFC_STREAM_HEVC : MFC_STREAM_H264, row = TEST_W * (ten ? 2 : 1), all = TEST_BYTES(ten);
	const struct mfc_io eio = io_of(enc), dio = io_of(dec);
	struct mfc_enc_settings set = { .width = TEST_W, .height = TEST_H, .y_stride = row, .uv_stride = row, .bitrate = 1000000, .fps = 30,
		.profile = MFC_ENC_HIGH, .constant = 1, .primaries = 1, .transfer = 1, .matrix = 1, .hevc = hevc, .ten = ten };
	struct mfc_stream_info probe = { 0 };
	struct mfc_session *d;
	struct test_frame *frames, source = { .region = -1 };
	uint32_t nframes = 0, right = 0, worst = 0, each = 0, second = 0, header = 0, i;
	uint8_t head[24] = { 0 };
	uint64_t begun = 0, ns = 0;
	bool none = false;
	int e;

	frames = kalloc_data(TEST_FRAMES * sizeof(*frames), Z_WAITOK | Z_ZERO);
	d = kalloc_data(sizeof(*d), Z_WAITOK | Z_ZERO);
	if (frames == NULL || d == NULL || !mfc_enc_settle(&set)) {
		e = ENOMEM;
		goto out;
	}
	if ((e = place_start(enc, &set, "self-test")) != 0) {
		goto out;
	}
	header = enc->e.header_bytes;
	memcpy(head, seen_at(enc, enc->e.stream_at), header < sizeof(head) ? header : sizeof(head));
	say(": self-test: %u bytes of header (%02x%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x), %u pictures kept, %u KB of scratch\n",
	    header, head[0], head[1], head[2], head[3], head[4], head[5], head[6], head[7], head[8], head[9], head[10], head[11], head[12], head[13],
	    head[14], head[15], head[16], enc->e.dpb, enc->e.scratch >> 10);
	/* the decoder, from the header as it was written */
	if (mfc_stream_probe(codec, seen_at(enc, enc->e.stream_at), header, &probe) != 0 || probe.shown_width != TEST_W ||
	    probe.shown_height != TEST_H || mfc_stream_wide(&probe) != ten) {
		say(": self-test: the header is not one of a %ux%u picture (%ux%u%s)\n", TEST_W, TEST_H, probe.shown_width, probe.shown_height,
		    ten && !mfc_stream_wide(&probe) ? ", of eight bits" : "");
		e = EBADMSG;
		goto out;
	}
	dec->first_bytes = MFC_SESSION_CONTEXT + (uint32_t)mfc_stream_buffer_bytes(&probe) + (8u << 20);
	dec->first = place_memory(dec, 0, dec->first_bytes, &dec->first_at);
	if (dec->first == NULL) {
		dec->first_bytes = 0;
		e = ENOMEM;
		goto out;
	}
	e = mfc_session_open(d, &dio, codec, place_at(dec), dec->first_bytes, mfc_stream_buffer_bytes(&probe));
	if (e == 0 && (e = mfc_session_rows_of(d, b2l_mfc_rows(ten ? B2L_MFC_HEVC10 : codec))) == 0 && (e = mfc_session_decode_order(d)) == 0) {
		memcpy(seen_at(dec, d->cpb_at), seen_at(enc, enc->e.stream_at), header);
		bzero(seen_at(dec, d->cpb_at) + header, MFC_STREAM_PAD);
		b2l_mfc_out(seen_at(dec, d->cpb_at), header + MFC_STREAM_PAD);
		e = mfc_session_header(d, &dio, header, &probe);
	}
	if (e == 0) {
		e = mfc_session_buffers(d, &dio);
	}
	if (e != 0) {
		say(": self-test: the decoder does not take the header: errno %d, error %#x\n", e, dio.rd(NULL, MFC_R_ERROR_CODE));
		goto out;
	}
	second = (uint32_t)round_page(d->plane0);
	each = second + (uint32_t)round_page(d->plane1);
	source.descriptor = b2l_mfc_memory(all, &source.memory);
	source.region = source.descriptor == NULL ? -1 : b2l_mfc_region_give(source.descriptor, all);
	none = source.region < 0;
	for (nframes = 0; nframes < d->slots + 2 && nframes < TEST_FRAMES && !none; nframes++) {
		frames[nframes].slot = -1;
		frames[nframes].descriptor = b2l_mfc_memory(each, &frames[nframes].memory);
		frames[nframes].region = frames[nframes].descriptor == NULL ? -1 : b2l_mfc_region_give(frames[nframes].descriptor, each);
		none = frames[nframes].region < 0;
	}
	if (none) {
		e = ENOMEM;
		goto out;
	}
	for (uint32_t n = 0; n < TEST_PICTURES; n++) {
		const bool key = n == 0 || n == TEST_KEY;
		const uint8_t *stream = seen_at(enc, enc->e.stream_at);
		struct mfc_enc_result r;
		struct mfc_frame_result shown;
		struct test_frame *f = NULL;
		uint32_t kind, wrong;

		if (ten) {
			draw_ten((uint16_t *)(void *)source.memory, n);
		} else {
			draw(source.memory, n);
		}
		b2l_mfc_out(source.memory, all);
		begun = mach_absolute_time();
		e = mfc_enc_frame(&enc->e, &eio, b2l_mfc_region_at((uint32_t)source.region), b2l_mfc_region_at((uint32_t)source.region) + row * TEST_H,
		    n == TEST_KEY ? MFC_ENC_KEY : 0, 33, n == 3 ? 2000000 : 0, &r);
		ns += mach_absolute_time() - begun;
		if (e != 0) {
			say(": self-test: picture %u: errno %d, error %#x, %u bytes\n", n, e, r.error_code, r.bytes);
			break;
		}
		b2l_mfc_out(stream, r.bytes);
		kind = mfc_enc_slice_of(stream, r.bytes, hevc);
		if (kind != (key ? 5u : 1u) || r.bytes > d->cpb_bytes - MFC_STREAM_PAD) {
			say(": self-test: picture %u came as kind %u (the firmware's type %u) of %u bytes, where %u was due\n", n, kind, r.type, r.bytes,
			    key ? 5 : 1);
			e = EBADMSG;
			break;
		}
		for (i = 0; i < nframes && f == NULL; i++) {
			f = frames[i].slot < 0 || !((d->used | d->pending) & (1u << frames[i].slot)) ? &frames[i] : NULL;
		}
		if (f == NULL) {
			e = ENOSPC;
			break;
		}
		f->slot = -1;
		memcpy(seen_at(dec, d->cpb_at), stream, r.bytes);
		bzero(seen_at(dec, d->cpb_at) + r.bytes, MFC_STREAM_PAD);
		b2l_mfc_out(seen_at(dec, d->cpb_at), r.bytes + MFC_STREAM_PAD);
		b2l_mfc_out(f->memory, each);
		e = mfc_session_frame(d, &dio, r.bytes, n, key ? MFC_FRAME_SYNC : 0, b2l_mfc_region_at((uint32_t)f->region),
		    b2l_mfc_region_at((uint32_t)f->region) + second, &shown);
		if (e != 0) {
			say(": self-test: picture %u does not decode: errno %d, error %#x\n", n, e, shown.error_code);
			break;
		}
		for (i = 0; i < nframes; i++) {
			if (frames[i].slot == shown.slot) {
				frames[i].slot = -1;
			}
		}
		f->slot = shown.slot;
		b2l_mfc_out(f->memory, each);
		wrong = !shown.shown || shown.shown_damaged || shown.shown_slot != f->slot ? 65025 :
		    (ten ? wrong_by_ten : wrong_by)(f->memory + d->crop_y * d->stride + d->crop_x * (ten ? 2 : 1),
		    f->memory + second + d->crop_y / 2 * d->stride + d->crop_x * (ten ? 2 : 1), d->stride, n);
		worst = wrong > worst ? wrong : worst;
		right += wrong <= TEST_ERROR_MAX;
		if (wrong > TEST_ERROR_MAX) {
			say(": self-test: picture %u is wrong by %u where %u is allowed\n", n, wrong, TEST_ERROR_MAX);
		}
	}
	absolutetime_to_nanoseconds(ns, &ns);
	say(": self-test: %u of %u pictures right, the worst by %u; %llu us each\n", right, TEST_PICTURES, worst, ns / 1000 / TEST_PICTURES);
	if (e == 0 && right != TEST_PICTURES) {
		e = EBADMSG;
	}
out:
	if (d != NULL && d->state != MFC_S_CLOSED && (mfc_session_close(d, &dio) != 0 || mfc_session_dead(d))) {
		b2l_mfc_dead("encoder (self-test, the decoder)");
	}
	place_end(enc, "encoder (self-test)");
	place_end(dec, "encoder (self-test)");
	if (!b2l_mfc_is_dead()) {
		(void)b2l_mfc_faults("encoder (self-test)");
		for (i = 0; i < nframes; i++) {
			if (frames[i].region >= 0) {
				b2l_mfc_region_take((uint32_t)frames[i].region, each);
			}
			if (frames[i].descriptor != NULL) {
				b2l_mfc_memory_free(frames[i].descriptor);
			}
		}
		if (source.region >= 0) {
			b2l_mfc_region_take((uint32_t)source.region, all);
		}
		if (source.descriptor != NULL) {
			b2l_mfc_memory_free(source.descriptor);
		}
	}
	if (frames != NULL) {
		kfree_data(frames, TEST_FRAMES * sizeof(*frames));
	}
	if (d != NULL) {
		kfree_data(d, sizeof(*d));
	}
	return b2l_mfc_is_dead() ? EIO : e;
}

/* ---- the devices ---- */

static int
enc_dev_open(dev_t dev, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	const uint32_t n = (uint32_t)minor(dev);
	struct place *const place = &places[n < B2L_MFC_ENC_CLIENTS ? n : 0];
	char name[32] = "";
	bool test;
	int e;

	/* as the decoder's: a guard against chance, not a lock on the door */
	proc_selfname(name, sizeof(name));
	if (n >= B2L_MFC_ENC_CLIENTS || (strncmp(name, "airplayd", sizeof(name)) != 0 && strncmp(name, "cameracaptured", sizeof(name)) != 0 &&
	    strncmp(name, "videocodecd", sizeof(name)) != 0)) {
		return EPERM;
	}
	b2l_mfc_lock();
	if (tested == WRONG || b2l_mfc_is_dead()) {
		b2l_mfc_unlock();
		return ENXIO;
	}
	if (place->open || testing) {
		b2l_mfc_unlock();
		return EBUSY;
	}
	test = testing = tested == UNTESTED;
	place->open = true;
	b2l_mfc_unlock();

	/* the mark goes to the disk with no lock held */
	if (test && !b2l_try_begin(MARK)) {
		b2l_mfc_lock();
		say(": THE LAST TRIES NEVER ENDED (%s): the block does not encode with this kernel, the processor does\n", MARK);
		tested = WRONG;
		testing = place->open = false;
		b2l_mfc_unlock();
		return ENXIO;
	}
	b2l_mfc_lock();
	e = b2l_mfc_enter();
	if (e == 0 && test) {
		e = self_test(false, false, &places[0], &places[1]);
		if (e != ENOMEM) {
			tested = e == 0 ? RIGHT : WRONG;
		}
		say(": %s\n", e == 0 ? "RIGHT: CarPlay's picture and films go to the block" : e == ENOMEM ? "no memory for the test: tried again at the next open" :
		    "NOT RIGHT: the processor goes on encoding, until the next boot");
		if (e != 0) {
			b2l_mfc_leave();
			e = e == ENOMEM ? EBUSY : ENXIO;
		}
	}
	if (test) {
		testing = false;
	}
	if (e != 0) {
		place->open = false;
	} else {
		memcpy(place->who, name, sizeof(place->who) - 1);
	}
	b2l_mfc_unlock();
	if (test) {
		b2l_try_end(MARK);
	}
	return e;
}

static void
session_said(struct place *p)
{
	uint64_t us, ms;

	if (p->e.state == MFC_E_CLOSED || sessions_said >= SESSIONS_SAID) {
		return;
	}
	sessions_said++;
	absolutetime_to_nanoseconds(p->ns, &us);
	absolutetime_to_nanoseconds(mach_absolute_time() - p->since, &ms);
	us /= 1000;
	ms = ms / 1000000 + 1;
	say(" %u: %s's session ends: %u pictures of %ux%u in %llu ms (%u of them key, %u copied first), %llu kbit/s, %llu us each, %u errors\n", (uint32_t)(p - places),
	    p->who, p->pictures, p->e.set.width, p->e.set.height, ms, p->keys, p->copied, p->bytes * 8 / ms, p->pictures != 0 ? us / p->pictures : 0, p->e.n_errors);
}

static int
enc_dev_close(dev_t dev, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	struct place *const place = &places[minor(dev) % B2L_MFC_ENC_CLIENTS];

	b2l_mfc_lock();
	session_said(place);
	place_end(place, "encoder (close)");
	if (!b2l_mfc_is_dead()) {
		(void)b2l_mfc_faults("encoder (close)");
	}
	b2l_mfc_leave();
	place->open = false;
	b2l_mfc_unlock();
	return 0;
}

/* A surface as a picture, held; or ENXIO: another format, or not all of the picture is in it. `ten': of two bytes a sample. */
static int
picture(uint32_t surface, uint32_t width, uint32_t height, bool ten, struct b2l_mfc_frame *f)
{
	const uint32_t row = width * (ten ? 2 : 1);

	if (b2l_mfc_frame(surface, f) != 0) {
		return ENXIO;
	}
	if ((ten ? f->format != FORMAT_X420 && f->format != FORMAT_XF20 : f->format != FORMAT_420V && f->format != FORMAT_420F) || f->width < width ||
	    f->height < height || height < 2 || f->y_stride < row || f->uv_stride < row || f->y_room < (uint64_t)f->y_stride * (height - 1) + row ||
	    f->uv_room < (uint64_t)f->uv_stride * (height / 2 - 1) + row) {
		static uint32_t said;

		if (said++ < 8) {
			say(": a surface of %ux%u, format %#x, rows of %u and %u, planes at %u and %u with room for %u and %u, will not do for %ux%u\n",
			    f->width, f->height, f->format, f->y_stride, f->uv_stride, f->y_offset, f->uv_offset, f->y_room, f->uv_room, width, height);
		}
		b2l_mfc_frame_done(f->hold);
		return ENXIO;
	}
	return 0;
}

/*
 * Can the block read the picture where it is? It reads whole blocks of 16 rows, and a film's 1080 rows are not a multiple:
 * a surface that ends its luma right after them would lend the encoder its chroma's first rows. `across': a row's samples, in whole
 * blocks, as bytes. Rows of `stride` bytes; 0: any the block takes.
 */
static bool
readable(const struct b2l_mfc_frame *f, uint32_t across, uint32_t height, uint32_t stride)
{
	const uint32_t rows = (uint32_t)MFC_ROUND_UP(height, 16);

	return f->y_stride == f->uv_stride && (stride != 0 ? f->y_stride == stride : (f->y_stride & 15) == 0 && f->y_stride <= 8192) &&
	    f->y_stride >= across && (f->y_offset & 0xff) == 0 && (f->uv_offset & 0xff) == 0 &&
	    f->y_room >= (uint64_t)f->y_stride * rows && f->uv_room >= (uint64_t)f->uv_stride * rows / 2 &&
	    f->bytes <= B2L_MFC_FRAME_BYTES - B2L_SYSMMU_PAGE;
}

/* one plane into the session's copy: its last sample and its last row go on to the end of the blocks. `width', `across', `sample' in bytes */
static void
copy_plane(uint8_t *to, uint32_t to_stride, const uint8_t *from, uint32_t from_stride, uint32_t width, uint32_t across, uint32_t height, uint32_t rows,
    uint32_t sample)
{
	for (uint32_t y = 0; y < rows; y++, to += to_stride) {
		if (y < height) {
			memcpy(to, from + (uint64_t)y * from_stride, width);
			for (uint32_t x = width; x < across; x++) {
				to[x] = to[x - sample];
			}
		} else {
			memcpy(to, to - to_stride, across);
		}
	}
}

/* a picture the block cannot read where it is, copied to where it can; its place there, or -1 */
static int
copied(struct place *p, const struct b2l_mfc_frame *f)
{
	const struct mfc_enc_settings *s = &p->e.set;
	const uint32_t rows = (uint32_t)MFC_ROUND_UP(s->height, 16), bytes = s->ten ? 2 : 1, across = bytes * (uint32_t)MFC_ROUND_UP(s->width, 16);

	if (p->copy == NULL) {
		int region = -1;

		p->copy = b2l_mfc_memory(copy_bytes(p), &p->copy_at);
		if (p->copy == NULL || (region = b2l_mfc_region_give(p->copy, copy_bytes(p))) < 0) {
			if (p->copy != NULL) {
				b2l_mfc_memory_free(p->copy);
				p->copy = NULL;
			}
			return -1;
		}
		p->copy_region = (uint32_t)region;
	}
	copy_plane(p->copy_at, s->y_stride, f->memory + f->y_offset, f->y_stride, s->width * bytes, across, s->height, rows, bytes);
	copy_plane(p->copy_at + s->y_stride * rows, s->y_stride, f->memory + f->uv_offset, f->uv_stride, s->width * bytes, across, s->height / 2, rows / 2,
	    2 * bytes);
	b2l_mfc_out(p->copy_at, s->y_stride * rows * 3 / 2);
	p->copied++;
	return (int)p->copy_region;
}

/* four bytes of what the block says of its stream, as they are read; 0 past its end */
static uint32_t
header_word(const struct b2l_mfc_enc_open *o, uint32_t word)
{
	const uint8_t *b = o->header + 4 * word;

	return 4 * word + 4 > o->header_bytes ? 0 : (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* may HEVC be tried now, in this client's place? Not over a session of its own, and not while a car's picture is encoded: the test holds
 * the block for about 50 ms */
static bool
hevc_may(const struct place *p)
{
	for (uint32_t i = 0; i < B2L_MFC_ENC_CLIENTS; i++) {
		if (places[i].open && for_a_car(&places[i])) {
			return false;
		}
	}
	return p->e.state == MFC_E_CLOSED;
}

/*
 * Is what the block encodes as HEVC right, of eight bits or of ten? Tested once each, before the first session that wants it, in that
 * client's own place. 0: it is. With no lock held: the mark goes to the disk.
 */
static int
hevc_ready(struct place *p, int which)
{
	const bool ten = which == MAIN10;
	const char *const mark = ten ? MARK_TEN : MARK_HEVC, *const what = ten ? "HEVC of ten bits" : "HEVC";
	int e = 0;
	bool test = false;

	b2l_mfc_lock();
	if (b2l_mfc_is_dead() || hevc_tested[which] == WRONG) {
		e = ENXIO;
	} else if (hevc_tested[which] == UNTESTED) {
		if (hevc_testing || !hevc_may(p)) {
			e = EBUSY;
		} else {
			test = hevc_testing = true;
		}
	}
	b2l_mfc_unlock();
	if (!test) {
		return e;
	}
	const bool may = b2l_try_begin(mark);

	b2l_mfc_lock();
	if (!may) {
		e = ENXIO;
		hevc_tested[which] = WRONG;
		say(": THE LAST TRIES OF %s NEVER ENDED (%s): it stays with the processor\n", what, mark);
	} else {
		e = hevc_may(p) ? b2l_mfc_codec_known(ten ? B2L_MFC_HEVC10 : MFC_STREAM_HEVC) : EBUSY;
		if (e == 0) {
			beside_of = place_no(p);
			e = self_test(true, ten, p, &beside);
		}
		if (e != ENOMEM && e != EBUSY) {
			hevc_tested[which] = e == 0 ? RIGHT : WRONG;
		}
		say(": %s: %s\n", what, e == 0 ? "RIGHT: films go to the block" : e == ENOMEM || e == EBUSY ? "not tested just now: again at the next film" :
		    "NOT RIGHT: the processor goes on encoding it, until the next boot");
		e = e == 0 || e == ENOMEM || e == EBUSY ? e : ENXIO;
	}
	hevc_testing = false;
	b2l_mfc_unlock();
	if (may) {
		b2l_try_end(mark);
	}
	return e;
}

/* MAIN, MAIN10; HEVCS: it is H.264 that is asked for */
static int
hevc_asked(const struct b2l_mfc_enc_open *o)
{
	return o->profile == B2L_MFC_ENC_HEVC ? MAIN : o->profile == B2L_MFC_ENC_HEVC10 ? MAIN10 : HEVCS;
}

static int
session_open(struct place *p, struct b2l_mfc_enc_open *o)
{
	struct mfc_enc_settings set = { .width = o->width, .height = o->height, .bitrate = o->bitrate, .fps = o->fps,
		.profile = hevc_asked(o) != HEVCS ? MFC_ENC_MAIN : o->profile, .level = o->level, .constant = o->constant,
		.primaries = o->primaries, .transfer = o->transfer, .matrix = o->matrix,
		.hevc = hevc_asked(o) != HEVCS, .ten = hevc_asked(o) == MAIN10 };
	const uint32_t bytes = set.ten ? 2 : 1;
	struct b2l_mfc_frame f;
	int e;

	if (o->abi != B2L_MFC_ENC_ABI) {
		return EINVAL;
	}
	if (p->e.state != MFC_E_CLOSED) {
		return EBUSY;
	}
	if (picture(o->surface, o->width, o->height, set.ten, &f) != 0) {
		return ENXIO;
	}
	set.y_stride = set.uv_stride = readable(&f, bytes * (uint32_t)MFC_ROUND_UP(o->width, 16), o->height, 0) ? f.y_stride :
	    (uint32_t)MFC_ROUND_UP(o->width * bytes, 64);
	set.full_range = f.format == FORMAT_420F || f.format == FORMAT_XF20;
	b2l_mfc_frame_done(f.hold);
	if (!mfc_enc_settle(&set)) {
		return EINVAL;
	}
	if ((e = place_start(p, &set, "device")) != 0) {
		return b2l_mfc_is_dead() ? EIO : e;
	}
	if (p->e.header_bytes > sizeof(o->header)) {
		place_end(p, "encoder (open)");
		return EBADMSG;
	}
	p->pictures = p->keys = p->copied = 0;
	p->bytes = p->ns = 0;
	p->since = mach_absolute_time();
	if (!for_a_car(p)) {
		const struct b2l_mfc_load load = { .width = set.width, .height = set.height, .fps = set.fps, .bits = set.bitrate,
			.frame_bytes = set.y_stride * (uint32_t)MFC_ROUND_UP(set.height, 16) * 3 / 2, .wide = set.ten, .encode = true };

		b2l_mfc_wants(1 + place_no(p), b2l_mfc_khz_for(&load));
	}
	o->header_bytes = p->e.header_bytes;
	o->stream_room = p->e.stream_bytes;
	memcpy(o->header, seen_at(p, p->e.stream_at), p->e.header_bytes);
	if (sessions_said < SESSIONS_SAID) {
		say(" %u: %s: %s%ux%u in rows of %u, %u kbit/s (%s), %u a second, profile %u, level %u\n", (uint32_t)(p - places), p->who,
		    set.ten ? "HEVC of ten bits, " : set.hevc ? "HEVC, " : "", set.width, set.height, set.y_stride, set.bitrate / 1000, set.constant ? "a limit" : "an average", set.fps,
		    set.profile, set.level);
		/* (how the picture's levels are to be read is in it: a car that shows it too bright, or not) */
		say(" %u: levels %s, colours %u %u %u; its header %08x %08x %08x %08x %08x\n", (uint32_t)(p - places), set.ten ? set.full_range ? "0 to 1023" : "64 to 940" : set.full_range ? "0 to 255" : "16 to 235",
		    set.primaries, set.transfer, set.matrix, header_word(o, 0), header_word(o, 1), header_word(o, 2), header_word(o, 3), header_word(o, 4));
	}
	return 0;
}

static int
session_frame(struct place *p, struct b2l_mfc_enc_frame *o)
{
	const struct mfc_io io = io_of(p);
	struct mfc_enc_result r = { 0 };
	struct b2l_mfc_frame f;
	uint64_t begun;
	uint8_t *stream;
	uint32_t y, uv;
	bool there;
	int e, region;

	o->bytes = o->is_key = o->error_code = 0;
	if (p->e.state != MFC_E_RUNNING || picture(o->surface, p->e.set.width, p->e.set.height, p->e.set.ten, &f) != 0) {
		return ENXIO;
	}
	begun = mach_absolute_time();
	if (!for_a_car(p)) {
		b2l_mfc_worked();
	}
	/* what a program drew with the processor to where the block reads, and what the graphics drew to where the processor does */
	b2l_mfc_out(f.memory, f.bytes);
	there = readable(&f, (uint32_t)MFC_ROUND_UP(p->e.set.width, 16) * (p->e.set.ten ? 2 : 1), p->e.set.height, p->e.set.y_stride);
	region = there ? b2l_mfc_region_give(f.descriptor, f.bytes) : copied(p, &f);
	if (region < 0) {
		b2l_mfc_frame_done(f.hold);
		return ENOMEM;
	}
	y = b2l_mfc_region_at((uint32_t)region) + (there ? f.y_offset : 0);
	uv = b2l_mfc_region_at((uint32_t)region) + (there ? f.uv_offset : p->e.set.y_stride * (uint32_t)MFC_ROUND_UP(p->e.set.height, 16));
	if (there) {
		(void)b2l_mfc_tail((uint32_t)region, f.bytes, true);
	}
	e = mfc_enc_frame(&p->e, &io, y, uv, o->key ? MFC_ENC_KEY : 0, o->ms, o->bitrate, &r);
	p->ns += mach_absolute_time() - begun;
	o->error_code = r.error_code;
	if (p->e.state == MFC_E_DEAD) {
		b2l_mfc_dead("encoder (a picture)");    /* the surface stays held, and at its place: the block may read it yet */
		return EIO;
	}
	if (there) {
		(void)b2l_mfc_tail((uint32_t)region, f.bytes, false);
		b2l_mfc_region_take((uint32_t)region, f.bytes);
	}
	b2l_mfc_frame_done(f.hold);
	if (e != 0) {
		say(" %u: %s: picture %u: errno %d, error %#x, %u bytes: the processor goes on with it\n", (uint32_t)(p - places), p->who, p->pictures, e,
		    r.error_code, r.bytes);
		return e;
	}
	stream = seen_at(p, p->e.stream_at);
	b2l_mfc_out(stream, r.bytes);           /* the block wrote them: the caches have the ones from before */
	o->is_key = mfc_enc_slice_of(stream, r.bytes < 4096 ? r.bytes : 4096, p->e.set.hevc) == 5;
	if ((e = copyout(stream, (user_addr_t)o->stream, r.bytes)) != 0) {
		return e;
	}
	o->bytes = r.bytes;
	p->pictures++;
	p->keys += o->is_key;
	p->bytes += r.bytes;
	return 0;
}

/* Round 171, for the Wi-Fi radio (osfmk/arm64/b2l_wifi_doze.h): how long ago a picture was last encoded, for a car or a film. */
static uint64_t encoded_at;
uint32_t b2l_mfc_encoded_ms_ago(void);
uint32_t
b2l_mfc_encoded_ms_ago(void)
{
	const uint64_t at = __atomic_load_n(&encoded_at, __ATOMIC_RELAXED);
	uint64_t ns = 0;

	if (at == 0) {
		return UINT32_MAX;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - at, &ns);
	return ns / NSEC_PER_MSEC > UINT32_MAX ? UINT32_MAX : (uint32_t)(ns / NSEC_PER_MSEC);
}

static int
enc_dev_ioctl(dev_t dev, u_long cmd, caddr_t data, int flag __unused, struct proc *proc __unused)
{
	struct place *const p = &places[minor(dev) % B2L_MFC_ENC_CLIENTS];
	const int which = cmd == B2L_MFC_ENC_OPEN ? hevc_asked((struct b2l_mfc_enc_open *)(void *)data) : HEVCS;
	int e;

	if (which != HEVCS && (e = hevc_ready(p, which)) != 0) {
		return e;
	}
	b2l_mfc_lock();
	if (b2l_mfc_is_dead()) {
		e = EIO;
	} else if (cmd == B2L_MFC_ENC_OPEN) {
		e = session_open(p, (struct b2l_mfc_enc_open *)(void *)data);
	} else if (cmd == B2L_MFC_ENC_FRAME) {
		e = session_frame(p, (struct b2l_mfc_enc_frame *)(void *)data);
		__atomic_store_n(&encoded_at, mach_absolute_time(), __ATOMIC_RELAXED);
	} else if (cmd == B2L_MFC_ENC_CLOSE) {
		session_said(p);
		place_end(p, "encoder (the client's close)");
		e = b2l_mfc_is_dead() ? EIO : 0;
	} else {
		e = ENOTTY;
	}
	b2l_mfc_unlock();
	return e;
}

static const struct cdevsw enc_cdevsw = {
	.d_open = enc_dev_open, .d_close = enc_dev_close, .d_read = eno_rdwrt,
	.d_write = eno_rdwrt, .d_ioctl = enc_dev_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

/* from b2l_mfc_decoder_init(): the decoder's device is there */
void
b2l_mfc_encoder_init(void)
{
	int major, on = 1, hevc = 1, ten = 1;

	PE_parse_boot_argn("b2l_mfc_enc", &on, sizeof(on));
	if (on != 1) {
		say(": b2l_mfc_enc=%d: no device, the processor encodes\n", on);
		return;
	}
	PE_parse_boot_argn("b2l_mfc_enc_hevc", &hevc, sizeof(hevc));
	PE_parse_boot_argn("b2l_mfc_enc_ten", &ten, sizeof(ten));
	hevc_tested[MAIN] = hevc == 0 ? WRONG : UNTESTED;
	hevc_tested[MAIN10] = hevc == 0 || ten == 0 ? WRONG : UNTESTED;
	major = cdevsw_add(-1, &enc_cdevsw);
	for (uint32_t i = 0; i < B2L_MFC_ENC_CLIENTS; i++) {
		if (major < 0 || devfs_make_node(makedev(major, i), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, B2L_MFC_ENC_NODE "%u", i) == NULL) {
			say(": /dev/" B2L_MFC_ENC_NODE "%u could not be made\n", i);
			return;
		}
	}
	say(": /dev/" B2L_MFC_ENC_NODE "0 and 1 are there; the block is tested as an encoder when one is first opened\n");
}
#endif /* ARM64_BOARD_CONFIG_B2L */
