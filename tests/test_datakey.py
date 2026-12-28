"""recomp/datakey.py on a made-up image with made-up strings."""
from pathlib import Path
import random
import stat
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'recomp'))
import datakey  # noqa: E402

KEY, IV = (0x2000, 32), (0x1000, 16)       # where, and how long
ASKED = 0x700, 0x728                       # the addresses that the game asks for
TEXTS = ('0123456789abcdef*+-/FEDCBA987654', 'Made-up_IV:16~~~')


def image(seed, texts=TEXTS):
    out, lines = bytearray(random.Random(1).randbytes(KEY[0] + 0x1000)), []
    for (at, size), text in zip((KEY, IV), texts):
        assert len(text) == size
        plain = b'\1\2\3' + text.encode() + b'\0'
        out[at:at + len(plain)] = datakey.unscramble(plain, seed)     # its own inverse
    for (at, size), asked in zip((KEY, IV), ASKED):                      # the protector's table, with a text of its own
        lines.append((asked, at, size + 4))
    out[0x2800:0x2804 + 12 * 3] = b''.join(struct.pack('<I', v ^ seed) for v in (3, 0x300, 0x500, 9, *lines[0], *lines[1]))
    return bytes(out)


class DataKey(unittest.TestCase):
    def test_found_for_any_seed(self):
        for seed in (0, 1, 0x80000000, 0xffffffff, *(random.Random(2).getrandbits(32) for _ in range(6))):
            self.assertEqual(datakey.find(image(seed), (KEY, IV)), list(TEXTS))

    def test_the_table_gives_the_games_texts_only(self):
        for seed in (0, 0x12345678, 0xffffffff):
            self.assertEqual(datakey.texts(image(seed), (KEY, IV)), dict(zip(ASKED, map(str.encode, TEXTS))))

    def test_other_data_is_refused(self):
        with self.assertRaises(ValueError):
            datakey.find(random.Random(3).randbytes(KEY[0] + 0x1000), (KEY, IV))

    def test_file_is_private(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / 'sdfkey.txt'
            datakey.write(image(0x12345678), (KEY, IV), out)
            self.assertEqual(out.read_text().split('\n')[:2], ['key=' + TEXTS[0], 'iv=' + TEXTS[1]])
            self.assertEqual(len(out.read_text().split()), 4)
            self.assertEqual(stat.S_IMODE(out.stat().st_mode), 0o600)


if __name__ == '__main__':
    unittest.main()
