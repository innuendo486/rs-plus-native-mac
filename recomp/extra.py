"""Stage 1b of the PC native build: lift functions the first lift did not find.

Most are small leaf functions (no .pdata record) that the game reaches only through
a pointer: a vtable slot, a callback table, or `lea reg, [rip+x]`. Without a lifted
body they run in the emulator. The roots come from the image itself, plus
WORK/extra-roots.txt (one hex address per line) for any that a run showed to be
missing. Results go to WORK/extra; the lifted input directory is only read.
"""
import array
import bisect
import concurrent.futures
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

import shards

HERE = Path(__file__).resolve().parent
from return_sites import rewrite as return_checks  # noqa: E402

DATA_END = 0x7004e60000 + 0x400000
SHARDS = 4
SEEN = {0x70023d4280}    # reached at run time; nothing in the image points at them
LEA = re.compile(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d](?=(....))', re.S)


def find_roots(image, base, windows, lifted, seen):
    """Aligned .text addresses that something points at and no lifted function starts at."""
    lo, hi = shards.TEXT
    q = array.array('Q')
    data = image[hi - base:min(DATA_END - base, len(image))]
    q.frombytes(data[:len(data) & ~7])
    found = {v for v in q if lo <= v < hi}
    found |= {v - windows + base for v in q if lo <= v - windows + base < hi}   # not rebased yet
    text = image[lo - base:hi - base]
    for m in LEA.finditer(text):
        found.add(lo + m.end() + 4 + int.from_bytes(m[1], 'little', signed=True))
    found |= seen
    return sorted(a for a in found if lo <= a < hi and a % 16 == 0 and a not in lifted)


def ranges(roots, lifted):
    """Decode windows: from each root to the next lifted function, at most 64 KB."""
    starts, out = sorted(lifted), []
    for a in roots:
        i = bisect.bisect_right(starts, a)
        end = min(starts[i] if i < len(starts) else shards.TEXT[1], a + 0x10000)
        if out and a < out[-1][1]:
            out[-1][1] = max(out[-1][1], end)
        else:
            out.append([a, end])
    return out


def lift(upstream, source, work):
    """Writes WORK/extra/extraN.c and entries.json. Returns {address: span end or 0}."""
    out = work / 'extra'
    out.mkdir(parents=True, exist_ok=True)
    layout = source / 'prep/layout.json'
    m = json.loads(layout.read_text())['modules'][0]
    image_path = source / 'prep/unpacked.exe.img'
    seen_file = work / 'extra-roots.txt'
    seen_text = seen_file.read_text() if seen_file.exists() else ''
    key = hashlib.sha256()
    for part in (Path(__file__).read_bytes(), (HERE / 'shards.py').read_bytes(), seen_text.encode(),
                 (upstream / 'tools/lift64.py').read_bytes(), repr(image_path.stat().st_mtime_ns).encode()):
        key.update(hashlib.sha256(part).digest())
    table = out / 'entries.json'
    if table.exists():
        old = json.loads(table.read_text())
        if old['key'] == key.hexdigest():
            return {int(a): end for a, end in old['entries']}
    sys.path.insert(0, str(upstream / 'tools'))
    import lift64
    lifted = shards.entries(source)
    image = image_path.read_bytes()
    roots = find_roots(image, m['map_addr'], m['map_addr'] - m['vma_delta'], lifted,
                       SEEN | {int(x, 16) for x in seen_text.split()})
    funcs = lift64.disassemble_module(m['elf_path'], m['base'], roots, is_pe=True, vma_delta=m['vma_delta'],
                                      image_path=str(image_path), map_addr=m['map_addr'],
                                      exec_ranges=ranges(roots, lifted))
    eh, setjmps = set(m['eh_funcs']), {f.addr for f in funcs if lift64._is_msvc_setjmp(f)}
    bodies, rows, dropped = [], [], 0
    for f in sorted(funcs, key=lambda f: f.addr):
        if f.addr in lifted or not f.insns or f.insns[0].addr != f.addr:
            continue
        bad = []
        body = lift64.emit_function_c(f, bad, setjmps, eh_funcs=eh)
        if bad:             # an instruction the lifter does not know: leave it to the fallback
            dropped += 1
            continue
        bodies.append(body)
        rows.append([f.addr, f.insns[-1].next_addr if lift64._func_has_ind_jmp(f) else 0])
    head = '#include "runtime64.h"\n#include <stdio.h>\n#include <stdlib.h>\n#include <math.h>\n'
    for n in range(SHARDS):
        text, _ = return_checks((head + '\n'.join(bodies[n::SHARDS]) + '\n').encode())
        (out / f'extra{n}.c').write_bytes(shards.rewrite(text)[0])
    table.write_text(json.dumps({'key': key.hexdigest(), 'entries': rows}))
    print(f'extra: {len(roots)} roots, {len(rows)} functions lifted, {dropped} left to the fallback')
    return dict(rows)


def build(work, opt):
    out, runtime = work / 'extra', work / 'runtime'
    abi = b''.join((runtime / n).read_bytes() for n in ('cpu64.h', 'runtime64.h')) + opt.encode()

    def one(n):
        src = out / f'extra{n}.c'
        obj, stamp = src.with_suffix('.o'), src.with_suffix('.key')
        key = hashlib.sha256(abi + src.read_bytes()).hexdigest()
        if not (obj.exists() and stamp.exists() and stamp.read_text() == key):
            subprocess.run(['clang', '-arch', 'arm64', opt, '-std=gnu11', '-w', '-fno-strict-aliasing', '-fwrapv',
                            '-I', runtime, '-c', src, '-o', obj], check=True)
            stamp.write_text(key)
        return obj
    with concurrent.futures.ThreadPoolExecutor(SHARDS) as pool:
        return list(pool.map(one, range(SHARDS)))
