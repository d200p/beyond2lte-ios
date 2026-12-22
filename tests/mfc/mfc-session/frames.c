// SPDX-License-Identifier: MIT-0
/*
 * tools/mfc-session/frames.c: parts 3 and 4 of tools/mfc_session_test.c: a client that holds frames the way the decoder
 * library does, made-up streams run through a session, and the error paths: no damaged picture goes out unmarked, and
 * from the next sync frame on every picture goes out clean again.
 */
#include "mfc-session/test.h"

/* ---- 3 and 4: frames ---- */

void
client_init(struct client *c, const struct mfc_session *s)
{
	memset(c, 0, sizeof(*c));
	for (int i = 0; i < 32; i++) {
		c->slot_frame[i] = -1;
	}
	c->nframes = s->slots + MFC_CLIENT_SPARE;
}

static int
client_free_frame(struct client *c)
{
	uint32_t start = rnd(c->nframes);

	for (uint32_t k = 0; k < c->nframes; k++) {
		uint32_t f = (start + k) % c->nframes;

		if (!c->busy[f] && c->hold[f] == 0) {
			return (int)f;
		}
	}
	return -1;
}

/*
 * One call as the decoder library makes it. `expect_clean`: by tag, whether the picture of that tag must be sound
 * (NULL: not checked). The session's error.
 */
int
client_step(struct client *c, struct mfc_session *s, const struct au *au, uint32_t tag, const uint8_t *must_be_sound, bool *finished)
{
	struct mfc_frame_result r;
	uint32_t flags = (au == NULL ? MFC_FRAME_LAST : 0) | (au != NULL && au->type == AU_IDR ? MFC_FRAME_SYNC : 0);
	int f = client_free_frame(c), e;

	CHECK(f >= 0, "the client has no free frame of %u", c->nframes);
	if (f < 0) {
		return ENOSPC;
	}
	if (au != NULL) {
		put_stream(s, au, sizeof(*au));
	}
	e = mfc_session_frame(s, &io, au != NULL ? sizeof(*au) : 0, tag, flags, frame_y(f), frame_uv(f), &r);
	if (finished != NULL) {
		*finished = r.finished;
	}
	for (uint32_t i = 0; i < c->nframes; i++) {
		if (c->hold[i] > 0) {
			c->hold[i]--;
		}
	}
	if (e == EBADMSG) {
		c->n_refused++;
	}
	if (e != 0 && e != ESTALE) {
		CHECK(r.slot == -1 && !r.shown, "an error %d with a slot %d or a frame shown", e, r.slot);
		return e;
	}
	if (r.slot >= 0) {
		CHECK(r.slot < (int)s->slots, "slot %d of %u", r.slot, s->slots);
		if (c->slot_frame[r.slot] >= 0) {
			c->busy[c->slot_frame[r.slot]] = false;
		}
		c->slot_frame[r.slot] = f;
		c->busy[f] = true;
	}
	if (r.shown) {
		if (r.shown_damaged) {
			c->n_dropped++;
			if (r.shown_tag < 4096) {
				c->dropped[r.shown_tag]++;
			}
		} else {
			int shown = r.shown_slot >= 0 ? c->slot_frame[r.shown_slot] : -1;

			CHECK(shown >= 0, "a frame shown from slot %d, which has none", r.shown_slot);
			if (shown >= 0) {
				CHECK(frame_is(shown, s->plane0, s->plane1, r.shown_tag, true), "the frame shown as tag %u is not that picture, sound", r.shown_tag);
				c->hold[shown] = 1 + (int)rnd(HOLD_MAX);
			}
			c->n_out++;
			if (r.shown_tag < 4096) {
				c->out[r.shown_tag]++;
				CHECK(c->out[r.shown_tag] == 1, "tag %u shown %u times", r.shown_tag, c->out[r.shown_tag]);
				CHECK(must_be_sound == NULL || must_be_sound[r.shown_tag], "tag %u went out unmarked, and it is not a sound picture", r.shown_tag);
			} else {
				CHECK(false, "a tag never given: %u", r.shown_tag);
			}
		}
	}
	/* what the block no longer holds goes back to the pool (unless the client still shows it) */
	for (uint32_t i = 0; i < 32; i++) {
		if (c->slot_frame[i] >= 0 && !(r.held & (1u << i))) {
			c->busy[c->slot_frame[i]] = false;
			c->slot_frame[i] = -1;
		}
	}
	return e;
}

