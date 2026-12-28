"""The window with Ubisoft's page (login/websignin.m), built to open a small page on this Mac instead. Windows show for a moment."""
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from login.web import WEB_APPID, Cancelled, Failed, WebSession  # noqa: E402

DONE = "location.href = new URLSearchParams(location.search).get('nextUrl')"
SESSION = "localStorage.setItem('PRODloginData', JSON.stringify({ticket: 'T' + 'x'.repeat(100000), nameOnPlatform: 'Ääni'}));"
PAGES = {
    # as Ubisoft's page does it: another window signs in and tells this one, which keeps the session and goes on
    'popup': "addEventListener('message', e => { if (e.data == 'token') { " + SESSION + "sessionStorage.x = 1; " + DONE + " } }); open('/other', 'x', 'width=300,height=300')",
    'remember': SESSION + "localStorage.setItem('PRODrememberMe', JSON.stringify({rememberMeTicket: 'R', email: 'a@example.com'}));" + DONE,
    'none': DONE,
    'broken': "localStorage.setItem('PRODloginData', '{');" + DONE,
    'cancel': SESSION + DONE + " + '?isCanceling=true'",
    'trace': "document.body.innerHTML = '<input value=SECRET><p class=error>Wrong a@example.com!</p>'; dispatchEvent(new Event('dd_blocked')); dispatchEvent(new Event('dd_response_passed')); localStorage.setItem('PRODloginData', "
             "JSON.stringify({ticket: 'SECRET'})); history.replaceState(0, '', '/link' + location.search); setTimeout(() => { " + DONE + " }, 2500)",
    'elsewhere': "location.href = 'https://example.invalid/'; setTimeout(() => { " + SESSION + DONE + " }, 300)",
}


class Window(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        d = tempfile.TemporaryDirectory()
        cls.addClassCleanup(d.cleanup)
        cls.exe = Path(d.name) / 'rsplus-websignin'
        subprocess.run(['clang', '-DRSPLUS_TEST', '-fobjc-arc', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', '-o', cls.exe, ROOT / 'login/websignin.m',
                        '-framework', 'Cocoa', '-framework', 'WebKit'], check=True)

    def open(self, kind, **env):
        self.seen, self.said = [], []
        seen = self.seen

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                seen.append((self.path, self.headers.get('User-Agent')))
                script = "opener.postMessage('token', '*'); close()" if self.path == '/other' else PAGES[kind]
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.end_headers()
                self.wfile.write(f'<!doctype html><body><script>{script}</script>'.encode())

            def log_message(self, *_):
                pass

        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        web = WebSession('signin', '2fa', 'remember', 'vault', self.exe, lambda *x: self.said.append(' '.join(x)))
        return web._ask(self.exe, env={'RSPLUS_APPID': WEB_APPID, 'RSPLUS_TEST_PAGE': f'http://127.0.0.1:{server.server_port}', **env})

    def test_another_window_signs_in(self):
        got = json.loads(self.open('popup')[0])
        self.assertEqual((len(got['login']['ticket']), got['login']['nameOnPlatform']), (100001, 'Ääni'))      # more than a pipe holds
        self.assertEqual((got['remember'], got['save'], got['auto']), (None, False, False))
        first, agent = self.seen[0]
        self.assertTrue(first.startswith(f'/login?appId={WEB_APPID}&lang='), first)
        self.assertIn('rsplus-native', agent)
        self.assertIn('/other', [p for p, _ in self.seen])

    def test_trace_names_the_window(self):
        self.open('popup', PC_PAGE_TRACE='1')
        self.assertIn('[page] opens a window at 127.0.0.1/other', self.said)
        self.assertIn('[page] that window closed', self.said)

    def test_remembered(self):
        got = json.loads(self.open('remember', RSPLUS_TEST_SAVE='1')[0])
        self.assertEqual((got['remember'], got['save']), ({'rememberMeTicket': 'R', 'email': 'a@example.com'}, True))

    def test_nothing_is_kept(self):
        self.open('remember')
        with self.assertRaisesRegex(Failed, 'without a session'):
            self.open('none')

    def test_broken_storage(self):
        with self.assertRaisesRegex(Failed, 'without a session'):
            self.open('broken')

    def test_our_own_window_instead(self):
        self.assertEqual(self.open('none', RSPLUS_TEST_OWN='1'), ['own', ''])

    def test_cancelled_on_the_page(self):
        with self.assertRaises(Cancelled):
            self.open('cancel')

    def test_other_addresses_do_not_open(self):
        self.assertTrue(json.loads(self.open('elsewhere')[0])['login']['ticket'])

    def test_trace(self):
        self.open('trace', PC_PAGE_TRACE='1')
        for line in ('step /link', 'says: Wrong E-MAIL', 'robot check: dd_blocked', "we say: Ubisoft's robot check passed. Click Log in, or the service's button, again.", 'has a session', 'goes to ubisoft.com'):
            self.assertIn('[page] ' + line, self.said)
        self.assertNotIn('SECRET', ' '.join(self.said))
        self.assertNotIn('example.com', ' '.join(self.said))
        self.open('remember')
        self.assertEqual(self.said, [])                    # only when asked for

    def test_only_into_a_pipe(self):
        self.assertEqual(subprocess.run([self.exe], stdout=subprocess.DEVNULL, env=dict(os.environ)).returncode, 3)


if __name__ == '__main__':
    unittest.main()
