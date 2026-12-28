"""The sign-in flow against made-up answers: no windows or Keychain, and no network but this Mac's own."""
import http.server
import json
from pathlib import Path
import sys
import threading
import unittest
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from app.gateway import allowed  # noqa: E402
from login.web import APPID, GAME_APPID, WEB_APPID, Cancelled, Failed, Unreachable, WebSession, _NoRedirect, build_session  # noqa: E402

GOOD = {'ticket': 'T', 'sessionId': 'S', 'sessionKey': 'K', 'profileId': 'P', 'nameOnPlatform': 'Name',
        'rememberMeTicket': 'R2', 'expiration': '2030-01-01T00:00:00.000Z', 'clientIpCountry': 'FI'}


class Fake(WebSession):
    def __init__(self, answers, windows, saved=None):
        super().__init__('signin', '2fa', 'remember', 'vault', 'web', lambda *x: self.said.append(' '.join(map(str, x))))
        self.said, self.sent, self.saved, self.locked = [], [], saved, False
        self.traded, self.trade, self.ids, self.asked = [], (200, GOOD), [], []
        self.answers, self.windows, self.keychain = list(answers), list(windows), True

    def _ask(self, exe, env=None):
        self.asked.append(exe.name)
        answer = self.windows.pop(0)
        if isinstance(answer, Exception):
            raise answer
        return list(answer)                     # the password is wiped from it after use

    def _post(self, authorization, code=None, appid=APPID, body=None):
        if appid == GAME_APPID:                               # the trade for a session under the game's own ID
            self.traded.append((authorization, appid, body))
            return self.trade
        self.sent.append((authorization.split(' ')[0], code))
        self.ids.append(appid)
        answer = self.answers.pop(0)
        if isinstance(answer, Exception):
            raise answer
        return answer

    def _vault_get(self):
        return self.saved

    def _vault_set(self, d):
        if self.keychain:
            self.saved = d
        return self.keychain

    def _vault_del(self):
        if not self.locked:
            self.saved = None
        return not self.locked


OWN = ['own', '']             # Ubisoft's page comes first; its button for our own window
LOGIN = ['login', 'a@example.com', 'secret', '0', '0']


def page(save=False, auto=False, remember=None, **login):
    """What websignin.m writes."""
    return [json.dumps({'login': {**GOOD, 'rememberMeTicket': '', 'ticket': 'PAGE', **login}, 'remember': remember, 'save': save, 'auto': auto}), '']


