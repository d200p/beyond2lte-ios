#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Teach Swift's concurrency runtime, AVFAudio and CoreHaptics that this counter runs at 26 MHz, not 24.

Only for a kernel that says so: up to build 158, or with b2l_clock24=0. Since round 170 the clock counts 24 000 000 a second as an
iPhone's (docs/clock.md), Apple's numbers are right, and these have to be put back (--undo).

swift/stdlib/public/Concurrency/DispatchGlobalExecutor.cpp, platform_time(): "Apple
arm platforms currently use a fixed mach timebase of 125/3 (24 MHz)". Deadlines in
nanoseconds become counter ticks with * 3 / 125. The Exynos 9820's counter runs at
26 MHz, which mach_timebase_info tells everybody else (500/13): those deadlines are
1/13 too early, counted from the start of the phone. After 39 s of uptime a
Task.sleep(for: .seconds(3)) ends at once, and the longer the phone is on the longer
the sleeps that do not happen: loops that should wait spin, time limits pass at once.

The function has the sum twice (below and above 2^64 / 3 ns). Both become one
multiplication by 26 / 1000 * 2^64, of which the high half is the result; nothing
moves and no instruction is added. libdispatch asks for the timebase: left as it is.

AVFAudio (round 145) has the rate as two numbers side by side, 1/24000000 and 24000000,
read by every sum between host time and seconds (AVAudioTime, AVAudioPlayer, the player
node, the recorder, the taps). Seconds come out 1/12 of the uptime too late: Voice Memos,
which keeps a buffer only once its end is in the past, threw all of them away and saved
memos of 0 s (boots 151 and 152). Both numbers become those of 26 MHz.

CoreHaptics (round 168) has one, 1/24000000. By it a program says at what time its vibration is over: "now", which came
out 1/12 of the uptime late. The sound server kept the actuator running until then, a fifth of a processor, after every
vibration: three hours after the start, for sixteen minutes (boot 178: begun at 11661.07 s, ended at 12632.8).

  fix-swift-clock.py CACHE_DIR            change the cache of a mounted root
  fix-swift-clock.py CACHE_DIR --check    only say how it is
  fix-swift-clock.py CACHE_DIR --undo     put the 24 MHz back, in all
"""
import glob
import os
import struct
import sys

IMAGE = b'/usr/lib/swift/libswift_Concurrency.dylib'
AUDIO = b'/System/Library/Frameworks/AVFAudio.framework/AVFAudio'
HAPTICS = b'/System/Library/Frameworks/CoreHaptics.framework/CoreHaptics'
NOP = 0xD503201F
BY125 = 0x0624DD2F1A9FBE77              # 2^70 / 125 - 2^64, for n / 125 with one umulh
TICKS = (26 << 64) // 1000              # ticks = high half of ns * this


def constant(rd, value):
    return [(0xD2800000 if not i else 0xF2800000) | i << 21 | (value >> 16 * i & 0xFFFF) << 5 | rd for i in range(4)]


def shapes():
    """[(24 MHz words, 26 MHz words)]: ns in x8, ticks to x21, x9 is free."""
    umulh, sub, half = 0x9BC97D09, 0xCB090108, 0x8B480528       # x9 = high(x8 * x9); x8 -= x9; x8 = x9 + x8 / 2
    low = [0x8B080508] + constant(9, BY125) + [umulh, sub, half, 0xD346FD15]            # (ns * 3) / 125
    high = constant(9, BY125) + [umulh, sub, half, 0xD346FD08, 0x8B080515]              # (ns / 125) * 3
    to_x21 = 0xAA0903F5                                                                 # mov x21, x9
    return [(low, [NOP] + constant(9, TICKS) + [umulh, NOP, NOP, to_x21]),
            (high, constant(9, TICKS) + [umulh, NOP, NOP, NOP, to_x21])]


def places(text):
    """[(byte offset, 24 MHz words, 26 MHz words, 'old' or 'new')] in the code of one image."""
    out = []
    for old, new in shapes():
        for which, words in (('old', old), ('new', new)):
            needle, at = struct.pack(f'<{len(words)}I', *words), -1
            while (at := text.find(needle, at + 1)) >= 0:
                if at % 4 == 0:
                    out.append((at, old, new, which))
    return sorted(out)


def pair(hz):
    """AVFAudio's two numbers, as the words they are made of."""
    return list(struct.unpack('<4I', struct.pack('<2d', 1 / hz, float(hz))))


