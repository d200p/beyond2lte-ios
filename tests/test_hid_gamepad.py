#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Game pads as iOS wants to find them (hid/b2l_hid_elements.h, B2LHIDDevice.h, B2LHIDResource.h), run on a computer.

1. The elements of a pad's descriptor, their order, what user space is told of each, the values of a report and the
   entries of a queue. The descriptors are written by hand from the HID specification, of the kinds pads have: one with
   a report id for its input, its motors and its calibration, one of a pad made for iPhone, one without ids. Which
   device is a pad and which stays what it was (keyboard, mouse, a car's knob and screen). Then noise.
2. The questions a pad's plug-in asks (a report wanted, a report for the pad) and the answers of the process that made
   the device: answered, late, never, too long, twice, the process gone; with and without waiting. The functions are
   taken from B2LHIDResource.h; under them are objects, ports and memory that count.
Every variant at the end is this code with one mistake in it, and must be caught.
"""
import os, pathlib, shutil, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HID = ROOT / "xnu-overlay/iokit/Kernel/arm/hid"
ELEMENTS = (HID / "b2l_hid_elements.h").read_text(encoding="utf-8")
RESOURCE = (HID / "B2LHIDResource.h").read_text(encoding="utf-8")
DEVICE = (HID / "B2LHIDDevice.h").read_text(encoding="utf-8")

PART1 = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_hid_elements.h"

static struct b2l_hide_dev d;
static struct b2l_hide e[B2L_HIDE_ELEMENTS];
static uint32_t v[65536];

/* id 1: X Y Z Rz of 8 bits, a hat of 4 bits with a null state, 13 buttons, 7 bits of padding, Rx Ry; id 5: 31 bytes out; id 2: 40 bytes feature */
static const uint8_t pad[] = {
 0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01,
  0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
  0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3b, 0x01, 0x65, 0x14, 0x75, 0x04, 0x95, 0x01, 0x81, 0x42,
  0x65, 0x00, 0x45, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x0d, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0d, 0x81, 0x02,
  0x75, 0x07, 0x95, 0x01, 0x81, 0x03,
  0x05, 0x01, 0x09, 0x33, 0x09, 0x34, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
  0x06, 0x00, 0xff, 0x85, 0x05, 0x09, 0x20, 0x95, 0x1f, 0x91, 0x02,
  0x85, 0x02, 0x09, 0x24, 0x95, 0x28, 0xb1, 0x02,
 0xc0,
};
/* a pad made for iPhone, without ids: the cross as four pressures, buttons 1 to 10, the menu button, two sticks -127..127 */
static const uint8_t mfi[] = {
 0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
  0x09, 0x90, 0x09, 0x92, 0x09, 0x91, 0x09, 0x93, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
  0x05, 0x09, 0x19, 0x01, 0x29, 0x08, 0x95, 0x08, 0x81, 0x02,
  0x19, 0x09, 0x29, 0x0a, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
  0x05, 0x0c, 0x0a, 0x23, 0x02, 0x95, 0x01, 0x81, 0x02,
  0x75, 0x05, 0x81, 0x03,
  0x05, 0x01, 0x15, 0x81, 0x25, 0x7f, 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
 0xc0,
};
static const uint8_t keyboard[] = {
 0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
  0x75, 0x08, 0x95, 0x01, 0x81, 0x03, 0x19, 0x00, 0x29, 0x65, 0x25, 0x65, 0x95, 0x06, 0x81, 0x00, 0xc0,
};
static const uint8_t mouse[] = {
 0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
  0x95, 0x03, 0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x03, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08,
  0x95, 0x02, 0x81, 0x06, 0xc0, 0xc0,
};
static const uint8_t knob[] = {         /* a car's knob for CarPlay: a multi-axis controller */
 0x05, 0x01, 0x09, 0x08, 0xa1, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
  0x75, 0x07, 0x81, 0x03, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02, 0xc0,
};
static const uint8_t screen[] = {       /* and its screen */
 0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
  0x75, 0x07, 0x81, 0x03, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x26, 0xff, 0x04, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0xc0, 0xc0,
};

static uint32_t rd(const uint8_t *p, size_t n, struct b2l_hide_dev *dev)
{
 uint8_t *copy = malloc(n ? n : 1);             /* its own block: a read past the end is caught */
 uint32_t count;
 memcpy(copy, p, n);
 memset(e, 0xa5, sizeof(e));
 if (b2l_hide_read(dev, copy, n, NULL, 0) != 0) { free(copy); return 0; }
 count = dev->elements;
 assert(count >= 1 && count <= B2L_HIDE_ELEMENTS);
 assert(count == 1 || b2l_hide_read(dev, copy, n, e, count - 1) != 0);  /* never past its room */
 assert(b2l_hide_read(dev, copy, n, e, count) == 0 && dev->elements == count);
 free(copy);
 return count;
}
static uint32_t find(uint32_t n, uint32_t type, uint32_t page, uint32_t usage)
{
 for (uint32_t i = 1; i < n; i++) if (e[i].type == type && e[i].page == page && e[i].usage == usage && !e[i].whole) return i;
 return 0;
}

static void test_pad(void)
{
 uint32_t n = rd(pad, sizeof(pad), &d), w[B2L_HIDE_WORDS], i, last, seen = 0;
 uint8_t r[11] = { 1, 0x80, 0x7f, 0x10, 0xff, 0x18, 0x00, 0x01, 0x22, 0x33 }, out[64];
 static const uint32_t cross[] = { 0x33, 0x34 };

 assert(n != 0 && d.with_ids && d.page == 1 && d.usage == 5 && d.reports >= 3);
 /* sizes: 1 id, 4 sticks, hat + 13 buttons + 7 = 3 bytes, 2 triggers */
 assert(d.bits[B2L_HIDE_IN][1] == 80 && d.bits[B2L_HIDE_OUT][5] == 8 + 31 * 8 && d.bits[B2L_HIDE_FEAT][2] == 8 + 40 * 8);
 assert(e[0].type == B2L_HIDE_COLLECTION && e[1].type == B2L_HIDE_COLLECTION && e[1].page == 1 && e[1].usage == 5);
 for (i = 0; i < 4; i++) {
  static const uint32_t axes[] = { 0x30, 0x31, 0x32, 0x35 };
  uint32_t a = find(n, B2L_HIDE_MISC, 1, axes[i]);
  assert(a && e[a].at == 8 + 8 * i && e[a].bits == 8 && e[a].report == 1 && e[a].lmin == 0 && e[a].lmax == 255);
 }
 i = find(n, B2L_HIDE_MISC, 1, 0x39);
 assert(i && e[i].bits == 4 && e[i].lmax == 7 && e[i].at == 40);
 for (uint32_t b = 1; b <= 13; b++) {
  i = find(n, B2L_HIDE_BUTTON, 9, b);
  assert(i && e[i].bits == 1 && e[i].at == 44 + b - 1);
 }
 for (i = 0; i < 2; i++) { uint32_t a = find(n, B2L_HIDE_MISC, 1, cross[i]); assert(a && e[a].at == 64 + 8 * i); }
 assert(find(n, B2L_HIDE_OUTPUT, 0xff00, 0x20) && find(n, B2L_HIDE_FEATURE, 0xff00, 0x24));
 for (last = b2l_hide_after(e, n, 0); last; last = b2l_hide_after(e, n, last)) { seen++; assert(last < n && !e[last].whole && seen < n); }
 for (i = 1, last = 0; i < n; i++) last += !e[i].whole;
 assert(seen == last);

 /* what user space is told: 24 words, the number first, the type third, usage and page */
 i = find(n, B2L_HIDE_MISC, 1, 0x39);
 b2l_hide_tell(&e[i], w);
 assert(w[0] == i && w[1] == i && w[2] == e[i].parent && w[3] == B2L_HIDE_MISC && w[6] == 1 && w[7] == 0x39 && w[8] == 0x39 && w[10] == 7);
 assert(w[13] == 4 && w[14] == 4 && w[15] == 1 && w[16] == 1 && w[21] == 1 && w[23] == 1);

 /* values: news once, then none for the same report */
 assert(b2l_hide_check(&d, r, 10) == 1 && b2l_hide_check(&d, r, 9) == -2 && b2l_hide_check(&d, r, 0) < 0);
 r[0] = 9; assert(b2l_hide_check(&d, r, 10) == -1); r[0] = 1;
 memset(v, 0, sizeof(v));
 for (i = 1; i < n; i++) if ((e[i].type == B2L_HIDE_MISC || e[i].type == B2L_HIDE_BUTTON) && !e[i].whole && e[i].report == 1) {
  uint32_t before = v[e[i].value], news = (uint32_t)b2l_hide_take(&e[i], r, 10, v);
  assert(news == (v[e[i].value] != before) && b2l_hide_take(&e[i], r, 10, v) == 0);
 }
 assert(v[e[find(n, B2L_HIDE_MISC, 1, 0x30)].value] == 0x80 && v[e[find(n, B2L_HIDE_MISC, 1, 0x35)].value] == 0xff);
 assert(v[e[find(n, B2L_HIDE_MISC, 1, 0x39)].value] == 8);              /* its null state: over the maximum */
 assert(v[e[find(n, B2L_HIDE_BUTTON, 9, 1)].value] == 1 && v[e[find(n, B2L_HIDE_BUTTON, 9, 2)].value] == 0);
 assert(v[e[find(n, B2L_HIDE_BUTTON, 9, 13)].value] == 1 && v[e[find(n, B2L_HIDE_MISC, 1, 0x34)].value] == 0x33);

 /* a queue's entry */
 {
  const uint32_t value = 0x11223344;
  uint32_t word, size = b2l_hide_entry(77, UINT64_C(0x0102030405060708), 6, &value, 1, out, sizeof(out));
  uint64_t when;
  assert(size == B2L_HIDE_HEAD + 4);
  memcpy(&word, out, 4); assert(word == 77);
  memcpy(&word, out + 4, 4); assert(word >> 8 == B2L_HIDE_HEAD + 1 || word >> 8 == size);
  memcpy(&when, out + 8, 8); assert(when == UINT64_C(0x0102030405060708));
  memcpy(&word, out + 16, 4); assert(word == 6);
  assert(out[20] == 0x44 && out[21] == 0 && out[22] == 0 && out[23] == 0);      /* nothing of the kernel's after the value */
  assert(b2l_hide_entry(77, 0, 0, r, 10, out, 31) == 0 && b2l_hide_entry(77, 0, 0, r, 10, out, 32) == 32);
  assert(b2l_hide_entry(77, 1, 8, &value, 0, out, 20) == 20);
  memcpy(&word, out + 16, 4); assert(word == 8);
 }
}

static void test_kinds(void)
{
 static uint8_t both[sizeof(pad) + sizeof(keyboard)];
 assert(rd(pad, sizeof(pad), &d) && b2l_pad_is(&d, 0x1234, 1));
 assert(rd(mfi, sizeof(mfi), &d) && b2l_pad_is(&d, 0x1234, 1));
 assert(rd(keyboard, sizeof(keyboard), &d) && !b2l_pad_is(&d, 0x1234, 1) && !b2l_pad_is(&d, 0x054c, 0x0ce6));
 assert(rd(mouse, sizeof(mouse), &d) && !b2l_pad_is(&d, 0x1234, 1));
 assert(rd(knob, sizeof(knob), &d) && !b2l_pad_is(&d, 0x1234, 1));
 assert(rd(screen, sizeof(screen), &d) && !b2l_pad_is(&d, 0x1234, 1));
 memcpy(both, pad, sizeof(pad)); memcpy(both + sizeof(pad), keyboard, sizeof(keyboard));
 assert(rd(both, sizeof(both), &d) && !b2l_pad_is(&d, 0x1234, 1) && b2l_pad_is(&d, 0x045e, 0x0b13));
 assert(!strcmp(b2l_pad_category(0x054c, 0x0ce6), "ps5") && !strcmp(b2l_pad_category(0x054c, 0x09cc), "ps4"));
 assert(!strcmp(b2l_pad_category(0x045e, 0x0b13), "xbox") && !strcmp(b2l_pad_category(0x057e, 0x2009), "switch"));
 assert(!b2l_pad_category(0x054c, 0x0b13) && !b2l_pad_category(0, 0));
}

static struct b2l_mfi m;
static int give(uint32_t n, const uint8_t *r, size_t len)
{
 for (uint32_t i = 1; i < n; i++)
  if ((e[i].type == B2L_HIDE_MISC || e[i].type == B2L_HIDE_BUTTON) && !e[i].whole) b2l_hide_take(&e[i], r, len, v);
 return b2l_mfi_take(&m, e, v);
}
static void test_mfi(void)
{
 /* up right down left, eight buttons, bits, X Y Z Rz */
 uint8_t r[17] = { 0 };
 uint32_t n = rd(pad, sizeof(pad), &d);
 assert(!b2l_mfi_find(&m, e, n));               /* a hat and no menu button: iOS's data base is asked */
 {      /* the same pad without the menu button is not one made for iPhone either */
  uint8_t other[sizeof(mfi)];
  memcpy(other, mfi, sizeof(mfi));
  for (size_t i = 0; i + 2 < sizeof(mfi); i++) if (other[i] == 0x0a && other[i + 1] == 0x23) other[i + 1] = 0x24;
  n = rd(other, sizeof(other), &d); assert(n && !b2l_mfi_find(&m, e, n));
 }
 n = rd(mfi, sizeof(mfi), &d);
 assert(n && !d.with_ids && d.bits[B2L_HIDE_IN][0] == 17 * 8 && b2l_mfi_find(&m, e, n));
 memset(v, 0, sizeof(v));
 assert(b2l_hide_check(&d, r, 17) == 0);
 assert(give(n, r, 17) == 0);                   /* at rest: nothing moved, the sticks are in the middle */
 r[1] = 255; assert(give(n, r, 17) == 1 && m.now[B2L_MFI_RIGHT] == 65536 && m.now[B2L_MFI_DOWN] == 0 && give(n, r, 17) == 0);
 r[1] = 0; r[2] = 255; r[3] = 51; assert(give(n, r, 17) == 1 && m.now[B2L_MFI_DOWN] == 65536 && m.now[B2L_MFI_LEFT] == 13107 && !m.now[B2L_MFI_RIGHT]);
 r[4] = 255; assert(give(n, r, 17) == 1 && m.now[B2L_MFI_B1] == 65536);
 r[12] = 4; assert(give(n, r, 17) == 2 && m.now[B2L_MFI_HOME] == 65536);
 r[12] = 1; assert(give(n, r, 17) == 3 && m.now[B2L_MFI_B1 + 8] == 65536 && m.now[B2L_MFI_HOME] == 0);
 r[13] = 0x81; r[14] = 0x7f; r[15] = 0x80; r[16] = 0;
 assert(give(n, r, 17) == 1 && m.now[B2L_MFI_X] == -65536 && m.now[B2L_MFI_Y] == 65536 && m.now[B2L_MFI_Z] == -65536 && m.now[B2L_MFI_RZ] == 0);
}

static uint32_t seed = 1;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void sane(uint32_t n)
{
 uint32_t seen = 0;
 uint8_t *entry = malloc(B2L_HIDE_HEAD + 8192 + 8);
 for (uint32_t i = b2l_hide_after(e, n, 0); i; i = b2l_hide_after(e, n, i)) assert(i < n && ++seen < n);
 for (uint32_t i = 0; i < n; i++) {
  uint32_t w[B2L_HIDE_WORDS];
  assert(e[i].cookie == i && (i == 0 || e[i].parent < n));
  b2l_hide_tell(&e[i], w);
  if ((e[i].type == B2L_HIDE_MISC || e[i].type == B2L_HIDE_BUTTON) && !e[i].whole) assert(e[i].value + (e[i].bits + 31) / 32 <= d.words && (e[i].bits || e[i].value < d.words));
 }
 assert(d.words < 65536);
 b2l_mfi_find(&m, e, n);
 for (int k = 0; k < 6; k++) {
  size_t len = rnd() % 80;
  uint8_t *r = malloc(len ? len : 1);
  int id;
  for (size_t i = 0; i < len; i++) r[i] = (uint8_t)rnd();
  if (len && d.with_ids) r[0] = (uint8_t)(rnd() % 6);
  id = b2l_hide_check(&d, r, len);
  assert(id >= -2 && id < 256);
  for (uint32_t i = 1; id >= 0 && i < n; i++)
   if ((e[i].type == B2L_HIDE_MISC || e[i].type == B2L_HIDE_BUTTON) && !e[i].whole && e[i].report == (uint32_t)id) {
    b2l_hide_take(&e[i], r, len, v);
    if (e[i].bits <= 65536) assert(b2l_hide_entry(i, 1, 2, &v[e[i].value], (e[i].bits + 7) / 8, entry, B2L_HIDE_HEAD + 8192 + 8) % 4 == 0);
   }
  b2l_mfi_take(&m, e, v);
  free(r);
 }
 free(entry);
}
static void test_noise(void)
{
 static const struct { const uint8_t *p; size_t n; } real[] = { { pad, sizeof(pad) }, { mfi, sizeof(mfi) }, { keyboard, sizeof(keyboard) }, { screen, sizeof(screen) } };
 static const uint8_t likely[] = { 0x05, 0x09, 0x0b, 0x15, 0x16, 0x25, 0x26, 0x27, 0x75, 0x95, 0x96, 0x85, 0x81, 0xa1, 0xc0, 0x19, 0x29, 0xa4, 0xb4, 0x91, 0xb1, 0xfe,
  0x01, 0x02, 0x0c, 0x22, 0x30, 0x31, 0x39, 0x08, 0x10, 0x20, 0x00, 0x06, 0x03, 0x90 };
 uint8_t desc[200];
 for (unsigned r = 0; r < 4; r++) for (size_t n = 0; n <= real[r].n; n++) { uint32_t c = rd(real[r].p, n, &d); if (c) sane(c); }
 for (int round = 0; round < 4000; round++) {
  size_t n = rnd() % sizeof(desc);
  uint32_t c;
  if (round % 3 == 0) { const unsigned r = rnd() % 4; n = real[r].n; memcpy(desc, real[r].p, n); for (int k = 0; k < 4; k++) desc[rnd() % n] = (uint8_t)rnd(); }
  else for (size_t i = 0; i < n; i++) desc[i] = round % 3 == 1 ? (uint8_t)rnd() : likely[rnd() % sizeof(likely)];
  c = rd(desc, n, &d);
  if (c) sane(c);
 }
}

int main(void)
{
 test_pad();
 test_kinds();
 test_mfi();
 test_noise();
 puts("elements ok");
 return 0;
}
"""


def part(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


PART2 = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifndef __unused
#define __unused __attribute__((unused))
#endif
typedef int IOReturn; typedef unsigned mach_port_t; typedef unsigned long vm_size_t; typedef unsigned long long IOByteCount;
typedef uint64_t io_user_reference_t; typedef uint64_t OSAsyncReference64[8]; typedef void *thread_call_param_t; typedef void *thread_call_t;
enum { kIOReturnSuccess = 0, kIOReturnNoMemory = -1, kIOReturnOffline = -2, kIOReturnBusy = -3, kIOReturnNoSpace = -4, kIOReturnTimeout = -5,
       kIOReturnAborted = -6, kIOReturnNotFound = -7, kIOReturnOverrun = -8, kIOReturnVMError = -9 };
enum { THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, THREAD_INTERRUPTED = 2, THREAD_ABORTSAFE = 2, kMillisecondScale = 1000000 };
#define MACH_PORT_NULL 0
#define B2L_PAD_REPORT_MAX 8192
#define IOLog(...) (said++)
static int said, blocks;
static uint64_t now = 1000;
static void *get_block(size_t n) { blocks++; void *p = malloc(n + 8); *(size_t *)p = n; return (char *)p + 8; }
static void *IOMallocData(size_t n) { void *p = get_block(n); memset(p, 0xee, n); return p; }
static void *IOMallocZeroData(size_t n) { void *p = get_block(n); memset(p, 0, n); return p; }
static void IOFreeData(void *p, size_t n) { size_t *h = (size_t *)((char *)p - 8); assert(*h == n); blocks--; free(h); }
#undef bcopy
#undef bzero
#define bcopy(a, b, n) memmove((b), (a), (n))
#define bzero(a, n) memset((a), 0, (n))
static uint64_t mach_absolute_time(void) { return now; }
static void clock_interval_to_deadline(uint32_t ms, uint32_t, uint64_t *to) { *to = now + ms; }
struct IOLock { bool held; };
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; }
static void *woken;
static void IOLockWakeup(IOLock *l, void *what, bool) { assert(l->held); woken = what; }
static void (*sleeping)(void);          /* what happens while the asker waits */
static int wakes_as;
static int IOLockSleepDeadline(IOLock *l, void *what, uint64_t until, int)
{
    int how = wakes_as;
    assert(l->held && until > now);
    IOLockUnlock(l);
    woken = NULL;
    if (sleeping) { void (*once)(void) = sleeping; sleeping = NULL; once(); if (woken == what) how = THREAD_AWAKENED; }
    IOLockLock(l);
    return how;
}
static bool timer_on; static uint64_t timer_at;
static bool thread_call_enter_delayed(thread_call_t, uint64_t at) { bool was = timer_on; timer_on = true; timer_at = at; return was; }
static bool thread_call_cancel(thread_call_t) { bool was = timer_on; timer_on = false; return was; }
struct IOMemoryDescriptor {
    const uint8_t *from; uint64_t length;
    uint64_t getLength() { return length; }
    IOReturn prepare() { return kIOReturnSuccess; }
    void complete() {}
    IOByteCount readBytes(IOByteCount, void *to, IOByteCount n) { memcpy(to, from, (size_t)n); return n; }
};
struct IOExternalMethodArguments { const uint64_t *scalarInput; const void *structureInput; uint32_t structureInputSize; IOMemoryDescriptor *structureInputDescriptor; };
class IOHIDLibUserClient {              /* whoever asks without waiting: every question's port right must come back once */
public:
    int count = 1, rights = 0, told = 0; IOReturn last = 1; uint32_t length = 0; uint8_t bytes[64] = {};
    void retain() { count++; }
    void release() { assert(count > 1); count--; }
    void answered(OSAsyncReference64 reference, IOReturn result, bool out, const uint8_t *from, uint32_t n)
    {
        assert(reference[0] == 0x77 && (!out || n == 0));
        rights--; told++; last = result; length = n;
        if (n) memcpy(bytes, from, n);
    }
};
struct b2l_pad_question { bool out; uint32_t type, id, timeout; uint8_t *bytes; uint32_t length; IOHIDLibUserClient *reader; io_user_reference_t *reference; };
struct IOSharedDataQueue {
    uint8_t last[9000] = {}; uint32_t size = 0; bool full = false;
    bool enqueue(void *p, uint32_t n) { if (full || n > sizeof(last)) return false; assert(n % 4 == 0); memcpy(last, p, n); size = n; return true; }
};
@STRUCT@
class IOHIDResourceDeviceUserClient {
public:
    int count = 1;
    IOLock lock = {}; IOSharedDataQueue queue = {};
    IOLock *fLock = &lock; void *fDevice = this; IOSharedDataQueue *fQueue = &queue; mach_port_t fPort = 5;
    struct b2l_hidres_open fOpen[B2L_HIDRES_ASKS] = {}; uint64_t fNumber = 0; thread_call_t fTimer = NULL; bool fEnding = false;
    uint32_t fAnswers = 0; char fWho[8] = "t";
    void retain() { count++; }
    void release() { assert(count > 1); count--; }
    void armLocked(void); void endAsks(void); void finish(struct b2l_hidres_open *open);
    static void late(thread_call_param_t self, thread_call_param_t unused);
    IOReturn ask(struct b2l_pad_question *question);
    static IOReturn _answer(IOHIDResourceDeviceUserClient *target, void *reference, IOExternalMethodArguments *arguments);
};
@CODE@
static IOHIDResourceDeviceUserClient the_client, *c = &the_client;
static IOHIDLibUserClient the_reader, *r = &the_reader;
static uint8_t report[16] = { 5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static uint64_t asked(void) { uint64_t n; memcpy(&n, c->fQueue->last + 16, 8); return n; }
static IOReturn answer(uint64_t number, IOReturn result, const uint8_t *p, uint32_t n, bool far = false)
{
    const uint64_t in[2] = { (uint64_t)(uint32_t)result, number };
    IOMemoryDescriptor memory = { p, n };
    IOExternalMethodArguments a = { in, far ? NULL : p, far ? 0 : n, far ? &memory : NULL };
    return IOHIDResourceDeviceUserClient::_answer(c, NULL, &a);
}
static io_user_reference_t reference[8] = { 0x77 };
static IOReturn ask(bool out, uint32_t length, uint8_t *room, bool wait, uint32_t ms = 0, uint32_t *came = NULL)
{
    struct b2l_pad_question q = {};
    q.out = out; q.type = out ? 1 : 2; q.id = 5; q.timeout = ms; q.bytes = room; q.length = length;
    if (!wait) { q.reader = r; q.reference = reference; r->rights++; }
    const IOReturn result = c->ask(&q);
    if (!wait && result != kIOReturnSuccess) r->rights--;       /* the caller gives the right back itself */
    if (came) *came = q.length;
    return result;
}
static void quiet(void)
{
    for (unsigned i = 0; i < B2L_HIDRES_ASKS; i++) assert(!c->fOpen[i].used);
    assert(r->rights == 0 && r->count == 1 && blocks == 0 && !c->fLock->held);
    assert(c->count == 1 + timer_on);
}
static void tick(uint64_t to) { now = to; if (timer_on && timer_at <= now) { timer_on = false; IOHIDResourceDeviceUserClient::late(c, NULL); } }

int main(void)
{
    uint8_t room[16];
    uint32_t came;

    /* the message: which way, type, id over the flags, length, number, the report */
    sleeping = [] { assert(answer(asked(), 0, NULL, 0) == 0); };
    assert(ask(true, 6, report, true, 0, &came) == 0);
    { uint32_t h[4]; memcpy(h, c->fQueue->last, 16); assert(h[0] == 1 && h[1] == 1 && h[2] == 5 << 8 && h[3] == 6 && c->fQueue->size == 32); }
    assert(!memcmp(c->fQueue->last + 24, report, 6) && c->fQueue->last[30] == 0 && c->fQueue->last[31] == 0);
    quiet();
    /* a report wanted: it comes, shorter than the room, near and far; the pad's own refusal; too long */
    sleeping = [] { assert(answer(asked(), 0, report, 10) == 0); };
    memset(room, 0, 16); assert(ask(false, 16, room, true, 0, &came) == 0 && came == 10 && !memcmp(room, report, 10) && room[10] == 0); quiet();
    { uint32_t h[4]; memcpy(h, c->fQueue->last, 16); assert(h[0] == 0 && h[3] == 16 && c->fQueue->size == 24); }
    sleeping = [] { assert(answer(asked(), 0, report, 12, true) == 0); };
    memset(room, 0, 16); assert(ask(false, 16, room, true, 0, &came) == 0 && came == 12 && !memcmp(room, report, 12)); quiet();
    sleeping = [] { assert(answer(asked(), -77, NULL, 0) == 0); };
    assert(ask(false, 16, room, true, 0, &came) == -77 && came == 0); quiet();
    sleeping = [] { assert(answer(asked(), 0, report, 9) == kIOReturnOverrun); };
    memset(room, 0x55, 16); assert(ask(false, 8, room, true, 0, &came) == kIOReturnOverrun && came == 0 && room[0] == 0x55 && room[8] == 0x55); quiet();
    /* never; aborted; an answer after its time finds nobody */
    wakes_as = THREAD_TIMED_OUT; assert(ask(false, 8, room, true) == kIOReturnTimeout); quiet();
    said = 0; assert(answer(asked(), 0, report, 8) == kIOReturnNotFound && said == 1);
    wakes_as = THREAD_INTERRUPTED; assert(ask(false, 8, room, true) == kIOReturnAborted); quiet();
    wakes_as = THREAD_TIMED_OUT;
    /* the wrong number, then the right one, then again */
    sleeping = [] { const uint64_t n = asked(); assert(answer(n + 1, 0, report, 8) == kIOReturnNotFound); assert(answer(n, 0, report, 8) == 0 && answer(n, 0, report, 4) == kIOReturnNotFound); };
    assert(ask(false, 8, room, true, 0, &came) == 0 && came == 8); quiet();
    /* no room in the queue, no listener */
    c->fQueue->full = true; assert(ask(true, 6, report, true) == kIOReturnNoSpace && ask(false, 6, NULL, false) == kIOReturnNoSpace); c->fQueue->full = false; quiet();
    c->fPort = 0; assert(ask(true, 6, report, true) == kIOReturnOffline && ask(false, 6, NULL, false) == kIOReturnOffline); c->fPort = 5; quiet();

    /* without waiting: answered, told once, the port's right back, nothing left but the timer */
    assert(ask(false, 16, NULL, false) == 0 && timer_on && timer_at == now + 1000 && r->told == 0);
    assert(answer(asked(), 0, report, 10) == 0 && r->told == 1 && r->last == 0 && r->length == 10 && !memcmp(r->bytes, report, 10)); quiet();
    tick(now + 1000); assert(!timer_on && r->told == 1); quiet();
    assert(ask(true, 6, report, false) == 0 && answer(asked(), 0, NULL, 0) == 0 && r->told == 2 && r->length == 0); quiet();
    tick(now + 1000); quiet();
    /* a time of its own; two whose time ends one after the other: the timer goes on to the second */
    assert(ask(true, 6, report, false, 5000) == 0 && ask(true, 6, report, false, 200) == 0 && timer_at == now + 200);
    { const uint64_t t = now; tick(t + 200); assert(r->told == 3 && r->last == kIOReturnTimeout && timer_on && timer_at == t + 5000); tick(t + 5000); assert(r->told == 4 && !timer_on); }
    quiet();
    assert(ask(true, 6, report, false, 5) == 0 && timer_at == now + 1000); tick(now + 1000); assert(r->told == 5); quiet();      /* too short a time: the usual */
    /* all the places taken, by those who wait for nothing */
    for (unsigned i = 0; i < B2L_HIDRES_ASKS; i++) assert(ask(false, 16, NULL, false) == 0);
    assert(ask(false, 16, NULL, false) == kIOReturnBusy && ask(true, 6, report, true) == kIOReturnBusy);
    /* the process goes: everyone is told, the timer is off, and nobody asks any more */
    c->endAsks(); assert(r->told == 5 + B2L_HIDRES_ASKS && r->last == kIOReturnAborted && !timer_on); quiet();
    assert(ask(true, 6, report, true) == kIOReturnOffline && ask(false, 6, NULL, false) == kIOReturnOffline); quiet();
    c->endAsks(); quiet();
    /* it goes while somebody waits */
    c->fEnding = false; sleeping = [] { c->endAsks(); assert(woken != NULL); };
    assert(ask(false, 8, room, true, 0, &came) == kIOReturnAborted && came == 0); quiet();
    puts("questions ok");
    return 0;
}
"""


def build_and_run(td, name, elements, resource, sanitize=True, quiet=False):
    p = pathlib.Path(td)
    (p / "b2l_hid_elements.h").write_text(elements, encoding="utf-8", newline="\n")
    (p / (name + "1.c")).write_text(PART1, encoding="utf-8", newline="\n")
    struct = part(resource, "#define B2L_HIDRES_ASKS ", "/* The connection of the process that makes one device. */")
    code = part(resource, "/* The timer looks after the first question", "static IOReturn\nb2l_hidres_ask(")
    code += resource[resource.index("/* The answer to a question on the queue"):].split("\n}\n")[0] + "\n}\n"
    (p / (name + "2.cpp")).write_text(PART2.replace("@STRUCT@", struct).replace("@CODE@", code), encoding="utf-8", newline="\n")
    san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if sanitize and sys.platform != "win32" else []
    cc = (os.environ.get("CC") or shutil.which("clang") or "cc").split()
    cxx = (os.environ.get("CXX") or shutil.which("clang++") or "clang++").split()
    out = {"stdout": subprocess.DEVNULL, "stderr": subprocess.DEVNULL} if quiet else {}
    strict = [] if quiet else ["-Wall", "-Wextra", "-Werror"]              # a broken variant may leave something unused
    subprocess.run([*cc, "-std=gnu11", "-O1", *strict, *san, "-I", str(p), str(p / (name + "1.c")), "-o", str(p / (name + "1"))], check=True, **out)
    good = subprocess.run([str(p / (name + "1"))], **out).returncode == 0
    subprocess.run([*cxx, "-std=gnu++17", "-O1", *strict, *san, str(p / (name + "2.cpp")), "-o", str(p / (name + "2"))], check=True, **out)
    return good, subprocess.run([str(p / (name + "2"))], **out).returncode == 0


if __name__ == "__main__":
    # which part must catch it, what is written, what is written instead
    BROKEN = [
        (0, "return d->pad != 0 && (d->other == 0 ||", "return (d->other == 0 ||"),
        (0, "return d->pad != 0 && (d->other == 0 || b2l_pad_category(vendor, product) != NULL);", "(void)vendor; (void)product; return d->pad != 0;"),
        (0, "{ B2L_MFI_UP, B2L_MFI_DOWN, B2L_MFI_RIGHT, B2L_MFI_LEFT }", "{ B2L_MFI_UP, B2L_MFI_DOWN, B2L_MFI_LEFT, B2L_MFI_RIGHT }"),
        (0, "v = of->lmin < 0 ? (int64_t)(int32_t)values[of->value] : (int64_t)values[of->value];", "v = (int64_t)values[of->value];"),
        (0, "news |= f == B2L_MFI_HOME ? 2 : 1;", "news |= 1;"),
        (0, "	return m->element[B2L_MFI_HOME] != 0;", "	return 1;"),
        (0, "	if (size > B2L_HIDE_HEAD) {\n		memset(to + size - 4, 0, 4);     /* what is after a value of odd bytes */\n	}\n", ""),
        (0, "		if (d->elements >= d->room) {", "		if (d->elements > d->room) {"),
        (1, "head[2] = question->id << 8;", "head[2] = question->id;"),
        (1, "head[3] = question->length;", "head[3] = size;"),
        (1, "	if (!open->out && length > open->room) {".replace("	if", "		if"), "		if (false) {"),
        (1, "if (!open->used || open->done || open->number", "if (!open->used || open->number"),
        (1, "		if (thread_call_enter_delayed(fTimer, first)) {\n			release();              /* it was pending already */\n		}", "		thread_call_enter_delayed(fTimer, first);"),
        (1, "	open->reader->release();\n", ""),
        (1, "			over = *open;\n			open->used = false;", "			over = *open;"),
        (1, "	if (!me->fEnding) {\n		me->armLocked();\n	}", ""),
        (1, "	if (pending) {\n		release();\n	}", "	(void)pending;"),
        (1, "over.deadline > mach_absolute_time()", "false"),
        (1, "result = open->done || !fEnding ? open->result : kIOReturnAborted;", "result = open->result;"),
        (1, "if (question->timeout >= B2L_HIDRES_ASK_LEAST &&", "if (question->timeout != 0 &&"),
        (1, "		room = NULL;                            /* the question's now */\n", ""),
        (1, "		open->used = false;\n	}\n	IOLockUnlock(fLock);\n	IOFreeData(message, size);", "	}\n	IOLockUnlock(fLock);\n	IOFreeData(message, size);"),
    ]
    with tempfile.TemporaryDirectory(prefix="b2l-gamepad-") as td:
        assert build_and_run(td, "g", ELEMENTS, RESOURCE) == (True, True)
        for number, (where, old, new) in enumerate(BROKEN):
            texts = [ELEMENTS, RESOURCE]
            assert texts[where].count(old) == 1, old
            texts[where] = texts[where].replace(old, new)
            assert build_and_run(td, "b%d" % number, *texts, quiet=True)[where] is False, "not caught: " + (new or old)
        print("%d broken variants caught" % len(BROKEN))

    # What only the source can say. Everything else (keyboards, mice, a car's knob) is made as before when the maker's device is no pad.
    create = RESOURCE.split("IOHIDResourceDeviceUserClient::create(IOExternalMethodArguments *arguments)")[1].split("\nIOReturn\n")[0]
    assert "(device = pad = fCar ? NULL : b2l_pad_make(properties)) == NULL" in create and 'fCar = strcmp(fWho, "airplayd") == 0;' in RESOURCE and "(device = service = OSTypeAlloc(B2LHIDUserService)) == NULL" in create
    make = DEVICE.split("\nb2l_pad_make(OSDictionary *properties)")[1].split("\n}\n")[0]
    assert make.index("!b2l_pad_wanted()") < make.index("b2l_hide_read(") < make.index("b2l_pad_is(") < make.index("OSTypeAlloc(IOHIDUserDevice)")
    assert 'PE_parse_boot_argn("b2l_gamepad"' in DEVICE
    # The names and words iOS looks for.
    for text in ("class IOHIDDevice : public IOService", "class IOHIDUserDevice : public IOHIDDevice", "class IOHIDLibUserClient : public IOUserClient2022",
                 "class IOGCDynamicDeviceProbe : public IOService", "class AppleGCHIDUserEventDriver : public IOHIDEventDriver", "#define B2L_PAD_OPEN_TYPE       0x484944u",
                 '"GameControllerCategory"', '"GameControllerSupport"', '"IOCFPlugInTypes"', '"IOHIDFamily.kext/PlugIns/IOHIDLib.plugin"',
                 '"IOHIDDeviceForceInterfaceRematch"', "com.apple.private.game-controller.dynamic-device-manager", "com.apple.hid.manager.user-access-interface-rematch"):
        assert text in DEVICE, text
    # The table of methods has nineteen, in the order of their numbers.
    table = DEVICE.split("IOHIDLibUserClient::sMethods[IOHIDLibUserClient::kMethods] = {")[1].split("};")[0]
    names = [line.split("IOHIDLibUserClient::")[1].split(",")[0] for line in table.splitlines() if "IOHIDLibUserClient::" in line]
    assert names == "_valid _open _close _make _end _add _remove _in _start _stop _values _setValues _get _set _count _list _port _giveBack _room".split()
    # The device's lock before a program's, and no program calls the device with its own held: every ask is after the unlock.
    for method in ("_get", "_set"):
        body = DEVICE.split("\nIOHIDLibUserClient::%s(IOHIDLibUserClient *target" % method)[1].split("\n}\n")[0]
        assert body.index("IOLockUnlock(target->fLock);") < body.index("fDevice->ask(") and body.count("IOLockLock(") == 1, method
    # Neither a name, a serial number nor a report's bytes reach the log.
    for call in DEVICE.split("IOLog(")[1:]:
        assert not any(word in call.split(");")[0] for word in ("kIOHIDSerial", "kIOHIDProductKey", "getCString", "bytes[")), call[:80]
    assert "python3 tests/test_hid_gamepad.py" in (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")
    print("test_hid_gamepad PASS")
