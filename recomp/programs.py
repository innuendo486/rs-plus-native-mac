"""The programs this project converts, and what must be known about each version of them beforehand.

Everything else is read from the program's own headers or searched for in it. What cannot be is in versions/*.json, one file
for each version of the game, made by newversion.py from the version before. Offsets are from the image's start:

  sha256          of the packed exe
  places          what native/ replaces or reads, by the names in native/pc_tables.h
  not_addresses   two numbers side by side, such as 1 and 100.0, that look like an address; without it unpack.py decides by rule
  seen            functions reached at run time that nothing in the image points at
  table, crib     the table of Windows functions, and one name in it that gives the seed; without them imports.py searches
  by_hand         calls to functions of the protector's own that stand in for these Windows functions, and the
                  register that the byte before the call saves; null if the odd byte comes after the call
  key, iv         where the scrambled key of the data archive is, and its length (datakey.py)
  stubs           how many calls to Windows were found, to notice when that goes wrong
"""
import hashlib
import json
from pathlib import Path
import re
import struct

BASE = 0x7000000000             # where the converted code expects the image
LOAD = 0x7ff79ade0000           # the Windows address it is unpacked for; its data points there
FILES = {'game': 'Rocksmith+.exe', 'workshop': 'RSWorkshop/RSWorkshop.exe'}     # the Workshop is the editor for arrangements


class Program:
    def __init__(self, name, sha256, version='', steam_manifest='', **known):
        def number(x):
            return int(x, 16)
        self.name, self.file, self.sha256 = name, FILES[name], sha256
        self.exe = self.file.rpartition('/')[2]
        self.version, self.steam_manifest = version, steam_manifest
        self.places = {k: number(a) for k, a in known.get('places', {}).items()}
        listed = known.get('not_addresses')
        self.not_addresses = None if listed is None else set(map(number, listed))
        self.seen = set(map(number, known.get('seen', ())))
        table, crib = known.get('table'), known.get('crib')
        self.table = table and (tuple(map(number, table)), number(crib[0]), crib[1].encode() + b'\0')
        self.by_hand = {number(a): tuple(x) for a, x in known.get('by_hand', {}).items()}
        self.key, self.iv = ((number(x[0]), x[1]) if (x := known.get(k)) else None for k in ('key', 'iv'))
        self.least_stubs = known.get('stubs', 1) * 97 // 100
        # Two imports the protector left as plain pointers. Any address will do that nothing else has:
        # native/pc_dispatch.inc puts our function there.
        self.plain_imports = {self.places[k]: 0x7ffd00000000 + 16 * i for i, k in enumerate(('SEND_MESSAGE_A', 'SEND_MESSAGE_W')) if k in self.places}


def read(path):
    v = json.loads(path.read_text())
    return {n: Program(n, version=v['version'], steam_manifest=v['steam_manifest'], **v[n]) for n in FILES if n in v}


VERSIONS = sorted(map(read, (Path(__file__).parent / 'versions').glob('*.json')), key=lambda v: [int(x) for x in re.findall(r'\d+', v['game'].version)])
GAME, WORKSHOP = (VERSIONS[-1][n] for n in ('game', 'workshop'))        # of the newest version we know
PROGRAMS = {p.name: p for p in (GAME, WORKSHOP)}


def of(name, path):
    """The program that this file is."""
    with open(path, 'rb') as f:
        is_ = hashlib.file_digest(f, 'sha256').hexdigest()
    found = next((v[name] for v in VERSIONS if name in v and v[name].sha256 == is_), None)
    if not found:
        raise SystemExit(f'{Path(path).name} is not of a version this project supports ({", ".join(v["game"].version for v in VERSIONS)})')
    return found


class Layout:
    """Where things are in an image, from its headers. Offsets from its start."""

    def __init__(self, image):
        pe = struct.unpack_from('<I', image, 0x3c)[0]
        count, optional = struct.unpack_from('<H', image, pe + 6)[0], struct.unpack_from('<H', image, pe + 20)[0]
        self.size = struct.unpack_from('<I', image, pe + 80)[0] + 0x3fff & ~0x3fff
        self.sections = []
        for i in range(count):
            name, size, rva = struct.unpack_from('<8sII', image, pe + 24 + optional + 40 * i)
            self.sections.append((name.rstrip(b'\0').decode('latin1'), rva, rva + size))
        whole = {n: (a, b + 0xfff & ~0xfff) for n, a, b in self.sections}
        self.text = next((a, b) for n, a, b in self.sections if n == '.text')
        self.data = whole['.text'][1]                           # data sections begin
        vmp = [ab for n, ab in whole.items() if n.startswith('.vmp')]
        self.vmp = min(a for a, _ in vmp), max(b for _, b in vmp)

    def named(self, *names):
        return [(a, b) for n, a, b in self.sections if n in names]


def start_up(image, text):
    """The C runtime's start: sub rsp, 28; call A; add rsp, 28; jmp B, where A makes the security cookie."""
    found = set()
    for m in re.finditer(rb'\x48\x83\xec\x28\xe8(....)\x48\x83\xc4\x28\xe9(....)', image[text[0]:text[1]], re.S):
        first = text[0] + m.start() + 9 + struct.unpack('<i', m[1])[0]
        then = text[0] + m.end() + struct.unpack('<i', m[2])[0]
        if text[0] <= first < text[1] and bytes.fromhex('32a2df2d992b0000') in image[first:first + 0x40]:
            found.add(then)
    if len(found) != 1:
        raise ValueError(f'the C runtime start was not found ({len(found)} candidates)')
    return found.pop()


def layout(program, image):
    """The first fields of the library's PcLibrary (native/pc_tables.h)."""
    at = Layout(image)
    places = ', '.join(f'[PC_{k}] = {BASE + a:#x}ULL' for k, a in program.places.items())
    return (f'    .places = {{ {places} }},\n'
            f'    .exe = "{program.exe}", .size = {at.size:#x}ULL, .data = {BASE + at.data:#x}ULL,\n'
            f'    .vmp_lo = {BASE + at.vmp[0]:#x}ULL, .vmp_hi = {BASE + at.vmp[1]:#x}ULL, .start = {BASE + start_up(image, at.text):#x}ULL,\n')
