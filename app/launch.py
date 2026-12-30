"""Run the native build in a sandbox: ./run.sh [--online | --workshop] [--seconds N] [--trace 0|1|2]
Rocksmith Workshop is started from the game's menu; --workshop runs it alone, for a look or a test.

It writes only inside a fresh run directory and, with --online, the player's own game data
in $RSPLUS_WORK/player. Without --online there is no network at all.
With --online, the player signs in on Ubisoft's own page, or in small windows of ours if that does not work
(login/web.py), and we hand the game the session.
The game itself can reach only Ubisoft's hosts (see gateway.py).
"""
import argparse
import json
import os
from pathlib import Path
import re
import signal
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'recomp')]
import gateway  # noqa: E402
from config import path  # noqa: E402
import journal  # noqa: E402
from login.web import Failed, WebSession  # noqa: E402

if os.environ.get('RSPLUS_APP'):                 # started by the installed app: stderr is play.log, which the player may send on
    sys.stderr = journal.Journal(sys.stderr)
p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--seconds', type=int, help='stop after N seconds (default: 60 offline, no limit with --online)')
p.add_argument('--trace', default='0')
p.add_argument('--tail', type=int, default=60)
p.add_argument('--reuse-run', type=Path, help='copy native user data from a previous run (including downloaded menu assets)')
p.add_argument('--fresh', action='store_true', help='start with empty game (or Workshop) data, and keep none of it')
p.add_argument('--build', type=Path, help="run the game in this folder, to try a new build before it replaces the one in $RSPLUS_WORK")
p.add_argument('--online', action='store_true', help="sign in and allow Ubisoft's hosts")
p.add_argument('--workshop', action='store_true', help='run Rocksmith Workshop by itself, without the game that it plays songs with')
p.add_argument('--logout', action='store_true', help='forget the saved login (Keychain), then exit')
a = p.parse_args()
if a.workshop and (a.online or a.logout):
    p.error('--workshop runs without signing in')
work, game = path('RSPLUS_WORK').resolve(), path('RSPLUS_GAME').resolve()
apps = (path('RSPLUS_APP', optional=True) or work).resolve()     # our own programs: ready made in an installed app
made = (a.build or work).resolve()                               # the game's code, converted on this Mac
session = first = None
if a.online or a.logout:
    session = WebSession(apps / 'rsplus-signin', apps / 'rsplus-2fa', apps / 'rsplus-remember', apps / 'rsplus-vault', apps / 'rsplus-websignin',
                         lambda *x: print('[login]', *x, flush=True))
if a.logout:
    sys.exit(0 if session.logout() else 1)
signal.signal(signal.SIGINT, signal.default_int_handler)
for ended in (signal.SIGTERM, signal.SIGHUP):                   # also when the terminal closes
    signal.signal(ended, lambda *_: sys.exit('stopped'))
if session:
    try:
        first = session.sign_in()
    except (Failed, KeyboardInterrupt) as e:
        sys.exit(f'not signed in: {e or "stopped"}')
elif a.seconds is None and not a.workshop:
    a.seconds = 60
(work / 'runs').mkdir(exist_ok=True)
if apps != work:                                                 # an installed app keeps the logs of the last few games
    for old in sorted((work / 'runs').glob('run-*'), key=lambda x: x.stat().st_mtime)[:-4]:
        shutil.rmtree(old, ignore_errors=True)
run = Path(tempfile.mkdtemp(prefix='run-', dir=work / 'runs'))
if a.reuse_run:
    shutil.copytree(a.reuse_run / 'My Games', run / 'My Games', symlinks=True)
player = None
if a.online and not a.fresh and not a.reuse_run:       # settings and downloads stay between starts
    player = work / 'player/My Games'
    player.mkdir(parents=True, exist_ok=True)
    (run / 'My Games').symlink_to(player)
native = (a.build.resolve() if a.build else apps) / 'rsplus-native.app/Contents/MacOS/rsplus-native'
key = os.path.realpath(work / 'sdfkey.txt')     # the game's data key, from the player's own copy (recomp/datakey.py); never logged


def quote(s):
    """For the sandbox's rules. They take UTF-8, not \\u00e4 for ä."""
    return json.dumps(s, ensure_ascii=False)


