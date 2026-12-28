"""The download through Steam, the look for Apple's tools, the progress and the log, with stand-ins for Steam, the tools and
the conversion. Nothing is opened or downloaded."""
import hashlib
import io
import json
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'app'), str(ROOT / 'recomp')]
import compiler  # noqa: E402
import install  # noqa: E402
import journal  # noqa: E402
import steam  # noqa: E402

GAME = b'the game'


class Steam:
    """Each `then` is what one command to it brings: 'done', 'other', 'no game', 'failed', 'stuck' or 'deaf'."""
    def __init__(self, *then, there=True, runs=True, signed_in=True):
        self.then, self.there, self.runs, self.signed_in = list(then), there, runs, signed_in
        self.sent, self.now = 0, 0.0
        (steam.HOME / 'logs').mkdir(parents=True)
        self.connection(signed_in)

    def connection(self, on):
        with (steam.HOME / 'logs/connection_log.txt').open('a') as f:
            f.write(f'[2026-12-27 10:00:00] [{"Logged On, 4, 7" if on else "Logged Off, 0, 0"}] [U:1:1] x\n')

    def says(self, line):
        with (steam.HOME / 'logs/console_log.txt').open('a') as f:
            f.write(f'[2026-12-27 10:00:00] {line}\n')

    def send(self):
        self.sent += 1
        what = self.then.pop(0)
        if what == 'deaf':
            return
        if what == 'no game':
            return self.says('Depot download failed : missing license for depot (No subscription)')
        if what == 'failed':
            return self.says('Depot download failed : no connection')
        self.says(f'Downloading depot {steam.DEPOT} (132 files, 1507 MB) ... ')
        steam.folder().mkdir(parents=True, exist_ok=True)
        (steam.folder() / 'Rocksmith+.exe').write_bytes(GAME if what != 'other' else b'newer')
        if what != 'stuck':
            self.says(f'Depot download complete : "x\\app_{steam.APP}\\depot_{steam.DEPOT}" (manifest {steam.MANIFEST}) ')

    def sleep(self, s):
        self.now += s
        if self.now > 5000:
            raise TimeoutError


