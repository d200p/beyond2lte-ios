#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The HID descriptor and report reader of the virtual HID devices (hid/b2l_hid_report.h), run on a computer.

Descriptors written by hand from the HID specification, of the kinds a car sends for CarPlay: a touch screen with
one finger, one with two fingers, report ids, contact names and a contact count, a knob (a multi-axis controller
with a push button, two consumer keys, tilt and a relative dial), a panel of buttons (consumer keys as bits and
as an array that names its usages, telephony keys, a keyboard array). For each: what the table holds, and what
every report gives (touches with their place and what changed, keys once per change, scroll, axes, buttons).
Then the limits (more fields, fingers and nesting than the tables hold), items of every size, and noise: random
descriptors and every prefix of the real ones, random reports of every length, under the sanitizers on the build
machine. Nothing may read outside what it was given, and every answer stays inside its table.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_hid_report.h"

#define U B2L_HIDR_U
static struct b2l_hidr_desc d;
static struct b2l_hidr_state s;
static struct b2l_hidr_out o;

/* one finger: tip switch and in range as two bits, six bits of padding, X 0..1279 and Y 0..719 as 16 bits each */
static const uint8_t one_finger[] = {
 0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01,
  0x09, 0x22, 0xa1, 0x02,
   0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
   0x95, 0x06, 0x81, 0x03,
   0x05, 0x01, 0x09, 0x30, 0x26, 0xff, 0x04, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
   0x09, 0x31, 0x26, 0xcf, 0x02, 0x81, 0x02,
  0xc0,
 0xc0,
};
/* two fingers in report 1: each tip (1 bit + 7 of padding), contact name (8 bits), X and Y 0..4095; then the count */
#define FINGER \
  0x09, 0x22, 0xa1, 0x02, \
   0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, \
   0x95, 0x07, 0x81, 0x03, \
   0x09, 0x51, 0x25, 0x0a, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, \
   0x05, 0x01, 0x09, 0x30, 0x26, 0xff, 0x0f, 0x75, 0x10, 0x81, 0x02, \
   0x09, 0x31, 0x81, 0x02, \
   0x05, 0x0d, \
  0xc0
static const uint8_t two_fingers[] = {
 0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0x01,
  FINGER, FINGER,
  0x09, 0x54, 0x25, 0x02, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
 0xc0,
};
/* a knob: button 1, AC home and AC back as bits, five bits of padding, X and Y -127..127, a relative dial */
static const uint8_t knob[] = {
 0x05, 0x01, 0x09, 0x08, 0xa1, 0x01,
  0x05, 0x09, 0x19, 0x01, 0x29, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
  0x05, 0x0c, 0x0a, 0x23, 0x02, 0x0a, 0x24, 0x02, 0x95, 0x02, 0x81, 0x02,
  0x95, 0x05, 0x81, 0x03,
  0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
  0x09, 0x37, 0x95, 0x01, 0x81, 0x06,
 0xc0,
};
/* buttons: report 2 consumer keys (four bits; an array of volume up, down, mute), report 3 telephony, report 4 a keyboard */
static const uint8_t buttons[] = {
 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02,
  0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x09, 0xcd, 0x09, 0xb5, 0x09, 0xb6, 0x09, 0xcf, 0x81, 0x02,
  0x95, 0x04, 0x81, 0x03,
  0x15, 0x01, 0x25, 0x03, 0x75, 0x08, 0x95, 0x01, 0x09, 0xe9, 0x09, 0xea, 0x09, 0xe2, 0x81, 0x00,
 0xc0,
 0x05, 0x0b, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x03,
  0x09, 0x20, 0x09, 0x2f, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
  0x95, 0x06, 0x81, 0x03,
 0xc0,
 0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x04,
  0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x15, 0x00, 0x25, 0x65, 0x75, 0x08, 0x95, 0x03, 0x81, 0x00,
 0xc0,
};

static int give(const uint8_t *r, size_t n) { return b2l_hidr_report(&d, &s, r, n, &o); }
#define GIVE(...) give((const uint8_t[]){ __VA_ARGS__ }, sizeof((const uint8_t[]){ __VA_ARGS__ }))
static void start(const uint8_t *desc, size_t n) { assert(b2l_hidr_parse(desc, n, &d) == 0); memset(&s, 0, sizeof(s)); }
static const struct b2l_hidr_touch *slot(unsigned k) {
 for (unsigned i = 0; i < o.touches; i++) if (o.touch[i].slot == k) return &o.touch[i];
 return NULL;
}
static int key(uint32_t usage, int down) {
 for (unsigned i = 0; i < o.keys; i++) if (o.key[i].usage == usage && o.key[i].down == down) return 1;
 return 0;
}
static void sane(void) {
 assert(o.touches <= B2L_HIDR_CONTACTS && o.keys <= B2L_HIDR_KEYS);
 for (unsigned i = 0; i < o.touches; i++) {
  assert(o.touch[i].slot < B2L_HIDR_CONTACTS && o.touch[i].x >= 0 && o.touch[i].x <= 65536 && o.touch[i].y >= 0 && o.touch[i].y <= 65536);
  assert(!o.touch[i].touching || o.touch[i].in_range);
  for (unsigned j = 0; j < i; j++) assert(o.touch[i].slot != o.touch[j].slot);
 }
 for (unsigned i = 0; i < 6; i++) assert(o.axis[i] >= -65536 && o.axis[i] <= 65536);
 for (unsigned i = 0; i < B2L_HIDR_CONTACTS; i++) assert(!s.slot[i].used || s.slot[i].in_range);
}