def audio_places(text):
    """The same as places(), for AVFAudio. A number of the two found alone is not touched: something has changed."""
    old, new, out = pair(24_000_000), pair(26_000_000), []
    for which, words in (('old', old), ('new', new)):
        needle, at = struct.pack('<4I', *words), -1
        while (at := text.find(needle, at + 1)) >= 0:
            if at % 8 == 0:
                out.append((at, old, new, which))
        if any(text.count(needle[i:i + 8]) != text.count(needle) for i in (0, 8)):
            return []
    return sorted(out)


def haptics_places(text):
    """The same, for CoreHaptics' one number."""
    old, new = pair(24_000_000)[:2], pair(26_000_000)[:2]
    out = []
    for which, words in (('old', old), ('new', new)):
        needle, at = struct.pack('<2I', *words), -1
        while (at := text.find(needle, at + 1)) >= 0:
            if at % 8 == 0:
                out.append((at, old, new, which))
    return sorted(out)


# image: what looks for the places, how many there must be, how many different ones
IMAGES = {IMAGE: (places, 2, 2), AUDIO: (audio_places, 1, 1), HAPTICS: (haptics_places, 1, 1)}


def known(image, text):
    """The places of one image; stops when they are not the ones known."""
    look, count, kinds = IMAGES[image]
    found = look(text)
    if len(found) != count or len({tuple(p[1]) for p in found}) != kinds:
        sys.exit(f'{image.decode()}: {len(found)} places instead of {count}: nothing changed')
    return found


def find(folder, image=IMAGE):
    """(file, file offset of the image's code, its bytes) from the cache's own tables."""
    main = os.path.join(folder, 'dyld_shared_cache_arm64e')
    with open(main, 'rb') as f:
        head = f.read(16 << 20)
    offset, count = struct.unpack_from('<II', head, 0x1C0)
    images = sorted(struct.unpack_from('<Q', head, offset + 32 * i)[0] for i in range(count))
    for i in range(count):
        address, _, _, path = struct.unpack_from('<QQQI', head, offset + 32 * i)
        if head[path:head.index(b'\0', path)] == image:
            break
    else:
        sys.exit(f'no {image.decode()} in this cache')
    end = min([a for a in images if a > address], default=address + (4 << 20))
    for name in sorted(glob.glob(main + '*')):
        with open(name, 'rb') as f:
            h = f.read(0x1000)
            if not h.startswith(b'dyld_v1'):
                continue
            at, maps = struct.unpack_from('<II', h, 0x10)
            for i in range(min(maps, 16)):
                start, size, off = struct.unpack_from('<QQQ', h, at + 32 * i)
                if start <= address < start + size:
                    f.seek(off + address - start)
                    return name, off + address - start, f.read(min(end, start + size) - address)
    sys.exit('the image is in no file')


def plan(folder):
    """([(cache file, offset of a page, [(offset in it, old word, new word)])], what was found), as fix-jcvt.py's."""
    pages, said = {}, {}
    for image in IMAGES:
        name, base, text = find(folder, image)
        found = known(image, text)
        said[os.path.basename(image.decode())] = [p[3] for p in found]
        for at, old, new, _ in found:
            for i, (o, n) in enumerate(zip(old, new)):
                off = base + at + 4 * i
                pages.setdefault((os.path.basename(name), off // 4096 * 4096), []).append((off % 4096, o, n))
    return [(name, off, words) for (name, off), words in sorted(pages.items())], said


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] not in ('--check', '--undo')):
        sys.exit(__doc__)
    target = 'old' if sys.argv[2:] == ['--undo'] else 'new'
    todo = []
    for image in IMAGES:
        name, base, text = find(sys.argv[1], image)
        found = known(image, text)
        print(f'{os.path.basename(image.decode())}, {os.path.basename(name)}: ' +
              ', '.join(f'{base + p[0]:#x} {"24" if p[3] == "old" else "26"} MHz' for p in found))
        todo.append((image, name, base, found))
    if sys.argv[2:] == ['--check']:
        return
    for image, name, base, found in todo:
        if any(p[3] != target for p in found):
            with open(name, 'r+b') as f:
                for at, old, new, _ in found:
                    words = old if target == 'old' else new
                    f.seek(base + at)
                    f.write(struct.pack(f'<{len(words)}I', *words))
                f.flush()
                os.fsync(f.fileno())
        if any(p[3] != target for p in known(image, find(sys.argv[1], image)[2])):
            sys.exit(f'{image.decode()}: NOT as wanted after the write')
    print('done')


if __name__ == '__main__':
    main()
