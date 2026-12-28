#!/usr/bin/env python3
"""What is known of the four cameras (round 144), run on the computer: bsd/dev/camera/b2l_cam_model.h's supplies against the
voltages of the phone's device tree and against what the power chip's own guard lets through (b2l_s2mpb02_model.h), each
camera's way on and off, its timing, the table walker, the exposure and the frame it shows in, RAW10, the DMA's tables."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_cam_model.h"
#include "b2l_s2mpb02_model.h"

/* microvolts of a register's value, by the two chips' steps */
static uint32_t volts(const struct b2l_cam_rail *r)
{
	if (r->chip == 0) {
		const uint32_t n = r->value & 0x3f, ldo = r->reg - 2u;
		return ldo >= 5 && ldo <= 7 ? 1800000 + 25000 * n : ldo == 3 ? 700000 + 25000 * n : 700000 + 12500 * n;
	}
	const uint32_t n = r->value & 0x7f, ldo = r->reg - 0x1du;
	return ldo >= 3 && ldo <= 5 ? 600000 + 12500 * n : 600000 + 25000 * n;
}
static const uint32_t wanted[B2L_CAM_RAILS] = {
	[B2L_CAM_RAIL_CORE] = 1050000, [B2L_CAM_RAIL_LINK] = 1100000, [B2L_CAM_RAIL_IO] = 1800000, [B2L_CAM_RAIL_KEEP] = 1025000,
	[B2L_CAM_RAIL_ANALOG24] = 2400000, [B2L_CAM_RAIL_ANALOG28] = 2800000, [B2L_CAM_RAIL_TELE_CORE] = 1050000,
	[B2L_CAM_RAIL_ULTRA_CORE] = 1050000, [B2L_CAM_RAIL_FRONT_CORE] = 1050000, [B2L_CAM_RAIL_FRONT_IO] = 1800000,
	[B2L_CAM_RAIL_TELE_IO] = 1800000, [B2L_CAM_RAIL_ULTRA_IO] = 1800000, [B2L_CAM_RAIL_TELE_ANALOG] = 2800000,
	[B2L_CAM_RAIL_TELE_LENS] = 2800000, [B2L_CAM_RAIL_FRONT_ANALOG] = 2950000, [B2L_CAM_RAIL_WIDE_LENS] = 3300000,
	[B2L_CAM_RAIL_ULTRA_ANALOG] = 2800000, [B2L_CAM_RAIL_FRONT_LENS] = 2800000,
	[B2L_CAM_RAIL_IRIS_MOTOR] = 2800000, [B2L_CAM_RAIL_IRIS_CORE] = 1800000,
};
static void supplies(void)
{
	unsigned allowed = 0;
	for (unsigned i = 0; i < B2L_CAM_RAILS; i++) {
		const struct b2l_cam_rail *r = &b2l_cam_rails[i];
		assert(volts(r) == wanted[i] && (r->value & B2L_CAM_RAIL_ON) != 0);
		for (unsigned j = 0; j < i; j++) assert(b2l_cam_rails[j].chip != r->chip || b2l_cam_rails[j].reg != r->reg);
		if (r->chip == 0) { assert(r->reg >= 3 && r->reg <= 9); continue; }
		assert(b2l_pb02_ldo_value(r->reg) == r->value);
		allowed++;
	}
	assert(allowed == 13);
	/* the guard lets nothing else through: every register, every value, whatever the register's converter holds */
	static const uint8_t held[] = { 0, 0x40, 0x70, 0x71, 0x8f, 0x90, 0x91, 0xff };
	for (unsigned ctrl = 0; ctrl < 256; ctrl += 1) for (unsigned h = 0; h < sizeof(held); h++) for (unsigned reg = 0; reg < 256; reg++) for (unsigned value = 0; value < 256; value++) {
		const unsigned v = held[h];
		const bool may = b2l_pb02_camera_may((uint8_t)reg, (uint8_t)value, (uint8_t)ctrl, (uint8_t)v); bool right = false;
		for (unsigned i = 0; i < B2L_CAM_RAILS; i++) right = right || (b2l_cam_rails[i].chip == 1 && b2l_cam_rails[i].reg == reg && (value == b2l_cam_rails[i].value || value < 0x80));
		if (reg == B2L_CAM_BUCK_VOLTS) right = (ctrl & 0xc0) == 0;
		if (reg == B2L_CAM_BUCK_CTRL) right = (value & 0x3f) == (ctrl & 0x3f) && (value < 0x40 || (value >= 0xc0 && v == B2L_CAM_BUCK_VALUE));
		/* what is always on under Android: on, and never off; BUCK1 at 1.3 V alone, the buck-boost at what it has, up to 4 V */
		if (reg == b2l_cam_bases[0].volts) right = value == 0x90;
		if (reg == b2l_cam_bases[0].ctrl) right = value == (ctrl | 0xc0) && v == 0x90;
		if (reg == b2l_cam_bases[1].ctrl) right = value == (ctrl | 0xc0) && v <= 0x70;
		assert(may == right);
	}
	for (unsigned reg = 0; reg < 256; reg++) {
		uint8_t ctrl = 0, at = 0; const bool buck = b2l_pb02_buck_of((uint8_t)reg, &ctrl, &at);
		assert(buck == (reg >= 0x0b && reg <= 0x10) && (!buck || ((ctrl == reg || at == reg) && at == ctrl + 1 && (ctrl & 1))));
	}
	assert(b2l_cam_bases[0].ctrl == 0x0b && b2l_cam_bases[0].volts == 0x0c && 400000 + 6250 * b2l_cam_bases[0].want == 1300000);
	assert(b2l_cam_bases[1].ctrl == 0x0f && b2l_cam_bases[1].volts == 0x10 && b2l_cam_bases[1].want == 0 && 2600000 + 12500 * b2l_cam_bases[1].most == 4000000);
	for (unsigned reg = 0x11; reg < 0x20; reg++) assert(!b2l_pb02_camera_reads((uint8_t)reg));      /* the flash's own */
}
/* the time of a frame found ended already: the sensor's beats counted, and never the same twice, nor after now */
static void beat(void)
{
	const uint64_t frame = 33316000;
	for (int off = -60; off <= 60; off += 5) {              /* tenths of a percent the sensor's clock is off by */
		const uint64_t real = frame + (int64_t)frame * off / 10000;
		uint64_t said = 1000000000, end = said, seed = (uint64_t)(off + 100);
		for (unsigned n = 0; n < 300; n++) {
			const uint64_t before = said; seed = seed * 6364136223846793005ull + 1442695040888963407ull;
			const uint64_t passed = 1 + (seed >> 40) % 3, look = (seed >> 20) % (real / 2);
			end += passed * real;
			said = b2l_cam_beat(said, end + look, frame);
			assert(said > before && said <= end + look);
			assert(said + real / 8 > end && said < end + real / 8);
			if (n % 5 == 4) said = end;     /* seen again: the reckoning begins anew */
		}
	}
	assert(b2l_cam_beat(100, 100, frame) == 101 && b2l_cam_beat(100, 50, frame) == 101 && b2l_cam_beat(0, frame - 1, frame) == frame - 1 && b2l_cam_beat(0, 10 * frame + 5, frame) == 10 * frame);
}
static void ways(void)
{
	for (uint32_t c = 1; c < B2L_CAM_COUNT; c++) {
		const struct b2l_cam_sensor *s = &b2l_cam_sensors[c];
		bool on[B2L_CAM_RAILS + 1] = { false }, reset = false, clock = false, low_first = false; unsigned turned = 0;
		assert(s->on_steps <= B2L_CAM_STEPS_MOST && s->off_steps <= B2L_CAM_STEPS_MOST && s->on_steps > 5);
		for (unsigned i = 0; i < s->on_steps; i++) {
			const struct b2l_cam_step *t = &s->on[i];
			assert(t->us <= 25000);
			if (t->kind == B2L_CAM_STEP_RAIL) { assert(t->which <= B2L_CAM_RAILS && !on[t->which] && !reset && !clock); on[t->which] = true; turned++; }
			if (t->kind == B2L_CAM_STEP_RESET) { if (t->which) { assert(low_first); reset = true; } else { assert(!reset); low_first = true; } }
			if (t->kind == B2L_CAM_STEP_CLOCK) { assert(t->which == 1 && !clock); clock = true; }
		}
		assert(reset && clock);
		/* the 1.05 V of the S2MPB02 is made from BUCK2: with one, the other */
		assert((c == B2L_CAM_WIDE) == !on[B2L_CAM_RAIL_BUCK]);
		for (unsigned i = 0; i < s->off_steps; i++) {
			const struct b2l_cam_step *t = &s->off[i];
			if (t->kind == B2L_CAM_STEP_RAIL) { assert(on[t->which]); on[t->which] = false; turned--; }
			if (t->kind == B2L_CAM_STEP_RESET) { assert(t->which == 0); reset = false; }
			if (t->kind == B2L_CAM_STEP_CLOCK) { assert(t->which == 0); clock = false; }
		}
		assert(turned == 0 && !reset && !clock);
		/* 30 frames a second, the lines with their gaps in what the lanes carry, a frame in its place in the DMA's addresses */
		const uint64_t frame = B2L_CAM_FRAME_NS(s, s->frame_lines);
		assert(frame > 33000000 && frame < 34000000);
		assert((uint64_t)s->width * s->height * 10 * 30 < (uint64_t)s->mbps * 4 * 1000000 / 2);
		assert(s->width % 32 == 0 && s->height % 2 == 0 && B2L_CAM_FRAME(s) < B2L_CAM_DMA_PLACE(false) && s->link < B2L_CAM_LINKS);
		assert(s->seen == (c == B2L_CAM_WIDE));
		/* every pixel: twice as many each way, thirty times a second too, and the rest as it is */
		struct b2l_cam_sensor w, back; assert(b2l_cam_whole_of(&w, c));
		assert(w.width == 2 * s->width && w.height == 2 * s->height && B2L_CAM_FRAME(&w) < B2L_CAM_DMA_PLACE(true) && w.width % 32 == 0 && B2L_CAM_STRIDE(&w) <= 5760);
		assert(B2L_CAM_FRAME_NS(&w, w.frame_lines) > 33000000 && B2L_CAM_FRAME_NS(&w, w.frame_lines) < 34000000 && w.mbps >= s->mbps);
		assert(((uint64_t)w.width * w.height + (uint64_t)w.vc1_width * w.vc1_height) * 10 * 30 < (uint64_t)w.mbps * 4 * 1000000);
		assert(w.mbps == s->mbps ? w.settle == s->settle : w.mbps == b2l_cam_sensors[B2L_CAM_ULTRA].mbps && w.settle == b2l_cam_sensors[B2L_CAM_ULTRA].settle);
		back = w; back.name = s->name; back.mbps = s->mbps; back.settle = s->settle; back.width = s->width; back.height = s->height; back.vc1_width = s->vc1_width;
		back.vc1_height = s->vc1_height; back.frame_lines = s->frame_lines; back.line_ns = s->line_ns;
		assert(back.id == s->id && back.address == s->address && back.link == s->link && back.on_steps == s->on_steps && !memcmp(back.on, s->on, sizeof(s->on)) && !memcmp(back.off, s->off, sizeof(s->off)) && back.margin == s->margin && back.gain_most == s->gain_most && back.lens_rom == s->lens_rom);
		for (uint32_t lines = s->lines_least; lines < 60000; lines = lines * 5 / 4 + 1) {
			const int64_t apart = (int64_t)B2L_CAM_FRAME_NS(&w, b2l_cam_lines_as(lines, s, &w)) - (int64_t)B2L_CAM_FRAME_NS(s, lines);
			assert(apart <= w.line_ns && -apart <= w.line_ns);
		}
		for (unsigned k = 0; k < 4; k++) {
			const struct b2l_cam_write *w = k == 0 ? s->before_mode : k == 1 ? s->after_mode : k == 2 ? s->stream_on : s->stream_off; unsigned n = 0; bool streams = false;
			while (n < B2L_CAM_WRITES_MOST && (w[n].reg != 0)) { assert(w[n].bytes <= 2 && (w[n].bytes != 1 || w[n].value < 256)); if (w[n].reg == 0x0100) streams = true; n++; }
			assert(streams == (k >= 2));
		}
	}
	/* no two cameras on the same lines, but for the two whose lines a switch shares */
	for (uint32_t a = 1; a < B2L_CAM_COUNT; a++) for (uint32_t b = 1; b < a; b++) {
		const struct b2l_cam_sensor *x = &b2l_cam_sensors[a], *y = &b2l_cam_sensors[b];
		assert(x->id != y->id && (x->reset_block != y->reset_block || x->reset_bank != y->reset_bank || x->reset_pin != y->reset_pin));
		assert(x->bus_bank != y->bus_bank || x->scl != y->scl);
	}
}
static void tables(void)
{
	static const uint32_t t[] = { 0x1234, 0xabcd, 2, 0xf0000001, 0x6f12, 0, 0xf0000002, 1, 0, 0xf0000002, 0xffff, 0, 0xf0000003, 500, 0, 0x100, 1, 1, 0x1234, 7, 2 };
	uint32_t at = 0, wrong[12]; struct b2l_cam_op op;
	op = b2l_cam_table_next(t, 21, &at); assert(op.kind == B2L_CAM_OP_WRITE && op.reg == 0x1234 && op.value == 0xabcd && op.bytes == 2 && at == 3);
	op = b2l_cam_table_next(t, 21, &at); assert(op.kind == B2L_CAM_OP_BURST && op.reg == 0x6f12 && op.count == 2 && op.data[1] == 1 && op.data[4] == 0xffff && at == 12);
	op = b2l_cam_table_next(t, 21, &at); assert(op.kind == B2L_CAM_OP_PAUSE && op.value == 500);
	op = b2l_cam_table_next(t, 21, &at); assert(op.kind == B2L_CAM_OP_WRITE && op.bytes == 1);
	op = b2l_cam_table_next(t, 21, &at); op = b2l_cam_table_next(t, 21, &at); assert(op.kind == B2L_CAM_OP_END && at == 21);
	assert(b2l_cam_table_says(t, 21, 0x1234, 9) == 7 && b2l_cam_table_says(t, 21, 0x5555, 9) == 9);
	at = 0; assert(b2l_cam_table_next(t, 2, &at).kind == B2L_CAM_OP_WRONG && at == 0);
	static const uint32_t bad[][3] = { { 0x10000, 0, 2 }, { 1, 0x10000, 2 }, { 1, 256, 1 }, { 1, 0, 3 }, { 1, 0, 0 }, { 0xf0000002, 1, 0 }, { 0xf0000001, 0x6f12, 0 }, { 0xf0000003, 100001, 0 }, { 0xf0000004, 0, 0 } };
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) { memcpy(wrong, bad[i], 12); at = 0; assert(b2l_cam_table_next(wrong, 3, &at).kind == B2L_CAM_OP_WRONG); }
}
static void exposure(void)
{
	for (uint32_t c = 1; c < B2L_CAM_COUNT; c++) {
		const struct b2l_cam_sensor *s = &b2l_cam_sensors[c];
		static const uint32_t some[] = { 0, 1, 4, 100, 1000, 0x5a3, 0x62c0, 40000, 0xfff0, 0xffff, 0x10000, 0xffffffff };
		for (unsigned i = 0; i < 12; i++) for (unsigned j = 0; j < 12; j++) for (unsigned k = 0; k < 12; k++) {
			const struct b2l_cam_exposure e = b2l_cam_exposure_fit(s, 0x200, some[i], some[j], some[k]);
			assert(e.gain >= 0x20 && e.gain <= 0x200 && e.frame >= s->frame_lines && e.frame <= b2l_cam_frame_most(s) && e.lines >= s->lines_least && e.lines + s->margin <= e.frame);
			assert(some[i] < s->lines_least || (uint64_t)some[i] + s->margin > b2l_cam_frame_most(s) || e.lines == some[i] - (s->lines_step ? some[i] % s->lines_step : 0));
		}
		/* the reader gives a camera up after a second: two of the longest frames are less than that, and it is longer than the usual one */
		assert((uint64_t)b2l_cam_frame_most(s) * s->line_ns <= 400000000 && b2l_cam_frame_most(s) <= 0xffff && b2l_cam_frame_most(s) > 2 * s->frame_lines);
		assert(b2l_cam_exposure_fit(s, 0, 100, 0x7c0, 0).gain == 0x200 && b2l_cam_exposure_fit(s, 0x7c0, 100, 0x7c0, 0).gain == 0x7c0);
		/* a sensor beside it: what is written shows in the second frame after, whatever the lengths; never told early, and told within one frame of true */
		for (uint32_t trial = 0; trial < 400; trial++) {
			struct b2l_cam_exposures x = { .count = 0 };
			const uint32_t f0 = trial & 1 ? s->frame_lines : 60048, f1 = trial & 2 ? s->frame_lines : 60048;
			struct b2l_cam_exposure a = b2l_cam_exposure_fit(s, 0, 100, 32, f0), b = b2l_cam_exposure_fit(s, 0, 200, 64, f1), exposing = a, reading = a;
			const uint32_t part = 50 + trial % 7 * 6;       /* of a hundred: how long a frame is read */
			uint64_t begins = 1000000000; bool written = false; unsigned late = 0;
			a.at = 0; b2l_cam_exposure_written(&x, a);
			for (unsigned n = 0; n < 9; n++) {
				reading = exposing; exposing = written ? b : a;
				const uint64_t length = B2L_CAM_FRAME_NS(s, exposing.frame), end = begins + length * part / 100;
				const uint64_t when = begins + length * (trial % 100) / 100;
				if (n == 2 && when < end) { b.at = when; b2l_cam_exposure_written(&x, b); written = true; }
				const struct b2l_cam_exposure said = b2l_cam_exposure_of(&x, s, end);
				assert(!(said.lines == 200 && reading.lines == 100));
				late += said.lines == 100 && reading.lines == 200;
				if (n == 2 && !written) { b.at = when; b2l_cam_exposure_written(&x, b); written = true; }
				begins += length;
			}
			assert(late <= f0 / f1);         /* a long one let go: known only when the longest it can last is over */
		}
	}
	struct b2l_cam_exposures x = { .count = 0 };
	for (uint32_t i = 0; i < 10; i++) b2l_cam_exposure_written(&x, (struct b2l_cam_exposure){ i, 32, 1000, i });
	assert(x.count == B2L_CAM_EXPOSURES && x.q[0].lines == 6 && x.q[3].lines == 9);
}
static uint32_t pages[2][4096]; static unsigned bad_at;
static uint64_t table_at(void *c, uint32_t at) { return *(const uint64_t *)c + at + (bad_at == 1 && at == 8192 ? 4096 : 0); }
static uint64_t ring_at(void *c, uint32_t at) { (void)c; return bad_at == 2 && at > 9000000 ? 1ull << 36 : 0x8a0000000ull + (at ^ 0x4000); }
static void memory(void)
{
	uint16_t v[64]; uint8_t g[80], h[80]; uint32_t seed = 1;
	for (unsigned round = 0; round < 1000; round++) {
		for (unsigned i = 0; i < 64; i++) { seed = seed * 1103515245u + 12345u; v[i] = seed >> 16 & 0x3ff; }
		memset(h, 0, sizeof(h));
		for (unsigned i = 0; i < 64; i++) { h[i / 4 * 5 + i % 4] = (uint8_t)(v[i] >> 2); h[i / 4 * 5 + 4] |= (uint8_t)((v[i] & 3) << (2 * (i % 4))); }
		b2l_cam_pack(v, g, 64);
		assert(!memcmp(g, h, 80));
	}
	static uint32_t map[B2L_CAM_TABLE_BYTES / 4]; uint64_t base = 0x880004000ull; (void)pages;
	const uint32_t frame = B2L_CAM_FRAME(&b2l_cam_sensors[B2L_CAM_WIDE]), slot = (frame + 4095) & ~4095u;
	struct b2l_cam_sensor every; assert(b2l_cam_whole_of(&every, B2L_CAM_ULTRA));
	const uint32_t larger = B2L_CAM_FRAME(&every), larger_slot = (larger + 4095) & ~4095u;
	/* alone, then with the other ring's beside it, then alone again: the first one's making empties them all */
	for (unsigned round = 0; round < 3; round++) {
		assert(round == 1 ? b2l_cam_dma_map(map, true, larger, table_at, ring_at, &base) : b2l_cam_dma_map(map, false, frame, table_at, ring_at, &base));
		for (uint32_t page = 0; page < 1u << 20; page++) {
			const bool other = round == 1 && (page << 12) >= B2L_CAM_DMA_AT(true);
			const uint32_t l1 = map[page >> 8], place = B2L_CAM_DMA_PLACE(other), at = (page << 12) - B2L_CAM_DMA_AT(other), n = at / place;
			const bool ours = (page << 12) >= B2L_CAM_DMA_AT(other) && n < B2L_CAM_SLOTS;
			uint32_t l2 = 0;
			if (l1 != 0) { assert((l1 & 0x3f) == 1); l2 = map[(((uint64_t)(l1 & ~3u) << 4) - base) / 4 + (page & 255)]; }
			if (ours && at % place < (other ? larger_slot : slot)) assert((l2 & 0xff) == 2 && (uint64_t)(l2 & ~3u) << 4 == ring_at(NULL, n * (other ? larger_slot : slot) + at % place));
			else assert(l2 == 0);
		}
	}
	bad_at = 1; assert(!b2l_cam_dma_map(map, false, frame, table_at, ring_at, &base));
	bad_at = 2; assert(!b2l_cam_dma_map(map, false, frame, table_at, ring_at, &base) && !b2l_cam_dma_map(map, true, larger, table_at, ring_at, &base)); bad_at = 0;
	for (unsigned w = 0; w < 2; w++) assert(!b2l_cam_dma_map(map, w, B2L_CAM_DMA_PLACE(w), table_at, ring_at, &base) && !b2l_cam_dma_map(map, w, 0, table_at, ring_at, &base));
	base += 4096; assert(!b2l_cam_dma_map(map, false, frame, table_at, ring_at, &base)); base = 0; assert(!b2l_cam_dma_map(map, false, frame, table_at, ring_at, &base));
	/* how a module sees white: this phone's telephoto; an empty memory, a wrong place, two greens far apart: nothing */
	{
		static const uint8_t tele[8] = { 0x64, 1, 5, 3, 9, 3, 0x7e, 1 }, greens[8] = { 0x64, 1, 5, 3, 0, 2, 0x7e, 1 }, red[8] = { 0xff, 3, 0, 1, 0, 1, 0, 1 };
		uint8_t none[8]; struct b2l_cam_white w = b2l_cam_white_measured(tele);
		assert(w.red == 356 * 8192 / (773 + 777) && w.blue == 382 * 8192 / (773 + 777));
		memset(none, 0xff, 8); assert(b2l_cam_white_measured(none).red == 0); memset(none, 0, 8); assert(b2l_cam_white_measured(none).red == 0);
		assert(b2l_cam_white_measured(greens).red == 0 && b2l_cam_white_measured(greens).blue == 0 && b2l_cam_white_measured(red).red == 0);
		for (int i = 0; i < B2L_CAM_COUNT; i++) { const struct b2l_cam_sensor *s = &b2l_cam_sensors[i]; assert(s->id == 0 || (s->white_rom != 0 && (s->white_address | 1) == 0x51 && (s->lens_rom == 0 || (s->white_rom > s->lens_rom && s->white_address == B2L_CAM_ROM_ADDRESS)))); }
	}
	/* the slot: whatever the pointer counts from, right from the first frame on */
	for (uint32_t from = 0; from < 4; from++) {
		uint32_t offset = 0;
		for (uint32_t n = 0; n < 9; n++) assert(b2l_cam_slot_of((n + (n & 1) + 4 - from) % 4, n & 1, &offset, n == 0 ? 1u << (n % 4) : 0) == n % 4);
		assert(offset == from);
		assert(b2l_cam_slot_of(1, false, &offset, 0xf) == (1 + from) % 4 && offset == from);
	}
	/* "a frame began", latched: whose? Frame f is at pointer f % 4; `last' was handled, `now' is the newest that has ended, the next one begun or not */
	for (uint32_t last = 0; last < 4; last++) for (uint32_t now = last + 1; now < last + 4; now++) for (uint32_t next = 0; next < 2; next++) {
		const uint32_t pointer = (now + next) % 4, frame = now + next - b2l_cam_next_began(true, pointer, last % 4, true);
		assert(frame > last && frame <= now && (now != last + 1 || frame == now));
	}
	for (uint32_t p = 0; p < 4; p++) for (uint32_t last = 0; last <= 4; last++) {
		assert(!b2l_cam_next_began(false, p, last, true) && !b2l_cam_next_began(false, p, last, false) && b2l_cam_next_began(true, p, last, false));
		assert(b2l_cam_next_began(true, p, 4, true));
	}
}
static unsigned puts_of[2]; static uint32_t phy_regs[0x140];
static void put(void *ctx, uint32_t reg, uint32_t mask, uint32_t value) { (void)ctx; assert(reg < 0x500 && (reg & 3) == 0 && (value & ~mask) == 0); phy_regs[reg / 4] = (phy_regs[reg / 4] & ~mask) | value; puts_of[0]++; }
/* round 170: the lens a frame says it saw, against the frame's middle line by line, for any moment it was told to go */
static void lens_seen(void)
{
	unsigned still = 0, all = 0;
	for (unsigned which = B2L_CAM_WIDE; which <= B2L_CAM_TELE; which++) for (unsigned part = 0; part < 3; part++) for (int told_us = -5000; told_us < 120000; told_us += 313) {
		const struct b2l_cam_sensor *s = &b2l_cam_sensors[which]; struct b2l_cam_lens_moves m; const uint64_t base = 10 * 1000000000ull, frame = B2L_CAM_FRAME_NS(s, s->frame_lines), told = base + (uint64_t)((int64_t)told_us * 1000);
		struct b2l_cam_exposure e = { 0 }; e.lines = part == 0 ? s->frame_lines / 100 + 1 : part == 1 ? s->frame_lines / 2 : s->frame_lines - s->margin; e.frame = s->frame_lines; memset(&m, 0, sizeof(m));
		b2l_cam_lens_told(&m, 338, base - 1000000000ull); b2l_cam_lens_told(&m, 386, told);
		for (unsigned n = 1; n < 6; n++) {
			const uint64_t ended = base + n * frame; const uint32_t is = b2l_cam_lens_of(&m, s, &e, ended); unsigned before = 0, after = 0, between = 0;
			for (unsigned line = 30; line <= 70; line++) for (unsigned k = 0; k <= 10; k++) {      /* a line's exposure ends as it is read out */
				const uint64_t at = ended - frame + frame * line / 100 - B2L_CAM_FRAME_NS(s, e.lines) * k / 10;
				if (at < told) before++; else if (at >= told + B2L_CAM_LENS_REST_NS) after++; else between++;
			}
			all++;
			if ((is & B2L_CAM_LENS_MOVED) == 0) { still++; assert(between == 0 && (before == 0 || after == 0) && is == (before ? 338u : 386u)); }
			else if (between == 0 && before > 4 * after) assert((is & 0xffff) == 338); else if (between == 0 && after > 4 * before) assert((is & 0xffff) == 386);
		}
	}
	assert(still > all / 2);
}

int main(void)
{
	lens_seen(); supplies(); beat(); ways(); tables(); exposure(); memory();
	for (uint32_t c = 1; c < B2L_CAM_COUNT; c++) {
		const struct b2l_cam_sensor *s = &b2l_cam_sensors[c];
		memset(phy_regs, 0, sizeof(phy_regs)); puts_of[0] = 0;
		b2l_cam_phy(&b2l_cam_links[s->link], s->mbps, s->settle, put, NULL);
		assert(puts_of[0] > 40);
		for (unsigned lane = 1; lane <= 4; lane++) assert((phy_regs[(lane * 0x100 + 0x30) / 4] & 0xff) == (s->settle & 0xffu) && phy_regs[(lane * 0x100 + 0x40) / 4] == (s->mbps >= 1500 ? 1u : 0u));
	}
	for (unsigned i = 0; i < B2L_CAM_PORTS; i++) { assert((B2L_CAM_PORT_SETTING(b2l_cam_ports[i]) & 0xfffffcff) == 0x1000a); for (unsigned j = 0; j < i; j++) assert(b2l_cam_ports[i] != b2l_cam_ports[j]); }
	assert(B2L_CAM_PORTS == 64);
	uint8_t two[2];
	for (uint32_t p = 0; p < 700; p++) { b2l_cam_lens_bytes(p, two); assert((two[0] << 1 | two[1] >> 7) == (int)(p > 511 ? 511 : p) && (two[1] & 0x7f) == 0); }
	assert(b2l_cam_mark_next('\0') == 'S' && b2l_cam_mark_next('S') == 'T' && b2l_cam_mark_next('T') == '\0' && b2l_cam_mark_next('D') == 'S' && b2l_cam_mark_next(B2L_CAM_MARK_NONE) == 'S');
	/* what a supply is found as: off, on at its one voltage, at another, and BUCK2 with one of its two bits */
	for (unsigned r = 0; r <= B2L_CAM_RAILS; r++) {
		uint8_t on = 0; const struct b2l_cam_rail rail = b2l_cam_rail_of(r, &on); const uint8_t value = r == B2L_CAM_RAIL_BUCK ? 0xd5 : rail.value, volts = r == B2L_CAM_RAIL_BUCK ? 0x90 : 0;
		assert(on == (r == B2L_CAM_RAIL_BUCK ? 0xc0 : 0x80) && b2l_cam_rail_found(r, value, volts) == B2L_CAM_FOUND_ON && b2l_cam_rail_found(r, value & (uint8_t)~on, volts) == B2L_CAM_FOUND_OFF);
		assert(b2l_cam_rail_found(r, r == B2L_CAM_RAIL_BUCK ? value : value ^ 1, volts ^ 1) == B2L_CAM_FOUND_OTHER);
		if (r == B2L_CAM_RAIL_BUCK) assert(b2l_cam_rail_found(r, 0x55, 0x90) == B2L_CAM_FOUND_HALF && b2l_cam_rail_found(r, 0x95, 0x90) == B2L_CAM_FOUND_HALF);
	}
	printf("cameras: supplies, ways on and off, tables, exposure, memory as the kernel's code has them: PASS\n");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-missing-field-initializers",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", str(ROOT / "xnu-overlay/bsd/dev/camera"),
                    "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
    subprocess.run([str(tmp / "t")], check=True)
