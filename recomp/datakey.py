"""Find the texts that the protector took out of the game in the unpacked image, and write sdfkey.txt: the key and IV of
the data archive, and the others, such as the products that count as a subscription.

The protector scrambled these two strings with one 32-bit seed:

    stored[i] = text[i] ^ low byte of (rotate_left(seed, i) + i)

The text starts at i = 3 and ends with a zero byte. The seed is not stored in the open, but
it need not be known: each step along the text brings in one more bit of it, and a wrong bit
soon gives something that is not a visible character. One seed must fit both strings.

The seed also opens the protector's table of all such texts: their number, and for each the address by which the game asks
for it, its place and its size. The game's own texts start with the same three bytes as the key; the rest are the protector's.

The result comes from the player's own copy of the game. It is never printed, and the file is
readable by its owner only.
"""
import os
import struct
from pathlib import Path

START = 3


def unscramble(stored, seed):
    return bytes(b ^ ((((seed << i % 32 | seed >> (32 - i) % 32) & 0xff) + i) & 0xff) for i, b in enumerate(stored))


def fits(byte, i, last):
    return byte == 0 if i == last else 0x20 < byte < 0x7f


def seeds(stored, last, known=None):
    """Every (bits, mask) of the seed that makes readable text of stored[START:last] and a zero after it."""
    states = known or [(0, 0)]
    for i in range(START, last + 1):
        window = [(j - i) % 32 for j in range(8)]       # the seed's bits in the low byte
        after = set()
        for bits, mask in states:
            new = [k for k in window if not mask >> k & 1]
            for choice in range(1 << len(new)):
                b = bits | sum((choice >> n & 1) << k for n, k in enumerate(new))
                low = sum((b >> k & 1) << j for j, k in enumerate(window))
                if fits(stored[i] ^ (low + i & 0xff), i, last):
                    after.add((b, mask | sum(1 << k for k in new)))
        states = list(after)
    return states


def seed_of(image, places):
    """places: (where stored[0] is, length of the text) of the key and of the IV"""
    if None in places:
        raise ValueError('where the data key is in this version of the game is not known')
    states = None
    for at, n in places:
        states = seeds(image[at:at + START + n + 1], START + n, states)
    if len(states) != 1 or states[0][1] != 0xffffffff:
        raise ValueError(f'the data key was not found in this version of the game ({len(states)} candidates)')
    return states[0][0]


def find(image, places):
    seed = seed_of(image, places)
    return [unscramble(image[at:at + START + n], seed)[START:].decode() for at, n in places]


def texts(image, places):
    """{the address that the game asks for, from the start of the image: its text}"""
    seed = seed_of(image, places)
    at, n = places[0]
    def line(at):
        asked, place, size = (v ^ seed for v in struct.unpack_from('<III', image, at))
        return (asked, place, size) if max(asked, place + size) <= len(image) and size < 5000 else None

    first = image.find(struct.pack('<II', at ^ seed, n + START + 1 ^ seed)) - 4     # the key's own line of the table
    if first < 0:
        raise ValueError("the protector's table of texts was not found in this version of the game")
    while first >= 16 and line(first - 12):
        first -= 12
    count = struct.unpack_from('<I', image, first - 4)[0] ^ seed
    lines = [line(first + 12 * k) for k in range(count)] if count < 5000 else [None]
    if None in lines:
        raise ValueError("the protector's table of texts is not as expected in this version of the game")
    found, mark = {}, unscramble(image[at:at + START], seed)
    for asked, place, size in lines:
        text = unscramble(image[place:place + size], seed)
        if text[:START] == mark:
            found[asked] = text[START:-1]
    return found


def write(image, places, output):
    key, iv = find(image, places)
    lines = [f'key={key}', f'iv={iv}', *(f'{asked:x}={text.hex()}' for asked, text in texts(image, places).items())]
    tmp = Path(output).with_suffix('.tmp')
    with open(os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    tmp.replace(output)
