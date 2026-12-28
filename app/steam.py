"""Has the player's own Steam app download the Windows game: this exact version, whatever Steam sells today.

The Steam that runs takes a console command from a second start of its program, and does the rest: we never see a sign-in.
How it goes is in Steam's own log files. The idea is RS Re-ARMed's (https://github.com/bbelgg/rs-rearmed).
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'recomp'))
import programs  # noqa: E402
from journal import log as note  # noqa: E402

APP, DEPOT, MANIFEST = '2834910', '2834911', programs.GAME.steam_manifest
COMMAND = ['download_depot', APP, DEPOT, MANIFEST]
SIZE = 1_680_000_000
SPARE = 1 << 30                             # what we leave free on Steam's disk
HOME = Path.home() / 'Library/Application Support/Steam'
PROGRAMS = [Path('/Applications/Steam.app'), Path.home() / 'Applications/Steam.app']
CONNECTION = re.compile(r'^\[[-\d: ]+\] \[(Logged On|Logged Off|Logging On|Logging Off|Connecting|Connected),', re.M)
START_WAIT, REACT_WAIT, STALL_WAIT, RETRY_WAIT, TRIES = 60, 45, 180, 20, 3       # seconds, and how often

MISSING = dict(title='Install Steam', button='Get Steam', url='https://store.steampowered.com/about/',
               text='The game comes from your own Steam account, through the Steam app. Install Steam, open it and sign in. This goes on by itself.')
STARTING = dict(title='Steam is starting', text='It may update itself first. If it asks, sign in with the account that has Rocksmith+.')
SIGN_IN = dict(title='Sign in to Steam', button='Open Steam', url='steam://open/main',
               text='Sign in with the account that has Rocksmith+. If Steam is in Offline Mode, choose Go Online in its menu. This goes on by itself.')
NO_GAME = dict(title='This Steam account does not have Rocksmith+', button='Show It in Steam', url=f'steam://store/{APP}',
               text='Add Rocksmith+ to this account in Steam; the basic game is free. Or change to the account that has it. This tries again by itself.')
STALLED = dict(title='The download has stopped moving', button='Open Steam', url='steam://open/main',
               text='Check that this Mac is on the internet and that Steam is signed in. It goes on by itself when it can.')
PASTE = dict(title='One step in Steam', button='Copy and Open Console', url='steam://open/console', copy=' '.join(COMMAND),
             text='Steam did not start the download by itself. Click the button, then click in the line at the bottom of Steam\'s console, press ⌘V and Return.')


class Failed(Exception):
    """What went wrong, in words for the player."""


def inside():
    """The Mac Steam's own folder, where it keeps downloads made this way."""
    return HOME / 'Steam.AppBundle/Steam/Contents/MacOS'


def folder():
    return inside() / f'steamapps/content/app_{APP}/depot_{DEPOT}'


def disk():
    """Steam's download folder may be a link to another disk."""
    return next(p for p in (folder().parents[1], inside(), HOME) if p.exists())


def program():
    return next((p for p in (x / 'Contents/MacOS/steam_osx' for x in PROGRAMS) if os.access(p, os.X_OK)), None)


def running():
    return subprocess.run(['/usr/bin/pgrep', '-x', 'steam_osx'], stdout=subprocess.DEVNULL).returncode == 0


def online():
    """Does the last word in Steam's connection log say that somebody is signed in?"""
    try:
        with (HOME / 'logs/connection_log.txt').open('rb') as f:
            f.seek(max(f.seek(0, 2) - (1 << 18), 0))
            said = CONNECTION.findall(f.read().decode(errors='replace'))
    except OSError:
        return False
    return bool(said) and said[-1] == 'Logged On'


def open_steam():
    subprocess.run(['/usr/bin/open', '-g', '-b', 'com.valvesoftware.steam'], check=False)


