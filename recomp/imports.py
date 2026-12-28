"""Find which Windows function each call in the game means, from the unpacked image alone.

The protector replaced every `call [import]` / `jmp [import]` in .text with a call to a small
stub, which reads a slot, adds that slot's key and goes there. A table in the image lists, for
each DLL, the name or number of every function with its slot and key. The names are scrambled
like the strings in datakey.py, with another seed.

Each stub is followed here with made-up register and stack values. It must arrive exactly at
the function its slot belongs to, and leaves one of four forms behind:

  call   call stub; junk        -> call [imp], return to ret+delta
  pcall  push reg; call stub    -> same, and the stub restores reg
  pjmp   push reg; call stub    -> jmp [imp], reg restored, ret dropped
  jmp    call stub              -> jmp [imp], ret dropped

The output holds game-derived addresses, so it belongs in the private work directory.

usage: imports.py game|workshop IMAGE OUTPUT_DIR
"""
import collections
from pathlib import Path
import re
import struct
import sys

from config import UPSTREAM
from datakey import unscramble
from programs import BASE as GUEST, PROGRAMS, Layout

sys.path.insert(0, str(UPSTREAM / 'tools'))
import x86dec  # noqa: E402

BASE = 0x140000000          # where the stubs are followed; any place will do
CRIB = b'IsProcessorFeaturePresent\0'          # Microsoft's C runtime uses it in every program
# Functions imported by number, by the names Microsoft documents.
ORDINALS = {
    'ws2_32.dll': dict(enumerate(
        'accept bind closesocket connect getpeername getsockname getsockopt htonl htons ioctlsocket inet_addr inet_ntoa '
        'listen ntohl ntohs recv recvfrom select send sendto setsockopt shutdown socket'.split(), 1)) | {
        52: 'gethostbyname', 57: 'gethostname', 111: 'WSAGetLastError', 112: 'WSASetLastError',
        115: 'WSAStartup', 116: 'WSACleanup', 151: '__WSAFDIsSet'},
    'oleaut32.dll': {2: 'SysAllocString', 6: 'SysFreeString', 7: 'SysStringLen', 9: 'VariantClear'},
    'shell32.dll': {28: 'SHILCreateFromPath'},
    'xinput1_3.dll': {3: 'XInputSetState'},
    'd2d1.dll': {1: 'D2D1CreateFactory', 2: 'D2D1MakeRotateMatrix'}}
# DLLs the game asks for by name at run time. Ours answer; the image does not import them.
MORE_DLLS = 'kernelbase.dll ntdll.dll ucrtbase.dll combase.dll dbgcore.dll'.split()
# Functions it looks up by name and expects to exist, though we have nothing behind them.
MORE_NAMES = [('imm32.dll', n) for n in ('ImmLockIMC', 'ImmLockIMCC', 'ImmUnlockIMC', 'ImmUnlockIMCC')]
DLL_BASE, DLL_SIZE = 0x7ff9c0000000, 0x100000
REGS = 'rax rbx rcx rdx rsi rdi rbp r8 r9 r10 r11 r12 r13 r14 r15'.split()
M64 = (1 << 64) - 1


def scan(image, where):
    """Targets of call/jmp rel32 from .text into the protector's sections."""
    start, vmp = where.text[0], where.vmp
    text = image[start:where.text[1]]
    found = set()
    for op in (b'\xe8', b'\xe9'):
        i = text.find(op)
        while 0 <= i <= len(text) - 5:
            to = start + i + 5 + struct.unpack_from('<i', text, i + 1)[0]
            if vmp[0] <= to < vmp[1]:
                found.add(to)
            i = text.find(op, i + 1)
    return found


def seed_from(stored, text):
    bits = mask = 0
    for i, ch in enumerate(text):
        low = (stored[i] ^ ch) - i & 0xff
        for j in range(8):
            k, b = (j - i) % 32, low >> j & 1
            if mask >> k & 1 and bits >> k & 1 != b:
                raise ValueError('the names of the Windows functions are not where this version keeps them')
            bits |= b << k
            mask |= 1 << k
    assert mask == 0xffffffff
    return bits


def find_names(image, vmp):
    """(where the scrambled CRIB is, CRIB). About half a minute for the game."""
    data, found = image[vmp[0]:vmp[1]], []
    for i in range(len(data) - len(CRIB)):
        # The low byte of the turned seed gains one bit with each step along the text.
        if (data[i + 1] ^ CRIB[1]) - 1 >> 1 & 0x7f == (data[i] ^ CRIB[0]) & 0x7f:
            try:
                seed_from(data[i:i + len(CRIB)], CRIB)
                found.append(vmp[0] + i)
            except ValueError:
                pass
    if len(found) != 1:
        raise ValueError(f'the names of the Windows functions were not found ({len(found)} candidates)')
    return found[0], CRIB