class Install(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.d = Path(d.name)
        self.game = self.d / 'game'
        self.said = []
        self.patch(steam, 'HOME', self.d / 'Steam')
        self.patch(steam, 'SIZE', 100)
        self.patch(steam, 'SPARE', 0)
        self.patch(install, 'say', lambda **w: self.said.append(w))
        self.patch(install.programs.GAME, 'sha256', hashlib.sha256(GAME).hexdigest())

    def patch(self, *a):
        p = mock.patch.object(*a)
        p.start()
        self.addCleanup(p.stop)

    def download(self, fake):
        self.patch(steam, 'program', lambda: fake.there)
        self.patch(steam, 'running', lambda: fake.runs)
        self.patch(steam, 'open_steam', lambda: setattr(fake, 'runs', True))
        self.patch(steam, 'send', fake.send)
        self.patch(steam.time, 'sleep', fake.sleep)
        self.patch(steam.time, 'monotonic', lambda: fake.now)
        install.download(self.game)

    def asked(self):
        return [x['ask'] for x in self.said if 'ask' in x]

    def test_all_well(self):
        fake = Steam('done')
        self.download(fake)
        self.assertEqual((self.game / 'Rocksmith+.exe').read_bytes(), GAME)
        self.assertFalse(steam.folder().exists())               # it came because of us
        self.assertEqual((fake.sent, self.asked()), (1, []))

    def test_an_earlier_download_stays(self):
        fake = Steam('done')
        steam.folder().mkdir(parents=True)
        self.download(fake)
        self.assertTrue(steam.folder().exists())

    def test_steam_is_opened(self):
        fake = Steam('done', runs=False)
        self.download(fake)
        self.assertEqual(self.asked(), ['Steam is starting'])

    def test_waits_for_a_sign_in(self):
        fake = Steam('done', signed_in=False)
        sleep = fake.sleep
        fake.sleep = lambda s: (sleep(s), fake.now == 100 and fake.connection(True))
        self.download(fake)
        self.assertEqual(self.asked(), ['Sign in to Steam'])

    def test_no_steam(self):
        with self.assertRaises(TimeoutError):
            self.download(Steam(there=False))
        self.assertEqual(self.asked(), ['Install Steam'])

    def test_account_gets_the_game(self):
        fake = Steam('no game', 'no game', 'done')
        self.download(fake)
        self.assertEqual(fake.sent, 3)
        self.assertEqual(set(self.asked()), {'This Steam account does not have Rocksmith+'})

    def test_gives_up(self):
        with self.assertRaisesRegex(install.Stop, 'no connection'):
            self.download(Steam('failed', 'failed', 'failed'))

    def test_stalled(self):
        fake = Steam('stuck')
        with self.assertRaises(TimeoutError):
            self.download(fake)
        self.assertEqual((fake.sent, self.asked()), (1, ['The download has stopped moving']))

    def test_steam_does_not_react(self):
        fake = Steam('deaf')
        with self.assertRaises(TimeoutError):
            self.download(fake)
        self.assertEqual(self.said[-1]['copy'], f'download_depot 2834910 2834911 {steam.MANIFEST}')

    def test_another_version(self):
        self.game.mkdir()
        (self.game / 'mine').touch()
        with self.assertRaisesRegex(install.Stop, 'another version'):
            self.download(Steam('other'))
        self.assertTrue((self.game / 'mine').exists())

    def test_the_version_before_stays_playable(self):
        work, old = self.d / 'work', self.d / 'previous'
        for name in ('program.dylib', 'workshop/files/Resources.zip'):
            (work / name).parent.mkdir(parents=True, exist_ok=True)
            (work / name).write_text('old')
        install.keep(self.game, work)
        self.assertFalse(old.exists())                          # no update
        (old / 'app').mkdir(parents=True)
        install.keep(self.game, work)
        for name in ('program.dylib', 'workshop/files/Resources.zip'):
            (work / name).write_text('new')
        install.keep(self.game, work)                           # stopped and started again: not the new ones now
        self.assertEqual({(old / 'work' / n).read_text() for n in ('program.dylib', 'workshop/files/Resources.zip')}, {'old'})
        (work / 'player/x').touch()
        self.assertTrue((old / 'work/player/x').exists())
        self.game.mkdir()
        (self.game / 'mine').touch()
        self.download(Steam('done'))                            # with another version of the game
        self.assertTrue((old / 'game/mine').exists())
        self.assertEqual((self.game / 'Rocksmith+.exe').read_bytes(), GAME)

    def test_disk_full(self):
        self.patch(steam, 'SPARE', 1 << 60)
        with self.assertRaisesRegex(install.Stop, 'GB free'):
            self.download(Steam('done'))

    def test_a_failed_copy_keeps_the_name_out_of_the_log(self):
        out = io.StringIO()
        steam.folder().mkdir(parents=True)
        (steam.folder() / 'x').touch()
        (steam.folder() / 'x').chmod(0)                         # cp says so, with the whole path
        with mock.patch.object(Path, 'home', lambda: self.d):
            j = journal.Journal(out)
        with mock.patch.object(sys, 'stderr', j), self.assertRaisesRegex(steam.Failed, 'could not be copied'):
            steam.take(self.game)
        self.assertRegex(out.getvalue(), 'cp: ~/Steam/.*Permission denied')
        self.assertNotIn(str(self.d), out.getvalue())

    def test_room_for_what_is_left(self):
        work = self.d / 'work'
        for name in ('game/exe', 'work/lifted/part0001.o', 'work/program.c', 'work/player/song', 'work/runs/run-1/native.log'):
            (self.d / name).parent.mkdir(parents=True, exist_ok=True)
            (self.d / name).write_bytes(b'x' * 100_000)
        there = sum(steam.used(self.d / x) for x in ('game', 'work/lifted', 'work/program.c'))
        self.assertGreaterEqual(there, 300_000)
        self.patch(install, 'ROOM', 9_000_000)
        self.assertEqual(install.room(self.game, work), 9_000_000 - there)
        self.patch(install, 'ROOM', 90_000)
        self.assertEqual(install.room(self.game, work), 10_000)         # never nothing: files are written anew
        self.assertEqual(install.room(self.d / 'none', self.d / 'work/runs/run-1'), 10_000)


class Tools(unittest.TestCase):
    """What is on the Mac after so many seconds: {seconds: {folder: (version, what is wrong with it)}}."""
    def find(self, then, chosen='/Xcode'):
        self.now, self.asked = 0, []
        on = lambda: then[max(t for t in then if t <= self.now)]      # noqa: E731

        def sleep(s):
            self.now += s
            if self.now > 1000:
                raise TimeoutError
        for name, what in dict(folders=lambda: [Path(chosen), compiler.TOOLS], there=lambda f: str(f) in on(), version=lambda f: on()[str(f)][0],
                               wrong=lambda f: on()[str(f)][1]).items():
            p = mock.patch.object(compiler, name, what)
            p.start()
            self.addCleanup(p.stop)
        for name, what in dict(sleep=sleep, monotonic=lambda: self.now).items():
            p = mock.patch.object(compiler.time, name, what)
            p.start()
            self.addCleanup(p.stop)
        say = install.asks(install.changes())
        with mock.patch.object(install, 'say', lambda **w: self.asked.append(w)):
            return str(compiler.find(say))

    def titles(self):
        return [x['ask'] for x in self.asked]

    def test_there_already(self):
        self.assertEqual(self.find({0: {'/Xcode': (21, '')}}), '/Xcode')
        self.assertEqual(self.asked, [])

    def test_installed_while_we_wait(self):
        tools = str(compiler.TOOLS)
        self.assertEqual(self.find({0: {}, 300: {tools: (0, '')}, 310: {tools: (21, 'no arm_neon.h')}, 320: {tools: (21, '')}}), tools)
        self.assertEqual(self.titles(), ["Install Apple's Command Line Tools"])
        self.assertEqual(self.asked[0]['start'], ['/usr/bin/xcode-select', '--install'])

    def test_xcode_without_its_licence(self):
        tools = str(compiler.TOOLS)
        self.assertEqual(self.find({0: {'/Xcode': (0, ''), tools: (21, '')}}), tools)

    def test_too_old(self):
        tools = str(compiler.TOOLS)
        self.assertEqual(self.find({0: {tools: (14, '')}, 60: {tools: (21, '')}}), tools)
        self.assertEqual(self.titles(), ["Update Apple's Command Line Tools"])

    def test_broken(self):
        with self.assertRaisesRegex(compiler.Failed, 'cannot find ld'):
            self.find({0: {str(compiler.TOOLS): (21, 'cannot find ld')}})

    def test_the_ones_on_this_mac(self):
        folder = compiler.find(lambda **w: self.fail(w))
        self.assertIn('error', compiler.run(folder, '/usr/bin/clang', '-c', '/nonexistent.c').stdout)


class Whole(unittest.TestCase):
    """install.py as the app starts it, with a conversion of a few lines in the place of recomp/build.py."""
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.d = Path(d.name)

    def start(self, build):
        """In a home folder of its own, to see that its name stays out of the log."""
        home = self.d / 'someone'
        (home / 'game').mkdir(parents=True)
        (home / 'game/Rocksmith+.exe').write_bytes(GAME)
        for name in ('app', 'recomp'):
            (self.d / name).mkdir()
            for f in (ROOT / name).iterdir():
                if f.name != 'build.py':
                    (self.d / name / f.name).symlink_to(f)
        (self.d / 'app/install.py').unlink()
        (self.d / 'app/install.py').write_text((ROOT / 'app/install.py').read_text().replace(
            'ROOM = 9 << 30', f'ROOM = 0\nprograms.GAME.sha256 = "{hashlib.sha256(GAME).hexdigest()}"\ncompiler.find = lambda ask: Path("/tools")'))
        (self.d / 'recomp/build.py').write_text('import os, sys, time\nname = sys.argv[1]\ndef say(x): print(x, flush=True)\n' + build)
        self.home = home
        return subprocess.Popen([sys.executable, self.d / 'app/install.py'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                env={'HOME': str(home), 'PATH': '/usr/bin:/bin', 'RSPLUS_GAME': str(home / 'game'), 'RSPLUS_WORK': str(home / 'work'), 'RSPLUS_VERSION': '9.9'})

    def end(self, p):
        out, log = p.communicate(timeout=60)
        self.assertNotIn(str(self.home), log)
        return [json.loads(x) for x in out.splitlines()], log

    def test_goes_on_to_the_end(self):
        said, log = self.end(self.start("""
say('step unpack'); say('lift: 3 slices')
for i in range(5): say(f'step read {i}/4')
for i in range(9): say(f'step compile {i}/8')
say('step link')
"""))
        self.assertEqual(said[-1], {'ready': True})
        parts = [x['part'] for x in said if 'step' in x]
        self.assertEqual(parts, sorted(parts))
        self.assertTrue(parts[0] == 0 and 0.99 < parts[-1] <= 1, parts)
        self.assertIn('Compiling it for this Mac, part 3 of 8', [x.get('detail') for x in said])
        for what in ('version 9.9', 'macOS', 'GB free', 'the right version', 'lift: 3 slices', 'part 3 of 8', 'ready'):
            self.assertIn(what, log)

    def test_what_went_wrong_is_in_the_log(self):
        said, log = self.end(self.start("""
say('step compile 3/8')
raise RuntimeError('clang ended with 1 for ' + os.environ['RSPLUS_WORK'] + '/part0004.c: error: too bad')
"""))
        self.assertIn('could not be converted', said[-1]['error'])
        for what in ('Traceback', 'clang ended with 1 for ~/work/part0004.c: error: too bad', 'build.py ended with 1', 'swap', 'FAILED'):
            self.assertIn(what, log)

    def test_a_full_disk(self):
        said, _ = self.end(self.start("say('OSError: [Errno 28] No space left on device'); sys.exit(1)"))
        self.assertEqual(said[-1]['error'], 'The disk is full.')

    def test_not_foreseen(self):
        p = self.start('')
        (self.home / 'work').write_text('a file where the folder should be')
        said, log = self.end(p)
        self.assertIn('error', said[-1])
        self.assertIn('Traceback', log)

    def test_stopped(self):
        p = self.start("say('step compile 3/8'); time.sleep(60)")
        while 'part 3 of 8' not in p.stdout.readline():
            pass
        t = time.monotonic()
        p.send_signal(signal.SIGTERM)
        said, log = self.end(p)
        self.assertLess(time.monotonic() - t, 5)
        self.assertEqual(p.returncode, 1)
        self.assertEqual([x for x in said if 'error' in x], [])
        self.assertIn('stopped by the player', log)


class Log(unittest.TestCase):
    def test_lines(self):
        out = io.StringIO()
        j = journal.Journal(out)
        j.write(f'one\ntwo {Path.home()}')
        j.write('/x\n')
        self.assertRegex(out.getvalue(), r'^\d\d:\d\d:\d\d  one\n\d\d:\d\d:\d\d  two ~/x\n$')

    def test_a_disk_with_no_room_for_it(self):
        class Full(io.StringIO):
            def write(self, *_):
                raise OSError(28, 'No space left on device')
            flush = write
        j = journal.Journal(Full())
        j.write('one\n')
        with mock.patch.object(sys, 'stderr', j):
            journal.log('two')

    def test_never_a_reason_to_stop(self):
        self.assertIn('NotFound', journal.ask('/nonexistent'))
        self.assertIn('GB free', journal.disk(Path('/nonexistent/folder')))


if __name__ == '__main__':
    unittest.main()
