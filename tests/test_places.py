"""recomp/places.py on a small made-up program and a "new version" of it, in which everything has moved."""
from pathlib import Path
import random
import re
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recomp'))
import datakey  # noqa: E402
import places  # noqa: E402
import programs  # noqa: E402

TEXT, RDATA, PDATA, VMP, END = 0x1000, 0x9000, 0xb000, 0xc000, 0x10000
SECTIONS = (('.text', TEXT, RDATA), ('.rdata', RDATA, PDATA), ('.pdata', PDATA, VMP), ('.vmp0', VMP, END))


def program(shift, far, junk_first, seed):
    """Functions of moves with numbers of their own. shift: how far the code moved; far: the protector's sections."""
    d, r = bytearray(END), random.Random(7)
    struct.pack_into('<I', d, 0x3c, 0x80)
    struct.pack_into('<4sHH', d, 0x80, b'PE\0\0', 0x8664, len(SECTIONS))
    struct.pack_into('<H', d, 0x80 + 20, 0xf0)
    struct.pack_into('<I', d, 0x80 + 80, END)
    for i, (name, a, b) in enumerate(SECTIONS):
        struct.pack_into('<8sII', d, 0x80 + 24 + 0xf0 + 40 * i, name.encode(), b - a, a)
    starts, at = [], TEXT + shift
    api, hidden, thunked, slot = VMP + far, VMP + far + 0x100, VMP + far + 0x200, RDATA + 0x500 + shift

    def put(code):
        nonlocal at
        d[at:at + len(code)] = code
        at += len(code)

    def to(op, target):
        put(op + struct.pack('<i', target - (at + len(op) + 4)))
    for n in range(40):
        starts.append(at)
        for k in range(12):
            put(b'\xb8' + r.randbytes(4))                       # mov eax, number
            if k == 4:                                          # a call to Windows
                if junk_first:
                    put(b'\x50')
                to(b'\xe8', api + (8 if junk_first else 0))
                if not junk_first:
                    put(b'\xcc')
            if k == 5 and n == 20:
                to(b'\xe8', hidden)
            if k == 5 and n == 21:
                to(b'\xff\x15', slot)                           # call [slot]
            if k == 5 and n == 22:
                to(b'\xe8', starts[3])
            if k == 5 and n == 23:
                to(b'\x48\x8d\x05', at + 400)                   # a distance that is not looked for
            if k == 5 and n in (30, 31):
                to(b'\xe8', TEXT + shift + 0x4000)
        put(b'\xc3')
        at = at + 15 & ~15
    at = TEXT + shift + 0x4000                                  # a function that is only a jump
    starts.append(at)
    to(b'\xe9', thunked)
    for i, a in enumerate(starts):
        struct.pack_into('<III', d, PDATA + 12 * i, a, a + (0x80 if i < 40 else 5), RDATA)
    struct.pack_into('<II', d, 0x80 + 136 + 24, PDATA, 12 * len(starts))
    d[RDATA + 0x800 + shift:RDATA + 0x900 + shift] = r.randbytes(256)
    d[VMP + far + 0x400:VMP + far + 0x800] = random.Random(far).randbytes(0x400)
    d[VMP + far + 0x500:VMP + far + 0x512] = datakey.unscramble(b'\1\2\3Made-up-text!!\0', seed)
    at = dict(windows=api, hidden=hidden, thunked=thunked, slot=slot, plain=starts[3], alone=starts[10], number=RDATA + 0x880 + shift, text=VMP + far + 0x500)
    return bytes(d), at


class Places(unittest.TestCase):
    def setUp(self):
        self.old, self.was = program(0, 0, False, 0x12345678)
        self.new, self.now = program(0x230, 0x90, True, 0x9abcdef0)

    def test_code(self):
        names = ['hidden', 'thunked', 'slot', 'plain', 'alone']
        found = places.code(self.old, self.new, [self.was[n] for n in names], {self.was['windows']: 1})
        self.assertEqual({n: found[self.was[n]][0] for n in names}, {n: self.now[n] for n in names})

    def test_call_to_windows(self):
        """The odd byte was after the call and is now before it, where it saves rax; and the other way round."""
        found = places.code(self.old, self.new, [self.was['windows']], {self.was['windows']: 1})
        self.assertEqual(found[self.was['windows']][::2], (self.now['windows'] + 8, 'rax'))
        back = places.code(self.new, self.old, [self.now['windows'] + 8], {self.now['windows'] + 8: 0})
        self.assertEqual(back[self.now['windows'] + 8][::2], (self.was['windows'], None))

    def test_gone(self):
        lo = self.now['alone']
        new = self.new[:lo] + random.Random(1).randbytes(0x40) + self.new[lo + 0x40:]
        self.assertIsNone(places.code(self.old, new, [self.was['alone']], {})[self.was['alone']][0])

    def test_numbers(self):
        self.assertEqual(places.data(self.old, self.new, [self.was['number']]), {self.was['number']: self.now['number']})

    def test_scrambled_text(self):
        for image, at in ((self.old, self.was), (self.new, self.now)):
            self.assertEqual(places.scrambled(image, b'Made-up-text!!'), at['text'])
        self.assertIsNone(places.scrambled(self.old, b'Another-text!!'))


class Versions(unittest.TestCase):
    def test_every_place_is_known(self):
        """The names in the app and in each version's file are the same ones."""
        text = (ROOT / 'native/pc_tables.h').read_text()
        text = re.sub(r'/\*.*?\*/', '', text[text.index('PC_ARCHIVE_CHECKSUM'):text.index('PC_PLACES\n')], flags=re.S)
        names = set(re.findall(r'PC_(\w+)', text))
        for version in programs.VERSIONS:
            self.assertEqual(set(version['game'].places), names, version['game'].version)


if __name__ == '__main__':
    unittest.main()