class SignIn(unittest.TestCase):
    def check(self, text):
        user, session, last = text.rstrip('\n').split('\n')
        self.assertEqual(user, 'user P Name')
        self.assertEqual(json.loads(session.removeprefix('session '))['ticket'], 'T')
        self.assertEqual(last, 'ticket intercepted')

    def test_password(self):
        s = Fake([(200, GOOD)], [OWN, LOGIN])
        self.check(s.sign_in())
        self.assertIsNone(s.saved)
        self.assertNotIn('secret', ' '.join(s.said))

    def test_two_step(self):
        s = Fake([(200, {'twoFactorAuthenticationTicket': 'X'}), (200, GOOD)], [OWN, LOGIN, ['123 456']])
        self.check(s.sign_in())
        self.assertEqual(s.sent, [('Basic', None), ('ubi_2fa_v1', '123456')])

    def test_saved_login_is_renewed(self):
        s = Fake([(200, GOOD)], [['remember']], {'email': 'a@example.com', 'ticket': 'R1', 'auto': False})
        self.check(s.sign_in())
        self.assertEqual((s.sent[0][0], s.saved['ticket']), ('rm_v1', 'R2'))

    def test_automatic_sign_in_on_and_off(self):
        for word, before in (('remember auto', False), ('remember', True)):
            s = Fake([(200, GOOD)], [[word]], {'email': 'a@example.com', 'ticket': 'R1', 'auto': before})
            self.check(s.sign_in())
            self.assertEqual(s.saved, {'email': 'a@example.com', 'ticket': 'R2', 'auto': not before})

    def test_forget(self):
        s = Fake([(200, GOOD)], [['forget'], OWN, LOGIN], {'email': 'a@example.com', 'ticket': 'R1'})
        self.check(s.sign_in())
        self.assertIsNone(s.saved)
        self.assertEqual([a for a, _ in s.sent], ['Basic'])

    def test_refused(self):
        with self.assertRaisesRegex(Failed, '401.*error 3'):
            Fake([(401, {'errorCode': 3})], [OWN, LOGIN]).sign_in()

    def test_session_is_ubisofts_own(self):
        out = json.loads(build_session(GOOD))
        self.assertEqual((out['clientIpCountry'], out['userId']), ('FI', 'P'))
        self.assertIsNone(out['rememberMeTicket'])          # the game does not need it
        self.assertNotIn('clientIp', out)                   # not in the answer, so not made up

    def test_trade(self):
        s = Fake([(200, {**GOOD, 'ticket': 'FIRST'})], [OWN, LOGIN])
        self.check(s.sign_in())                             # the game gets the second session
        self.assertEqual(s.traded, [('ubi_v1 t=FIRST', GAME_APPID, b'')])

    def test_trade_refused(self):
        s = Fake([(200, GOOD)], [OWN, LOGIN])
        s.trade = (403, {'errorCode': 4})
        with self.assertRaisesRegex(Failed, 'HTTP 403.*error 4'):
            s.sign_in()
        self.assertEqual(len(s.traded), 1)

    def test_trade_refused_with_saved_login_stops(self):
        s = Fake([(200, GOOD)], [['remember']], {'email': 'a@example.com', 'ticket': 'R1'})
        s.trade = (403, {})
        with self.assertRaisesRegex(Failed, 'HTTP 403'):
            s.sign_in()                                     # no second window, no second try
        self.assertEqual((len(s.sent), len(s.traded)), (1, 1))

    def test_incomplete_session(self):
        for field in ('sessionKey', 'profileId', 'expiration', 'nameOnPlatform'):
            with self.assertRaisesRegex(Failed, field):
                s = Fake([(200, GOOD)], [OWN, LOGIN])
                s.trade = (200, {**GOOD, field: None})
                s.sign_in()

    def test_name_stays_on_one_line(self):
        s = Fake([(200, GOOD)], [OWN, LOGIN])
        s.trade = (200, {**GOOD, 'nameOnPlatform': 'Na\nme'})
        self.check(s.sign_in())

    def test_save(self):
        for works in (True, False):
            s = Fake([(200, GOOD)], [OWN, ['login', 'a@example.com', 'secret', '1', '1']])
            s.keychain = works
            self.check(s.sign_in())
            self.assertEqual(s.saved, {'email': 'a@example.com', 'ticket': 'R2', 'auto': True} if works else None)
            self.assertEqual(any(t.startswith('saved this login') for t in s.said), works)

    def test_expired_saved_login_asks_again(self):
        s = Fake([(401, {}), (200, GOOD)], [['remember'], OWN, LOGIN], {'email': 'a@example.com', 'ticket': 'R1'})
        self.check(s.sign_in())
        self.assertEqual([a for a, _ in s.sent], ['rm_v1', 'Basic'])

    def test_no_network_does_not_ask_for_the_password(self):
        s = Fake([Unreachable('no answer')], [['remember']], {'email': 'a@example.com', 'ticket': 'R1'})
        with self.assertRaises(Unreachable):
            s.sign_in()
        self.assertEqual(s.saved['ticket'], 'R1')

    def test_page(self):
        s = Fake([], [page()])
        self.check(s.sign_in())
        self.assertEqual((s.asked, s.sent, s.saved), (['web'], [], None))
        self.assertEqual(s.traded, [('ubi_v1 t=PAGE', GAME_APPID, b'')])
        self.assertNotIn('PAGE', ' '.join(s.said))

    def test_page_closed(self):
        s = Fake([], [Cancelled('cancelled')])
        with self.assertRaises(Cancelled):
            s.sign_in()
        self.assertEqual((s.asked, s.sent), (['web'], []))

    def test_each_window_leads_to_the_other(self):
        s = Fake([], [OWN, ['web', ''], page()])
        self.check(s.sign_in())
        self.assertEqual((s.asked, s.sent), (['web', 'signin', 'web'], []))

    def test_page_without_a_session(self):
        for said in ([''], ['nonsense SECRET'], ['[]'], ['{"login": null}'], ['{"login": {"ticket": ""}}'], ['{"login": "SECRET"}']):
            s = Fake([], [said])
            with self.assertRaisesRegex(Failed, "no session from Ubisoft's page") as e:
                s.sign_in()
            self.assertNotIn('SECRET', str(e.exception) + ' '.join(s.said))
            self.assertEqual((s.sent, s.traded), ([], []))

    def test_page_saves_its_own_token(self):
        s = Fake([], [page(True, True, {'rememberMeTicket': 'RP', 'email': 'a@example.com'})])
        self.check(s.sign_in())
        self.assertEqual(s.saved, {'email': 'a@example.com', 'ticket': 'RP', 'auto': True, 'appid': WEB_APPID})
        self.assertEqual(s.sent, [])

    def test_page_without_a_token_asks_once(self):
        for answer, kept in (((200, GOOD), 'R2'), ((200, {}), None), ((403, {}), None), (Unreachable('no answer'), None)):
            s = Fake([answer], [page(True)])
            self.check(s.sign_in())                         # the sign-in goes on whatever the answer is
            self.assertEqual((s.sent, s.ids), ([('ubi_v1', None)], [WEB_APPID]))
            self.assertEqual(s.saved, {'email': 'Name', 'ticket': 'R2', 'auto': False, 'appid': WEB_APPID} if kept else None)

    def test_saved_token_is_used_with_its_own_id(self):
        for more, expected in (({}, APPID), ({'appid': WEB_APPID}, WEB_APPID)):
            s = Fake([(200, GOOD)], [['remember']], {'email': 'a@example.com', 'ticket': 'R1', 'auto': False, **more})
            self.check(s.sign_in())
            self.assertEqual(s.ids, [expected])
            self.assertEqual(s.saved, {'email': 'a@example.com', 'ticket': 'R2', 'auto': False, **more})

    def test_logout_says_what_happened(self):
        s = Fake([], [], {'email': 'a@example.com', 'ticket': 'R1'})
        self.assertTrue(s.logout())
        self.assertIsNone(s.saved)
        self.assertIn('forgot the saved login', ' '.join(s.said))
        self.assertNotIn('R1', ' '.join(s.said))

    def test_logout_refused(self):
        s = Fake([], [], {'email': 'a@example.com', 'ticket': 'R1'})
        s.locked = True
        self.assertFalse(s.logout())
        self.assertIn('refused', ' '.join(s.said))


