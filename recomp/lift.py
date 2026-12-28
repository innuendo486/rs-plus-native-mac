"""Turn the game's own code (.text of the unpacked image) into C, in one step.

Function starts come from the image: its exception table, the pointers in its data, and the
calls, jumps and address loads in the code itself. The code is cut into slices at function
starts, and a slice is made again when another one jumps to an address in it that has no
function yet. Writes WORK/code/lifted/partNNNN.c, with a .json that lists its entries.
"""
import array
import bisect
import collections
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys

from config import UPSTREAM
from programs import BASE, PROGRAMS
from return_sites import rewrite as return_checks

HERE = Path(__file__).resolve().parent
SLICE = 0x20000
HEAD = '#include "runtime64.h"\n#include <stdio.h>\n#include <stdlib.h>\n#include <math.h>\n'
PADDING = re.compile(rb'\xcc*')
CALL = re.compile(r'\tcall\t0x([0-9a-f]+)$', re.M)
TABLE = re.compile(r'\[r\w+ \+ r\w+(?:\*[1248])? \+ (0x[0-9a-f]+)\]')
TRAP = re.compile(r'(trap int3 at 0x[0-9a-f]+\\n"\);) .*')
LEA = re.compile(r'^([0-9a-f]+)\t(\d+)\tlea\t\w+, \[rip ([+-]) (0x[0-9a-f]+|\d+)\]$', re.M)


