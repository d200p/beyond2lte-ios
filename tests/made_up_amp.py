"""Made-up protection files for the two amplifiers, in the vendor's two formats (no vendor byte):
used by test_amp_plan.py and test_audio_two_speakers.py."""
import struct

X_WORDS, Y_WORDS, P, X_PACKED, Y_PACKED = 0x05, 0x06, 0x10, 0x11, 0x12
ALGORITHM, FIRMWARE = 0x77, 0x51234


def packed(words):
    """Words of 24 bits as they go on the wire: four in three registers, the lowest first."""
    out = b""
    for i in range(0, len(words), 4):
        group = sum(w << 24 * k for k, w in enumerate(words[i:i + 4]))
        out += struct.pack(">3I", *(group >> 32 * k & 0xffffffff for k in range(3)))
    return out


def region(kind, offset, data):
    return struct.pack("<II", kind << 24 | offset, len(data)) + data


def wmfw(seed=1, version=3, core=4, x_at=0x90, y_at=9, extra=b""):
    """A program: 280 words of X with its header and its one algorithm, 60 more elsewhere, 512 of Y, 1600 bytes of P."""
    x = [(i * 40503 * seed + 7) & 0xffffff for i in range(280)]
    x[:16] = [0x40000, 0x30000, 2, FIRMWARE, 1, 0x14, 7, 0, 0, 1, ALGORITHM, 0x10000, x_at, 0x93, y_at, 0x300]
    y = [(i * 7919 * seed + 3) & 0xffffff for i in range(512)]
    p = bytes((i * 31 * seed + i // 251) & 255 for i in range(1600))
    head = b"WMFW" + struct.pack("<IHBB", 40, 0x300, core, version) + bytes(16) + bytes(12)
    return (head + region(0xff, 0, b"made up on a Tuesday") + region(X_PACKED, 0, packed(x)) +
            region(X_PACKED, 0x400, packed(x[100:160])) + region(Y_PACKED, 0, packed(y)) + region(P, 0, p) +
            region(0xf2, 0, b"names and so on ") + extra)


def tuning(seed=1, algorithm=ALGORITHM, extra=b""):
    """A tuning: one word, a packed run and three words of Y."""
    def block(kind, offset, data):
        b = struct.pack("<HHIIII", offset, kind, algorithm, 0x10000, 0, len(data)) + data
        return b + bytes(-len(b) % 4)
    run = [(i * 104729 * seed + 11) & 0xffffff for i in range(340)]
    return (b"WMDR" + struct.pack("<III", 16, 0x01000001, 0x4030000) + block(0xfe00, 0, b"made up\0name.bin") +
            block(Y_WORDS, 0, struct.pack(">I", 0x12345 * seed & 0xffffff)) + block(Y_PACKED, 12, packed(run)) +
            block(Y_WORDS, 0x570, struct.pack(">3I", seed, 2, 3)) + extra)