static void test_one_finger(void) {
 start(one_finger, sizeof(one_finger));
 assert(d.app == U(0x0d, 0x04) && !d.ids && d.fields == 4 && d.groups == 2 && d.touch == 4 && !d.other && !d.bad && !d.dropped);
 assert(d.reports == 1 && d.report[0].id == 0 && d.report[0].bits == 40 && !d.keys && !d.scroll && !d.axes);
 assert(d.field[0].kind == B2L_HIDR_TIP && d.field[0].bit == 0 && d.field[0].bits == 1 && d.field[0].group == 2);
 assert(d.field[1].kind == B2L_HIDR_RANGE && d.field[1].bit == 1);
 assert(d.field[2].kind == B2L_HIDR_X && d.field[2].bit == 8 && d.field[2].bits == 16 && d.field[2].lmax == 1279);
 assert(d.field[3].kind == B2L_HIDR_Y && d.field[3].bit == 24 && d.field[3].lmax == 719 && d.field[3].usage == U(1, 0x31));
 /* nothing on the screen: nothing to tell */
 assert(!GIVE(0, 0, 0, 0, 0) && !o.touches);
 /* down in the middle: X 640 of 1279, Y 360 of 719 */
 assert(GIVE(3, 0x80, 0x02, 0x68, 0x01) && o.touches == 1 && o.touch_changed);
 assert(o.touch[0].slot == 0 && o.touch[0].touching && o.touch[0].in_range && !o.touch[0].was_touching && !o.touch[0].was_in_range && o.touch[0].moved);
 assert(o.touch[0].x == (640 << 16) / 1279 && o.touch[0].y == (360 << 16) / 719);
 /* the same report again: nothing changed */
 assert(!GIVE(3, 0x80, 0x02, 0x68, 0x01) && !o.touches);
 /* it moves to the far corner */
 assert(GIVE(3, 0xff, 0x04, 0xcf, 0x02) && o.touch[0].moved && o.touch[0].was_touching && o.touch[0].x == 65536 && o.touch[0].y == 65536);
 /* it leaves, and the report says 0,0 as many do: it leaves from where it was */
 assert(GIVE(0, 0, 0, 0, 0) && o.touches == 1 && !o.touch[0].touching && !o.touch[0].in_range && o.touch[0].was_touching && !o.touch[0].moved);
 assert(o.touch[0].x == 65536 && o.touch[0].y == 65536 && !s.slot[0].used);
 assert(!GIVE(0, 0, 0, 0, 0));
 /* in range without touching, then touching, then only in range, then gone */
 assert(GIVE(2, 10, 0, 10, 0) && o.touch[0].in_range && !o.touch[0].touching && !o.touch[0].was_in_range);
 assert(GIVE(3, 10, 0, 10, 0) && o.touch[0].touching && o.touch[0].was_in_range && !o.touch[0].was_touching && !o.touch[0].moved);
 assert(GIVE(2, 10, 0, 10, 0) && !o.touch[0].touching && o.touch[0].in_range && o.touch[0].was_touching);
 assert(GIVE(0, 10, 0, 10, 0) && !o.touch[0].in_range && o.touch[0].was_in_range && !s.slot[0].used);
 /* a position past the range is the edge; a report cut short gives what it has and says so */
 assert(GIVE(3, 0xff, 0xff, 0xff, 0x7f) && o.touch[0].x == 65536 && o.touch[0].y == 65536 && !o.cut);
 assert(!GIVE(3, 0xff, 0xff) && o.cut && !o.touches && s.slot[0].used);
 assert(!GIVE(3) && o.cut);
 assert(!give(NULL, 0) && o.cut);
 assert(GIVE(0, 0, 0, 0, 0, 0x55, 0x55) && !o.touch[0].in_range);                /* longer than the descriptor says: the rest is ignored */
}

static void test_two_fingers(void) {
 start(two_fingers, sizeof(two_fingers));
 assert(d.app == U(0x0d, 0x04) && d.ids && d.groups == 3 && d.fields == 9 && d.reports == 1 && d.report[0].id == 1);
 assert(d.report[0].bits == 2 * 48 + 8 && !d.bad && !d.dropped && !d.other);
 assert(d.field[8].kind == B2L_HIDR_COUNT && d.field[8].bit == 96 && d.field[4].kind == B2L_HIDR_TIP && d.field[4].group == 3 && d.field[4].bit == 48);
 /* a report id the descriptor has not */
 assert(!GIVE(9, 1, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0) && o.unknown);
 /* finger "5" down at 1000, 2000; the second transducer is empty */
 assert(GIVE(1, 1, 5, 0xe8, 0x03, 0xd0, 0x07, 0, 0, 0, 0, 0, 0, 1) && o.touches == 1 && o.touch[0].id == 5 && o.touch[0].slot == 0);
 assert(o.touch[0].x == (1000 << 16) / 4095 && o.touch[0].y == (2000 << 16) / 4095 && o.touch[0].touching);
 /* finger "7" joins at 4095, 0: both are told, the first one as it was */
 assert(GIVE(1, 1, 5, 0xe8, 0x03, 0xd0, 0x07, 1, 7, 0xff, 0x0f, 0, 0, 2) && o.touches == 2);
 assert(slot(0) && slot(0)->id == 5 && slot(0)->touching && slot(0)->was_touching && !slot(0)->moved);
 assert(slot(1) && slot(1)->id == 7 && slot(1)->touching && !slot(1)->was_touching && slot(1)->x == 65536 && slot(1)->y == 0);
 /* only "7" moves */
 assert(GIVE(1, 1, 5, 0xe8, 0x03, 0xd0, 0x07, 1, 7, 0x00, 0x08, 0x10, 0, 2) && o.touches == 2 && !slot(0)->moved && slot(1)->moved);
 /* the report now lists them the other way round: they keep their places */
 assert(GIVE(1, 1, 7, 0x00, 0x08, 0x10, 0, 1, 5, 0xe9, 0x03, 0xd0, 0x07, 2) && slot(0)->id == 5 && slot(0)->moved && slot(1)->id == 7 && !slot(1)->moved);
 /* "5" leaves; "7" stays */
 assert(GIVE(1, 1, 7, 0x00, 0x08, 0x10, 0, 0, 5, 0, 0, 0, 0, 2) && o.touches == 2 && !slot(0)->touching && slot(0)->was_touching && slot(1)->touching);
 assert(!s.slot[0].used && s.slot[1].used);
 /* a new finger "9" takes the free place */
 assert(GIVE(1, 1, 7, 0x00, 0x08, 0x10, 0, 1, 9, 1, 0, 1, 0, 2) && slot(0) && slot(0)->id == 9 && !slot(0)->was_touching);
 /* the count says one contact: what the second transducer holds is not a contact, and "9" stays down */
 assert(!GIVE(1, 1, 7, 0x00, 0x08, 0x10, 0, 1, 3, 0x55, 0x05, 0x55, 0x05, 1));
 assert(s.slot[0].used && s.slot[0].id == 9 && s.slot[1].used);
 /* a report that speaks of "7" alone (count 1) and moves it: "9" is told too, unchanged */
 assert(GIVE(1, 1, 7, 0x01, 0x08, 0x10, 0, 0, 0, 0, 0, 0, 0, 1) && o.touches == 2 && slot(1)->moved && slot(0)->id == 9 && !slot(0)->moved && slot(0)->touching);
 /* cut after the first finger: the first is read, the second and the count are not, and it says so */
 assert(GIVE(1, 1, 7, 0x02, 0x08, 0x10, 0) && o.cut && slot(1)->moved);
 /* a finger that is up and unknown is not a contact */
 assert(!GIVE(1, 1, 7, 0x02, 0x08, 0x10, 0, 0, 4, 9, 9, 9, 9, 2));
 /* the device goes away: both leave */
 assert(b2l_hidr_release(&d, &s, &o) && o.touches == 2 && !o.touch[0].touching && !o.touch[1].touching && o.touch[0].was_touching);
 assert(!b2l_hidr_release(&d, &s, &o) && !s.slot[0].used && !s.slot[1].used);
}