class Image:
    """What the headers of the mapped image say about its code."""

    def __init__(self, data):
        self.data = data
        pe = self.u32(0x3c)
        self.sections = {}
        at = pe + 24 + struct.unpack_from('<H', data, pe + 20)[0]
        for i in range(struct.unpack_from('<H', data, pe + 6)[0]):
            name, size, rva = struct.unpack_from('<8sII', data, at + 40 * i)
            self.sections[name.rstrip(b'\0').decode('latin1')] = (rva, rva + size)
        self.home = struct.unpack_from('<Q', data, pe + 48)[0]
        self.dirs = [struct.unpack_from('<II', data, pe + 136 + 8 * i) for i in range(16)]
        self.entry = self.u32(pe + 40)

    def u32(self, at):
        return struct.unpack_from('<I', self.data, at)[0]

    def functions(self):
        """{start: (end, has an exception handler)}, and the handlers, from the exception table."""
        found, handlers, start = {}, set(), None
        rva, size = self.dirs[3]
        for a, b, unwind in struct.iter_unpack('<III', self.data[rva:rva + size // 12 * 12]):
            if not a or b <= a or unwind + 4 > len(self.data):
                continue
            flags = self.data[unwind] >> 3
            if flags & 4:           # a later part of a function
                if start is not None and found[start][0] == a:
                    found[start] = (b, found[start][1])
                continue
            found[a], start = (b, bool(flags & 3)), a
            if flags & 3:
                handlers.add(self.u32(unwind + 4 + ((self.data[unwind + 2] + 1) & ~1) * 2))
        return found, handlers

    def exports(self):
        """[(name, address)] of the export table, less what the protector scrambled."""
        at, d = self.dirs[0][0], self.data
        count, functions, names, order = struct.unpack_from('<4I', d, at + 24)
        found = []
        for i in range(count):
            at, slot = self.u32(names + 4 * i), struct.unpack_from('<H', d, order + 2 * i)[0]
            if at < len(d) and (name := re.match(rb'[!-~]+(?=\0)', d[at:at + 512])) and b'"' not in name[0] and b'\\' not in name[0]:
                found.append((name[0].decode(), self.u32(functions + 4 * slot)))
        return found

    def thread_data(self):
        """(address, size) of the initial thread-local data, and the callbacks for new threads."""
        def here(v):    # some pointers carry the address the exe asks for, others the one it was unpacked at
            return next(v - b for b in (self.home, 0x140000000, BASE) if 0 <= v - b < len(self.data))
        start, end, _, at = struct.unpack_from('<4Q', self.data, self.dirs[9][0])
        calls, at = [], at and here(at)
        while at and (v := struct.unpack_from('<Q', self.data, at)[0]):
            calls.append(here(v))
            at += 8
        return here(start), end - start, calls

    def pointers(self):
        """Every aligned pointer into .text in the data sections. The protector removed the relocation table."""
        lo, hi = self.sections['.text']
        for name in ('.rdata', '.data', '_RDATA', '.rodata'):
            a, b = self.sections.get(name, (0, 0))
            q = array.array('Q')
            q.frombytes(self.data[a:a + (b - a & ~7)])
            for home in (self.home, BASE):
                yield from (v - home for v in q if lo <= v - home < hi)


_JOB = {}


def set_job(image, eh, ends, leaves=frozenset()):
    sys.path.insert(0, str(UPSTREAM / 'tools'))
    import lift64
    import x86dec
    if not x86dec.available():
        raise SystemExit('the Capstone library is missing')
    _JOB.update(path=image, data=Path(image).read_bytes(), eh=eh, ends=ends, leaves=leaves, listed=sorted(ends), lift64=lift64, x86dec=x86dec)


def scan(ranges):
    """Addresses that these functions call or load. Reading more would take data for code."""
    called, loaded = collections.Counter(), set()
    for lo, hi in ranges:
        text = _JOB['x86dec'].decode_raw(_JOB['data'][lo - BASE:hi - BASE], lo, False)
        called.update(int(a, 16) for a in CALL.findall(text))
        loaded |= {int(a, 16) + int(n) + (int(d, 0) if s == '+' else -int(d, 0)) for a, n, s, d in LEA.findall(text)}
    return called, loaded


def branch(ins):
    """The fixed address that an instruction may go to, or None."""
    if ins.ops and (ins.mnemonic[0] == 'j' or ins.mnemonic[:4] in ('call', 'loop')):
        return _JOB['lift64'].parse_imm(ins.ops[0])


def load(ins):
    """The address that `lea reg, [rip + n]` loads, or None."""
    m = ins.mnemonic == 'lea' and re.fullmatch(r'\[rip ([+-]) (0x[0-9a-f]+|\d+)\]', ins.ops[1])
    return ins.next_addr + int(m[1] + m[2], 0) if m else None


def listed_at(a):
    """Whether a lies inside a listed function."""
    k = bisect.bisect_right(_JOB['listed'], a) - 1
    return k >= 0 and _JOB['listed'][k] < a < _JOB['ends'][_JOB['listed'][k]]


def tables(f):
    """The numbers of a switch, which stand after the code that reads them: [rax + rcx*4 + place in the image]."""
    return [a for i in f.insns for op in i.ops for n in TABLE.findall(op) if (a := BASE + int(n, 16)) > i.addr and a < f.addr + 0x100000]


def cases(f):
    """Where the function's switches go: (every case, the first table). f may be only the rest of a listed function,
    from some place in its middle; then some cases can lie before it."""
    ends = sorted(tables(f))
    if not ends:
        return set(), None
    first, found = f.addr, set()
    if listed_at(f.addr):
        first = _JOB['listed'][bisect.bisect_right(_JOB['listed'], f.addr) - 1]
    for a, z in zip(ends, [*ends[1:], ends[-1] + 0x1000]):
        while a < z and first <= (to := BASE + int.from_bytes(_JOB['data'][a - BASE:a - BASE + 4], 'little')) < ends[0]:
            found.add(to)
            a += 4
    return found, ends[0]


def by_cases(f, anyway):
    """The function's instructions when it has a switch: each case is read from its own start, since a call that
    never comes back can have junk behind it that would run into the next one. None if there is no such table, or (unless anyway) every case was seen."""
    starts, end = cases(f)
    starts = {a for a in starts if a >= f.addr}
    if not starts or f.addr in _JOB['eh'] or not _JOB['lift64']._func_has_ind_jmp(f):
        return None
    if not anyway and starts <= {i.addr for i in f.insns}:
        return None
    kept = {}
    for at in [f.addr, *sorted(starts)]:
        if at in kept:
            continue
        piece = _JOB['lift64'].disassemble_module(_JOB['path'], BASE, [at], is_pe=True, image_path=_JOB['path'], map_addr=BASE, exec_ranges=[[at, end]])
        here = {i.addr: i for i in piece[0].insns} if piece else {}
        todo = [at]
        while todo:
            ins = here.get(todo.pop())
            if ins is None or ins.addr in kept:
                continue
            kept[ins.addr] = ins
            if ins.mnemonic != 'call' and branch(ins) in here:
                todo.append(branch(ins))
            if ins.mnemonic not in ('ret', 'jmp', 'int3', 'ud2') and branch(ins) not in _JOB['leaves']:
                todo.append(ins.next_addr)
    return [kept[a] for a in sorted(kept)]


def reached(f):
    """The function's instructions that can run, as far as fixed jumps show."""
    if _JOB['lift64']._func_has_ind_jmp(f) or f.addr in _JOB['eh']:
        end = min([_JOB['ends'].get(f.addr, f.insns[-1].next_addr), *tables(f)])
        return [i for i in f.insns if i.addr < end]
    at = {ins.addr: k for k, ins in enumerate(f.insns)}
    todo, seen = [0], set()
    while todo:
        k = todo.pop()
        if k in seen or k >= len(f.insns):
            continue
        seen.add(k)
        ins = f.insns[k]
        if ins.mnemonic != 'call' and branch(ins) in at:
            todo.append(at[branch(ins)])
        if ins.mnemonic not in ('ret', 'jmp', 'int3', 'ud2') and branch(ins) not in _JOB['leaves']:
            todo.append(k + 1)
    return [f.insns[k] for k in sorted(seen)]


def inside(start, a):
    """Whether a lies in the middle of an instruction of the code that starts at start."""
    text = _JOB['x86dec'].decode_raw(_JOB['data'][start - BASE:a - BASE + 16], start, False)
    for line in text.splitlines():
        at, size = line.split('\t')[:2]
        if int(at, 16) + int(size) > a:
            return int(at, 16) < a
    return False


def gaps(lo, hi, known):
    """Between the listed functions of [lo, hi): where functions start, and the known addresses that are inside one.
    A start is known, or it follows padding. The number 0.1 has padding's byte in it too, and a table read as code
    gives false addresses, so a place inside an instruction of the function before never cuts that one."""
    data, listed, at = _JOB['data'], _JOB['listed'], lo
    starts, odd = [], set()
    for k in range(bisect.bisect_left(listed, lo), bisect.bisect_left(listed, hi) + 1):
        end = listed[k] if k < len(listed) and listed[k] < hi else hi
        sure = set(known[bisect.bisect_left(known, at):bisect.bisect_left(known, end)])
        before = None
        for a in sorted({*sure, *range((at + 15) & ~15, end, 16)}):
            if a not in sure and (data[a - BASE - 1] != 0xcc or data[a - BASE] in (0xcc, 0)):
                continue
            if before and inside(before, a):
                odd |= {a} & sure
                continue
            starts.append(a)
            before = a
        at = max(at, _JOB['ends'].get(end, end))
    return starts, odd


def lift(task):
    """Returns the slice's text, its entries, the addresses its functions leave to (sure ones, all), and how many failed."""
    (lo, hi), roots = task
    l64, ends, listed = _JOB['lift64'], _JOB['ends'], _JOB['listed']
    here = listed[bisect.bisect_left(listed, lo):bisect.bisect_left(listed, hi)]
    # Listed functions are surely code, and stay whole. What lies between them may be data, so it is read on
    # its own, each piece up to the next known start: a false start there cannot harm anything else.
    within = set(here)
    between, odd = gaps(lo, hi, roots)
    stops = sorted(set(between) | set(here) | {hi})
    def padded(a):      # with the padding: a call that never returns may come last
        return PADDING.match(_JOB['data'], ends[a] - BASE).end() + BASE
    parts = [(within, [[a, padded(a)] for a in here]),
             (between, [[a, stops[bisect.bisect_right(stops, a)]] for a in between])]
    bodies, rows, left, rest, dropped = [], [], set(), odd, 0
    for starts, ranges in parts:
        funcs = l64.disassemble_module(_JOB['path'], BASE, sorted(starts), is_pe=True, image_path=_JOB['path'], map_addr=BASE,
                                       exec_ranges=ranges) if ranges else []
        for f in funcs:
            if not f.insns or f.insns[0].addr != f.addr:
                continue
            body, row, to = convert(f)
            if not body:
                dropped += 1
                continue
            bodies.append(body)
            rows.append(row)
            rest |= to
            if starts is between:       # may still be data: believe only what looks like a start
                to = {a for a in to if a % 16 == 0 and not listed_at(a)}
            left |= to
    text, _ = return_checks((HEAD + '\n'.join(bodies) + '\n').encode())
    return text, rows, left, rest, dropped


def convert(f):
    """One function: its C (None if it has an unknown instruction), its table row, the addresses it leaves to."""
    l64, bad = _JOB['lift64'], []
    f.insns = by_cases(f, False) or f.insns
    # setjmp gets no special treatment: it and longjmp run as converted, and pc_resume continues at the call.
    body = l64.emit_function_c(f, bad, eh_funcs=_JOB['eh'])
    if bad:
        f.insns, bad = by_cases(f, True) or reached(f), []         # what is between and after may be data
        body = l64.emit_function_c(f, bad, eh_funcs=_JOB['eh'])
    if bad:
        return None, None, set()
    own, run = {ins.addr for ins in f.insns}, reached(f)
    to = ({branch(ins) for ins in run} | {a for a in map(load, run) if a and not listed_at(a)} | cases(f)[0]) - own - {None}
    if run[-1] is f.insns[-1] and run[-1].mnemonic not in ('ret', 'jmp', 'int3', 'ud2') and branch(run[-1]) not in _JOB['leaves']:
        to.add(run[-1].next_addr)
    row = [f.addr, f.insns[-1].next_addr if l64._func_has_ind_jmp(f) else 0, 0]
    return TRAP.sub(r'\1 abort();', body), row, to         # padding: nothing should get there


def alone(a):
    """An address in the middle of a function that other code goes to: the rest of it, as one more function."""
    listed, ends = _JOB['listed'], _JOB['ends']
    k = bisect.bisect_right(listed, a) - 1
    end = ends[listed[k]] if listed_at(a) else listed[k + 1] if k + 1 < len(listed) else a + 0x1000
    funcs = _JOB['lift64'].disassemble_module(_JOB['path'], BASE, [a], is_pe=True, image_path=_JOB['path'], map_addr=BASE,
                                              exec_ranges=[[a, min(end, a + 0x10000)]])
    if not funcs or funcs[0].addr != a:
        return None, None, set()
    f = funcs[0]
    f.insns = reached(f)
    return convert(f)


def slices(lo, hi, starts):
    """Cut [lo, hi) at function starts, about SLICE bytes each."""
    cuts, starts = [lo], sorted(a for a in starts if lo < a < hi)
    while cuts[-1] < hi:
        i = bisect.bisect_left(starts, cuts[-1] + SLICE)
        cuts.append(starts[i] if i < len(starts) else hi)
    return list(zip(cuts, cuts[1:]))


def run(image_path, out, jobs=None, log=print, leaves=(), seen=(), entered=(), progress=lambda done, of: None):
    """progress: called for each slice of the first round, which takes most of the time.
    seen: offsets of functions that nothing in the image points at.
    entered: addresses in the middle of functions where code surely goes on after a call.
    leaves: addresses outside .text that a call never comes back from (import stubs that stand for a jmp)."""
    leaves = frozenset(leaves)
    data = Path(image_path).read_bytes()
    key = hashlib.sha256(data + repr((sorted(leaves), sorted(seen), sorted(entered))).encode() + b''.join(p.read_bytes() for p in (
        Path(__file__), HERE / 'return_sites.py', UPSTREAM / 'tools/lift64.py', UPSTREAM / 'tools/x86dec.c'))).hexdigest()
    stamp = out / 'lift.key'
    if stamp.exists() and stamp.read_text() == key:
        return
    stamp.unlink(missing_ok=True)
    img = Image(data)
    lo, hi = (BASE + x for x in img.sections['.text'])
    hi = (hi + 0xfff) & ~0xfff
    table, handlers = img.functions()
    known = {BASE + a for a in table} | {BASE + a for a in handlers} | {BASE + a for a in img.pointers()} | {BASE + img.entry}
    known = {a for a in known | {BASE + a for a in seen} if lo <= a < hi}
    eh = {BASE + a for a, (_, e) in table.items() if e}
    ends = {BASE + a: BASE + b for a, (b, _) in table.items()}
    spans = slices(lo, hi, (BASE + a for a in table))
    starts = [a for a, _ in spans]
    with concurrent.futures.ProcessPoolExecutor(jobs or os.cpu_count(), initializer=set_job, initargs=(str(image_path), eh, ends, leaves)) as pool:
        calls = collections.Counter()
        inside = [[] for _ in spans]
        for a, b in sorted(ends.items()):
            if lo <= a < hi:
                inside[bisect.bisect_right(starts, a) - 1].append((a, b))
        for called, loaded in pool.map(scan, inside):
            calls.update(called)
            known |= {a for a in loaded if lo <= a < hi and a % 16 == 0}
        known |= {a for a, n in calls.items() if lo <= a < hi and (a % 16 == 0 or n > 1)}
        log(f'lift: {len(spans)} slices, {len(known)} addresses to start from')
        done, todo = {}, range(len(spans))
        roots = [set() for _ in spans]
        set_job(str(image_path), eh, ends, leaves)
        middle = {a for a in known if listed_at(a)}         # inside a listed function: a copy of the rest of it, see alone()
        for a in known - middle:
            roots[bisect.bisect_right(starts, a) - 1].add(a)
        middle |= set(entered)
        while todo:
            first = not done
            for i, r in zip(todo, pool.map(lift, [(spans[i], sorted(roots[i])) for i in todo])):
                done[i] = r
                if first:
                    progress(len(done), len(spans))
            entries = {row[0] for r in done.values() for row in r[1]}
            again = set()
            for r in done.values():
                for a in r[2]:
                    i = bisect.bisect_right(starts, a) - 1
                    if a % 16 or listed_at(a):
                        middle.add(a)
                    elif lo <= a < hi and a not in entries and a not in roots[i]:
                        roots[i].add(a)
                        again.add(i)
            todo = sorted(again)
            log(f'lift: {len(entries)} functions; {len(todo)} slices to make again')
        tried, more = set(), []
        while True:
            wanted = middle | {a for r in done.values() for a in r[3]} | {a for _, _, to in more for a in to}
            wanted = sorted(a for a in wanted if lo <= a < hi and a not in entries and a not in tried)
            if not wanted:
                break
            tried |= set(wanted)
            new = [r for r in pool.map(alone, wanted, chunksize=16) if r[0]]
            more += new
            entries |= {row[0] for _, row, _ in new}
        more.sort(key=lambda r: r[1][0])
        log(f'lift: {len(more)} of {len(tried)} other addresses that code goes to')
        text, _ = return_checks((HEAD + '\n'.join(r[0] for r in more) + '\n').encode())
        done[len(spans)] = text, [r[1] for r in more], set(), set(), len(tried) - len(more)
        spans.append((lo, hi))
    folder = out / 'lifted'
    folder.mkdir(parents=True, exist_ok=True)
    for old in folder.glob('part*'):
        if int(old.stem[4:8]) >= len(spans):
            old.unlink()
    for i, (text, rows, _, _, _) in done.items():
        c = folder / f'part{i:04d}.c'
        if not c.exists() or c.read_bytes() != text:
            c.write_bytes(text)
        c.with_suffix('.json').write_text(json.dumps({'index': i, 'start': spans[i][0], 'end': spans[i][1], 'entries': rows}))
    log(f'lift: {sum(r[4] for r in done.values())} functions have an instruction the converter does not know')
    stamp.write_text(key)


if __name__ == '__main__':
    run(Path(sys.argv[1]), Path(sys.argv[2]), seen=PROGRAMS['game'].seen)
