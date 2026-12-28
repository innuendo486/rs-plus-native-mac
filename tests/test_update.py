"""The updater (app/update.m) in a tiny app of its own, with a key made for the test and releases from this Mac."""
import base64
import functools
import http.server
import json
import os
from pathlib import Path
import plistlib
import subprocess
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[1]
MAIN = '''#import "update.h"
int main(void) { @autoreleasepool {
    update_check(^(NSDictionary *r) {
        if (!r) { puts("none"); exit(0); }
        printf("found %s: %s\\n", [r[@"version"] UTF8String], [r[@"notes"] UTF8String]);
        update_install(r, [NSBundle.mainBundle.bundleURL.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"previous/app"], ^(double part) { (void)part; }, ^(NSString *wrong) { puts(wrong ? wrong.UTF8String : "installed"); exit(0); });
    });
    [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:20]];
    puts("too late");
} }'''


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_):
        pass


class Update(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        d = cls.d = Path(cls.dir.name)
        cls.web = d / 'web'
        (cls.web / 'repos/o/r/releases').mkdir(parents=True)
        cls.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=cls.web))
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.site = f'http://localhost:{cls.server.server_port}'
        for name in ('ours', 'other'):
            subprocess.check_call(['openssl', 'ecparam', '-name', 'prime256v1', '-genkey', '-noout', '-out', d / name])
        der = subprocess.check_output(['openssl', 'ec', '-in', d / 'ours', '-pubout', '-outform', 'DER'], stderr=subprocess.DEVNULL)
        cls.key = base64.b64encode(der[-65:]).decode()
        (d / 'main.m').write_text(MAIN)
        subprocess.check_call(['clang', '-arch', 'arm64', '-fobjc-arc', '-I', ROOT / 'app', d / 'main.m', ROOT / 'app/update.m',
                               '-framework', 'Foundation', '-framework', 'Security', '-o', d / 'program'])

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.dir.cleanup()

    def app(self, where, version):
        c = where / 'Test.app/Contents'
        (c / 'MacOS').mkdir(parents=True)
        os.link(self.d / 'program', c / 'MacOS/Test')
        (c / 'Resources').mkdir()
        (c / 'Resources/of').write_text(version)
        (c / 'Info.plist').write_bytes(plistlib.dumps({
            'CFBundleIdentifier': 'local.test', 'CFBundleName': 'Test', 'CFBundleExecutable': 'Test', 'CFBundleVersion': version,
            'UpdateFrom': 'o/r', 'UpdateKey': self.key, 'UpdateSite': self.site, 'NSAppTransportSecurity': {'NSAllowsArbitraryLoads': True}}))
        return where / 'Test.app'

    def update(self, tag, holds, key='ours'):
        """What 0.9.0 says about a release of this name, and which version is there afterwards."""
        with tempfile.TemporaryDirectory(dir=self.d) as t:
            t = Path(t)
            subprocess.check_call(['ditto', '-c', '-k', '--keepParent', self.app(t / 'new', holds), self.web / 'Test.zip'])
            subprocess.check_call(['openssl', 'dgst', '-sha256', '-sign', self.d / key, '-out', self.web / 'Test.zip.sig', self.web / 'Test.zip'])
            (self.web / 'repos/o/r/releases/latest').write_text(json.dumps({'tag_name': tag, 'body': 'news', 'assets': [
                {'name': n, 'browser_download_url': f'{self.site}/{n}'} for n in ('Test.zip', 'Test.zip.sig')]}))
            here = self.app(t / 'here', '0.9.0')
            said = subprocess.run([here / 'Contents/MacOS/Test'], capture_output=True, text=True, timeout=30).stdout
            kept = t / 'here/previous/app/of'
            self.assertEqual(kept.exists() and kept.read_text(), '0.9.0' if 'installed' in said and 'not' not in said else False)
            return said, plistlib.loads((here / 'Contents/Info.plist').read_bytes())['CFBundleVersion']

    def test_newer(self):
        self.assertEqual(self.update('v0.10.0', '0.10.0'), ('found 0.10.0: news\ninstalled\n', '0.10.0'))

    def test_same_or_older(self):
        for tag in ('v0.9.0', 'v0.8.9'):
            self.assertEqual(self.update(tag, tag[1:]), ('none\n', '0.9.0'))

    def test_signed_by_another(self):
        said, now = self.update('v1.0.0', '1.0.0', key='other')
        self.assertIn('not the one that we released', said)
        self.assertEqual(now, '0.9.0')

    def test_old_one_under_a_new_name(self):
        said, now = self.update('v1.0.0', '0.8.0')
        self.assertIn('another version', said)
        self.assertEqual(now, '0.9.0')


if __name__ == '__main__':
    unittest.main()
