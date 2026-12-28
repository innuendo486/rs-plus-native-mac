"""The download through Steam and the look for Apple's tools, with stand-ins for both. Nothing is opened or downloaded."""
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'app'), str(ROOT / 'recomp')]
import compiler  # noqa: E402
import install  # noqa: E402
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


if __name__ == '__main__':
    unittest.main()