def send():
    subprocess.Popen([program(), '+' + COMMAND[0], *COMMAND[1:]], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


class Log:
    """What Steam's console log says from now on about our download: None, 'started', 'done', 'no game' or 'failed'."""
    def __init__(self):
        self.path = HOME / 'logs/console_log.txt'
        self.at = self.path.stat().st_size if self.path.exists() else 0
        self.state, self.why = None, ''

    def look(self):
        try:
            if self.path.stat().st_size < self.at:      # Steam started again, with a new log
                self.at = 0
            with self.path.open('rb') as f:
                f.seek(self.at)
                new = f.read()
        except OSError:
            return self.state
        new = new[:new.rfind(b'\n') + 1]
        self.at += len(new)
        for line in new.decode(errors='replace').splitlines():
            line = re.sub(r'^\[[-\d: ]+\] ', '', line)
            if DEPOT in line or 'Depot download' in line:
                note('Steam says:', line)
            if f'Downloading depot {DEPOT}' in line:
                self.state = 'started'
            elif 'Depot download complete' in line and f'depot_{DEPOT}' in line:
                self.state = 'done'
            elif 'Depot download failed' in line:
                self.state, self.why = 'no game' if re.search('license|subscription', line, re.I) else 'failed', line
        return self.state


def written():
    """Bytes there: Steam makes each file as long as it will be first, so not their lengths."""
    return sum(f.lstat().st_blocks * 512 for f in folder().rglob('*') if f.is_file()) if folder().exists() else 0


def download(step, ask):
    """step(text, detail, part) shows how far it is, ask(**words) what the player has to do."""
    note(f'Steam: {program() or "not there"}, running: {running()}, signed in: {online()}, {written() / 1e9:.2f} GB of the game there, folder: {disk()}')
    log, sent, opened, moved, last, tries = Log(), None, 0, time.monotonic(), 0, 0
    while True:
        time.sleep(1)
        now = time.monotonic()
        if not program():
            ask(**MISSING)
            continue
        if not running():
            if not opened or now - opened > START_WAIT:
                open_steam()
                opened = now
            sent = None
            ask(**STARTING)
            continue
        if not online():
            ask(**(STARTING if opened and now - opened < START_WAIT else SIGN_IN))
            continue
        if sent is None:
            have = written()
            need = max(SIZE - have, 0) + SPARE
            if (free := shutil.disk_usage(disk()).free) < need:
                raise Failed(f'Steam downloads the game to its own folder first and needs {need / 1e9:.1f} GB free there. '
                             f'There is {free / 1e9:.1f} GB.')
            log, sent, moved, last = Log(), now, now, have
            note(f'to Steam: {" ".join(COMMAND)}; {free / 1e9:.1f} GB free there')
            send()
            step('Asking Steam for the game', '', 0)
            continue
        state = log.look()
        if state == 'done':
            return
        if state == 'no game':
            ask(**NO_GAME)
            if now - sent > RETRY_WAIT:
                sent = None
        elif state == 'failed':
            if now - sent > RETRY_WAIT:
                tries += 1
                if tries >= TRIES:
                    raise Failed(f'Steam could not download the game. It says: {log.why}')
                sent = None
        elif state == 'started':
            have = written()
            if have != last:
                last, moved = have, now
            if now - moved > STALL_WAIT:
                ask(**STALLED)
            else:
                step('Steam is downloading the game', f'{min(have, SIZE) / 1e9:.2f} of {SIZE / 1e9:.2f} GB', min(have / SIZE, 0.99))
        elif now - sent > REACT_WAIT:
            ask(**PASTE)


def take(game):
    """Our own copy: a Steam update or clean-up cannot touch it, and on the same disk it takes no more room."""
    new = game.with_name(game.name + '.new')
    shutil.rmtree(new, ignore_errors=True)
    new.parent.mkdir(parents=True, exist_ok=True)
    if subprocess.run(['/bin/cp', '-Rc', folder(), new]).returncode:
        shutil.rmtree(new, ignore_errors=True)
        raise Failed('The game could not be copied from Steam\'s folder. Is the disk full?')
    return new
