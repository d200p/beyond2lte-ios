#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: telling iOS which motion sensors the phone has (userspace/b2l-motion.h), on images made in memory.

Written only into the image the addresses were read in, only where the image itself writes, only while nobody asked yet;
the value before the token; locationd's position providers first, the coprocessor's abilities (none; in locationd the object they are asked of) before the type; every
image is reported, also one that comes long after the start. Then broken on purpose, one rule at a time."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "userspace/b2l-motion.h").read_text(encoding="utf-8")
TEST = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct mach_header { uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags; };
struct mach_header_64 { uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved; };
struct load_command { uint32_t cmd, cmdsize; };
struct segment_command_64 { uint32_t cmd, cmdsize; char segname[16]; uint64_t vmaddr, vmsize, fileoff, filesize; int maxprot, initprot; uint32_t nsects, flags; };
struct uuid_command { uint32_t cmd, cmdsize; uint8_t uuid[16]; };
#define LC_SEGMENT_64 0x19
#define LC_UUID 0x1b
#define B2L_MOTION_HOST 1
#include "motion.h"
#define BYTES 0x2700000ull              /* as far as locationd's variables */
static uint8_t *memory;
static struct { uint64_t data, bytes; int prot; uint32_t flags; int with_uuid; uint32_t size0; } how;
static struct mach_header_64 *image(const struct motion_image *of)
{
	struct mach_header_64 *h = (struct mach_header_64 *)memory;
	memset(memory, 0, 0x1000); memset(memory + 0x2500000, 0, BYTES - 0x2500000);
	uint8_t *c = (uint8_t *)(h + 1);
	struct load_command other = { 0x2a, how.size0 ? how.size0 : 24 };
	h->magic = 0xfeedfacf;
	memcpy(c, &other, sizeof(other)); c += 24; h->ncmds = 1;
	struct segment_command_64 text = { LC_SEGMENT_64, sizeof(text), "__TEXT", of->base, how.data - of->base, 0, 0, 5, 5, 0, 0 };
	memcpy(c, &text, sizeof(text)); c += sizeof(text); h->ncmds++;
	if (how.with_uuid) { struct uuid_command u = { LC_UUID, sizeof(u), { 0 } }; memcpy(u.uuid, of->uuid, 16); memcpy(c, &u, sizeof(u)); c += sizeof(u); h->ncmds++; }
	struct segment_command_64 data = { LC_SEGMENT_64, sizeof(data), "__DATA", how.data, how.bytes, 0, 0, how.prot, how.prot, 0, how.flags };
	memcpy(c, &data, sizeof(data)); c += sizeof(data); h->ncmds++;
	h->sizeofcmds = (uint32_t)(c - (uint8_t *)(h + 1));
	return h;
}
static const struct motion_image *loc;
static uint64_t token(int i) { uint64_t v; memcpy(&v, memory + (loc->answer[i].token - loc->base), 8); return v; }
static uint32_t value(int i) { uint32_t v; memcpy(&v, memory + (loc->answer[i].at - loc->base), 4); return v; }
static void put(uint64_t at, uint64_t v, int n) { memcpy(memory + (at - loc->base), &v, (size_t)n); }
static void plain(void) { how.data = 0x1024c4000; how.bytes = 0x110000; how.prot = 3; how.flags = 0; how.with_uuid = 1; how.size0 = 0; motion_told = motion_refused = 0; }
static int untouched(void) { for (int i = 0; i < 4; i++) if (token(i) || value(i)) return 0; return 1; }
static unsigned heard, heard_with;
static void hears(void) { heard++; heard_with = motion_told | motion_refused << 8; }
int main(void)
{
	assert(MOTION_IMAGES == 3);
	for (unsigned i = 0; i < MOTION_IMAGES; i++) {
		const struct motion_image *m = &motion_images[i];
		if (!strcmp(m->name, "locationd")) loc = m;
		/* in every image: the word of abilities, 8 bytes, and after it the type */
		assert(m->answers >= 2 && m->answers <= 4 && m->answer[m->answers - 1].value == (!strcmp(m->name, "locationd") ? 0x9c : 0x20) && m->answer[m->answers - 1].bytes == 4 && (m->base & 0xfff) == 0);
		assert(B2L_MOTION_ABILITIES == 0 && B2L_MOTION_OBJECT == 1u << 1 && m->answer[m->answers - 2].bytes == 8);
		/* the apps are promised steps, when they are counted, and nothing else; locationd's object must be there: with 0 it fell four times in boot 151 and in 152 */
		assert(m->answer[m->answers - 2].value == (!strcmp(m->name, "locationd") ? B2L_MOTION_OBJECT : !strcmp(m->name, "CoreMotion") ? B2L_MOTION_COUNTS : B2L_MOTION_ABILITIES));
		assert(B2L_MOTION_STEPS_BIT == 1u << 29 && B2L_MOTION_STEPS == 0x10);
		for (unsigned k = 0; k < m->answers; k++) {
			const struct motion_answer *a = &m->answer[k];
			assert((a->token & 7) == 0 && (a->at & (a->bytes - 1)) == 0 && a->token - m->base < 0x50000000);
			for (unsigned j = 0; j < m->answers; j++) assert(a->at + a->bytes <= m->answer[j].token || a->at >= m->answer[j].token + 8);
		}
	}
	assert(loc && loc->answers == 4 && loc->answer[0].value == B2L_MOTION_PROVIDERS && loc->answer[0].bytes == 4);  /* the providers first */
	/* the type without a modem looks for the compass by itself: told, and nothing but its own byte's word is written (boot 189) */
	assert(loc->answer[1].value == B2L_MOTION_COMPASS && loc->answer[1].token == 0x1025c10c0 && loc->answer[1].at == 0x1025c10c8);
	memory = calloc(1, BYTES);
	assert(memory && ((uintptr_t)memory & 7) == 0);
	const intptr_t slide = (intptr_t)((uintptr_t)memory - loc->base);
	#define LOADED() motion_image_loaded((const struct mach_header *)image(loc), slide)

	#define TOLD() (token(0) == ~0ull && token(1) == ~0ull && token(2) == ~0ull && token(3) == ~0ull && value(1) == 1 && value(2) == 2 && value(3) == 0x9c)
	plain(); LOADED();
	assert(TOLD() && value(0) == 0 && motion_told == 4 && motion_refused == 0);
	{       /* nothing else of the image is written */
		uint64_t others = 0;
		for (uint64_t at = 0x25c0000; at < 0x25c2000; at++) others += memory[at];
		assert(others == 32 * 255 + 1 + 2 + 0x9c);
	}
	/* whoever hears of it: when an image of ours comes, not at every other one, and with the answer already noted */
	motion_heard = hears;
	plain(); LOADED(); assert(heard == 1 && heard_with == 4);
	plain(); motion_image_loaded((const struct mach_header *)image(loc), slide + 0x4000); assert(heard == 1);
	plain(); how.prot = 1; LOADED(); assert(heard == 2 && heard_with == 4 << 8);
	motion_heard = NULL;
	/* a kernel that tells locationd the model: what an iPhone has but the cells */
	assert(B2L_MOTION_SOURCES == 0xa51a);           /* an iPhone's (0xa51f) without the cells and the bit beside them */
	plain(); motion_providers = B2L_MOTION_SOURCES; LOADED();
	assert(TOLD() && value(0) == 0xa51a && motion_told == 4);
	motion_providers = 0;
	/* the steps, by the word that says so: in a copy of the table's line, for CoreMotion lies too far for this memory */
	{
		struct motion_image copy = *loc;
		copy.answer[2].value = B2L_MOTION_COUNTS;
		plain(); assert(motion_image_tell(&copy, image(loc), slide) == 1 && token(2) == ~0ull && value(2) == 0 && value(3) == 0x9c);
		plain(); motion_counts = B2L_MOTION_STEPS_BIT; assert(motion_image_tell(&copy, image(loc), slide) == 1 && value(2) == 0x20000000u && value(0) == 0);
		plain(); assert(motion_image_tell(loc, image(loc), slide) == 1 && value(2) == 2);
		motion_counts = 0;
	}
	plain(); LOADED();
	/* dyld may say it twice: then the answers are there, and stay */
	motion_image_loaded((const struct mach_header *)memory, slide);
	assert(TOLD() && motion_told == 4 && motion_refused == 4);
	/* another program at the same address: every main program has it */
	plain(); image(loc); { uint8_t *u = memory + 32 + 24 + sizeof(struct segment_command_64) + 8; assert(!memcmp(u, loc->uuid, 16)); u[15] ^= 1; }
	motion_image_loaded((const struct mach_header *)memory, slide);
	assert(untouched() && !motion_told && !motion_refused);
	plain(); how.with_uuid = 0; LOADED(); assert(untouched() && !motion_told && !motion_refused);
	/* the same image somewhere it should not be */
	plain(); motion_image_loaded((const struct mach_header *)image(loc), slide + 0x4000); assert(untouched() && !motion_told && !motion_refused);
	/* its variables where it may not write, or where nothing is */
	plain(); how.prot = 1; LOADED(); assert(untouched() && motion_refused == 4);
	plain(); how.flags = 0x10; LOADED(); assert(untouched() && motion_refused == 4);
	plain(); how.bytes = 0x1025c1110 - how.data; LOADED(); assert(untouched() && motion_refused == 4);
	plain(); how.bytes = 0x1025c1118 + 7 - how.data; LOADED(); assert(untouched() && motion_refused == 4);          /* half a token */
	plain(); how.bytes = 0x1025c1118 + 8 - how.data; LOADED(); assert(TOLD() && motion_told == 4);
	/* a list of commands that lies */
	plain(); how.size0 = 0x10000; LOADED(); assert(untouched() && !motion_told);
	plain(); how.size0 = 4; LOADED(); assert(untouched() && !motion_told);
	plain(); image(loc)->sizeofcmds = 24 + sizeof(struct segment_command_64) + 16;          /* it ends in the middle of the UUID */
	motion_image_loaded((const struct mach_header *)memory, slide); assert(untouched() && !motion_told && !motion_refused);
	/* somebody asked already: all of it stays, the first pair too */
	for (int i = 0; i < 3; i++) for (int what = 0; what < 3; what++) {
		if (what == 2 && loc->answer[i].bytes == 4) continue;                   /* the upper half of an 8-byte one */
		plain(); image(loc);
		const uint64_t at = what == 1 ? loc->answer[i].token : loc->answer[i].at + (what == 2 ? 4 : 0);
		put(at, what == 1 ? ~0ull : 0x1f, what == 1 ? 8 : 4);
		motion_image_loaded((const struct mach_header *)memory, slide);
		assert(motion_told == 0 && motion_refused == 4);
		for (int k = 0; k < 3; k++) assert(token(k) == (i == k && what == 1 ? ~0ull : 0) && value(k) == (i == k && what == 0 ? 0x1fu : 0));
	}
	/* who is told, by kern.b2l_sensors */
	assert(motion_wanted("Maps", 0x30f) && motion_wanted("Maps", 0x10f) && !motion_wanted("Maps", 0x20f));
	assert(motion_wanted("locationd", 0x30f) && motion_wanted("locationd", 0x20f) && !motion_wanted("locationd", 0x10f));
	assert(!motion_wanted("SpringBoard", 0x30f) && !motion_wanted("Maps", 0) && !motion_wanted("locationd", 0) && !motion_wanted("Maps", 0x0f));
	assert(!motion_wanted("Maps", 0x30b) && !motion_wanted("Maps", 0x308) && !motion_wanted("locationd", 0x30b));   /* a phone whose magnetometer was not found */
	assert(!motion_wanted("Maps", 0x307) && !motion_wanted("locationd", 0x207));            /* or its barometer: the type promises it too */
	free(memory);
	return 0;
}
"""
BROKEN = [
    ("!= image->base || !motion_uuid(h, image->uuid)", "!= image->base"),
    ("(s->initprot & 2) != 0 && ", ""),
    (" && (s->flags & 0x10) == 0", ""),
    ("bytes <= s->vmsize - (at - s->vmaddr)", "bytes"),
    ("l->cmdsize < sizeof(*l) || l->cmdsize > (uint64_t)(end - c)", "l->cmdsize == 1"),
    ("*(const volatile uint64_t *)(uintptr_t)(a->token + (uint64_t)slide) != 0 ||", "false_ ||"),
    ("*(const volatile uint32_t *)(uintptr_t)(a->at + (uint64_t)slide) != 0 ||", "false_ ||"),
    ("a->value == B2L_MOTION_PROVIDERS ? motion_providers :", ""),
    ("a->value == B2L_MOTION_COUNTS ? motion_counts : a->value", "a->value"),
    ("#define B2L_MOTION_STEPS_BIT 0x20000000u ", "#define B2L_MOTION_STEPS_BIT 0x60000000u "),
    ("0x1025c0f70, 0x1025c0f68, 4, B2L_MOTION_PROVIDERS", "0x1025c0f70, 0x1025c0f68, 4, B2L_MOTION_TYPE"),
    ("{ { 0x1ee1caf78, 0x1ee1caf80, 8, B2L_MOTION_COUNTS }, { 0x1ee1caef0, 0x1ee1caed4, 4, B2L_MOTION_TYPE } }", "{ { 0x1ee1caef0, 0x1ee1caed4, 4, B2L_MOTION_TYPE }, { 0x1ee1caf78, 0x1ee1caf80, 8, B2L_MOTION_COUNTS } }"),
    ("#define B2L_MOTION_ABILITIES 0u ", "#define B2L_MOTION_ABILITIES 0x14078001u "),
    ("0x1025c10d8, 8, B2L_MOTION_OBJECT", "0x1025c10d8, 8, B2L_MOTION_ABILITIES"),
    ("#define B2L_MOTION_OBJECT 0x2u ", "#define B2L_MOTION_OBJECT 0x1u "),
    ("0x1ee1caf80, 8, B2L_MOTION_COUNTS", "0x1ee1caf80, 8, B2L_MOTION_OBJECT"),
    ("0x1edf2a098, 8, ", "0x1edf2a098, 4, "),
    ("(a->bytes == 8 && ", "(a->bytes == 9 && "),
    ("\t\t\t\tif (motion_heard != NULL) {", "\t\t\t\tif (motion_heard != NULL && answer > 0) {"),
    ("#define B2L_MOTION_NEEDED 0xf ", "#define B2L_MOTION_NEEDED 0x7 "),
    ("|| !strcmp(program, \"SpringBoard\")", ""),
    ("(sensors & B2L_MOTION_NEEDED) != B2L_MOTION_NEEDED", "(sensors & B2L_MOTION_NEEDED) == 0"),
]
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    def tried(number):
        text = HEADER
        if number >= 0:
            old, new = BROKEN[number]
            assert text.count(old) >= 1, old
            text = text.replace(old, new).replace("false_", "0")
        folder = d / f"v{number}"
        folder.mkdir()
        (folder / "motion.h").write_text(text, encoding="utf-8")
        (folder / "t.c").write_text(TEST, encoding="utf-8")
        exe = folder / "t.exe"
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", *([] if number < 0 else ["-Wno-error"]), "-I", str(folder), str(folder / "t.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, errors="replace")
        if number < 0 and r.returncode:
            sys.exit(r.stdout + r.stderr)
        return r.returncode == 0
    assert tried(-1)
    with ThreadPoolExecutor(4) as pool:
        missed = [BROKEN[i][0] for i, ok in enumerate(pool.map(tried, range(len(BROKEN)))) if ok]
    assert not missed, missed
# the numbers the kernel and the library share
kernel = (ROOT / "xnu-overlay/bsd/dev/b2l_shub.c").read_text(encoding="utf-8")
assert "sensors | counted | (motion & 3) << 8" in kernel and "? 0x10 : 0;" in kernel and "(sensors_told & 0x200) != 0" in kernel and "_kern, OID_AUTO, b2l_sensors," in kernel
assert "#define B2L_MOTION_APPS 0x100 " in HEADER and "#define B2L_MOTION_LOCATIOND 0x200\n" in HEADER
library = (ROOT / "userspace/b2l-kbd.c").read_text(encoding="utf-8")
start = library[library.index("\nb2l_kbd_start(void)"):]
assert start.index("motion_start();") < start.index('"locationd") == 0) {\n\t\treturn;') < start.index("\t\treturn;") < start.index("gamut_install();"), "locationd gets more than the motion part"
assert re.search(r"\n/\* dyld, at every image.*?\nmotion_image_loaded\(.*?\n}\n", HEADER, re.S) and "objc_" not in HEADER
# every image is reported, and never from dyld's callback itself, whose locks are held
soon = re.search(r"\nmotion_say_soon\(void\)\n\{\n(.*?)\n\}\n", library, re.S)
assert soon and soon[1].strip().startswith("dispatch_async_f(") and soon[1].count(";") == 1
told = library[library.index("\nmotion_start(void)"):]
assert told.index("motion_counts = (sensors & B2L_MOTION_STEPS) != 0 ? B2L_MOTION_STEPS_BIT : 0;") < told.index("motion_heard = motion_say_soon;") < told.index("_dyld_register_func_for_add_image(motion_image_loaded);")
print(f"motion types: told once, to the right image, in its own memory, and {len(BROKEN)} variants broken on purpose caught: PASS")
