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
    printf("game audio %s\n", getenv("PC_AUDIO_BLOCK"));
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

    def run_it(self, *args, installed=True, block=None):
        env = {'HOME': str(Path.home()), 'PATH': '/usr/bin:/bin', 'RSPLUS_GAME': str(self.d / 'game'), 'RSPLUS_WORK': str(self.d / 'work' if installed else self.d / 'apps')}
        if installed:
            env['RSPLUS_APP'] = str(self.d / 'apps')
        if block is not None:
            env['PC_AUDIO_BLOCK'] = block
        return subprocess.run([sys.executable, ROOT / 'app/launch.py', *args], env=env, capture_output=True, text=True, timeout=60)

    def test_game_audio_default_and_opt_out(self):
        for installed in (False, True):
            for block in (None, '64', '128'):
                with self.subTest(installed=installed, block=block):
                    p = self.run_it(installed=installed, block=block)
                    self.assertEqual(p.returncode, 0, p.stderr)
                    self.assertIn('game audio ' + (block or '64') + '\n', p.stdout)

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


class Text(unittest.TestCase):
    def test_the_default_encoding_is_utf8(self):
        """C++ opens a file by converting its name from the default encoding: the Workshop did not start from a folder with an ä."""
        source = (ROOT / 'third_party/x64-mac-recomp/runtime/win32_64.c').read_text()
        start = source.index('static void w_MultiByteToWideChar(CPU64 *c, void *ud) {')
        program = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { uint64_t rax, rcx, rdx, r8, r9, more[2]; } CPU64;
static uint64_t win64_arg_i(CPU64 *c, int i) { return c->more[i - 4]; }
''' + source[start:source.index('\n}\n', start) + 3] + r'''
int main(void) {
    static const int pages[] = { 0, 1, 3, 65001, 1252 };
    for (int i = 0; i < 5; i++) {
        uint16_t out[8] = { 0 };
        CPU64 c = { .rcx = pages[i], .r8 = (uintptr_t)"\xc3\x84x\xe4", .r9 = 4, .more = { (uintptr_t)out, 8 } };
        w_MultiByteToWideChar(&c, 0);
        printf("%d:", pages[i]);
        for (int k = 0; k < (int)c.rax; k++) printf(" %x", out[k]);
        puts("");
    }
}'''
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['clang', '-w', '-x', 'c', '-', '-o', f'{d}/t'], input=program, text=True, check=True)
            said = subprocess.check_output([f'{d}/t'], text=True).splitlines()
        self.assertEqual(said, ['0: c4 78 e4', '1: c4 78 e4', '3: c4 78 e4', '65001: c4 78 e4', '1252: c3 84 78 e4'])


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