static void test_knob(void) {
 start(knob, sizeof(knob));
 assert(d.app == U(1, 8) && !d.ids && !d.groups && !d.touch && d.fields == 6 && d.report[0].bits == 32 && !d.other);
 assert(d.field[0].kind == B2L_HIDR_BUTTON && d.field[1].kind == B2L_HIDR_KEY && d.field[1].usage == U(0x0c, 0x223) && d.field[2].usage == U(0x0c, 0x224));
 assert(d.field[3].kind == B2L_HIDR_AXIS && d.field[4].kind == B2L_HIDR_AXIS && d.field[5].kind == B2L_HIDR_SCROLL_V && d.field[5].relative);
 /* pushed */
 assert(GIVE(1, 0, 0, 0) && o.axes && o.buttons == 1 && o.buttons_before == 0 && !o.keys && !o.scroll_v);
 assert(GIVE(0, 0, 0, 0) && o.buttons == 0 && o.buttons_before == 1);
 /* home down and up, back down: each once */
 assert(GIVE(2, 0, 0, 0) && o.keys == 1 && key(U(0x0c, 0x223), 1));
 assert(GIVE(2, 0, 0, 0) && o.keys == 0);
 assert(GIVE(4, 0, 0, 0) && o.keys == 2 && key(U(0x0c, 0x223), 0) && key(U(0x0c, 0x224), 1));
 assert(GIVE(0, 0, 0, 0) && o.keys == 1 && key(U(0x0c, 0x224), 0));
 /* tilted right, left, down: -127..127 is -1..1, and -128 is no further than -1 */
 assert(GIVE(0, 0x7f, 0, 0) && o.axis[0] == 65536 && o.axis[1] == 0);
 assert(GIVE(0, 0x81, 0x7f, 0) && o.axis[0] == -65536 && o.axis[1] == 65536);
 assert(GIVE(0, 0x80, 0x40, 0) && o.axis[0] == -65536 && o.axis[1] == (2 * 64 << 16) / 254);
 /* turned three clicks one way, two the other */
 assert(GIVE(0, 0, 0, 3) && o.scroll_v == 3 << 16 && o.scroll_h == 0);
 assert(GIVE(0, 0, 0, 0xfe) && o.scroll_v == -(2 << 16));
 /* held down when the device goes: the button is let go */
 assert(GIVE(3, 0, 0, 0) && o.buttons == 1 && key(U(0x0c, 0x223), 1));
 assert(b2l_hidr_release(&d, &s, &o) && o.axes && o.buttons == 0 && o.buttons_before == 1 && key(U(0x0c, 0x223), 0));
 assert(!b2l_hidr_release(&d, &s, &o));
}