class Http(unittest.TestCase):
    """The real request code against a small server on this Mac."""

    def setUp(self):
        self.seen = seen = []

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_POST(self):
                seen.append((self.path, self.headers.get('Authorization')))
                self.rfile.read(int(self.headers.get('Content-Length', 0)))
                if self.path == '/drop':
                    return
                self.send_response(302 if self.path == '/move' else 403)
                self.send_header('Location', '/elsewhere')
                self.end_headers()
                self.wfile.write(b'{"errorCode": 4}' if self.path == '/no' else b'[]')

            def do_GET(self):
                seen.append((self.path, self.headers.get('Authorization')))
                self.send_response(200)
                self.end_headers()

            def log_message(self, *_):
                pass

        self.server = http.server.HTTPServer(('127.0.0.1', 0), Handler)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.web = WebSession('signin', '2fa', 'remember', 'vault', 'web', lambda *_: None)
        self.web._open = lambda req, timeout: urllib.request.build_opener(_NoRedirect()).open(req, timeout=timeout)

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()

    def send(self, path):
        return self.web._send(urllib.request.Request(f'http://127.0.0.1:{self.server.server_port}{path}', data=b'{}',
                                                     headers={'Authorization': 'Basic x'}, method='POST'))

    def test_error_answer(self):
        self.assertEqual(self.send('/no'), (403, {'errorCode': 4}))

    def test_redirect_is_not_followed(self):
        self.assertEqual(self.send('/move'), (302, {}))
        self.assertEqual(self.seen, [('/move', 'Basic x')])

    def test_dropped_connection(self):
        with self.assertRaises(Unreachable):
            self.send('/drop')



class Hosts(unittest.TestCase):
    def test_only_ubisofts(self):
        for host in ('public-ubiservices.ubi.com', 'ubisoft.com', 'UBISTATIC2-A.akamaihd.net'):
            self.assertTrue(allowed(host, 443), host)
        for host in ('akamaihd.net', 'other.akamaihd.net', 'x.ubistatic2-a.akamaihd.net', 'evilubi.com', 'ubi.com.example.org', '127.0.0.1'):
            self.assertFalse(allowed(host, 443), host)
        self.assertFalse(allowed('ubisoft.com', 80))


if __name__ == '__main__':
    unittest.main()