def app_of(program):
    return program.parents[2]


def sandbox(folder, program, more, *writable):
    """The rules for a program that runs in this folder: no IP network, no other programs, nothing of the player's."""
    writable = ' '.join(f'(subpath {quote(os.path.realpath(d))})' for d in (folder, *writable))
    (folder / 'launch.sb').write_text(f'''(version 1)
(allow default)
(deny network*)
(deny process-exec)
(allow process-exec (literal {quote(str(program))}))
(deny file-read* (subpath {quote(str(Path.home()))}))
(allow file-read* {' '.join(f'(subpath {quote(os.path.realpath(d))})' for d in (folder, game, app_of(program), *writable))})
(allow file-read* (literal {quote(key)}) (subpath {quote(str(made / 'program.dylib'))}) (subpath {quote(os.path.realpath(made / 'game.img'))}) (subpath {quote(str(work / 'workshop/program.dylib'))}) (subpath {quote(str(work / 'workshop/game.img'))}) (subpath {quote(str(work / 'workshop/files'))}))
(allow file-read-metadata)
(deny file-write*)
(allow file-write* {writable} (literal "/dev/null") (literal "/dev/tty") (subpath "/private/var/folders"))
{more}''', encoding='utf-8')
    return ['/usr/bin/sandbox-exec', '-f', folder / 'launch.sb', program]


def reach(folder):                              # unix sockets there
    return f'(allow network* (subpath {quote(os.path.realpath(folder))}))\n'


def link(at, to):
    at.unlink(missing_ok=True)
    at.symlink_to(to)


def workshop(folder, with_game, args=()):
    """Its command line, for a run in this folder. The player's own files: only of the kinds that it works with."""
    folder.mkdir(parents=True, exist_ok=True)
    for item in (game / 'RSWorkshop').iterdir():
        at = folder / item.name
        if item.suffix != '.rsw':
            link(at, item)
        elif at.is_symlink() or not at.exists():            # the demo song: the player's own copy, to change and save
            at.unlink(missing_ok=True)
            shutil.copyfile(item, at)
    link(folder / 'Resources.zip', work / 'workshop/files/Resources.zip')
    link(folder / 'game', with_game or 'nowhere')
    home = re.escape(str(Path.home()))
    files = (f'(allow file-read* (regex #"^{home}/.*\\.(rsw|xml|musicxml|mxl)$"))\n'
             f'(allow file-write* (regex #"^(/Volumes|{home})/.*\\.rsw$"))\n'
             f'(deny file-write* (subpath {quote(str(game))}))\n')       # never the game's own
    program = (work / 'workshop' if apps == work else apps) / 'rsplus-workshop.app/Contents/MacOS/rsplus-workshop'
    return [*sandbox(folder, program, files + (reach(with_game) if with_game else '')), *args]


env = {'HOME': str(run), 'TMPDIR': str(run), 'PATH': '/usr/bin:/bin', 'PC_TRACE': a.trace}
debug = ('ELF64_', 'PC_', 'MTL_') if session is None else ()   # signed in: only the ones listed below
env.update({k: v for k, v in os.environ.items() if k.startswith(debug)})
env['PC_SDFKEY'] = key
env['PC_LIBRARY'] = str((work / 'workshop' if a.workshop else made) / 'program.dylib')
if a.workshop:
    if not a.fresh:                             # its settings and autosaves stay, at a place that stays the same
        shutil.rmtree(run)
        run = work / 'player/workshop'
        env['HOME'] = env['TMPDIR'] = str(run)
    command = workshop(run, os.environ.get('RSPLUS_BESIDE'))       # for tests: the run folder of a game that is already on
else:
    for item in game.iterdir():
        (run / item.name).symlink_to(item)
    command = sandbox(run, native, reach(run) if a.online else '', *([player] if player else []))
env.setdefault('PC_SKIP_PROTECTOR', '1')       # for a game built before 27 December's split; a new build ignores it
pass_fds = ()
details = None
crashed = False
if a.online:
    env['PC_GATEWAY'] = 'gateway'          # in the run directory, which is the game's cwd