static void test_buttons(void) {
 start(buttons, sizeof(buttons));
 assert(d.app == U(0x0c, 1) && d.ids && d.reports == 3 && d.fields == 4 + 1 + 2 + 3 && d.keys == 10 && !d.touch && !d.other && !d.bad);
 assert(d.field[4].kind == B2L_HIDR_KEY_ARRAY && d.field[4].pool_n == 3 && d.pooled == 3 && d.pool[1] == U(0x0c, 0xea) && d.field[4].bit == 8);
 assert(d.field[7].kind == B2L_HIDR_KEY_ARRAY && !d.field[7].pool_n && d.field[7].usage == U(7, 0) && d.field[7].usage_last == U(7, 0x65));
 /* play, then voice command with it, then both up */
 assert(GIVE(2, 0x01, 0) && o.keys == 1 && key(U(0x0c, 0xcd), 1));
 assert(GIVE(2, 0x09, 0) && o.keys == 1 && key(U(0x0c, 0xcf), 1));
 assert(GIVE(2, 0x00, 0) && o.keys == 2 && key(U(0x0c, 0xcd), 0) && key(U(0x0c, 0xcf), 0));
 /* the array: 1 is volume up, 2 volume down, 3 mute, anything else nothing */
 assert(GIVE(2, 0, 1) && o.keys == 1 && key(U(0x0c, 0xe9), 1));
 assert(!GIVE(2, 0, 1));
 assert(GIVE(2, 0, 2) && o.keys == 2 && key(U(0x0c, 0xe9), 0) && key(U(0x0c, 0xea), 1));
 assert(GIVE(2, 0, 9) && o.keys == 1 && key(U(0x0c, 0xea), 0));
 assert(GIVE(2, 0, 3) && key(U(0x0c, 0xe2), 1));
 /* the telephone's report does not let go of the consumer report's keys */
 assert(GIVE(3, 0x01) && o.keys == 1 && key(U(0x0b, 0x20), 1));
 assert(GIVE(3, 0x02) && o.keys == 2 && key(U(0x0b, 0x20), 0) && key(U(0x0b, 0x2f), 1));
 assert(GIVE(2, 0, 0) && o.keys == 1 && key(U(0x0c, 0xe2), 0));
 /* the keyboard: a and b, then b alone, then the same key in two places counts once; 1 is "too many keys", not a key */
 assert(GIVE(4, 0x04, 0x05, 0) && o.keys == 2 && key(U(7, 4), 1) && key(U(7, 5), 1));
 assert(GIVE(4, 0x05, 0, 0) && o.keys == 1 && key(U(7, 4), 0));
 assert(!GIVE(4, 0, 0x05, 0x05));
 assert(GIVE(4, 1, 1, 1) && o.keys == 1 && key(U(7, 5), 0));
 assert(GIVE(4, 0x65, 0x66, 0xff) && o.keys == 1 && key(U(7, 0x65), 1));
 /* everything held goes up with the device */
 assert(GIVE(3, 0x03) && GIVE(2, 0x0f, 1));
 assert(b2l_hidr_release(&d, &s, &o) && o.keys == 1 + 2 + 4 + 1 && key(U(7, 0x65), 0) && key(U(0x0b, 0x20), 0) && key(U(0x0c, 0xb5), 0) && key(U(0x0c, 0xe9), 0));
 assert(!b2l_hidr_release(&d, &s, &o));
}

/* the plainest touch screen: no finger collection, button 1 for "touching", X and Y 0..799 in one item */
static const uint8_t plain_screen[] = {
 0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01,
  0x05, 0x09, 0x09, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
  0x75, 0x07, 0x81, 0x03,
  0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x26, 0x1f, 0x03, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
 0xc0,
};

static void test_plain_screen(void) {
 start(plain_screen, sizeof(plain_screen));
 assert(d.app == U(0x0d, 4) && d.groups == 1 && d.fields == 3 && d.touch == 3 && !d.other && d.report[0].bits == 40);
 assert(d.field[0].kind == B2L_HIDR_TIP && d.field[0].group == 1 && d.field[1].kind == B2L_HIDR_X && d.field[2].kind == B2L_HIDR_Y && d.field[2].bit == 24);
 assert(!GIVE(0, 0x90, 0x01, 0x1f, 0x03));                                          /* a position without the button: no finger */
 assert(GIVE(1, 0x90, 0x01, 0x1f, 0x03) && o.touches == 1 && o.touch[0].touching && o.touch[0].id == (0x80000000u | 1));
 assert(o.touch[0].x == (400 << 16) / 799 && o.touch[0].y == 65536 && o.touch[0].slot == 0);
 assert(GIVE(1, 0x91, 0x01, 0x1f, 0x03) && o.touch[0].moved && o.touch[0].was_touching);
 assert(GIVE(0, 0x91, 0x01, 0x1f, 0x03) && !o.touch[0].touching && !o.touch[0].in_range && !s.slot[0].used);
}

/* a wheel, Z and the consumer page's AC pan, each a relative byte, outside any knob */
static const uint8_t wheels[] = {
 0x05, 0x01, 0x09, 0x02, 0xa1, 0x01,
  0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,
  0x09, 0x32, 0x81, 0x06,
  0x05, 0x0c, 0x0a, 0x38, 0x02, 0x81, 0x06,
  0x05, 0x01, 0x09, 0x30, 0x81, 0x06,
 0xc0,
};

static void test_scroll(void) {
 start(wheels, sizeof(wheels));
 assert(d.app == U(1, 2) && d.fields == 3 && d.scroll == 3 && d.other == 1 && !d.axes && !d.touch && d.report[0].bits == 32);
 assert(d.field[0].kind == B2L_HIDR_SCROLL_V && d.field[1].kind == B2L_HIDR_SCROLL_H && d.field[2].kind == B2L_HIDR_SCROLL_PAN);
 assert(!GIVE(0, 0, 0, 0) && !GIVE(0, 0, 0, 9));                                   /* a mouse's X alone is nothing here */
 assert(GIVE(1, 0, 0, 0) && o.scroll_v == 1 << 16 && o.scroll_h == 0 && !o.axes && !o.keys);
 assert(GIVE(0xff, 0, 0, 0) && o.scroll_v == -(1 << 16));
 assert(GIVE(0, 2, 0, 0) && o.scroll_h == 2 << 16 && o.scroll_v == 0);
 assert(GIVE(0, 0, 3, 0) && o.scroll_h == -(3 << 16));                              /* the pan goes the other way */
 assert(GIVE(0, 2, 0xff, 0) && o.scroll_h == 3 << 16);
 assert(!GIVE(0, 2, 2, 0));                                                        /* and the two together cancel */
 assert(!b2l_hidr_release(&d, &s, &o));
}

