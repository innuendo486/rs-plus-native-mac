"""recomp/imports.py on hand-written x86 code. The forms that restore a register are only checked
by a run on the real image."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'recomp'))
import imports  # noqa: E402

VMP = 0x5000, 0x8000
AT, SLOT, KEY, GOAL = VMP[0] + 0x100, VMP[0] + 0x800, 0x1234, 0x7ff9c0001000
# rbx = slot's address; rbx = [rbx]; rbx += key
LOAD = '488d1df9060000' '488b1b' '488d9b34120000'


def follow(code):
    image = bytearray(VMP[0] + 0x1000)
    code = bytes.fromhex(code.replace(' ', ''))
    image[AT:AT + len(code)] = code
    machine = imports.Machine(bytes(image), {SLOT: GOAL - KEY}, VMP)
    return imports.form(machine, AT, 0x10)


class Stubs(unittest.TestCase):
    def test_call(self):            # push rbx; load; swap it with the pushed one; go there
        self.assertEqual(follow('53 90' + self.load(2) + '48871c24 c3'), ('PC_CALL', GOAL, -1, 0))

    def test_jmp(self):             # the same, but the return address goes as well
        self.assertEqual(follow('53' + self.load(1) + '48871c24 c20800'), ('PC_JMP', GOAL, -1, 0))

    def test_damaged_stack(self):
        code = self.load(0) + '48871c24' + '48875c2408' + '48871c24' + '48875c2408' + '48871c24'
        self.assertIsNone(follow(code + 'c3'))          # leaves the stack as no stub does

    def test_other_code(self):
        self.assertIsNone(follow('0fa2 c3'))            # cpuid
        self.assertIsNone(follow('ebfe'))               # never ends
        self.assertIsNone(follow('488b00 c3'))          # reads memory that is no slot

    @staticmethod
    def load(before):
        """LOAD, when `before` bytes come first."""
        return '488d1d' + (0x6f9 - before).to_bytes(4, 'little').hex() + LOAD[14:]


class Registers(unittest.TestCase):
    def setUp(self):
        self.m = imports.Machine(b'', {}, VMP)
        self.m.r = {r: 0x1122334455667788 for r in imports.REGS + ['rsp']}

    def test_parts(self):
        for name, value in (('eax', 0x55667788), ('ax', 0x7788), ('ah', 0x77), ('al', 0x88), ('r9d', 0x55667788),
                            ('sil', 0x88), ('bpl', 0x88), ('r15b', 0x88), ('di', 0x7788)):
            self.assertEqual(self.m.read(name), value, name)

    def test_writes(self):
        self.m.write('ah', 0xff)
        self.assertEqual(self.m.read('rax'), 0x112233445566ff88)
        self.m.write('ecx', 1)      # clears the upper half
        self.assertEqual(self.m.read('rcx'), 1)

    def test_seed(self):
        text = imports.CRIB
        self.assertEqual(imports.seed_from(imports.unscramble(text, 0xdeadbeef), text), 0xdeadbeef)
        with self.assertRaises(ValueError):
            imports.seed_from(bytes(len(text)), text)


if __name__ == '__main__':
    unittest.main()