/* a made-up stream of n access units; sound[i]: whether tag i's picture must come out, and clean */
static void
make_stream(struct au *aus, uint8_t *sound, uint32_t n, const struct hdr *h, uint32_t gop, uint32_t error_every, uint32_t error_flags)
{
	uint32_t poc_base = 0, in_gop = 0;
	bool gop_sound = true, gop_flagged = false;

	for (uint32_t i = 0; i < n; i++) {
		struct au *a = &aus[i];

		memset(a, 0, sizeof(*a));
		a->magic = AU_MAGIC;
		if (i == 0 || in_gop >= gop) {
			a->type = AU_IDR;
			in_gop = 0;
			poc_base = 0;
			gop_sound = true;
			gop_flagged = false;
		} else if (h->reorder > 0 && in_gop % (h->reorder + 1) != 1) {
			a->type = AU_NONREF;
		} else {
			a->type = AU_REF;
		}
		/* display order: a reference comes `reorder` pictures ahead of the non-references decoded after it */
		if (a->type == AU_IDR) {
			a->poc = 0;
		} else if (a->type == AU_REF) {
			poc_base += h->reorder + 1;
			a->poc = poc_base;
		} else {
			a->poc = poc_base - (h->reorder + 1) + ((in_gop - 1) % (h->reorder + 1));
		}
		if (error_every != 0 && i != 0 && i % error_every == error_every - 1 && a->type != AU_IDR) {
			a->flags = error_flags;
			if (error_flags & (AU_REFUSED | AU_CONCEALED)) {
				gop_sound = false;
			}
		}
		/*
		 * 1: the picture must come out, once, unmarked. 0: it must not come out unmarked. 2: either (its picture is sound,
		 * and it follows a warning or a frame flagged when shown, after which the session trusts nothing until the next
		 * sync frame: when exactly the mark falls depends on when the flagged frame is shown).
		 */
		sound[i] = !gop_sound || (a->flags & AU_FLAG_SHOWN) ? 0 : gop_flagged || (a->flags & AU_WARN_ONLY) ? 2 : 1;
		if (a->flags & (AU_FLAG_SHOWN | AU_WARN_ONLY)) {
			gop_flagged = true;
		}
		in_gop++;
	}
}

static void
run_stream(uint32_t width, uint32_t height, uint32_t dpb, uint32_t reorder, uint32_t refs, uint32_t n, uint32_t gop, uint32_t error_every,
    uint32_t error_flags, bool used_reports_unshown, const char *what)
{
	static struct au aus[4096];
	static uint8_t sound[4096];
	static struct client c;
	struct mfc_session s;
	struct hdr h = header_of(width, height, dpb, reorder, refs);
	bool finished = false, exact = (error_flags & AU_DROP_UNSHOWN) == 0;
	uint32_t guard = 0, want = 0, got = 0;
	int e;

	current = what;
	model_reset();
	M.used_reports_unshown = used_reports_unshown;
	CHECK(start(&s, &h, 256 << 10) == 0, "%s: start", what);
	client_init(&c, &s);
	make_stream(aus, sound, n, &h, gop, error_every, error_flags);
	for (uint32_t i = 0; i < n; i++) {
		e = client_step(&c, &s, &aus[i], i, sound, NULL);
		CHECK(e == 0 || (e == EBADMSG && (aus[i].flags & AU_REFUSED)), "%s: access unit %u: error %d", what, i, e);
		if (e != 0 && e != EBADMSG) {
			break;
		}
		CHECK((s.used | s.pending) == (s.used | s.pending) && s.state == MFC_S_RUNNING, "%s: state %d", what, s.state);
		if (start_decode_order && error_every == 0) {
			/* decoding order: the picture of this access unit is out already, nothing waits for a later call or a drain */
			CHECK(s.pending == 0 && c.out[i] == 1, "%s: decoding order: after access unit %u, pending %#x, out %u", what, i, s.pending,
			    c.out[i]);
		}
	}
	while (!finished && guard++ < 100) {
		e = client_step(&c, &s, NULL, 0xffff, sound, &finished);
		CHECK(e == 0, "%s: a drain call: error %d", what, e);
		if (e != 0) {
			break;
		}
	}
	CHECK(finished && s.state == MFC_S_DONE, "%s: the drain did not finish (state %d)", what, s.state);
	for (uint32_t i = 0; i < n; i++) {
		if (sound[i] == 1) {
			want++;
			got += c.out[i];
			if (exact) {
				CHECK(c.out[i] == 1, "%s: tag %u (sound) came out %u times, dropped %u times", what, i, c.out[i], c.dropped[i]);
			}
		} else if (sound[i] == 0) {
			CHECK(c.out[i] == 0, "%s: tag %u (not sound) went out unmarked", what, i);
		}
	}
	if (!exact && error_every > 2 * (reorder + 1)) {
		/*
		 * frames the firmware forgot never come out: most of the others still do. Not asked when the errors come closer
		 * together than the pictures are shown: every sound picture may then still be unshown when it is forgotten (an
		 * error every 3 access units with 3 pictures of reordering: none of a GOP's first two is out before the third).
		 */
		CHECK(got * 4 >= want, "%s: only %u of %u sound pictures came out", what, got, want);
	}
	CHECK(M.violations == 0, "%s: the model: %s (%u)", what, M.why, M.violations);
	CHECK(mfc_session_close(&s, &io) == 0 && s.state == MFC_S_CLOSED, "%s: close", what);
	for (uint32_t i = 0; i < WINDOW_BYTES; i += 4096) {
		/* (the model's fill bytes: nothing else wrote the session's memory past what was laid out) */
		if (i >= (s.codec_at - WINDOW_BASE) + s.codec_bytes) {
			CHECK(M.window[i] == 0x33, "%s: the block's memory past the session's buffers was written at %#x", what, i);
			break;
		}
	}
}

