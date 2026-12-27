#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/fix-swift-clock.py: run Swift's sums, before and after, instruction by instruction; AVFAudio's two numbers,
CoreHaptics' one; and the whole script on a made-up cache."""
import importlib.util
import os
import random
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('clock', os.path.join(HERE, '..', 'scripts', 'fix-swift-clock.py'))
clock = importlib.util.module_from_spec(spec)
spec.loader.exec_module(clock)
M = (1 << 64) - 1


def run(words, ns):
    """x21 after the words, with ns in x8. Only the instructions they use."""
    x = {i: 0xDEAD0000 + i for i in range(32)}
    x[8], x[31] = ns, 0
    for w in words:
        d, n, m, imm6 = w & 31, w >> 5 & 31, w >> 16 & 31, w >> 10 & 63
        if w == clock.NOP:
            continue
        if w & 0xFF800000 == 0xD2800000:                        # movz
            x[d] = (w >> 5 & 0xFFFF) << 16 * (w >> 21 & 3)
        elif w & 0xFF800000 == 0xF2800000:                      # movk
            s = 16 * (w >> 21 & 3)
            x[d] = x[d] & ~(0xFFFF << s) | (w >> 5 & 0xFFFF) << s
        elif w & 0xFFE0FC00 == 0x9BC07C00:                      # umulh
            x[d] = x[n] * x[m] >> 64
        elif w & 0xFF200000 == 0x8B000000:                      # add, shifted left or right
            x[d] = x[n] + ((x[m] >> imm6) if w >> 22 & 3 == 1 else (x[m] << imm6)) & M
            assert w >> 22 & 3 < 2
        elif w & 0xFFE0FC00 == 0xCB000000:                      # sub
            x[d] = x[n] - x[m] & M
        elif w & 0xFFC0FC00 == 0xD340FC00:                      # lsr
            x[d] = x[n] >> (w >> 16 & 63)
        elif w & 0xFFE0FFE0 == 0xAA0003E0:                      # mov
            x[d] = x[m]
        else:
            raise AssertionError(f'unexpected instruction {w:#010x}')
    return x[21]


def voice_memos(seconds):
    """Boot 151, 446 s after the start: does the application keep a buffer of 4096 frames that has ended 0.5 s ago?"""
    ticks = 446 * 26_000_000
    return ticks * seconds + 4096 / 48000 <= 446 + 4096 / 48000 + 0.5


def cache(folder, swift, audio, haptics):
    """A cache of one file with the three images, at the places its tables say."""
    path, start = os.path.join(folder, 'dyld_shared_cache_arm64e'), 0x180000000
    head = bytearray(0x8000)
    head[:8] = b'dyld_v1 '
    struct.pack_into('<II', head, 0x10, 0x200, 1)
    struct.pack_into('<QQQII', head, 0x200, start, 0x14000, 0, 5, 5)
    struct.pack_into('<II', head, 0x1C0, 0x300, 3)
    for i, (image, at) in enumerate(((clock.IMAGE, 0x8000), (clock.AUDIO, 0xC000), (clock.HAPTICS, 0x10000))):
        struct.pack_into('<QQQII', head, 0x300 + 32 * i, start + at, 0, 0, 0x400 + 0x80 * i, 0)
        head[0x400 + 0x80 * i:0x400 + 0x80 * i + len(image)] = image
    with open(path, 'wb') as f:
        f.write(bytes(head) + swift.ljust(0x4000, b'\0') + audio.ljust(0x4000, b'\0') + haptics.ljust(0x4000, b'\0'))
    return path


