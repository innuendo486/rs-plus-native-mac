"""Find in a new version of a program what we know in an old one: functions we replace, strings, slots.

Code is found by the code around it. A window of instructions that is unique in the old image, with the distances to other
places left open, is searched for in the new one. Many places are in the protector's sections, which are different each
time; for those the window is around an instruction that leads there. Every window that is found must give the same answer.
The protector also rewrites each call to Windows, 6 bytes, as its own call of 5 and a junk byte before or after it.
"""
import array
import bisect
import collections
import re
import struct
import sys

from config import UPSTREAM
from datakey import START
import lift
from programs import LOAD, Layout

WINDOWS = 6                     # how many references to one place are tried
PUSHED = dict(enumerate('rax rcx rdx rbx rsp rbp rsi rdi'.split(), 0x50))     # push of a register, one byte
HOMES = (0x140000000, LOAD)     # a pointer in the data may still have the address the exe asks for


def decoder():
    sys.path.insert(0, str(UPSTREAM / 'tools'))
    import x86dec
    if not x86dec.available():
        raise SystemExit('the Capstone library is missing')
    return x86dec


def distance(data, at, size, name, args):
    """Where in this instruction the 4-byte distance to another place is, or None."""
    if (name[0] == 'j' or name == 'call') and '[' not in args:
        return size - 4 if size >= 5 and data[at] in (0xe8, 0xe9, 0x0f) else None
    if m := re.search(r'\[rip ([+-]) (0x[0-9a-f]+|\d+)\]', args):
        v = struct.pack('<i', int(m[1] + m[2], 0))
        p = data[at:at + size].find(v, 1)
        return p if p > 0 else None
    return None


class Old:
    def __init__(self, data, skips):
        at = Layout(data)
        self.data, self.text, self.vmp, self.skips = data, at.text, at.vmp, skips
        self.ends = {a: e for a, (e, _) in lift.Image(data).functions()[0].items()}
        self.starts = sorted(self.ends)
        self.x86 = decoder()

    def references(self, places):
        """{place: [where in .text a 4-byte distance leads there]}"""
        (lo, hi), found = self.text, collections.defaultdict(list)
        for start in range(lo, lo + 4):
            q = array.array('i')
            q.frombytes(self.data[start:start + (hi - start & ~3)])
            first = start + 4
            for i, v in enumerate(q):
                if first + 4 * i + v in places:
                    found[first + 4 * i + v].append(start + 4 * i)
        return found

    def protected(self, at, size):
        """Where a call or jmp goes, if into the protector's sections."""
        if size == 5 and self.data[at] in (0xe8, 0xe9):
            to = at + 5 + struct.unpack_from('<i', self.data, at + 1)[0]
            return to if self.vmp[0] <= to < self.vmp[1] else None

    def code(self, a, end):
        out = []
        while a < end:
            for x in self.x86.decode_insns(self.data[a:end], a, False) or []:
                out.append(x)
                a = x[0] + x[1]
                if (skip := self.skips.get(self.protected(*x[:2]))):
                    a += skip                   # code goes on after a junk byte
                    break
            else:
                break
        return out

    def around(self, at):
        """The instructions of the function that `at` is in, and the number of the one there."""
        a = self.starts[max(bisect.bisect_right(self.starts, at) - 1, 0)]
        code = self.code(a, self.ends[a]) if a <= at < self.ends[a] else []
        return code, next((i for i, x in enumerate(code) if x[0] <= at < x[0] + x[1]), None)

    def pattern(self, code):
        out, before = [], 0
        for at, size, name, args in code:
            to = self.protected(at, size)
            if to in self.skips:                # in the new version the odd byte may be at the other end
                if before == 1 and not self.skips[to]:
                    out[-1] = b'.'
                out.append(b'.{%d}' % (size + self.skips[to]))
            else:
                raw, p = self.data[at:at + size], distance(self.data, at, size, name, args)
                out.append(re.escape(raw) if p is None else re.escape(raw[:p]) + b'.{4}' + re.escape(raw[p + 4:]))
            before = size
        return re.compile(b''.join(out), re.S)

    def windows(self, place, references):
        """(pattern, how far into it, whether a distance is there)"""
        lo, hi = self.text
        ways = [(place, None)] if lo <= place < hi else []
        ways, found = ways + [(p, p) for p in references], 0
        for at, p in ways:
            code, i = self.around(at) if p is not None else (self.code(place, min(self.ends.get(place, place + 400), place + 2000)), 0)
            if i is None or not code or p is not None and distance(self.data, *code[i]) != p - code[i][0]:
                continue                        # these four bytes only look like a distance
            for n in (6, 12, 24, 48, 96):
                part = code[max(i - n, 0) if p is not None else 0:i + n]
                want = self.pattern(part)
                if len(matches(want, self.data, lo, hi)) == 1:
                    found += 1
                    yield want, at - part[0][0], p is not None
                    break
            if found == WINDOWS:
                return


