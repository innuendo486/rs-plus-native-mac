"""For the owner, when Ubisoft updates the game: does the new version convert, and does it start?

usage: newversion.py VERSION STEAM_MANIFEST FOLDER WORK

FOLDER holds the new version's files as Steam downloaded them, WORK is an empty folder for its build (6 GB). The version known
so far must be built in RSPLUS_WORK: everything is found by comparing with it (places.py). One line for each step:

  unpacked, Windows functions, places, data key, written (recomp/versions/VERSION.json), converted, starts

"starts" is without signing in, up to the game's own message that there is no connection. Then play it: ./run.sh --online.
What is not found is listed, and has to be found by hand and added to the file.
"""
import concurrent.futures
import json
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import time

import datakey
import imports
import places
import programs
import unpack
from config import path

ROOT = Path(__file__).resolve().parents[1]
FOUND = {}                      # in each worker: the two images


def set_images(old, new):
    FOUND.update(old=Path(old).read_bytes(), new=Path(new).read_bytes())


def skips(folder):
    """places.code()'s: what write() of imports.py made of the known version."""
    text = (folder / 'pc_imports.inc').read_text()
    return {int(a, 16) - programs.BASE: int(d) for a, d in re.findall(r'\{ 0x([0-9a-f]+)ULL, \d+, PC_P?CALL, -?\d+, (\d) \}', text)}


def code(known, gen):
    was = [*known.places.values(), *known.seen, *known.by_hand]
    return places.code(FOUND['old'], FOUND['new'], was, skips(gen))


def data(known):
    """Those in the protector's sections are left out: only its loader reads there, and we never run it."""
    vmp = programs.Layout(FOUND['old']).vmp[0]
    return places.data(FOUND['old'], FOUND['new'], sorted(a for a in known.not_addresses or () if a < vmp))


def windows():
    """The table of Windows functions: (its bounds, where the crib is, the crib)."""
    image = FOUND['new']
    vmp = programs.Layout(image).vmp
    at, crib = imports.find_names(image, vmp)
    stream = datakey.unscramble(bytes(256), imports.seed_from(image[at:], crib))
    return imports.find_table(image, vmp, imports.reader(image, stream)), at, crib


def text(n, sdfkey):
    """Where the archive's key or IV is, if it is still the same text."""
    return places.scrambled(FOUND['new'], Path(sdfkey).read_text().split()[n].partition('=')[2].encode())


def say(what, good, how=''):
    print(f'{"ok  " if good else "NOT "} {what}{": " if how else ""}{how}', flush=True)
    return good


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    version, manifest, folder, work = sys.argv[1], sys.argv[2], Path(sys.argv[3]).resolve(), Path(sys.argv[4]).resolve()
    base = path('RSPLUS_WORK').resolve()
    known = programs.of('game', path('RSPLUS_GAME') / programs.GAME.file)
    work.mkdir(parents=True, exist_ok=True)
    exe = folder / known.file
    image = unpack.unpack(programs.Program('game', ''), exe)
    new = work / 'new.img'
    new.write_bytes(image)
    say('unpacked', True, f'{len(image) >> 20} MB')
    with concurrent.futures.ProcessPoolExecutor(5, initializer=set_images, initargs=(base / 'game.img', new)) as pool:
        jobs = [pool.submit(code, known, base / 'gen'), pool.submit(data, known), pool.submit(windows),
                pool.submit(text, 0, base / 'sdfkey.txt'), pool.submit(text, 1, base / 'sdfkey.txt')]
        at, slots = jobs[0].result(), jobs[1].result()
        (bounds, crib_at, crib), key, iv = (j.result() for j in jobs[2:])
    out = {'sha256': hashlib.sha256(exe.read_bytes()).hexdigest(),
           'places': {k: hex(at[a][0]) for k, a in known.places.items() if at[a][0] is not None}}
    if known.not_addresses is not None and None not in slots.values():      # an empty list would mean: there are none
        out['not_addresses'] = [hex(a) for a in slots.values()]
    out |= {'seen': [hex(at[a][0]) for a in known.seen if at[a][0] is not None], 'table': [*map(hex, bounds)],
            'crib': [hex(crib_at), crib.rstrip(b'\0').decode()],
            'by_hand': {hex(at[a][0]): [*x[:2], at[a][2]] for a, x in known.by_hand.items() if at[a][0] is not None}}
    if key and iv:
        out |= {'key': [hex(key), known.key[1]], 'iv': [hex(iv), known.iv[1]]}
    names = {**{a: k for k, a in known.places.items()}, **{a: f'seen {a:x}' for a in known.seen}, **{a: x[1] for a, x in known.by_hand.items()}}
    missing = [names[a] for a, (b, _, _) in at.items() if b is None]
    good = say('places', not missing, f'{len(at) - len(missing)} of {len(at)}' + (f', not found: {", ".join(missing)}' if missing else ''))
    say('numbers that look like addresses', 'not_addresses' in out, f'{sum(b is not None for b in slots.values())} of {len(slots)}' + ('' if 'not_addresses' in out else '; a rule decides instead'))
    good &= say('data key', bool(key and iv), '' if key and iv else 'it has another text now, or is stored another way')
    windows_found = len(imports.find(programs.Program('game', **out), image)[1])
    good &= say('calls to Windows', windows_found >= known.least_stubs, f'{windows_found}')
    out['stubs'] = windows_found
    now = {'version': version, 'steam_manifest': manifest, 'game': out}
    editor = folder / programs.WORKSHOP.file
    if editor.exists():
        now['workshop'] = {'sha256': hashlib.sha256(editor.read_bytes()).hexdigest()}
    file = ROOT / f'recomp/versions/{version}.json'
    file.write_text(json.dumps(now, indent=1) + '\n')
    say('written', True, str(file.relative_to(ROOT)))
    new.unlink()
    if not good:
        sys.exit('Add what was not found to that file, then: RSPLUS_GAME=FOLDER RSPLUS_WORK=WORK ./build.sh')
    env = {**os.environ, 'RSPLUS_GAME': str(folder), 'RSPLUS_WORK': str(work)}
    t = time.time()
    with (work / 'build.log').open('w') as log:
        built = subprocess.run([sys.executable, ROOT / 'recomp/build.py', '--jobs', str(os.cpu_count())], env=env, stdout=log, stderr=log).returncode == 0
    if not say('converted', built, f'{(time.time() - t) / 60:.0f} minutes; {work / "build.log"}'):
        sys.exit(1)
    starts(env, work)


def starts(env, work):
    env = {**env, 'PC_AUDIO_MUTE': '1', 'PC_STARTUP_TRACE': '1', 'PC_FRAMES': '1'}
    subprocess.run([sys.executable, ROOT / 'app/launch.py', '--seconds', '20', '--tail', '0'], env=env, stdout=subprocess.DEVNULL)
    log = (max((work / 'runs').iterdir(), key=lambda p: p.stat().st_mtime) / 'native.log').read_text(errors='replace')
    if not say('starts', 'error dialog' in log and 'beat: frame' in log, 'to the message that there is no connection' if 'error dialog' in log else 'see its log'):
        sys.exit(1)


if __name__ == '__main__':
    main()