def find_table(image, vmp, text):
    """(start, end) of the table: the longest run of entries that reads through."""
    u32 = lambda o: struct.unpack_from('<I', image, o)[0]
    best, o = (0, 0), vmp[0]
    while o < vmp[1] - 4:
        end = o
        try:
            while vmp[0] <= u32(end) < vmp[1] and re.search(r'\.(dll|drv)$', text(u32(end)).lower()):
                p = end + 4
                while (what := u32(p)):
                    if not what >> 31 and (not vmp[0] <= what < vmp[1] or not text(what)):
                        break
                    p += 12
                if what:
                    break
                end = p + 4
        except (ValueError, struct.error):
            pass
        best = max(best, (o, end), key=lambda r: r[1] - r[0])
        o = max(o + 1, end)
    return best


def reader(image, stream):
    def text(at):
        s = bytes(a ^ b for a, b in zip(image[at:at + 256], stream)).partition(b'\0')[0].decode('latin1')
        if not re.fullmatch(r'[\w.?@$-]+', s):
            raise ValueError(f'no name at {at:x}')
        return s
    return text


def table(program, image, where):
    """{slot: (dll, function, key)}"""
    u32 = lambda o: struct.unpack_from('<I', image, o)[0]
    bounds, crib_at, crib = program.table or (None, *find_names(image, where.vmp))
    stream = unscramble(bytes(256), seed_from(image[crib_at:], crib))

    text = reader(image, stream)
    start, end = bounds or find_table(image, where.vmp, text)
    out, o = {}, start
    while o < end:
        dll, o = text(u32(o)).lower(), o + 4
        while (what := u32(o)):
            name = ORDINALS[dll][what & 0xffff] if what >> 31 else text(what)
            out[u32(o + 4)] = dll, name, u32(o + 8)
            o += 12
        o += 4
    if o != end or not out:
        raise ValueError('the table of Windows functions does not end where it should')
    return out


PARTS = {}      # name of a register or of a part of one -> (whole register, width, shift)
for _r in REGS + ['rsp']:
    PARTS[_r] = _r, 64, 0
    if _r[1:].isdigit():
        PARTS.update({_r + 'd': (_r, 32, 0), _r + 'w': (_r, 16, 0), _r + 'b': (_r, 8, 0)})
    else:
        PARTS.update({'e' + _r[1:]: (_r, 32, 0), _r[1:]: (_r, 16, 0)})
        PARTS[_r[1:] + 'l' if _r[2] != 'x' else _r[1] + 'l'] = _r, 8, 0
        if _r[2] == 'x':
            PARTS[_r[1] + 'h'] = _r, 8, 8
ADDRESS = re.compile(r'(?:qword|dword|word|byte)? ?(?:ptr )?\[(\w+)(?: ([+-]) (\w+))?\]$')
# Nothing in a stub changes the flags, and they start out clear.
TRUE = {'ae', 'ne', 'ns', 'no', 'np', 'a', 'ge', 'g'}
WIDEN = {'cbw': ('ax', 'al'), 'cwde': ('eax', 'ax'), 'cdqe': ('rax', 'eax')}
SPREAD = {'cwd': ('dx', 'ax'), 'cdq': ('edx', 'eax'), 'cqo': ('rdx', 'rax')}


class Stub(Exception):
    """Not one of the import stubs."""