void
test_streams(void)
{
	char what[100];

	/* sound streams: every picture out once, in every shape */
	for (uint32_t reorder = 0; reorder <= 3; reorder++) {
		for (uint32_t refs = 1; refs <= 4; refs += 3) {
			for (int unshown = 0; unshown <= 1; unshown++) {
				snprintf(what, sizeof(what), "sound, reorder %u, refs %u, used%s", reorder, refs, unshown ? " reports unshown" : "");
				run_stream(640, 368, refs + reorder, reorder, refs, 400, 30, 0, 0, unshown, what);
			}
		}
	}
	run_stream(1920, 1088, 4, 2, 2, 120, 24, 0, 0, false, "1080p");
	/* the same streams asked for in decoding order (what the decoder library does): each picture at its own call */
	start_decode_order = true;
	for (uint32_t reorder = 0; reorder <= 3; reorder++) {
		for (uint32_t refs = 1; refs <= 4; refs += 3) {
			snprintf(what, sizeof(what), "decoding order, reorder %u, refs %u", reorder, refs);
			run_stream(640, 368, refs + reorder, reorder, refs, 400, 30, 0, 0, false, what);
		}
		snprintf(what, sizeof(what), "decoding order, refused access units, reorder %u", reorder);
		run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, 7, AU_REFUSED, false, what);
		snprintf(what, sizeof(what), "decoding order, concealed pictures, reorder %u", reorder);
		run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, 7, AU_CONCEALED, false, what);
	}
	run_stream(1920, 1088, 4, 2, 2, 120, 24, 0, 0, false, "decoding order, 1080p");
	start_decode_order = false;
	/* HEVC: the same session with the firmware's other codec number and its own sizes; in decoding order, as the library asks */
	start_codec = MFC_STREAM_HEVC;
	for (int order = 0; order <= 1; order++) {
		start_decode_order = order;
		for (uint32_t reorder = 0; reorder <= 3; reorder++) {
			snprintf(what, sizeof(what), "HEVC%s, reorder %u", order ? ", decoding order" : "", reorder);
			run_stream(640, 368, 3 + reorder, reorder, 3, 400, 30, 0, 0, false, what);
			snprintf(what, sizeof(what), "HEVC%s, refused access units, reorder %u", order ? ", decoding order" : "", reorder);
			run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, 7, AU_REFUSED, false, what);
			snprintf(what, sizeof(what), "HEVC%s, concealed pictures, reorder %u", order ? ", decoding order" : "", reorder);
			run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, 7, AU_CONCEALED, false, what);
		}
		run_stream(1920, 1088, 6, 2, 4, 120, 24, 0, 0, false, order ? "HEVC, decoding order, 1080p" : "HEVC, 1080p");
		run_stream(1280, 720, 6, 2, 4, 120, 24, 0, 0, false, order ? "HEVC, decoding order, 720p (rows not a multiple of 32)" : "HEVC, 720p");
	}
	start_decode_order = false;
	start_codec = MFC_STREAM_H264;
	run_stream(176, 144, 16, 3, 13, 600, 250, 0, 0, false, "many references");
	run_stream(640, 368, 2, 1, 1, 300, 1, 0, 0, false, "every frame a sync frame");
	/* streams with errors */
	for (uint32_t reorder = 0; reorder <= 3; reorder++) {
		for (uint32_t every = 7; every <= 43; every += 12) {
			snprintf(what, sizeof(what), "refused access units, reorder %u, every %u", reorder, every);
			run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, every, AU_REFUSED, false, what);
			snprintf(what, sizeof(what), "concealed pictures, reorder %u, every %u", reorder, every);
			run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, every, AU_CONCEALED, false, what);
			snprintf(what, sizeof(what), "frames flagged when shown, reorder %u, every %u", reorder, every);
			run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, every, AU_FLAG_SHOWN, false, what);
			snprintf(what, sizeof(what), "warnings, reorder %u, every %u", reorder, every);
			run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, every, AU_WARN_ONLY, false, what);
			snprintf(what, sizeof(what), "refused and forgotten, reorder %u, every %u", reorder, every);
			run_stream(640, 368, 3 + reorder, reorder, 3, 500, 20, every, AU_REFUSED | AU_DROP_UNSHOWN, false, what);
		}
	}
	/* random shapes */
	for (uint32_t k = 0; k < 150; k++) {
		static const uint32_t flags[] = { 0, AU_REFUSED, AU_CONCEALED, AU_FLAG_SHOWN, AU_REFUSED | AU_DROP_UNSHOWN, AU_WARN_ONLY };
		uint32_t reorder = rnd(4), refs = 1 + rnd(6), f = flags[rnd(6)];

		/* one call a statement: the order of calls among a function's arguments is the compiler's choice, and gcc and clang differ */
		uint32_t width = 16 * (1 + rnd(40)), height = 16 * (1 + rnd(30)), n = 100 + rnd(300), gop = 1 + rnd(60);
		uint32_t every = f ? 3 + rnd(40) : 0;
		bool unshown = rnd(2);

		snprintf(what, sizeof(what), "random %u (reorder %u, refs %u, flags %u)", k, reorder, refs, f);
		run_stream(width, height, refs + reorder, reorder, refs, n, gop, every, f, unshown, what);
	}
}

