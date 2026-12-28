#!/usr/bin/env python3
"""recomp/lift.py on a small made-up program: which functions it finds, and where they end."""
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'recomp'))
import lift  # noqa: E402

BASE, TEXT, RDATA, PDATA, UNWIND = lift.BASE, 0x1000, 0x2000, 0x3000, 0x3800


def program():
    image = bytearray(0x4000)
    text = bytearray(b'\xcc' * 0x1000)

    def put(at, code):
        text[at - TEXT:at - TEXT + len(bytes.fromhex(code))] = bytes.fromhex(code)

    def rel(at, size, to):
        return struct.pack('<i', to - (at + size)).hex()
    put(0x1000, 'e8' + rel(0x1000, 5, 0x1100) + '488d05' + rel(0x1005, 7, 0x1140) + 'c3')     # listed: call, lea, ret
    put(0x1040, '85c9 7405 b801000000 e9' + rel(0x1049, 5, 0x1085))             # listed: jumps into the next one
    put(0x1080, 'b802000000 83c001 c3' + '6c6e6f' * 5)                          # listed; what follows is data
    put(0x1100, '8d4101 c3')                    # not listed, called
    put(0x1140, '8d4102 c3')                    # not listed, only its address is loaded
    put(0x1180, '8d4103 c3')                    # not listed, only a pointer in the data
    put(0x11c0, '8d4104 c3')                    # not listed, nothing points at it: found after padding
    put(0x1240, '488d05' + rel(0x1243 - 3, 7, 0x1254) + 'c3')                   # found after padding; loads an odd address
    put(0x1254, 'eb01 ec 8d4105 c3')            # jumps over a byte that is no code
    put(0x1280, 'e8' + rel(0x1280, 5, 0x2f00) + 'f1ec')     # a call that never comes back, then junk
    put(0x1200, 'b803000000 6690 c705000e0000cdcccc3d c3')      # 0.1 in it: 0x1210 looks like a start after padding
    # not listed: a switch whose table follows it. The table would read as an unknown instruction (in al, dx), and so
    # would the junk behind the first call that never comes back; that behind the second one hides the case after it
    put(0x1300, '488d15' + rel(0x1300, 7, 0) + '8b8c82' + struct.pack('<I', 0x1328).hex() + '4801d1 ffe1')
    put(0x1313, 'e8' + rel(0x1313, 5, 0x2f00) + 'ec' + '8d4106 c3' + 'e8' + rel(0x131d, 5, 0x2f00) + '48' + '5e c3')
    put(0x1328, struct.pack('<IIIII', 0x1313, 0x1319, 0x131d, 0x1323, 0xececec).hex())
    # listed: it is also entered at 0x1408, before its switch. The first case lies before that; the last is behind junk
    put(0x1400, 'eb04' + '8d4107 c3' + '6690' + '488d15' + rel(0x1408, 7, 0) + '8b8c82' + struct.pack('<I', 0x142c).hex() + '4801d1 ffe1')
    put(0x141b, '8d4108 c3' + 'e8' + rel(0x141f, 5, 0x2f00) + '48' + '8d4109 c3')
    put(0x142c, struct.pack('<IIII', 0x1402, 0x141b, 0x1425, 0xececec).hex())
    image[TEXT:TEXT + 0x1000] = text
    struct.pack_into('<Q', image, RDATA, 0x140000000 + 0x1180)
    listed = [(0x1000, 0x100d), (0x1040, 0x104e), (0x1080, 0x1089), (0x1400, 0x142c)]
    for i, (a, b) in enumerate(listed):
        struct.pack_into('<III', image, PDATA + 12 * i, a, b, UNWIND)
    image[UNWIND] = 1
    image[:2] = b'MZ'
    struct.pack_into('<I', image, 0x3c, 0x80)
    struct.pack_into('<4sHH', image, 0x80, b'PE\0\0', 0x8664, 2)
    struct.pack_into('<H', image, 0x94, 240)
    struct.pack_into('<I', image, 0x80 + 40, 0x1000)
    struct.pack_into('<Q', image, 0x80 + 48, 0x140000000)
    struct.pack_into('<II', image, 0x80 + 136 + 8 * 3, PDATA, 12 * len(listed))
    for i, (name, a) in enumerate(((b'.text', TEXT), (b'.rdata', RDATA))):
        struct.pack_into('<8sII', image, 0x98 + 240 + 40 * i, name, 0x1000, a)
    return bytes(image)


class Lift(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / 'img').write_bytes(program())
            lift.run(d / 'img', d / 'out', jobs=2, log=lambda *_: None, leaves={BASE + 0x2f00}, entered={BASE + 0x1083, BASE + 0x1408})
            text = ''.join(p.read_text() for p in sorted((d / 'out/lifted').glob('*.c')))
        found = re.split(r'^void fn_([0-9a-f]+)\(CPU64 \* __restrict c\) \{\n', text, flags=re.M)
        cls.code = {int(a, 16) - BASE: body for a, body in zip(found[1::2], found[2::2])}

    def test_finds_every_function(self):
        for a in (0x1000, 0x1040, 0x1080, 0x1100, 0x1140, 0x1180, 0x11c0):
            self.assertIn(a, self.code, hex(a))

    def test_jump_into_the_middle(self):
        self.assertIn(0x1085, self.code)
        self.assertRegex(self.code[0x1040], r'rt_tailcall\(c, 0x7000001085ULL\)')

    def test_switch_of_a_function_entered_in_the_middle(self):
        for a in (0x1408, 0x1402):
            self.assertIn(a, self.code, hex(a))
        for a in (0x141b, 0x1425):
            self.assertIn(f'L_{BASE + a:x}', self.code[0x1408], hex(a))

    def test_return_place_in_the_middle(self):
        self.assertIn(0x1083, self.code)        # nothing but the caller of a protected import knows it

    def test_odd_address_and_junk(self):
        self.assertIn('return;', self.code[0x1254])

    def test_call_that_never_returns(self):
        self.assertIn(0x1280, self.code)
        self.assertNotIn('UNIMPLEMENTED', self.code[0x1280])

    def test_switch_table_is_not_code(self):
        self.assertIn(0x1300, self.code)
        self.assertNotIn('UNIMPLEMENTED', self.code[0x1300])
        self.assertIn('case 0x7000001323ULL', self.code[0x1300])

    def test_listed_functions_stay_whole(self):
        self.assertIn('return;', self.code[0x1080])
        self.assertNotIn('rt_tailcall', self.code[0x1080])

    def test_data_is_not_code(self):
        self.assertFalse([hex(a) for a in self.code if 0x1089 <= a < 0x1100])

    def test_number_like_padding(self):
        self.assertNotIn(0x1210, self.code)
        self.assertIn('return;', self.code[0x1200])

    def test_padding_stops(self):
        self.assertIn('abort();', self.code[0x1000])


if __name__ == '__main__':
    unittest.main()
