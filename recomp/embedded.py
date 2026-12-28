"""Files that VMProtect carries inside an exe. On Windows its loader shows them to the program as if they
lay beside it; ours is left out, so the build writes them out and app/launch.py puts them there.

A table lists them: name, place, size and flags, each XORed with one 32-bit key. Names and contents are
masked character by character with the key turned left by the position, plus the position. A known name
therefore finds both itself and the key.

    embedded.py IMAGE NAME OUT
"""
import array
from pathlib import Path
import struct
import sys

M = 0xffffffff


def turn(v, n):
    n &= 31
    return ((v << n) | (v >> (32 - n))) & M


def masks(key, n, bits):
    return [(turn(key, i) + i) & ((1 << bits) - 1) for i in range(n)]


def key_of(image, at, name):
    """The key that turns the 16-bit characters at `at` into the name, with the bits that they show; None if there is none."""
    key = known = 0
    for i, c in enumerate(name + '\0'):
        x = ((struct.unpack_from('<H', image, at + 2 * i)[0] ^ ord(c)) - i) & 0xffff
        x, m = turn(x, 32 - i), turn(0xffff, 32 - i)
        if (key ^ x) & known & m:
            return None
        key, known = key | x, known | m
    return key, known


def places(image, name):
    """Where the masked name may stand: a quick test of its first two characters, then all of them."""
    a, b = ord(name[0]), ord(name[1])
    for odd in (0, 1):
        words = array.array('H', image[odd:odd + (len(image) - odd) // 2 * 2])
        before = words[0]
        for i, w in enumerate(words):
            if not (((w ^ b) - 1) ^ ((before ^ a) << 1)) & 0xfffe:
                at = odd + 2 * (i - 1)
                if at + 2 * len(name) + 2 <= len(image) and (k := key_of(image, at, name)):
                    yield at, *k
            before = w


def find(image, name):
    """The contents of one embedded file."""
    for at, key, known in places(image, name):
        rest = [1 << i for i in range(32) if not known >> i & 1]
        for pick in range(1 << len(rest)):
            k = key | sum(b for i, b in enumerate(rest) if pick >> i & 1)
            row = image.find(struct.pack('<I', at ^ k))
            while row >= 0 and row + 16 <= len(image):
                _, place, size, flags = (x ^ k for x in struct.unpack_from('<4I', image, row))
                if 0 < size and place + size <= len(image) and flags < 256:
                    mask = bytes(masks(k, 256, 8))      # it repeats after that
                    long = int.from_bytes((mask * (size // 256 + 1))[:size], 'little')
                    return (int.from_bytes(image[place:place + size], 'little') ^ long).to_bytes(size, 'little')
                row = image.find(struct.pack('<I', at ^ k), row + 1)
    raise SystemExit(f'{name} is not inside this program')


if __name__ == '__main__':
    image, name, out = sys.argv[1:]
    Path(out).write_bytes(find(Path(image).read_bytes(), name))
