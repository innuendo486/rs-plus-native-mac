#!/usr/bin/env python3
"""app/launch.py with a small program in the game's place: its sandbox, what goes in the log, and the sign-out. No network."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recomp'))
import build  # noqa: E402

GAME = r'''
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int can(const char *path, int how) { int f = open(path, how, 0644); if (f >= 0) close(f); return f >= 0; }
int main(void) {
    char path[2000];
    printf("reads %d, writes %d", can("data.txt", O_RDONLY), can("new.txt", O_WRONLY | O_CREAT));
    snprintf(path, sizeof path, "%s/../../../outside.txt", getcwd(NULL, 0));
    printf(", outside %d\n", can(path, O_WRONLY | O_CREAT));
    fflush(stdout);
    if (can("crash", O_RDONLY)) raise(SIGKILL);
}
'''


class Launch(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory(prefix='Äänet "é" ', dir=Path.home() / 'Library/Caches')       # not in /var/folders: all may write there
        self.addCleanup(d.cleanup)
        self.d = Path(d.name)
        program = self.d / 'apps/rsplus-native.app/Contents/MacOS/rsplus-native'
        for x in (program.parent, self.d / 'game', self.d / 'work'):
            x.mkdir(parents=True)
        (self.d / 'game/data.txt').write_text('x')
        subprocess.run(['clang', '-w', '-x', 'c', '-', '-o', program], input=GAME, text=True, check=True)
        self.vault = self.d / 'apps/rsplus-vault'

    def run_it(self, *args, installed=True):
        env = {'HOME': str(Path.home()), 'PATH': '/usr/bin:/bin', 'RSPLUS_GAME': str(self.d / 'game'), 'RSPLUS_WORK': str(self.d / 'work' if installed else self.d / 'apps')}
        if installed:
            env['RSPLUS_APP'] = str(self.d / 'apps')
        return subprocess.run([sys.executable, ROOT / 'app/launch.py', *args], env=env, capture_output=True, text=True, timeout=60)

    def test_a_folder_with_other_letters(self):
        p = self.run_it()
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn('reads 1, writes 1, outside 0', p.stdout)
        self.assertIn('exit 0', p.stdout)

    def test_a_crash(self):
        (self.d / 'game/crash').touch()
        p = self.run_it('--tail', '200')
        self.assertEqual(p.returncode, 1)
        self.assertIn('exit -9', p.stdout)
        self.assertIn('reads 1', p.stdout)                      # the end of the game's own log
        self.assertRegex(p.stdout, r'work/runs/run-\w+\n')      # and where the rest is

    def test_sign_out(self):
        for status in (0, 1):
            self.vault.write_text(f'#!/bin/sh\n[ "$1" = get ] || exit {status}\n')
            self.vault.chmod(0o755)
            p = self.run_it('--logout')
            self.assertEqual(p.returncode, status)
            self.assertIn('refused' if status else 'nothing is saved now', p.stdout)

    def test_no_name_in_the_log(self):
        (self.d / 'work/runs').write_text('a file where the folder should be')
        p = self.run_it()
        self.assertIn('Traceback', p.stderr)
        self.assertIn('~/', p.stderr)
        self.assertNotIn(str(Path.home()), p.stderr)
        for line in p.stderr.splitlines():
            self.assertRegex(line, r'^\d\d:\d\d:\d\d  ')


class Headers(unittest.TestCase):
    def test_every_folder_counts(self):
        with tempfile.TemporaryDirectory() as d:
            folders = [Path(d) / x for x in 'abcd']
            for f in folders:
                f.mkdir()
                (f / 'x.h').write_text('1')
            before = build.headers_of(folders)
            (folders[0] / 'pc_imports.inc').write_text('only the library has it')
            self.assertEqual(build.headers_of(folders), before)
            (folders[3] / 'x.h').write_text('2')
            self.assertNotEqual(build.headers_of(folders), before)


if __name__ == '__main__':
    unittest.main()