static void test_items_and_limits(void) {
 /* a field of 12 signed bits that begins in the middle of a byte, after 4 bits */
 { struct b2l_hidr_field f = { 0, 0, -2048, 2047, 4, 12, 0, 0, 0, 0, 0, 0 }; int32_t v = 0;
   assert(b2l_hidr_get(&f, (const uint8_t[]){ 0xf0, 0xff }, 2, &v) && v == -1);
   assert(b2l_hidr_get(&f, (const uint8_t[]){ 0x1f, 0x00 }, 2, &v) && v == 1);
   assert(b2l_hidr_get(&f, (const uint8_t[]){ 0x00, 0x80 }, 2, &v) && v == -2048);
   assert(!b2l_hidr_get(&f, (const uint8_t[]){ 0xf0 }, 1, &v));
   f.lmin = 0; assert(b2l_hidr_get(&f, (const uint8_t[]){ 0xf0, 0xff }, 2, &v) && v == 4095);
   f.bit = 7; f.bits = 32; assert(b2l_hidr_get(&f, (const uint8_t[]){ 0x80, 0xff, 0xff, 0xff, 0x7f }, 5, &v) && v == -1);
   assert(!b2l_hidr_get(&f, (const uint8_t[]){ 0x80, 0xff, 0xff, 0xff }, 4, &v));
   f.bits = 33; assert(!b2l_hidr_get(&f, (const uint8_t[]){ 0, 0, 0, 0, 0, 0 }, 6, &v));
   f.bits = 0; assert(!b2l_hidr_get(&f, (const uint8_t[]){ 0 }, 1, &v));
   f.lmin = 5; f.lmax = 5; assert(b2l_hidr_unit(&f, 5) == 0 && b2l_hidr_centred(&f, 5) == 0);          /* no range: no division */
   f.lmin = INT32_MIN; f.lmax = INT32_MAX; assert(b2l_hidr_unit(&f, INT32_MAX) == 65536 && b2l_hidr_unit(&f, INT32_MIN) == 0);
   assert(b2l_hidr_centred(&f, INT32_MAX) >= 65535 && b2l_hidr_centred(&f, INT32_MIN) <= -65535); }
 /* a usage of four bytes carries its page; push and pop keep and bring back the page; a long item is passed over */
 { static const uint8_t x[] = { 0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01,
     0x0b, 0x23, 0x02, 0x0c, 0x00, 0x81, 0x02,
     0x05, 0x0b, 0xa4, 0x05, 0x0c, 0xb4, 0x09, 0x20, 0x81, 0x02,
     0xfe, 0x04, 0x00, 0x09, 0xcd, 0x81, 0x02,                                      /* its data would be a key, were it read */
     0x05, 0x0c, 0x09, 0xe2, 0x81, 0x02, 0xc0 };
   start(x, sizeof(x));
   assert(d.fields == 3 && d.field[0].usage == U(0x0c, 0x223) && d.field[1].usage == U(0x0b, 0x20) && d.field[2].usage == U(0x0c, 0xe2));
   assert(d.field[2].bit == 2 && !d.bad && d.app == U(1, 6)); }
 /* two arrays that name their usages: a value under the range of the second is not the last usage of the first */
 { static const uint8_t x[] = { 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x01, 0x25, 0x03, 0x75, 0x08, 0x95, 0x01,
     0x09, 0xe9, 0x09, 0xea, 0x09, 0xe2, 0x81, 0x00,
     0x25, 0x01, 0x09, 0xcd, 0x81, 0x00, 0xc0 };
   start(x, sizeof(x)); assert(d.fields == 2 && d.field[1].pool == 3 && d.field[1].pool_n == 1 && d.pooled == 4);
   assert(!GIVE(0, 0));
   assert(GIVE(0, 1) && o.keys == 1 && key(U(0x0c, 0xcd), 1));
   assert(GIVE(3, 2) && o.keys == 2 && key(U(0x0c, 0xcd), 0) && key(U(0x0c, 0xe2), 1)); }
 /* output and feature items are no part of an input report */
 { static const uint8_t x[] = { 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x08, 0x95, 0x01,
     0x09, 0xcd, 0x91, 0x02, 0x09, 0xcd, 0xb1, 0x02, 0x09, 0xcd, 0x81, 0x02, 0xc0 };
   start(x, sizeof(x)); assert(d.fields == 1 && d.field[0].bit == 0 && d.report[0].bits == 8); }
 /* more keys than the table holds: the first ones are kept and the rest counted; their reports still parse */
 { uint8_t x[32]; size_t n = 0;
   static const uint8_t head[] = { 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x96, 0x2c, 0x01, 0x19, 0x01, 0x29, 0x30, 0x81, 0x02, 0xc0 };
   memcpy(x, head, sizeof(head)); n = sizeof(head);
   start(x, n);
   assert(d.fields == B2L_HIDR_FIELDS && d.dropped == 300 - B2L_HIDR_FIELDS && d.keys == 300 && d.report[0].bits == 300);
   assert(d.field[0].usage == U(0x0c, 1) && d.field[47].usage == U(0x0c, 0x30) && d.field[159].usage == U(0x0c, 0x30));
   uint8_t r[38]; memset(r, 0xff, sizeof(r));
   assert(give(r, sizeof(r)) && o.keys == B2L_HIDR_KEYS && o.lost);                 /* 160 keys at once: 24 a report */
   unsigned told = o.keys; for (int k = 0; k < 20 && give(r, sizeof(r)); k++) told += o.keys;
   assert(told == B2L_HIDR_FIELDS);                                                  /* and each is told once */
   memset(r, 0, sizeof(r)); told = 0; while (give(r, sizeof(r))) told += o.keys;
   assert(told == B2L_HIDR_FIELDS); }
 /* more fingers than there are places for transducers: the table is full, and it says so */
 { uint8_t x[6 + 40 * 21 + 1]; size_t n = 0;
   static const uint8_t head[] = { 0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01 };
   static const uint8_t finger[] = { 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0xc0 };
   memcpy(x, head, sizeof(head)); n = sizeof(head);
   for (int k = 0; k < 40; k++) { memcpy(x + n, finger, sizeof(finger)); n += sizeof(finger); }
   x[n++] = 0xc0;
   start(x, n);
   assert(d.groups == B2L_HIDR_GROUPS && d.dropped == 40 - (B2L_HIDR_GROUPS - 1) && !d.bad);
   assert(d.touch == B2L_HIDR_GROUPS - 1 && d.other == 40 - (B2L_HIDR_GROUPS - 1) && d.field[22].group == B2L_HIDR_GROUPS); }
 /* twelve fingers in a report, ten places: never more contacts told than places, and a place is told once a report */
 { uint8_t r[1 + 12 * 4]; size_t n = 0;
   static const uint8_t head[] = { 0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0x07, 0x15, 0x00 };
   static const uint8_t finger[] = { 0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x25, 0x01, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
       0x09, 0x51, 0x25, 0x7f, 0x81, 0x02, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x25, 0x64, 0x95, 0x02, 0x81, 0x02, 0xc0 };
   uint8_t big[sizeof(head) + 12 * sizeof(finger) + 1];
   memcpy(big, head, sizeof(head)); n = sizeof(head);
   for (int k = 0; k < 12; k++) { memcpy(big + n, finger, sizeof(finger)); n += sizeof(finger); }
   big[n++] = 0xc0;
   start(big, n); assert(d.groups == 13 && d.fields == 48 && !d.bad && !d.dropped && d.report[0].bits == 12 * 32);
   memset(r, 0, sizeof(r)); r[0] = 7;
   for (int k = 0; k < 12; k++) { r[1 + 4 * k] = 1; r[2 + 4 * k] = (uint8_t)(k + 1); r[3 + 4 * k] = (uint8_t)(k * 5); r[4 + 4 * k] = 50; }
   assert(give(r, sizeof(r)) && o.touches == B2L_HIDR_CONTACTS && o.lost); sane();        /* twelve down: ten are told */
   for (int k = 0; k < 10; k++) r[1 + 4 * k] = 0;                                   /* the ten leave, the other two are still down */
   assert(give(r, sizeof(r)) && o.touches == B2L_HIDR_CONTACTS && o.lost); sane();        /* ten leave; no place yet for the two */
   for (unsigned k = 0; k < o.touches; k++) assert(!o.touch[k].touching && o.touch[k].was_touching);
   assert(give(r, sizeof(r)) && o.touches == 2 && !o.lost); sane();                       /* now there is */
   assert(o.touch[0].id == 11 && o.touch[1].id == 12 && o.touch[0].touching && !o.touch[0].was_touching);
   assert(!give(r, sizeof(r)));
   for (int k = 0; k < 12; k++) { r[1 + 4 * k] = 1; r[2 + 4 * k] = 11; }                    /* all twelve say they are contact 11 */
   assert(give(r, sizeof(r)) && o.touches == 2 && o.lost && slot(0)->id == 11 && slot(0)->moved && !slot(1)->moved); sane();
   assert(slot(0)->x == 0 && slot(0)->y == 65536 / 2);                                    /* and the first of them is believed */
   memset(r, 0, sizeof(r)); r[0] = 7; r[2] = 11; r[6] = 12;
   assert(give(r, sizeof(r)) && o.touches == 2 && !s.slot[0].used && !s.slot[1].used); }
 /* scrolls that add up past what a number holds: bounded, not wrapped */
 { static const uint8_t x[] = { 0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x16, 0x00, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x03,
     0x09, 0x38, 0x09, 0x38, 0x09, 0x37, 0x81, 0x06, 0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0 };
   start(x, sizeof(x)); assert(d.fields == 4 && d.scroll == 4);
   assert(GIVE(0xff, 0x7f, 0xff, 0x7f, 0xff, 0x7f, 0x00, 0x80) && o.scroll_v == 32767 * 65536 && o.scroll_h == 32767 * 65536);
   assert(GIVE(0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0xff, 0x7f) && o.scroll_v == -32767 * 65536 && o.scroll_h == -32767 * 65536);
   assert(GIVE(0x01, 0x00, 0xff, 0xff, 0x05, 0x00, 0x00, 0x00) && o.scroll_v == 5 * 65536 && o.scroll_h == 0); }
 /* a position below its range (a signed field under its minimum) is the edge, by plain arithmetic */
 { struct b2l_hidr_field f = { 0, 0, 100, 200, 0, 16, 0, 0, 0, 0, 0, 0 };
   assert(b2l_hidr_unit(&f, -30000) == 0 && b2l_hidr_unit(&f, 150) == 32768 && b2l_hidr_unit(&f, 30000) == 65536);
   assert(b2l_hidr_centred(&f, -30000) == -65536 && b2l_hidr_centred(&f, 150) == 0 && b2l_hidr_centred(&f, 175) == 32768); }
 /* collections nested deeper than the table: nothing breaks and they close as they opened */
 { uint8_t x[80]; size_t n = 0;
   x[n++] = 0x05; x[n++] = 0x0c;
   for (int k = 0; k < 14; k++) { x[n++] = 0x09; x[n++] = 0x01; x[n++] = 0xa1; x[n++] = 0x01; }
   for (int k = 0; k < 14; k++) x[n++] = 0xc0;
   start(x, n); assert(!d.bad && d.dropped == 14 - B2L_HIDR_DEPTH && d.app == U(0x0c, 1));
   x[n++] = 0xc0; start(x, n); assert(d.bad == 1);                                 /* one close too many */
   start(x, n - 3); assert(d.bad == 1);                                            /* two missing */
   start(x, 3); assert(d.bad == 1 && !d.fields); }                                 /* ends inside an item */
 /* reports too large to be real, sizes that are no field, counts in the thousands */
 { static const uint8_t x[] = { 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01,
     0x75, 0x40, 0x95, 0x01, 0x09, 0xcd, 0x81, 0x02,                                /* 64 bits a field */
     0x75, 0x01, 0x97, 0xff, 0xff, 0xff, 0x7f, 0x09, 0xcd, 0x81, 0x02,              /* two thousand million fields */
     0x75, 0x20, 0x96, 0x01, 0x04, 0x09, 0xcd, 0x81, 0x02,                          /* 1025 fields */
     0x96, 0x00, 0x04, 0x81, 0x03,                                                  /* 32768 bits of padding: that fits */
     0x81, 0x03,                                                                    /* and as much again: that does not */
     0x75, 0x01, 0x95, 0x01, 0x09, 0xe2, 0x81, 0x02, 0xc0 };
   start(x, sizeof(x)); assert(d.fields == 1 && d.dropped == 4 && d.field[0].usage == U(0x0c, 0xe2) && d.field[0].bit == 32768);
   uint8_t big[4097]; memset(big, 0, sizeof(big)); big[4096] = 1;
   assert(give(big, sizeof(big)) && key(U(0x0c, 0xe2), 1) && !give(big, 4096) && o.cut); }
 /* no descriptor, no table */
 assert(b2l_hidr_parse(NULL, 0, &d) == -1 && !d.fields && b2l_hidr_parse(one_finger, sizeof(one_finger), NULL) == -1);
 assert(b2l_hidr_parse(one_finger, 0, &d) == 0 && !d.fields && !d.bad);
 memset(&s, 0, sizeof(s)); assert(!GIVE(1, 2, 3) && o.unknown);                     /* a device of no reports */
}