def main():
    (low_old, low_new), (high_old, high_new) = clock.shapes()
    assert len(low_old) == len(low_new) and len(high_old) == len(high_new)
    limit = 0x5555555555555554
    rnd = random.Random(26)
    small = [1, 2, 38, 39, 1000, 10**9, 3 * 10**9, 10**15, limit - 1] + [rnd.randrange(1, limit) >> rnd.randrange(60) for _ in range(4000)]
    large = [limit, limit + 1, 2**63 - 2] + [rnd.randrange(limit, 2**63 - 1) for _ in range(2000)]
    for ns in small:
        assert run(low_old, ns) == ns * 3 // 125, ns            # the sum really is Swift's
        assert 0 <= ns * 26 // 1000 - run(low_new, ns) <= 1, ns
    for ns in large:
        assert run(high_old, ns) == ns // 125 * 3, ns
        assert 0 <= ns * 26 // 1000 - run(high_new, ns) <= 1, ns
    # boot 122: ten minutes after the start, three seconds from now
    now = 600 * 10**9
    ticks = now * 26 // 1000
    assert run(low_old, now + 3 * 10**9) < ticks                # already past: the sleep ended at once
    assert abs(run(low_new, now + 3 * 10**9) - ticks - 3 * 26_000_000) <= 1

    pack = lambda w: struct.pack(f'<{len(w)}I', *w)  # noqa: E731
    image = pack([clock.NOP] * 5 + high_old + [0xD65F03C0] * 3 + low_old + [0xD65F03C0])
    found = clock.places(image)
    assert [(p[0], p[3]) for p in found] == [(20, 'old'), (20 + 4 * len(high_old) + 12, 'old')]
    for at, old, new, _ in found:
        image = image[:at] + pack(new) + image[at + 4 * len(new):]
    assert [p[3] for p in clock.places(image)] == ['new', 'new']

    # AVFAudio
    old, new = struct.unpack('<2d', pack(clock.pair(24_000_000))), struct.unpack('<2d', pack(clock.pair(26_000_000)))
    assert old == (1 / 24e6, 24e6) and new == (1 / 26e6, 26e6)
    assert not voice_memos(old[0]) and voice_memos(new[0])
    assert abs(26_000_000 * 3600 * new[0] - 3600) < 1e-9 and round(3600 * new[1]) == 26_000_000 * 3600
    numbers = struct.pack('<3d', 1e7, 0.01, 0.02) + pack(clock.pair(24_000_000)) + struct.pack('<2d', 0.333, 0.1)
    assert [(p[0], p[3]) for p in clock.audio_places(numbers)] == [(24, 'old')]
    assert clock.audio_places(numbers + struct.pack('<d', 24e6)) == []          # one more, alone: not the known library
    assert clock.audio_places(b'\0' * 4 + numbers) == []                        # not where a number can be

    # CoreHaptics: boot 178, a vibration's end told three hours after the start
    one = struct.pack('<2d', 0.5, 1 / 24e6) + b'\0' * 8
    assert [(p[0], p[3]) for p in clock.haptics_places(one)] == [(8, 'old')] and clock.haptics_places(b'\0' * 4 + one) == []
    ticks = 11661.07 * 26e6
    assert abs(ticks * struct.unpack('<d', pack(clock.haptics_places(one)[0][1]))[0] - 12632.8) < 0.1
    assert abs(ticks * struct.unpack('<d', pack(clock.haptics_places(one)[0][2]))[0] - 11661.07) < 1e-6

    script = os.path.join(HERE, '..', 'scripts', 'fix-swift-clock.py')
    swift = pack([clock.NOP] * 5 + high_old + [0xD65F03C0] * 3 + low_old + [0xD65F03C0])
    with tempfile.TemporaryDirectory() as folder:
        path = cache(folder, swift, numbers, one)
        before = open(path, 'rb').read()
        say = lambda *a: subprocess.run([sys.executable, script, folder, *a], capture_output=True, text=True)  # noqa: E731
        r = say('--check')
        assert r.returncode == 0 and r.stdout.count('24 MHz') == 4 and open(path, 'rb').read() == before, r
        assert say().stdout.endswith('done\n') and say('--check').stdout.count('26 MHz') == 4
        after = open(path, 'rb').read()
        differ = [i for i in range(len(before)) if before[i] != after[i]]
        assert len(before) == len(after) and all(0x8000 <= i < 0x8000 + len(swift) or 0xC018 <= i < 0xC028 or 0x10008 <= i < 0x10010 for i in differ)
        pages, said = clock.plan(folder)
        assert said == {'libswift_Concurrency.dylib': ['new', 'new'], 'AVFAudio': ['new'], 'CoreHaptics': ['new']}
        words = {off + at: (old, new) for _, off, page in pages for at, old, new in page}
        assert all(struct.unpack_from('<I', before, at)[0] == w[0] and struct.unpack_from('<I', after, at)[0] == w[1] for at, w in words.items())
        assert {i // 4 * 4 for i in differ} <= set(words) and len(words) == 2 * 9 + 4 + 2
        assert say('--undo').returncode == 0 and open(path, 'rb').read() == before
        # one of them is not the library known: none is written
        for audio, haptics in ((numbers + numbers, one), (numbers, one + one)):
            path = cache(folder, swift, audio, haptics)
            before = open(path, 'rb').read()
            assert say().returncode != 0 and open(path, 'rb').read() == before
    print('swift and audio clock: ok')


if __name__ == '__main__':
    main()
