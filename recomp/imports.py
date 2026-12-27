"""Resolve the game's API imports offline.

VMProtect replaced every `call [import]` / `jmp [import]` in .text with a call to a
small stub that decrypts the API address the Windows loader had bound at capture
time. The result never changes, so each stub is run once here in Unicorn, with
marker values in every register and stack slot, and reduced to one of four forms:

  call   call stub; junk        -> call [imp], return to ret+delta
  pcall  push reg; call stub    -> same, and the stub restores reg
  pjmp   push reg; call stub    -> jmp [imp], reg restored, ret dropped
  jmp    call stub              -> jmp [imp], ret dropped

Addresses are named from the export tables of the DLLs in the guest that produced
the capture (guest_dlls.py). A DLL base is accepted only if it explains every
imported address inside that DLL. The output holds game-derived addresses, so it
belongs in the private work directory.

usage: imports.py unpacked.exe DLL_DIR[,DLL_DIR...] WORK     (needs `unicorn`)
"""
import collections
import glob
import json
import os
import shutil
from pathlib import Path
import struct
import sys

BASE = 0x7ff752280000
GUEST = 0x7000000000
SIZE = 0x9868000
TEXT = (0x1000, 0x2d1635c)
VMP = (0x5417000, 0x9814000)
DLLS = (0x7ff800000000, 0x7ffb00000000)
REGS = 'rax rbx rcx rdx rsi rdi rbp r8 r9 r10 r11 r12 r13 r14 r15'.split()


def scan(image):
    """Targets of call/jmp rel32 from .text into the protector's sections."""
    text = image[TEXT[0]:TEXT[1]]
    found = {}
    for op in (b'\xe8', b'\xe9'):
        i = text.find(op)
        while 0 <= i <= len(text) - 5:
            to = TEXT[0] + i + 5 + struct.unpack_from('<i', text, i + 1)[0]
            if VMP[0] <= to < VMP[1]:
                found.setdefault(to, []).append((op[0], TEXT[0] + i))
            i = text.find(op, i + 1)
    return found


def resolve(image, targets):
    import unicorn as U
    import unicorn.x86_const as X
    regs = [getattr(X, 'UC_X86_REG_' + r.upper()) for r in REGS]
    uc = U.Uc(U.UC_ARCH_X86, U.UC_MODE_64)
    uc.mem_map(BASE, SIZE)
    uc.mem_write(BASE, image)
    stack = 0x10000000
    uc.mem_map(stack, 0x100000)
    left = [0]

    def block(u, a, size, _):
        if not BASE + VMP[0] <= a < BASE + VMP[1]:
            left[0] = a
            u.emu_stop()
    uc.hook_add(U.UC_HOOK_BLOCK, block)

    def run(target, salt):
        ret = BASE + 0x100000 + salt
        slots = [ret] + [0x2220000000000000 + salt * 0x10001 + k for k in range(1, 32)]
        sp = stack + 0x80000
        uc.mem_write(sp - 0x800, bytes(0x800))
        uc.mem_write(sp, struct.pack('<32Q', *slots))
        before = [0x1110000000000000 + salt * 0x101 + k * 0x10001 for k in range(15)]
        for r, v in zip(regs, before):
            uc.reg_write(r, v)
        uc.reg_write(X.UC_X86_REG_RSP, sp)
        uc.reg_write(X.UC_X86_REG_EFLAGS, 0x202)
        left[0] = 0
        try:
            uc.emu_start(BASE + target, 0, 0, 4000)
        except U.UcError:
            left[0] = uc.reg_read(X.UC_X86_REG_RIP)
        if not DLLS[0] <= left[0] < DLLS[1]:
            return None
        after = [uc.reg_read(r) for r in regs]
        sp2 = uc.reg_read(X.UC_X86_REG_RSP)
        if not sp <= sp2 <= sp + 32:
            return None
        top = struct.unpack('<Q', uc.mem_read(sp2, 8))[0]
        changed = [k for k in range(15) if after[k] != before[k]]
        rest = struct.unpack('<4Q', uc.mem_read(sp2 + 8, 32))
        depth = (sp2 - sp) // 8
        if tuple(slots[depth + 1:depth + 5]) != rest:
            return None
        if depth == 0 and not changed and 0 <= top - ret < 8:
            return 'call', left[0], -1, top - ret
        if depth == 1 and len(changed) == 1 and after[changed[0]] == slots[1] and 0 <= top - ret < 8:
            return 'pcall', left[0], changed[0], top - ret
        if depth == 2 and len(changed) == 1 and after[changed[0]] == slots[1] and top == slots[2]:
            return 'pjmp', left[0], changed[0], 0
        if depth == 1 and not changed and top == slots[1]:
            return 'jmp', left[0], -1, 0
        return None

    out = {}
    for target in sorted(targets):
        a = run(target, 0x10)
        if a and a == run(target, 0x7730):
            out[target] = a
    return out