static uint32_t seed = 0x1234567u;
static uint32_t rnd(void) { seed = seed * 1664525u + 1013904223u; return seed >> 8; }

static void test_noise(void) {
 static const struct { const uint8_t *p; size_t n; } real[] = { { one_finger, sizeof(one_finger) }, { two_fingers, sizeof(two_fingers) },
     { knob, sizeof(knob) }, { buttons, sizeof(buttons) }, { wheels, sizeof(wheels) }, { plain_screen, sizeof(plain_screen) } };
 uint8_t desc[400], rep[40];
 /* every prefix of the real descriptors, each with reports of every length */
 for (unsigned r = 0; r < sizeof(real) / sizeof(real[0]); r++) {
  for (size_t n = 0; n <= real[r].n; n++) {
   uint8_t *copy = malloc(n ? n : 1);                                              /* its own block: a read past the end is caught */
   memcpy(copy, real[r].p, n);
   assert(b2l_hidr_parse(copy, n, &d) == 0);
   free(copy);
   assert(d.fields <= B2L_HIDR_FIELDS && d.reports <= B2L_HIDR_REPORTS && d.groups <= B2L_HIDR_GROUPS && d.pooled <= B2L_HIDR_POOL);
   memset(&s, 0, sizeof(s));
   for (size_t len = 0; len <= 20; len++) {
    uint8_t *data = malloc(len ? len : 1);
    for (size_t i = 0; i < len; i++) data[i] = (uint8_t)rnd();
    if (len) data[0] = (uint8_t)(rnd() % 6);
    give(data, len); sane();
    free(data);
   }
   while (b2l_hidr_release(&d, &s, &o)) sane();
  }
 }
 /* descriptors of noise, and of items in a likely order with unlikely numbers; reports of noise for each */
 for (int round = 0; round < 6000; round++) {
  size_t n = rnd() % sizeof(desc);
  for (size_t i = 0; i < n; i++) {
   static const uint8_t likely[] = { 0x05, 0x09, 0x0b, 0x15, 0x16, 0x25, 0x26, 0x27, 0x75, 0x95, 0x96, 0x85, 0x81, 0xa1, 0xc0, 0x19, 0x29, 0xa4, 0xb4, 0x91, 0xfe,
       0x01, 0x02, 0x0d, 0x0c, 0x22, 0x30, 0x31, 0x42, 0x51, 0x54, 0x08, 0x10, 0x20, 0x00, 0x06, 0x03 };
   desc[i] = round & 1 ? (uint8_t)rnd() : likely[rnd() % sizeof(likely)];
  }
  uint8_t *copy = malloc(n ? n : 1);
  memcpy(copy, desc, n);
  assert(b2l_hidr_parse(copy, n, &d) == 0);
  free(copy);
  assert(d.fields <= B2L_HIDR_FIELDS && d.reports <= B2L_HIDR_REPORTS && d.groups <= B2L_HIDR_GROUPS && d.pooled <= B2L_HIDR_POOL);
  for (unsigned i = 0; i < d.fields; i++) {
   assert(d.field[i].bits >= 1 && d.field[i].bits <= 32 && d.field[i].group <= d.groups && d.field[i].kind != B2L_HIDR_OTHER);
   assert(d.field[i].kind != B2L_HIDR_AXIS || (B2L_HIDR_ID(d.field[i].usage) >= 0x30 && B2L_HIDR_ID(d.field[i].usage) <= 0x35));
   assert(d.field[i].kind != B2L_HIDR_BUTTON || (B2L_HIDR_ID(d.field[i].usage) >= 1 && B2L_HIDR_ID(d.field[i].usage) <= 32));
   assert((unsigned)d.field[i].pool + d.field[i].pool_n <= d.pooled);
  }
  memset(&s, 0, sizeof(s));
  for (int k = 0; k < 12; k++) {
   size_t len = rnd() % sizeof(rep);
   uint8_t *data = malloc(len ? len : 1);
   for (size_t i = 0; i < len; i++) data[i] = (uint8_t)rnd();
   if (len && d.reports) data[0] = d.report[rnd() % d.reports].id;
   give(data, len); sane();
   free(data);
  }
  for (int k = 0; k < 40 && b2l_hidr_release(&d, &s, &o); k++) sane();
  assert(!b2l_hidr_release(&d, &s, &o));
 }
}

