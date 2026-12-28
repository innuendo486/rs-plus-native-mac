"""Apple's Command Line Tools, which compile the game on the player's Mac.

macOS brings only stand-ins for them, which open Apple's installer when they are run; so we look for the real files first.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'recomp'))
from config import FLAGS, LINK, SDK  # noqa: E402
from journal import log  # noqa: E402

TOOLS = Path('/Library/Developer/CommandLineTools')
OLDEST = 15                                 # Apple's clang for macOS 14
WAIT, BROKEN_WAIT = 2, 120                  # seconds

MISSING = dict(title='Install Apple\'s Command Line Tools', button='Install Apple\'s Tools', start=['/usr/bin/xcode-select', '--install'],
               text='They compile the game for this Mac. They are free and come from Apple. Click the button, then Install in the window that '
                    'Apple opens. That can take a while. This goes on by itself when they are there.')
OLD = dict(title='Update Apple\'s Command Line Tools', button='Open Software Update',
           url='x-apple.systempreferences:com.apple.Software-Update-Settings.extension',
           text='The ones on this Mac are too old. Install the update for Command Line Tools there. This goes on by itself after that.')


class Failed(Exception):
    """What went wrong, in words for the player."""


def folders():
    """Where they can be: the place chosen on this Mac, which may be Xcode, and their own."""
    chosen = subprocess.run(['/usr/bin/xcode-select', '-p'], capture_output=True, text=True).stdout.strip()
    return list(dict.fromkeys([*([Path(chosen)] if chosen else []), TOOLS]))


def there(folder):
    return any((folder / x / 'usr/bin/clang').exists() for x in ('', 'Toolchains/XcodeDefault.xctoolchain'))


def run(folder, *command):
    return subprocess.run(list(map(str, command)), env={**os.environ, 'DEVELOPER_DIR': str(folder)}, stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')


def version(folder):
    """0: it does not run, for example because Xcode's licence was never accepted."""
    said = re.search(r'^Apple clang version (\d+)', run(folder, '/usr/bin/clang', '--version').stdout, re.M)
    return int(said[1]) if said else 0


def wrong(folder):
    """Compiles and links a line the way the game is. Returns what it complains about, or ''."""
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / 'a.c').write_text('#include <arm_neon.h>\n#include <string.h>\nint a(int8x16_t x) { return vaddvq_s8(x); }\n')
        for command in (['/usr/bin/clang', *FLAGS, '-O2', '-c', d / 'a.c', '-o', d / 'a.o'],
                        ['/usr/bin/ld', *LINK, d / 'a.o', SDK / 'libSystem.tbd', '-o', d / 'a.dylib']):
            p = run(folder, *command)
            if p.returncode:
                return p.stdout or f'{command[0]} ended with {p.returncode}'
    return ''


def find(ask):
    """The folder of tools that work, for DEVELOPER_DIR. ask(**words) shows what the player has to do until there is one."""
    since, noted = None, []

    def note(*what):                        # once: this looks again every other second
        if what not in noted:
            noted.append(what)
            log(*what)
    while True:
        versions = {f: version(f) for f in folders() if there(f)}
        good = [f for f, v in versions.items() if v >= OLDEST]
        why = ''
        if not versions:
            note('Apple\'s tools: none in', ', '.join(map(str, folders())))
        for f, v in versions.items():
            said = run(f, '/usr/bin/clang', '--version').stdout.strip()
            note(f'Apple\'s tools in {f}:', said.split('\n')[0] if v else f'do not run: {said}')
        for f in good:
            if not (why := wrong(f)):
                note('using', f)
                return f
            note(f'{f} does not work: {why.strip()}')
        if good:                            # still being installed, or broken
            since = since or time.monotonic()
            if time.monotonic() - since > BROKEN_WAIT:
                raise Failed(f'Apple\'s Command Line Tools are on this Mac but do not work. They say: {why.strip()[:300]}')
        ask(**(OLD if any(versions.values()) and not good else MISSING))
        time.sleep(WAIT)