def exports(path):
    d = Path(path).read_bytes()
    u16 = lambda o: struct.unpack_from('<H', d, o)[0]
    u32 = lambda o: struct.unpack_from('<I', d, o)[0]
    if d[:2] != b'MZ' or u16(u32(0x3c) + 4) != 0x8664:
        return None
    pe = u32(0x3c)
    opt = pe + 24
    er, es = u32(opt + 112), u32(opt + 116)
    if not er:
        return None
    secs = [(u32(o + 12), max(u32(o + 8), u32(o + 16)), u32(o + 20))
            for o in (opt + u16(pe + 20) + 40 * i for i in range(u16(pe + 6)))]
    off = lambda r: next(p + r - v for v, s, p in secs if v <= r < v + s)
    e = off(er)
    ordinal, nf, nn = u32(e + 16), u32(e + 20), u32(e + 24)
    af, an, ao = off(u32(e + 28)), off(u32(e + 32)), off(u32(e + 36))
    names = {}
    for i in range(nn):
        o = off(u32(an + 4 * i))
        names.setdefault(u16(ao + 2 * i), d[o:d.index(b'\0', o)].decode('latin1'))
    table = {}
    for i in range(nf):
        r = u32(af + 4 * i)
        if r and not er <= r < er + es:     # skip forwarders
            table.setdefault(r, names.get(i, f'#{ordinal + i}'))
    return u32(opt + 56), table


def name(addresses, folders):
    dlls = {}
    for folder in folders:
        for path in glob.glob(folder + '/*.dll'):
            try:
                x = exports(path)
            except (StopIteration, struct.error, ValueError):
                continue
            if x and x[1]:
                dlls[path] = x
    low = collections.defaultdict(list)
    for a in addresses:
        low[a & 0xffff].append(a)
    votes = collections.Counter((p, a - r) for p, (_, t) in dlls.items() for r in t for a in low.get(r & 0xffff, ()))
    named, taken, every, loaded = {}, set(), {}, []
    for (path, base), _ in votes.most_common():
        size, table = dlls[path]
        if path in taken:
            continue
        inside = [a for a in addresses if base <= a < base + size]
        if any(a in named for a in inside) or not all(a - base in table for a in inside):
            continue
        # A lone hit is weak evidence unless the DLL is small.
        if len(inside) < 2 and len(table) > 60:
            continue
        taken.add(path)
        dll = os.path.basename(path).lower()
        loaded.append((base, size, dll, path))
        for a in inside:
            named[a] = (dll, table[a - base])
        for r, fn in table.items():
            every[base + r] = (dll, fn)
    return named, every, sorted(loaded)


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    image = Path(sys.argv[1]).read_bytes()
    work = Path(sys.argv[3])
    work.mkdir(parents=True, exist_ok=True)
    stubs = resolve(image, scan(image))
    addresses = sorted({s[1] for s in stubs.values()})
    named, every, loaded = name(addresses, sys.argv[2].split(','))
    index = {a: i for i, a in enumerate(addresses)}
    forms = {'call': 'PC_CALL', 'pcall': 'PC_PCALL', 'pjmp': 'PC_PJMP', 'jmp': 'PC_JMP'}
    lines = ['/* Generated by imports.py. Game-derived, keep private. */',
             'static const PcImport pc_imports[] = {']
    for a in addresses:
        dll, fn = named.get(a, ('?', f'0x{a:x}'))
        lines.append(f'    {{ 0x{a:x}ULL, "{dll}", "{fn}" }},')
    lines += ['};', 'static const PcStub pc_stubs[] = {']
    for t, (form, a, reg, delta) in sorted(stubs.items()):
        lines.append(f'    {{ 0x{GUEST + t:x}ULL, {index[a]}, {forms[form]}, {reg}, {delta} }},')
    lines += ['};', '']
    (work / 'pc_imports.inc').write_text('\n'.join(lines))
    # The protector's embedded library has its own import table, so any export of
    # these DLLs can turn up as a call target.
    with (work / 'pc_exports.inc').open('w') as f:
        f.write('static const PcImport pc_exports[] = {\n')
        f.writelines(f'    {{ 0x{a:x}ULL, "{d}", "{n}" }},\n' for a, (d, n) in sorted(every.items()))
        f.write('};\n')
    # Copies of the DLLs, mapped as data where the capture had them.
    (work / 'dlls').mkdir(exist_ok=True)
    with (work / 'pc_dlls.inc').open('w') as f:
        f.write('static const PcDll pc_dlls[] = {\n')
        for base, size, dll, path in loaded:
            shutil.copyfile(path, work / 'dlls' / dll)
            f.write(f'    {{ 0x{base:x}ULL, 0x{size:x}, "{dll}" }},\n')
        f.write('};\n')
    listing = collections.defaultdict(list)
    for a in addresses:
        dll, fn = named.get(a, ('?', hex(a)))
        listing[dll].append(fn)
    (work / 'imports.json').write_text(json.dumps(listing, indent=1))
    print(len(stubs), 'stubs', dict(collections.Counter(s[0] for s in stubs.values())),
          len(addresses), 'imports', len(addresses) - len(named), 'unnamed',
          [hex(a) for a in addresses if a not in named])


if __name__ == '__main__':
    main()