int main(void) {
 test_one_finger();
 test_two_fingers();
 test_knob();
 test_buttons();
 test_scroll();
 test_plain_screen();
 test_items_and_limits();
 test_noise();
 puts("test_hid_report: ok");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm/hid"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

# The kernel side (hid/B2LHIDResource.h) cannot run here. What it must keep, because iOS's IOKit speaks exactly this:
# the service's name, type 0, six methods in this order with these arguments, the queue, the entitlement.
HID = ROOT / "xnu-overlay/iokit/Kernel/arm/hid"
res = (HID / "B2LHIDResource.h").read_text()
main = (HID / "B2LHID.cpp").read_text()
assert "class IOHIDResource : public IOService" in res and "OSDefineMetaClassAndStructors(IOHIDResource, IOService)" in res
assert "class IOHIDResourceDeviceUserClient : public IOUserClient2022" in res
methods = ("_create, 1, kIOUCVariableStructureSize, 0, 0, false }", "_terminate, 0, 0, 0, 0, false }",
           "_report, 1, kIOUCVariableStructureSize, 0, 0, true }", "_answer, 2, kIOUCVariableStructureSize, 0, 0, false }",
           "_register, 0, 0, 0, 0, false }", "_token, 1, 0, 0, 0, false }")
places = [res.index("&IOHIDResourceDeviceUserClient::" + m) for m in methods]
assert places == sorted(places) and res.count("(IOExternalMethodAction) &IOHIDResourceDeviceUserClient::") == 6
assert '"com.apple.hid.manager.user-access-device"' in res and "if (type != 0) {" in res
for key in ("IOUserClientClass", "IOClass", "IOProviderClass", "IOKitDebug", "IOServiceDEXTEntitlements", "Privileged"):
    assert '"%s"' % key in res.split("static const char *const kB2LHIDResRefused[] = {")[1].split("}")[0], key
assert "getObject(kB2LHIDResRefused[i])" in res.split("b2l_hidres_refused(OSDictionary *properties)")[1].split("\n}\n")[0]
# Properties set on the client are the device's (IOHIDUserDeviceSetProperty). Boot 152: with none to take them AirPlaySender
# ended the car's session, 64 times. The device is held across it, the six keys are passed over, no value is logged.
assert "virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;" in res
sets = res.split("IOHIDResourceDeviceUserClient::setProperties(OSObject *properties)")[1].split("\n}\n")[0]
order = [sets.index(x) for x in ("if (isInactive()) {\n\t\treturn kIOReturnOffline;", "if (wanted == NULL) {\n\t\treturn kIOReturnSuccess;",
         "IOLockLock(fLock);", "device = fDevice;", "device->retain();", "IOLockUnlock(fLock);",
         "if (device == NULL) {\n\t\treturn kIOReturnOffline;", "OSCollectionIterator::withCollection(wanted)",
         "refused = b2l_hidres_refused_key(key);", "if (!refused) {\n\t\t\tdevice->setProperty(key, wanted->getObject(key));",
         "keys->release();\n\tdevice->release();\n\treturn kIOReturnSuccess;")]
assert order == sorted(order) and sets.count("IOLog(") == 1 and "key->getCStringNoCopy()" in sets
assert "#define B2L_HIDRES_QUEUE            16384u" in res and "IOSharedDataQueue::withCapacity(B2L_HIDRES_QUEUE)" in res
for key in ("kIOUserClientDefaultLockingKey, kOSBooleanTrue", "kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue",
            "kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse", "kIOUserClientEntitlementsKey, kOSBooleanFalse"):
    assert key in res, key
assert "#include <IOKit/IOKitKeys.h>" in res      # where those four are (build 123's first try failed without it)
# The properties end in a zero byte before they are parsed, the sizes are bounded, and a device that ends lets go first.
create = res.split("IOHIDResourceDeviceUserClient::create(IOExternalMethodArguments *arguments)")[1].split("\nIOReturn\n")[0]
assert create.index("length > B2L_HIDRES_PROPERTIES_MAX") < create.index("IOMallocData") < create.index("strnlen(text, (size_t)length) >= length") < create.index("OSUnserializeXML(text, (size_t)length)")
assert create.index("b2l_hidres_refused(properties)") < create.index("b2l_pad_make(properties)") < create.index("OSTypeAlloc(B2LHIDUserService)")
assert "length > B2L_HIDRES_REPORT_MAX" in res
for end in ("IOHIDResourceDeviceUserClient::clientClose(void)", "IOHIDResourceDeviceUserClient::endDevice(void)"):
    body = res.split(end)[1].split("\n}\n")[0]
    assert body.index("b2l_hidres_letgo(device);") < body.index("erminate();"), end
# Values of properties and contents of reports never reach the log: only names, sizes and counts.
assert "getCStringNoCopy()" in res and "OSString, " not in res and "bytes[0]" not in res
# It is part of the kernel only through B2LHID.cpp, and a boot argument leaves it out.
assert main.split("\n}\n")[-1].count('#include "B2LHIDResource.h"') == 1 and main.count("b2l_hid_resource_publish(provider);") == 1
assert 'PE_parse_boot_argn("b2l_hid_resource"' in res
assert "python3 tests/test_hid_report.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print("test_hid_report: sources ok")