class Machine:
    """The few instructions that the stubs are made of."""

    def __init__(self, image, slots, vmp):
        self.image, self.slots, self.vmp, self.known = image, slots, vmp, {}

    def fetch(self, at):
        if at not in self.known:
            code = self.image[at - BASE:at - BASE + 15]
            got = x86dec.decode_insns(code, at, False, 1)
            if not got:
                raise Stub
            _, size, name, ops = got[0]
            self.known[at] = size, name, [x.strip() for x in ops.split(',')] if ops else []
        return self.known[at]

    def address(self, op, after):
        m = ADDRESS.match(op)
        if not m:
            raise Stub
        base = after if m[1] == 'rip' else self.read(m[1])
        return base + (int(m[3], 0) * (-1 if m[2] == '-' else 1) if m[3] else 0) & M64

    def load(self, at):
        if at in self.stack:
            return self.stack[at]
        if at - BASE in self.slots:
            return self.slots[at - BASE]
        raise Stub

    def read(self, op, after=0):
        if op in PARTS:
            reg, width, shift = PARTS[op]
            return self.r[reg] >> shift & (1 << width) - 1
        if '[' in op:
            if not op.startswith('qword'):
                raise Stub
            return self.load(self.address(op, after))
        return int(op, 0) & M64

    def write(self, op, value, after=0):
        if op in PARTS:
            reg, width, shift = PARTS[op]
            keep = 0 if width >= 32 else self.r[reg] & ~((1 << width) - 1 << shift)
            self.r[reg] = keep | (value & (1 << width) - 1) << shift
        elif op.startswith('qword') and (at := self.address(op, after)) in self.stack:
            self.stack[at] = value & M64
        else:
            raise Stub

    def signed(self, op):
        width = PARTS[op][1]
        v = self.read(op)
        return v - (1 << width) if v >> width - 1 else v

    def run(self, at, registers, sp, stack):
        """Follow the code from `at` until it leaves the protector's sections. Returns where to."""
        self.r, self.stack = dict(registers, rsp=sp), stack
        for _ in range(400):
            if not self.vmp[0] <= at - BASE < self.vmp[1]:
                return at
            size, name, ops = self.fetch(at)
            at += size
            if name == 'jmp' and ops[0][0] in '0123456789':
                at = int(ops[0], 0)
            elif name == 'ret':
                at = self.load(self.r['rsp'])
                self.r['rsp'] += 8 + (int(ops[0], 0) if ops else 0)
            elif name == 'push':
                value = self.read(ops[0], at)
                self.r['rsp'] -= 8
                self.stack[self.r['rsp']] = value
            elif name == 'pop':
                value = self.load(self.r['rsp'])
                self.r['rsp'] += 8
                self.write(ops[0], value, at)
            elif name in ('mov', 'movabs', 'movzx'):
                self.write(ops[0], self.read(ops[1], at), at)
            elif name == 'lea':
                self.write(ops[0], self.address(ops[1], at))
            elif name == 'xchg':
                a, b = self.read(ops[0], at), self.read(ops[1], at)
                where = ops[0] if '[' not in ops[0] else None
                if where is None:               # its address must not see the new register
                    self.stack[self.address(ops[0], at)] = b
                else:
                    self.write(where, b)
                self.write(ops[1], a, at)
            elif name in ('movsx', 'movsxd') and ops[1] in PARTS:
                self.write(ops[0], self.signed(ops[1]))
            elif name in WIDEN:
                self.write(WIDEN[name][0], self.signed(WIDEN[name][1]))
            elif name in SPREAD:
                self.write(SPREAD[name][0], -1 if self.signed(SPREAD[name][1]) < 0 else 0)
            elif name == 'not':
                self.write(ops[0], ~self.read(ops[0]))
            elif name == 'bswap':
                n = PARTS[ops[0]][1] // 8
                self.write(ops[0], int.from_bytes(self.read(ops[0]).to_bytes(n, 'little'), 'big'))
            elif name == 'lahf':
                self.write('ah', 2)
            elif name.startswith('set'):
                self.write(ops[0], name[3:] in TRUE)
            elif name.startswith('cmov'):
                self.write(ops[0], self.read(ops[1 if name[4:] in TRUE else 0], at))
            elif name != 'nop':
                raise Stub
        raise Stub


def form(machine, target, salt):
    """(form, where it goes, restored register or -1, bytes skipped after the call), or None."""
    sp, ret = 0x10080000, BASE + 0x100000 + salt
    slots = [ret] + [0x2220000000000000 + salt * 0x10001 + k for k in range(1, 32)]
    before = [0x1110000000000000 + salt * 0x101 + k * 0x10001 for k in range(15)]
    try:
        left = machine.run(BASE + target, zip(REGS, before), sp, {sp + 8 * k: v for k, v in enumerate(slots)})
    except (Stub, KeyError, ValueError, IndexError):
        return None
    after, sp2 = [machine.r[r] for r in REGS], machine.r['rsp']
    depth = (sp2 - sp) // 8
    if not 0 <= depth <= 4 or [machine.stack[sp2 + 8 * k] for k in range(1, 5)] != slots[depth + 1:depth + 5]:
        return None
    top = machine.stack[sp2]
    changed = [k for k in range(15) if after[k] != before[k]]
    if depth == 0 and not changed and 0 <= top - ret < 8:
        return 'PC_CALL', left, -1, top - ret
    if depth == 1 and not changed and top == slots[1]:
        return 'PC_JMP', left, -1, 0
    if len(changed) == 1 and after[changed[0]] == slots[1]:
        if depth == 1 and 0 <= top - ret < 8:
            return 'PC_PCALL', left, changed[0], top - ret
        if depth == 2 and top == slots[2]:
            return 'PC_PJMP', left, changed[0], 0
    return None


