"""Turn a packed program (programs.py) into the memory image the build starts from.

VMProtect packed every section with plain LZMA. One table in the file lists the streams:
the coder settings first, then a source and a target address for each section. Nothing of
the game or the protector is run.

The list of addresses to adjust for the load address is encrypted, so they are found by
value: an aligned word in .rdata or .data that points into the image. Checked against a
memory dump of the game, that finds all 1,181,490 and wrongly takes 13, which versions/
lists with four more in the protector's sections. Those sections hold other values that only
the protector's loader fills in; we never run it. For a program with no list, by_rule() decides.

usage: unpack.py [game|workshop] PROGRAM.exe OUTPUT
"""
import array
import lzma
from pathlib import Path
import struct
import sys

from programs import LOAD, PROGRAMS, Layout, of

PREFERRED = 0x140000000
UNUSED = {'.vmp0', '.vmp1'}         # the protector's own; the game's image never had them adjusted


def sections(exe):
    pe = struct.unpack_from('<I', exe, 0x3c)[0]
    count, optional = struct.unpack_from('<H', exe, pe + 6)[0], struct.unpack_from('<H', exe, pe + 20)[0]
    for i in range(count):
        at = pe + 24 + optional + 40 * i
        size, rva, raw, offset = struct.unpack_from('<IIII', exe, at + 8)
        yield exe[at:at + 8].rstrip(b'\0').decode('latin1'), rva, size, raw, offset


def streams(image, table):
    """The packed sections: (coder settings, [(source, target), ...])."""
    lo, hi = next((rva, rva + raw) for _, rva, _, raw, _ in table if raw)
    empty = {rva for _, rva, _, raw, _ in table if not raw}
    first = struct.pack('<I', min(empty))
    at = image.find(first, lo, hi)
    while at >= 0:
        settings, length, source = struct.unpack_from('<III', image, at - 12)
        if length == 5 and lo <= settings < hi and lo <= source < hi:
            out = []
            while len(out) < len(empty):
                source, target = struct.unpack_from('<II', image, at - 4 + 8 * len(out))
                if not lo <= source < hi or target not in empty:
                    break
                out.append((source, target))
            if len(out) == len(empty):
                return image[settings:settings + 5], out, hi
        at = image.find(first, at + 1, hi)
    raise SystemExit('unpack: no table of packed sections in this file')


def by_rule(image, words):
    """The slots of {slot: target} that hold two numbers and no address. A function starts at a multiple
    of 4 or is in the exception table. A target like 0x2c80000 is 1 and a round number such as 100.0,
    unless a pointer stands next to it. Of the game's 17 this finds 13, and takes 15 good ones with them."""
    at = Layout(image)
    listed = {a for lo, hi in at.named('.pdata') for a, _, _ in struct.iter_unpack('<III', bytes(image[lo:lo + (hi - lo) // 12 * 12]))}
    found = set()
    for slot, to in words.items():
        code = at.text[0] <= to < at.text[1]
        if to % 4 and to not in listed and (code or slot >= at.vmp[0]):
            found.add(slot)
        elif not to & 0xffff and slot - 8 not in words and slot + 8 not in words:
            found.add(slot)
    return found


def unpack(program, path):
    exe = Path(path).read_bytes()
    table, size = list(sections(exe)), Layout(exe).size
    image = bytearray(size)
    head = struct.unpack_from('<I', exe, struct.unpack_from('<I', exe, 0x3c)[0] + 84)[0]
    image[:head] = exe[:head]
    for _, rva, _, raw, offset in table:
        image[rva:rva + raw] = exe[offset:offset + raw]
    (kind, dictionary), listed, end = struct.unpack('<BI', (s := streams(image, table))[0]), s[1], s[2]
    coder = [{'id': lzma.FILTER_LZMA1, 'lc': kind % 9, 'lp': kind // 9 % 5, 'pb': kind // 45, 'dict_size': dictionary}]
    packed = bytes(image[:end])
    for source, target in listed:
        data = lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=coder).decompress(packed[source:])
        image[target:target + len(data)] = data
    words = {}
    for lo, hi in Layout(image).named('.rdata', '.data', *(n for n, _, _, raw, _ in table if n.startswith('.vmp') and n not in UNUSED)):
        for i, v in enumerate(array.array('Q', bytes(image[lo:hi - (hi - lo) % 8]))):
            if PREFERRED <= v < PREFERRED + size:
                words[lo + 8 * i] = v - PREFERRED
    for slot in program.not_addresses if program.not_addresses is not None else by_rule(image, words):
        words.pop(slot, None)
    for slot, to in words.items():
        struct.pack_into('<Q', image, slot, to + LOAD)
    for slot, address in program.plain_imports.items():
        struct.pack_into('<Q', image, slot, address)
    struct.pack_into('<Q', image, struct.unpack_from('<I', image, 0x3c)[0] + 48, LOAD)
    if len(image) != size:
        raise SystemExit('unpack: a section does not fit')
    return bytes(image)


if __name__ == '__main__':
    if len(sys.argv) != 4 or sys.argv[1] not in PROGRAMS:
        sys.exit(__doc__)
    Path(sys.argv[3]).write_bytes(unpack(of(*sys.argv[1:3]), sys.argv[2]))