def matches(want, data, lo, hi):
    found = []
    for m in want.finditer(data, lo, hi):
        found.append(m.start())
        if len(found) > 1:
            break
    return found


def code(old, new, places, skips):
    """{place in old: (place in new or None, windows that agree, windows tried)}
    skips: {what the protector put in place of a call to Windows: 1 if a junk byte follows}, in old.
    For a place that is one of those, the last of the three is instead the name of the register that the byte before the
    call saves in the new version, or None if the odd byte comes after the call."""
    was, now, out = Old(old, skips), Layout(new), {}
    (lo, hi), vmp = now.text, now.vmp
    references = was.references(set(places))
    # A function that is only a jump into the protector is found first, by what leads to it.
    jumps = {q: [p for p in references[q] if p - 1 in was.ends and old[p - 1] == 0xe9] for q in places}
    first = {p - 1 for ps in jumps.values() for p in ps} - set(places)
    more = was.references(first) if first else {}

    def find(place, refs):
        said, tried, saves = collections.Counter(), 0, set()
        for want, into, leads in was.windows(place, refs):
            tried += 1
            there = matches(want, new, lo, hi)
            if len(there) != 1:
                continue
            p = there[0] + into
            if leads and was.vmp[0] <= place < was.vmp[1]:
                here = p
                p = next((q for q in (p, p - 1, p + 1) if new[q - 1] in (0xe8, 0xe9) and vmp[0] <= follow(new, q) < vmp[1]), None)
                if p is None:
                    continue
                before = p - here + (not skips.get(place, 1))
                saves.add(PUSHED.get(new[p - 2], '?') if before else None)
            said[follow(new, p) if leads else p] += 1
        if len(said) != 1 or place in skips and (len(saves) != 1 or '?' in saves):
            return None, 0, tried
        return next(iter(said)), said.total(), saves.pop() if place in skips else tried
    for place in places:
        out[place] = find(place, references[place])
        for p in jumps[place]:
            if out[place][0] is None:
                at, agree, tried = find(p - 1, more.get(p - 1, []))
                if at is not None and new[at] == 0xe9 and vmp[0] <= follow(new, at + 1) < vmp[1]:
                    out[place] = follow(new, at + 1), agree, tried
    return out


def follow(data, p):
    return p + 4 + struct.unpack_from('<i', data, p)[0]


def data(old, new, slots):
    """The same for 8-byte slots in the data sections, by the numbers around them."""
    out = {}
    sections = Layout(old).named('.rdata', '.data'), Layout(new).named('.rdata', '.data')

    def number(at):
        v = struct.unpack_from('<Q', old, at)[0]
        return b'.{8}' if any(h <= v < h + len(old) for h in HOMES) else re.escape(old[at:at + 8])
    for slot in slots:
        out[slot] = None
        if not any(lo <= slot < hi for lo, hi in sections[0]):
            continue
        for n in (2, 4, 8, 16, 32, 64):
            want = re.compile(b''.join(b'.{8}' if i == 0 else number(slot + 8 * i) for i in range(-n, n + 1)), re.S)
            if sum(len(matches(want, old, *s)) for s in sections[0]) == 1:
                there = [m for s in sections[1] for m in matches(want, new, *s)]
                if len(there) == 1:
                    out[slot] = there[0] + 8 * n
                break
    return out


def scrambled(image, text):
    """Where the protector keeps this text, scrambled with a seed we do not know (datakey.py). Returns stored[0]'s place."""
    lo, hi = Layout(image).vmp
    part, n, found = image[lo:hi], len(text), []
    a, b = text[0], text[1]
    for i in range(START, len(part) - n):
        # The low byte of the turned seed gains one bit with each step along the text.
        if (part[i + 1] ^ b) - START - 1 >> 1 & 0x7f == (part[i] ^ a) - START & 0x7f:
            bits = mask = 0
            for j, ch in enumerate(text, START):
                low = (part[i + j - START] ^ ch) - j & 0xff
                for k in range(8):
                    at, v = (k - j) % 32, low >> k & 1
                    if mask >> at & 1 and bits >> at & 1 != v:
                        break
                    bits |= v << at
                    mask |= 1 << at
                else:
                    continue
                break
            else:
                found.append(lo + i - START)
    return found[0] if len(found) == 1 else None
