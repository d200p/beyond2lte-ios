#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 159: how many pictures the kernel's room for shared data holds (patches/0107, docs/kernel-room.md).

XNU's guard objects written as a model: an allocation up to a limit takes a slot of the next power of two in a chunk of
2 to 16 slots, a quarter of which stay empty; a larger one lies where there is room. With Apple's limit the model is full
where boot 175 was (the phone: refusals from 805 to 897 MB of pictures); with the patch's it is not up to what the driver
itself allows (B2L_SURFACE_WIRED_MAX)."""
import pathlib
import random
import re

ROOT = pathlib.Path(__file__).resolve().parents[1]
PATCH = (ROOT / 'patches/0107-b2l-kernel-room.patch').read_text(encoding='utf-8')
SURFACE = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LSurface.cpp').read_text(encoding='utf-8')
MB, PAGE = 1 << 20, 16384
ROOM = 1913 * MB

ours = re.search(r'^\+#if defined\(ARM64_BOARD_CONFIG_B2L\)\n(?:\+.*\n)*?\+#define VMGO_MAX_KDATA_SIZE\s+MiB\((\d+)\)\n\+#else\n'
                 r' #define VMGO_MAX_KDATA_SIZE\s+MiB\((\d+)\)\n\+#endif\n', PATCH, re.M)
assert ours, 'the patch no longer reads as it did'
OURS, APPLE = int(ours[1]) * MB, int(ours[2]) * MB
assert APPLE == 128 * MB
ALLOWED = int(re.search(r'#define\s+B2L_SURFACE_WIRED_MAX\s+\(?(\d+)', SURFACE)[1]) * MB
assert ALLOWED == 1536 * MB


class Room:
    def __init__(self, limit):
        self.limit, self.used, self.chunks = limit, [], {}

    def place(self, size, align):
        at = 0
        for i, (a, b) in enumerate(self.used):
            p = (at + align - 1) // align * align
            if p + size <= a:
                self.used.insert(i, (p, p + size))
                return p
            at = b
        p = (at + align - 1) // align * align
        if p + size > ROOM:
            return None
        self.used.append((p, p + size))
        return p

    def take(self, size):
        size = (size + PAGE - 1) // PAGE * PAGE
        if size > self.limit:
            p = self.place(size, PAGE)
            return None if p is None else (p,)
        slot = PAGE
        while slot < size:
            slot *= 2
        chunks = self.chunks.setdefault(slot, [])
        for c in chunks:
            if c[1] > 0:
                c[1] -= 1
                return slot, c
        many = 16 if slot <= 64 * 1024 else 8 if slot <= 2 * MB else 4 if slot <= 64 * MB else 2
        p = self.place(many * slot, min(many * slot, 256 * 1024))
        if p is None:
            return None
        c = [p, many - max(1, many // 4) - 1, many]
        chunks.append(c)
        return slot, c

    def give(self, taken):
        first = taken[0]
        if len(taken) == 2:
            c = taken[1]
            c[1] += 1
            if c[1] < c[2] - max(1, c[2] // 4):
                return
            self.chunks[taken[0]].remove(c)
            first = c[0]
        self.used = [u for u in self.used if u[0] != first]


SCREEN = 12435456                                               # 1179 x 2556, four bytes, as iOS asks for it
KINDS = [(SCREEN, 60), (1179 * 4 * 1536, 16), (4864 * 2085, 5), (1536 * 1536 * 4, 3), (3 * MB, 10), (600 * 1024, 60), (90 * 1024, 60)]


def screens(limit):
    room, n = Room(limit), 0
    while room.take(SCREEN):
        n += 1
    return n


def refused_at(limit, most, seed):
    """Applications come and go; how much was in use at the first refusal, None when there was none."""
    chance = random.Random(seed)
    room, live, total = Room(limit), [], 0
    for size in (32 * MB, 24 * MB, 32 * MB):                    # what the kernel has there from its start
        assert room.take(size)
    for _ in range(4000):
        size = chance.choices([k for k, _ in KINDS], [w for _, w in KINDS])[0]
        if total + size > most or (live and chance.random() < 0.45):
            gone, taken = live.pop(chance.randrange(len(live)))
            room.give(taken)
            total -= gone
            continue
        taken = room.take(size)
        if taken is None:
            return total
        live.append((size, taken))
        total += size
    return None


before, after = screens(APPLE), screens(OURS)
assert before * SCREEN < 1100 * MB and after * SCREEN > 1850 * MB, (before, after)
first = [refused_at(APPLE, 1400 * MB, s) for s in range(4)]
assert all(f is not None and 700 * MB < f < 1000 * MB for f in first), first
assert all(refused_at(OURS, 1400 * MB, s) is None for s in range(4))
print('kernel room: %d screens instead of %d; mixed pictures refused from %d MB before, not at 1400 now: PASS' %
      (after, before, min(first) // MB))
