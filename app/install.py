"""Everything between a fresh copy of the app and a game that starts. The app's window (main.m) runs this and shows it.

    python3 app/install.py [--no-workshop]

One JSON object a line on stdout:
  {"step": NAME, "text": what is happening, "part": 0 to 1 or null}
  {"ask": title, "text": what the player has to do, "button": label or null, and what that does:
   "url": opens it, "copy": copies it, "start": [program, argument...]}
  {"error": text for the player}  and it ends
  {"ready": true}                 and it ends
Every step looks first at what is there already, so it can be stopped and started again at any point.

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

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'app'), str(ROOT / 'recomp')]
import compiler  # noqa: E402
import programs  # noqa: E402
import steam  # noqa: E402
from config import path  # noqa: E402

ROOM = 9 << 30          # the game's files, and what is made on the way, for both programs


def say(**what):
    print(json.dumps(what), flush=True)


def step(name, text, part=None):
    say(step=name, text=text, part=part)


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
        return None
    with exe.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest() == programs.GAME.sha256


def download(game):
    """Steam downloads into a folder of its own; what it put there because of us goes away again."""
    ours = game.with_name('steam-download')         # there while a download of ours is not finished
    if not steam.folder().exists():
        ours.parent.mkdir(parents=True, exist_ok=True)
        ours.touch()
    once = changes()
    try:
        steam.download(lambda text, part: once(step='steam', text=text, part=part and round(part, 2)), asks(once))
        step('steam', 'Copying the game')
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
            subprocess.check_call(['/bin/cp', '-Rcp', work / name, old / 'work' / name])
    (work / 'player').mkdir(exist_ok=True)
    (old / 'work/player').symlink_to(work / 'player')       # settings and downloads are the same ones
    (old / 'ready').touch()


def convert(name, title):
    """build.py says `shards 50/358` as it goes."""
    step(name, f'Converting {title}: reading its code')
    last = []
    with child([sys.executable, ROOT / 'recomp/build.py', name, '--library', '--jobs', str(os.cpu_count() or 4)]) as p:
        for line in p.stdout:
            last = [*last[-30:], line]
            if m := re.match(r'shards (\d+)/(\d+)', line):
                step(name, f'Converting {title}', int(m[1]) / int(m[2]))
    if p.returncode:
        print(''.join(last), file=sys.stderr)
        raise Stop('The disk is full.' if 'No space left' in ''.join(last) else f'{title} could not be converted. The log has the details.')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--no-workshop', action='store_true')
    a = ap.parse_args()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))
    game, work = path('RSPLUS_GAME'), path('RSPLUS_WORK')
    work.mkdir(parents=True, exist_ok=True)
    try:
        have = supported(game)
        try:
            keep(game, work)
        except (OSError, subprocess.CalledProcessError) as e:           # no reason not to go on
            print('the version before cannot be kept:', e, file=sys.stderr)
        if not (have and (work / 'program.dylib').exists()) and shutil.disk_usage(work).free < ROOM:
            raise Stop(f'This needs {ROOM >> 30} GB of free space on the disk.')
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


if __name__ == '__main__':
    main()