def find(program, image):
    """The imports [(address, dll, name)] and the stubs [(address, import number, form, reg, delta)]."""
    where, by_hand = Layout(image), program.by_hand
    slots = table(program, image, where)
    dlls = sorted({d for d, _, _ in slots.values()} | set(MORE_DLLS) | {d for d, _ in MORE_NAMES})
    names = sorted({v[:2] for v in slots.values()} | {v[:2] for v in by_hand.values()} | set(MORE_NAMES))
    base = {d: DLL_BASE + i * 0x1000000 for i, d in enumerate(dlls)}
    count, address = collections.Counter(), {}
    for d, n in names:
        address[d, n] = base[d] + 0x1000 + 16 * count[d]
        count[d] += 1
    number = {n: i for i, n in enumerate(names)}
    at = {address[n]: number[n] for n in names}
    machine = Machine(image, {s: address[d, n] - key & M64 for s, (d, n, key) in slots.items()}, where.vmp)
    stubs = [(t, number[d, n], 'PC_CALL', -1, 1) if r is None else (t, number[d, n], 'PC_PCALL', REGS.index(r), 0) for t, (d, n, r) in by_hand.items()]
    for target in scan(image, where) - set(by_hand):
        a = form(machine, target, 0x10)
        if a and a[1] in at and a == form(machine, target, 0x7730):
            stubs.append((target, at[a[1]], a[0], a[2], a[3]))
    return [(address[n], *n) for n in names], sorted(stubs), [(base[d], DLL_SIZE, d) for d in dlls]


def jumps(folder):
    """The stubs that stand for a jmp: a call to one never comes back. From what write() made."""
    text = (folder / 'pc_imports.inc').read_text()
    return {int(a, 16) for a in re.findall(r'\{ 0x([0-9a-f]+)ULL, \d+, PC_P?JMP, ', text)}


def returns(image, folder):
    """Where calls to Windows come back when the stub skips a junk byte: code goes on there, one byte after
    the address that the call itself names."""
    skips = {int(a, 16) - GUEST: int(d) for a, d in re.findall(
        r'\{ 0x([0-9a-f]+)ULL, \d+, PC_P?CALL, -?\d+, ([1-9]) \}', (folder / 'pc_imports.inc').read_text())}
    lo, hi = Layout(image).text
    text, found = image[lo:hi], set()
    i = text.find(b'\xe8')
    while 0 <= i <= len(text) - 5:
        after = lo + i + 5
        if (skip := skips.get(after + struct.unpack_from('<i', text, i + 1)[0])):
            found.add(GUEST + after + skip)
        i = text.find(b'\xe8', i + 1)
    return found


def write(program, image, folder):
    imports, stubs, dlls = find(program, image)
    if len(stubs) < program.least_stubs:
        raise ValueError(f'only {len(stubs)} calls to Windows were found')
    rows = [f'    {{ {a:#x}ULL, "{d}", "{n}" }},' for a, d, n in imports]
    note = '/* Generated by imports.py. Game-derived, keep private. */\n'
    (folder / 'pc_imports.inc').write_text('\n'.join(
        [note + 'static const PcImport pc_imports[] = {', *rows, '};', 'static const PcStub pc_stubs[] = {',
         *(f'    {{ {GUEST + t:#x}ULL, {i}, {f}, {r}, {d} }},' for t, i, f, r, d in stubs), '};', '']))
    (folder / 'pc_exports.inc').write_text('\n'.join(
        [note + 'static const PcImport pc_exports[] = {', *sorted(rows), '};', '']))
    (folder / 'pc_dlls.inc').write_text('\n'.join(
        [note + 'static const PcDll pc_dlls[] = {', *(f'    {{ {b:#x}ULL, {s:#x}, "{d}" }},' for b, s, d in dlls), '};', '']))
    print(f'imports: {len(imports)} functions of {len(dlls)} DLLs, {len(stubs)} stubs')


if __name__ == '__main__':
    if len(sys.argv) != 4 or sys.argv[1] not in PROGRAMS:
        sys.exit(__doc__)
    write(PROGRAMS[sys.argv[1]], Path(sys.argv[2]).read_bytes(), Path(sys.argv[3]))
