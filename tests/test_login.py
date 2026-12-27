"""The sign-in flow against made-up answers: no network, windows or Keychain."""
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from login.web import Failed, WebSession  # noqa: E402

GOOD = {'ticket': 'T', 'sessionId': 'S', 'sessionKey': 'K', 'profileId': 'P', 'nameOnPlatform': 'Name',
        'rememberMeTicket': 'R2'}


class Fake(WebSession):
    def __init__(self, answers, windows, saved=None):
        super().__init__('signin', '2fa', 'remember', 'vault', lambda *x: self.said.append(' '.join(map(str, x))))
        self.said, self.sent, self.saved = [], [], saved
        self.answers, self.windows = list(answers), list(windows)

    def _ask(self, exe, env=None):
        return list(self.windows.pop(0))        # the password is wiped from it after use

    def _post(self, authorization, code=None):
        self.sent.append((authorization.split(' ')[0], code))
        return self.answers.pop(0)

    def _vault_get(self):
        return self.saved

    def _vault_set(self, d):
        self.saved = d

    def _vault_del(self):
        self.saved = None

    def _delete_session(self, authorization):
        self.sent.append(('DELETE', None))


LOGIN = ['login', 'a@example.com', 'secret', '0', '0']


class SignIn(unittest.TestCase):
    def check(self, text):
        user, session, last = text.rstrip('\n').split('\n')
        self.assertEqual(user, 'user P Name')
        self.assertEqual(json.loads(session.removeprefix('session '))['ticket'], 'T')
        self.assertEqual(last, 'ticket intercepted')

    def test_password(self):
        s = Fake([(200, GOOD)], [LOGIN])
        self.check(s.sign_in())
        self.assertIsNone(s.saved)
        self.assertNotIn('secret', ' '.join(s.said))

    def test_two_step(self):
        s = Fake([(200, {'twoFactorAuthenticationTicket': 'X'}), (200, GOOD)], [LOGIN, ['123 456']])
        self.check(s.sign_in())
        self.assertEqual(s.sent, [('Basic', None), ('ubi_2fa_v1', '123456')])

    def test_saved_login_is_renewed(self):
        s = Fake([(200, GOOD)], [['remember']], {'email': 'a@example.com', 'ticket': 'R1', 'auto': False})
        self.check(s.sign_in())
        self.assertEqual((s.sent[0][0], s.saved['ticket']), ('rm_v1', 'R2'))

    def test_forget(self):
        s = Fake([(200, GOOD)], [['forget'], LOGIN], {'email': 'a@example.com', 'ticket': 'R1'})
        self.check(s.sign_in())
        self.assertIsNone(s.saved)
        self.assertEqual(s.sent[0][0], 'DELETE')

    def test_refused(self):
        with self.assertRaises(Failed):
            Fake([(401, {})], [LOGIN]).sign_in()


if __name__ == '__main__':
    unittest.main()
