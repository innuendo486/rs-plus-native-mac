"""Run the native build in a sandbox: ./run.sh [--online] [--seconds N] [--trace 0|1|2]

It writes only inside a fresh run directory. Without --online there is no network at all.
With --online, the player signs in with email, password and a two-step code in small
windows, we do the account login over HTTPS (login/web.py) and hand the game the session.
The game itself can reach only Ubisoft's hosts (see gateway.py).
"""
import argparse
import json
import os
from pathlib import Path
import signal
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'recomp')]
import gateway  # noqa: E402
from config import path  # noqa: E402
from login.web import Failed, WebSession  # noqa: E402

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--seconds', type=int, help='stop after N seconds (default: 60 offline, no limit with --online)')
p.add_argument('--trace', default='0')
p.add_argument('--tail', type=int, default=60)
p.add_argument('--reuse-run', type=Path, help='copy native user data from a previous run (including downloaded menu assets)')
p.add_argument('--online', action='store_true', help="sign in and allow Ubisoft's hosts")
p.add_argument('--logout', action='store_true', help='forget the saved login (Keychain), end it at Ubisoft, then exit')
a = p.parse_args()
work, game = path('RSPLUS_WORK').resolve(), path('RSPLUS_GAME').resolve()
session = first = None
if a.online or a.logout:
    session = WebSession(work / 'rsplus-signin', work / 'rsplus-2fa', work / 'rsplus-remember', work / 'rsplus-vault',
                         lambda *x: print('[login]', *x, flush=True))
if a.logout:
    session.logout()
    sys.exit(0)
if session:
    signal.signal(signal.SIGINT, signal.default_int_handler)
    for ended in (signal.SIGTERM, signal.SIGHUP):               # also when the terminal closes
        signal.signal(ended, lambda *_: sys.exit('stopped'))
    try:
        first = session.sign_in()
    except (Failed, KeyboardInterrupt) as e:
        sys.exit(f'not signed in: {e or "stopped"}')
elif a.seconds is None:
    a.seconds = 60
(work / 'runs').mkdir(exist_ok=True)
run = Path(tempfile.mkdtemp(prefix='run-', dir=work / 'runs'))
if a.reuse_run:
    shutil.copytree(a.reuse_run / 'My Games', run / 'My Games', symlinks=True)
native = work / 'rsplus-native.app/Contents/MacOS/rsplus-native'
if not native.exists():
    native = work / 'rsplus-native'
quote = json.dumps
key = os.path.realpath(path('RSPLUS_SDFKEY'))               # the game's data key; never in the repo, never logged
online = f'(allow network* (subpath {quote(str(run))}))\n' if a.online else ''    # unix sockets there, no IP
(run / 'launch.sb').write_text(f'''(version 1)
(allow default)
(deny network*)
{online}(deny process-exec)
(allow process-exec (literal {quote(str(native))}))
(deny file-read* (subpath {quote(str(Path.home()))}))
(allow file-read* (literal {quote(key)}))
(allow file-read-metadata)
(deny file-write*)
(allow file-write* (subpath {quote(str(run))}) (literal "/dev/null") (literal "/dev/tty") (subpath "/private/var/folders"))
''')
for item in game.iterdir():
    (run / item.name).symlink_to(item)
env = {'HOME': str(run), 'TMPDIR': str(run), 'PATH': '/usr/bin:/bin', 'PC_TRACE': a.trace}
debug = ('ELF64_', 'PC_', 'MTL_') if session is None else ()   # signed in: only the ones listed below
env.update({k: v for k, v in os.environ.items() if k.startswith(debug)})
env['PC_SDFKEY'] = key
env.setdefault('PC_SKIP_PROTECTOR', '1')
pass_fds = ()
details = None
if a.online:
    env['PC_GATEWAY'] = 'gateway'          # in the run directory, which is the game's cwd
if session:
    details, w = os.pipe()
    env['PC_CONNECT_FD'], env['PC_TRACE'] = str(details), '0'
    pass_fds = (details,)
    for k in ('PC_NET_DUMP', 'PC_FRAMES', 'PC_BADCALL_BT', 'PC_VMPROF', 'PC_NO_RESUME', 'PC_STARTUP_TRACE',
              'PC_AUDIO_INPUT', 'PC_AUDIO_OUTPUT', 'PC_AUDIO_CHANNEL', 'PC_AUDIO_BUFFER', 'PC_AUDIO_METER', 'PC_AUDIO_MUTE'):  # none of these logs a credential
        if os.environ.get(k):
            env[k] = os.environ[k]
    session.pass_on(w, first)
    del first
print(run, flush=True)
log = run / 'native.log'
with log.open('a') as f:
    if a.online:
        def note(line):
            with log.open('a') as g:
                g.write(line + '\n')
        cwd = os.getcwd()
        os.chdir(run)                      # unix socket paths are limited to 104 bytes
        gateway.start('gateway', note)
        os.chdir(cwd)
    proc = subprocess.Popen(['/usr/bin/sandbox-exec', '-f', run / 'launch.sb', native],
                            stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT, env=env, cwd=run, pass_fds=pass_fds)
    if details is not None:
        os.close(details)
    try:
        print('exit', proc.wait(a.seconds))
    except subprocess.TimeoutExpired:
        proc.kill()
        print(f'still running after {a.seconds} s, stopped')
    except KeyboardInterrupt:
        proc.kill()
        print('stopped')
    if a.online:
        time.sleep(1)                      # let the gateway log its last lines
if a.online:
    said = ('[net] request', '[net] status', '[net] Ubisoft', '[net] sign-in', '[gateway] refused')
    print('\n'.join(l for l in log.read_text(errors='replace').splitlines() if l.startswith(said)))
print(''.join(log.read_text(errors='replace').splitlines(True)[-a.tail:] if a.tail else []))