/* frames the firmware forgot are given up when every slot is held, oldest first, and the session goes on */
void
test_given_up(void)
{
	static struct client c;
	static uint8_t sound[4096];
	struct mfc_session s;
	struct hdr h = header_of(320, 240, 4, 3, 1);
	struct au a = { .magic = AU_MAGIC };
	uint32_t tag = 0, forgotten = 0, out_before;
	int e;

	current = "given up";
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0 && s.slots == 7, "start");
	client_init(&c, &s);
	memset(sound, 2, sizeof(sound));
	/* three times: pictures that wait to be shown (reorder 3: none is shown yet), then an access unit refused and all of them forgotten */
	for (int round = 0; round < 3; round++) {
		a.flags = 0;
		a.type = AU_IDR, a.poc = 0;
		CHECK(client_step(&c, &s, &a, tag++, sound, NULL) == 0, "a sync frame");
		a.type = AU_NONREF, a.poc = 5;
		CHECK(client_step(&c, &s, &a, tag++, sound, NULL) == 0, "a non-reference");
		a.type = AU_NONREF, a.poc = 6;
		CHECK(client_step(&c, &s, &a, tag++, sound, NULL) == 0, "another");
		forgotten = tag;
		a.type = AU_REF, a.poc = 12, a.flags = AU_REFUSED | AU_DROP_UNSHOWN;
		CHECK(client_step(&c, &s, &a, tag++, NULL, NULL) == EBADMSG && s.tainted, "the refused access unit");
	}
	CHECK(c.n_out + c.n_dropped <= 3, "forgotten pictures came out (%u)", c.n_out + c.n_dropped);
	/* more of the stream: the forgotten frames' slots are never freed by the firmware, and the session must not stop on them */
	out_before = c.n_out;
	a.flags = 0;
	for (uint32_t i = 0; i < 60; i++) {
		a.type = i % 10 == 0 ? AU_IDR : AU_REF;
		a.poc = a.type == AU_IDR ? 0 : a.poc + 4;
		e = client_step(&c, &s, &a, tag, sound, NULL);
		CHECK(e == 0, "after the forgotten frames: access unit %u: error %d (pending %#x, used %#x)", i, e, s.pending, s.used);
		if (e != 0) {
			break;
		}
		tag++;
	}
	CHECK(s.gave_up, "the frames the firmware forgot were not given up");
	CHECK(strstr(said, "given up") != NULL, "said: %s", said);
	CHECK(c.n_out - out_before >= 50, "after them only %u of 60 pictures came out", c.n_out - out_before);
	for (uint32_t i = 0; i < forgotten; i++) {
		CHECK(c.out[i] + c.dropped[i] <= 1, "tag %u came out twice", i);
	}
	CHECK(M.violations == 0, "the model: %s", M.why);
	CHECK(s.state == MFC_S_RUNNING, "the session goes on (state %d)", s.state);
	/* the oldest first: a slot is given up only when none is free, one a call */
	CHECK(s.pending != 0 || s.used != 0, "everything was given up at once");
}

