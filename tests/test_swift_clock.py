#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/fix-swift-clock.py: run the sums, before and after, instruction by instruction."""
import importlib.util
import os
import random
import struct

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
    print('swift clock: ok')


if __name__ == '__main__':
    main()