if session:
    details, w = os.pipe()
    env['PC_CONNECT_FD'], env['PC_TRACE'] = str(details), '0'
    pass_fds = (details,)
    for k in ('PC_GAPS', 'PC_NET_DUMP', 'PC_NET_LOGS', 'PC_SUBSCRIPTION', 'PC_FRAMES', 'PC_SLOW', 'PC_BADCALL_BT', 'PC_STARTUP_TRACE', 'PC_NETTRACE', 'PC_DRIVE',
              'PC_AUDIO_CABLE', 'PC_AUDIO_INPUT', 'PC_AUDIO_OUTPUT', 'PC_AUDIO_CHANNEL', 'PC_AUDIO_BUFFER', 'PC_AUDIO_BLOCK',
              'PC_AUDIO_LINEUP', 'PC_AUDIO_METER', 'PC_AUDIO_MIXRT', 'PC_AUDIO_STALLS', 'PC_AUDIO_MUTE'):  # none of these logs a credential
        if os.environ.get(k):
            env[k] = os.environ[k]
    session.pass_on(w, first)
    del first

if not a.workshop:
    env.setdefault('PC_AUDIO_BLOCK', '64')   # run.sh uses the same default as the app


def end(proc):
    """The game's own way out first: it saves and closes its connections. SDL makes a quit of the signal."""
    proc.terminate()
    try:
        proc.wait(8)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()


def beside_game(proc):
    """Starts the Workshop when the game asks for it (native/pc_app.c), and tells the game when it was closed."""
    asked, ended, program = run / 'workshop-start', run / 'workshop-ended', None
    while proc.poll() is None or program:
        time.sleep(0.3)
        if program and program.poll() is not None:
            print('Rocksmith Workshop closed, exit', program.returncode, flush=True)
            program = None
            ended.touch()
        if not asked.exists():
            continue
        args = [x for x in asked.read_text().split() if re.fullmatch(r'-Language=[\w-]{2,12}', x)]
        asked.unlink()
        if program:
            continue
        folder = work / 'player/workshop' if player else run / 'workshop'
        try:
            command = workshop(folder, run, args)
            with (folder / 'native.log').open('w') as out:
                program = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT, cwd=folder,
                                           env={k: v for k, v in env.items() if k not in ('PC_GATEWAY', 'PC_CONNECT_FD')}
                                           | {'HOME': str(folder), 'TMPDIR': str(folder), 'PC_LIBRARY': str(work / 'workshop/program.dylib')})
        except OSError as e:
            print('Rocksmith Workshop did not start:', e, flush=True)
            ended.touch()


print(run, flush=True)
log = run / 'native.log'
log.write_text('')                          # the Workshop's folder is used again
with log.open('a') as f:
    if a.online:
        def note(line):
            with log.open('a') as g:
                g.write(line + '\n')
        cwd = os.getcwd()
        os.chdir(run)                      # unix socket paths are limited to 104 bytes
        gateway.start('gateway', note)
        os.chdir(cwd)
    proc = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT, env=env, cwd=run, pass_fds=pass_fds)
    beside = None if a.workshop else threading.Thread(target=beside_game, args=(proc,))
    if beside:
        beside.start()
    if details is not None:
        os.close(details)
    try:
        crashed = proc.wait(a.seconds) < 0
        print('exit', proc.returncode)
    except subprocess.TimeoutExpired:
        end(proc)
        print(f'still running after {a.seconds} s, stopped')
    except KeyboardInterrupt:
        end(proc)
        print('stopped')
    except SystemExit:                     # the terminal closed: do not leave the game running
        end(proc)
        raise
    if beside:
        beside.join()                      # the Workshop may still be open, with the player's work in it
    if a.online:
        time.sleep(1)                      # let the gateway log its last lines
if a.online:
    said = ('[net] request', '[net] status', '[net] Ubisoft', '[net] sign-in', '[gateway] refused', '[gateway] failed')
    print('\n'.join(l for l in log.read_text(errors='replace').splitlines() if l.startswith(said)))
print(''.join(log.read_text(errors='replace').splitlines(True)[-a.tail:] if a.tail else []))
sys.exit(crashed)