/* a frame given up and given again at the same address, then shown late with its old tag: only the tag tells */
void
test_late_same_address(void)
{
	struct mfc_session s;
	struct hdr h = header_of(320, 240, 1, 2, 1);
	struct au a = { .magic = AU_MAGIC };
	struct mfc_frame_result r;
	uint32_t tag = 100;
	int e, lost = -1;
	uint32_t lost_tag = 0;

	current = "late, at the same address";
	model_reset();
	M.show_late = true;
	CHECK(start(&s, &h, 256 << 10) == 0 && s.slots == 4, "start (%u slots)", s.slots);
	/* frames 0..3 fill the four slots: a sync frame, then non-references that wait (reorder 2) */
	for (int f = 0; f < 3; f++) {
		a.type = f == 0 ? AU_IDR : AU_NONREF;
		a.poc = f == 0 ? 0 : 10 - (uint32_t)f;
		put_stream(&s, &a, sizeof(a));
		e = mfc_session_frame(&s, &io, sizeof(a), tag + (uint32_t)f, f == 0 ? MFC_FRAME_SYNC : 0, frame_y(f), frame_uv(f), &r);
		CHECK(e == 0 && r.slot == f, "frame %d: error %d, slot %d", f, e, r.slot);
	}
	/* refused, and the firmware forgets the waiting ones: the first of them (the sync frame's, tag 100) is the one it will show late */
	a.type = AU_REF, a.poc = 20, a.flags = AU_REFUSED | AU_DROP_UNSHOWN;
	put_stream(&s, &a, sizeof(a));
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 900, 0, frame_y(3), frame_uv(3), &r) == EBADMSG, "refused");
	CHECK(M.late_armed, "the model forgot nothing");
	lost = frame_at(M.late.y);
	lost_tag = M.late.tag;
	M.show_late = false;
	/* the slots fill; then the given-up slot is given the very frame it had */
	a.flags = 0;
	for (int k = 0; k < 6 && !s.gave_up; k++) {
		a.type = AU_NONREF, a.poc = 30 + (uint32_t)k;
		put_stream(&s, &a, sizeof(a));
		e = mfc_session_frame(&s, &io, sizeof(a), 200 + (uint32_t)k, 0, frame_y(10 + k), frame_uv(10 + k), &r);
		CHECK(e == 0 || e == EBUSY, "filling: error %d", e);
	}
	CHECK(s.gave_up, "nothing was given up");
	/* a sync frame, clean: nothing decoded from here on is under the error's mark */
	a.type = AU_IDR, a.poc = 0;
	put_stream(&s, &a, sizeof(a));
	e = mfc_session_frame(&s, &io, sizeof(a), 250, MFC_FRAME_SYNC, frame_y(21), frame_uv(21), &r);
	CHECK(e == 0 && !s.tainted, "a sync frame after the error: error %d", e);
	/* the forgotten picture's memory is free by the session's lights (its slot was given up): it is given again, for a new picture */
	a.type = AU_NONREF, a.poc = 50;
	put_stream(&s, &a, sizeof(a));
	e = mfc_session_frame(&s, &io, sizeof(a), 300, 0, frame_y(lost), frame_uv(lost), &r);
	CHECK(e == 0 && r.slot >= 0 && (s.tagged & (1u << r.slot)) && !(s.damaged & (1u << r.slot)), "the forgotten frame's memory given again: error %d", e);
	/* now the firmware shows the forgotten picture, from that address, with its old tag: only the tag says it is not the new picture */
	M.show_late = true;
	a.type = AU_NONREF, a.poc = 51;
	put_stream(&s, &a, sizeof(a));
	e = mfc_session_frame(&s, &io, sizeof(a), 301, 0, frame_y(22), frame_uv(22), &r);
	CHECK(e == 0 && r.shown && r.shown_tag == lost_tag, "the late frame: error %d, shown %d, tag %u (wanted %u)", e, r.shown, r.shown_tag, lost_tag);
	CHECK(r.shown_damaged, "a picture shown from memory that is another picture's by now was let out");
}

