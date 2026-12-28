"""Everything between a fresh copy of the app and a game that starts. The app's window (main.m) runs this and shows it.

    python3 app/install.py [--no-workshop]

One JSON object a line on stdout:
  {"step": NAME, "text": what is happening, "detail": more about it, "part": 0 to 1, how far the whole installation is}
  {"ask": title, "text": what the player has to do, "button": label or null, and what that does:
   "url": opens it, "copy": copies it, "start": [program, argument...]}
  {"error": text for the player}  and it ends
  {"ready": true}                 and it ends
Every step looks first at what is there already, so it can be stopped and started again at any point.
On stderr it writes the installation log (journal.py).

Folders come from the environment (recomp/config.py): RSPLUS_GAME and RSPLUS_WORK, where the files go.
"""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import time
import traceback

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'app'), str(ROOT / 'recomp')]
import compiler  # noqa: E402
import journal  # noqa: E402
import programs  # noqa: E402
import steam  # noqa: E402
from config import path  # noqa: E402
from journal import log  # noqa: E402

ROOM = 9 << 30          # the game's files, and what is made on the way, for both programs


# How many seconds each part takes on an M2 with 8 cores, so that the bar moves evenly. The first word is the step.
PARTS = {'tools': 2, 'steam': 120, 'copy': 1,
         'game unpack': 3, 'game read': 65, 'game compile': 648, 'game link': 1,
         'workshop unpack': 15, 'workshop read': 14, 'workshop compile': 138, 'workshop link': 1}
WORDS = {'unpack': 'Unpacking it', 'read': 'Reading its code', 'compile': 'Compiling it for this Mac', 'link': 'Putting it together'}      # build.py's steps


class Bar:
    """How far everything is, 0 to 1. It never goes back."""
    def __init__(self, parts):
        self.parts, self.at = parts, 0

    def reach(self, part, done=0):
        names = list(self.parts)
        before = sum(self.parts[x] for x in names[:names.index(part)])
        self.at = max(self.at, (before + self.parts[part] * min(done, 1)) / sum(self.parts.values()))
        return round(self.at, 4)


bar = Bar(PARTS)


said_last = ['']


def say(**what):
    print(json.dumps(what), flush=True)
    if 'step' in what:                      # short lines: the app shows them too
        if what['text'] != said_last[0]:
            said_last[0] = what['text']
            log(what['text'])
        if what['detail']:
            log(f"{what['part']:4.0%}  {what['detail']}")
    elif 'ask' in what:
        log('the player is asked:', what['ask'])
    else:
        log('ready' if 'ready' in what else f"FAILED: {what['error']}")


def step(part, text, detail='', done=0, tell=None):
    (tell or say)(step=part.split()[0], text=text, detail=detail, part=bar.reach(part, done))


def changes():
    """say, but not the same thing again and again."""
    said = []

    def once(**what):
        if what != (said[-1] if said else None):
            said[:] = [what]
            say(**what)
    return once


def asks(once):
    return lambda title, text, button=None, url=None, copy=None, start=None: once(ask=title, text=text, button=button, url=url, copy=copy, start=start)


class Stop(Exception):
    """What went wrong, in words for the player."""


@contextlib.contextmanager
def child(command, **how):
    """A program whose output we read. It and all that it started end with us."""
    p = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace',
                         start_new_session=True, **how)
    try:
        yield p
        p.wait()
    except BaseException:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(p.pid, signal.SIGKILL)
        p.wait()
        raise
    finally:
        p.stdout.close()


def supported(game):
    """Is the game there, in the version this app converts? None: not there at all."""
    exe = game / programs.GAME.file
    if not exe.exists():
        log('the game is not in', game)
        return None
    with exe.open('rb') as f:
        found = hashlib.file_digest(f, 'sha256').hexdigest()
    log(f'the game in {game}: {exe.stat().st_size} bytes, sha256 {found}, {"the right version" if found == programs.GAME.sha256 else "ANOTHER version"}')
    return found == programs.GAME.sha256


def download(game):
    """Steam downloads into a folder of its own; what it put there because of us goes away again."""
    ours = game.with_name('steam-download')         # there while a download of ours is not finished
    if not steam.folder().exists():
        ours.parent.mkdir(parents=True, exist_ok=True)
        ours.touch()
    once = changes()
    try:
        steam.download(lambda text, detail, part: step('steam', text, detail, round(part, 2), once), asks(once))
        step('copy', 'Copying the game')
        new = steam.take(game)
    except steam.Failed as e:
        raise Stop(str(e))
    if not supported(new):
        shutil.rmtree(new)
        raise Stop('Steam downloaded another version of the game than this app knows. Look for an update of the app.')
    old = game.with_name('previous')
    if game.exists() and (old / 'ready').exists() and not (old / 'game').exists():
        game.replace(old / 'game')                  # the version before still needs it
    shutil.rmtree(game, ignore_errors=True)
    new.replace(game)
    if ours.exists():
        shutil.rmtree(steam.folder(), ignore_errors=True)
        ours.unlink()


