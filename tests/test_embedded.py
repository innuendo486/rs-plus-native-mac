#!/usr/bin/env python3
"""recomp/embedded.py on a made-up program with one masked file."""
from pathlib import Path
import random
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'recomp'))
import embedded  # noqa: E402


def program(name, content, key, at=0x1003, row=0x8000, place=0x9001):
    image = bytearray(random.Random(1).randbytes(0x20000))
    text = [ord(c) ^ m for c, m in zip(name + '\0', embedded.masks(key, len(name) + 1, 16))]
    struct.pack_into(f'<{len(text)}H', image, at, *text)
    struct.pack_into('<4I', image, row, *(x ^ key for x in (at, place, len(content), 0)))
    image[place:place + len(content)] = bytes(c ^ m for c, m in zip(content, embedded.masks(key, len(content), 8)))
    return bytes(image)


class Embedded(unittest.TestCase):
    content = bytes(range(256)) * 5 + b'the end'

    def test_finds_the_file(self):
        for key in (0x12345678, 0xfedcba98, 0x80000001):
            for at in (0x1002, 0x1003):
                self.assertEqual(embedded.find(program('Resources.zip', self.content, key, at), 'Resources.zip'), self.content)

    def test_says_when_there_is_none(self):
        with self.assertRaises(SystemExit):
            embedded.find(program('Resources.zip', self.content, 0x12345678), 'Something.zip')


if __name__ == '__main__':
    unittest.main()