def room(game, work):
    """What is still to come of ROOM, after an installation that was stopped. The player's own data is no part of it."""
    there = steam.used(game) + sum(steam.used(x) for x in work.iterdir() if x.name not in ('player', 'runs'))
    return max(ROOM - there, ROOM // 9)


def keep(game, work):
    """After an update of the app: what the version before runs with, so that it can be played until this one is ready.
    The updater has put that app's own files in previous/app. Copies on one APFS disk take no room."""
    old = work.with_name('previous')
    if not (old / 'app').exists() or (old / 'ready').exists() or not (work / 'program.dylib').exists():
        return
    shutil.rmtree(old / 'work', ignore_errors=True)
    for name in ('program.dylib', 'game.img', 'sdfkey.txt', 'workshop/program.dylib', 'workshop/game.img', 'workshop/files'):
        if (work / name).exists():
            (old / 'work' / name).parent.mkdir(parents=True, exist_ok=True)
            if not journal.run('/bin/cp', '-Rcp', work / name, old / 'work' / name):
                raise OSError(f'{name} could not be copied')
    (work / 'player').mkdir(exist_ok=True)
    (old / 'work/player').symlink_to(work / 'player')       # settings and downloads are the same ones
    (old / 'ready').touch()


def convert(name, title):
    """build.py says `step compile 50/358` as it goes."""
    last, text = [], f'Converting {title}'
    with child([sys.executable, ROOT / 'recomp/build.py', name, '--library', '--steps', '--jobs', str(os.cpu_count() or 4)]) as p:
        for line in p.stdout:
            if m := re.match(r'step (\w+)(?: (\d+)/(\d+))?$', line):
                done, of = int(m[2] or 0), int(m[3] or 1)
                step(f'{name} {m[1]}', text, WORDS[m[1]] + (f', part {done} of {of}' if m[2] else ''), done / of)
            else:
                last = [*last[-200:], line]
                log('     ', line.rstrip('\n'))
    if p.returncode:
        log(f'build.py ended with {p.returncode}; disk: {journal.disk(path("RSPLUS_WORK"))}; memory: {journal.memory()}')
        raise Stop('The disk is full.' if 'No space left' in ''.join(last) else f'{title[0].upper()}{title[1:]} could not be converted. The log has the details.')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--no-workshop', action='store_true')
    a = ap.parse_args()
    sys.stderr = journal.Journal(sys.stderr)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit('stopped by the player'))        # Python writes that in the log
    game, work = path('RSPLUS_GAME'), path('RSPLUS_WORK')
    log(f"---- {time.strftime('%Y-%m-%d')}, version {os.environ.get('RSPLUS_VERSION', 'from the repository')} ----")
    journal.mac()
    log(f'into {work}')
    try:
        work.mkdir(parents=True, exist_ok=True)
        log('disk:', journal.disk(work))
        there = [x for x in ('program.dylib', 'workshop/program.dylib', '../previous/ready') if (work / x).exists()]
        log(f'there from before: {", ".join(there) or "nothing finished"}; {sum(1 for x in ("lifted", "workshop/lifted") for _ in (work / x).glob("part*.o"))} compiled parts')
        have = supported(game)
        try:
            keep(game, work)
        except OSError as e:                    # no reason not to go on
            log('the version before cannot be kept:', e)
        need, free = room(game, work), shutil.disk_usage(work).free
        if not (have and (work / 'program.dylib').exists()) and free < need:
            raise Stop(f'This needs {need / 1e9:.1f} GB of free space on the disk. There is {free / 1e9:.1f} GB.')
        left_out = (['steam', 'copy'] if have else []) + ([x for x in PARTS if x.startswith('workshop')] if a.no_workshop else [])
        bar.parts = {x: s for x, s in PARTS.items() if x not in left_out}
        step('tools', 'Looking for Apple\'s Command Line Tools')
        try:                                # first of all: that is when the player is at the Mac
            os.environ['DEVELOPER_DIR'] = str(compiler.find(asks(changes())))
        except compiler.Failed as e:
            raise Stop(str(e))
        if not have:
            download(game)
        convert('game', 'the game')
        if not a.no_workshop:
            convert('workshop', 'Rocksmith Workshop')
        shutil.rmtree(work.with_name('previous'), ignore_errors=True)
        say(ready=True)
    except Stop as e:
        say(error=str(e))
        sys.exit(1)
    except Exception as e:                  # not foreseen: the log gets all of it, the player at least what it is about
        traceback.print_exc()
        say(error=f'Something went wrong that this app does not know: {e or type(e).__name__}')
        sys.exit(1)


if __name__ == '__main__':
    main()
