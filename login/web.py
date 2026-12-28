"""Sign in to Ubisoft directly over HTTPS, with no Ubisoft Connect, Wine or Windows game.

This gives the native build a `/v3/profiles/sessions` object: a ubi_v1 ticket, sessionId,
sessionKey and the account's ids. native/pc_net.c answers the game's own session request with it.

The player signs in on Ubisoft's own page (websignin.m, built as rsplus-websignin), with an email or through PlayStation, Facebook
and the like. This module gets the session that the page was given.

If the page does not work, the player can type the email, password and (if the account has two-step) the code into small macOS
windows of ours (signin.m and twofa.m, built as rsplus-signin and rsplus-2fa). This module then
reads them from a pipe, POSTs them to public-ubiservices.ubi.com exactly as a Ubisoft client
would, keeps only the session the service returns, and overwrites the password once it is sent.
Nothing is written to disk, and no ticket, key or password is ever printed.

Why a non-Rocksmith+ app id: the game's own PC app id refuses a real account's password login
(307 to a Ubisoft test host, then 403 error 9999); Ubisoft's launcher app id is the one that
accepts email+password+two-step for real accounts. Ubisoft's common services accept the session it
gives, but the game's own server refuses it (401, error 203001). So _trade() then asks for a
session under the game's own id, which that server accepts.
"""
import base64
import http.client
import json
import os
from pathlib import Path
import queue
import ssl
import subprocess
import sys
import threading
import urllib.error
import urllib.request


class Failed(Exception):
    pass


class Cancelled(Failed):
    pass


class Unreachable(Failed):
    """No answer from Ubisoft, so it says nothing about the login itself."""


# What the game reads from a session, all of it from Ubisoft's answer. Nothing is made up here.
FIELDS = ('platformType', 'ticket', 'twoFactorAuthenticationTicket', 'profileId', 'userId', 'nameOnPlatform',
          'environment', 'expiration', 'spaceId', 'clientIp', 'clientIpCountry', 'serverTime', 'sessionId', 'sessionKey')
NEEDED = ('ticket', 'sessionId', 'sessionKey', 'profileId', 'expiration', 'nameOnPlatform')


def build_session(f):
    """The /v3/profiles/sessions object for the game: Ubisoft's answer without the remember-me token."""
    out = {k: f[k] for k in FIELDS if k in f}
    out['userId'] = f.get('userId') or f['profileId']
    out['rememberMeTicket'] = None
    return json.dumps(out, separators=(',', ':'))


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *_):
        return None                                # a redirect target must never see the credentials


# A Ubisoft app id whose authentication service accepts a real account's email+password login.
# Probed 2026-12-26 with throwaway creds: this one reaches credential validation at the production
# host (401 "Invalid credentials"), with no redirect to a test host. The old community id
# 39baebad... is now rejected (400 "Ubi-AppId header is invalid"); b8fde481/685a3038 give an
# empty 403 (looks anti-bot); 314d4fef has authentication disabled (403 error 1002). Override with
# PC_UBI_APPID to try another, e.g. the game's own PC app id.
APPID = os.environ.get('PC_UBI_APPID', 'f68a4bb5-608a-4ff2-8123-be8ef797e0a6')
# For Ubisoft's own page (websignin.m): the ID decides which other services it offers. This one has Facebook, Xbox, PlayStation, Twitch
# and Steam, seen 2026-12-28 in the page's public settings (connect.ubisoft.com/v2/webauth/public/config?appId=ID). APPID has none.
WEB_APPID = os.environ.get('PC_UBI_WEB_APPID', '1068ef52-dfd2-4e62-8ac9-37a47e6c0b78')
GAME_APPID = '172517d7-64e7-4bb4-9f94-a2bca0af2286'         # Rocksmith+ for PC, "Ibex PC" at Ubisoft
HOST = os.environ.get('PC_UBI_HOST', 'public-ubiservices.ubi.com')
UA = os.environ.get('PC_UBI_UA', 'rsplus-native/0.1')      # honest; not a spoofed browser


class WebSession:
    """sign_in() returns the first lines for the game; pass_on() feeds them to it through a pipe."""

    def __init__(self, signin_exe, twofa_exe, remember_exe, vault_exe, web_exe, say=print):
        self.signin_exe = Path(signin_exe)
        self.twofa_exe = Path(twofa_exe)
        self.remember_exe = Path(remember_exe)
        self.vault_exe = Path(vault_exe)
        self.web_exe = Path(web_exe)
        self.say = say
        self.lines = queue.Queue()     # launch.py's pass_on drains this; a web login sends nothing later

    # --- the small windows, each writes its fields to a pipe and nothing else ---
    def _ask(self, exe, env=None):
        if not exe.exists():
            raise Failed(f'{exe.name} is not built')
        full = dict(os.environ)
        if env:
            full.update(env)
        proc = subprocess.Popen([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=full)

        def pass_on():                             # not by itself: launch.py keeps the player's name out of its log
            for line in proc.stderr:
                line = line.decode('utf-8', 'replace')
                if exe != self.web_exe:
                    sys.stderr.write(line)
                elif line.startswith('[page] '):   # no others: WebKit's own messages may name an address with a token in it
                    self.say(line.rstrip())
        listener = threading.Thread(target=pass_on, daemon=True)
        listener.start()
        with proc:
            data = proc.stdout.read()              # as it comes: a session may not fit in a pipe
            proc.wait()
            listener.join(2)
        if proc.returncode == 4:
            raise Failed("Ubisoft's page ended without a session")
        if proc.returncode:
            raise Cancelled('cancelled')
        return data.decode('utf-8', 'replace').split('\n')

    # --- the saved login, kept in the Keychain by rsplus-vault (a remember-me ticket, no password) ---
    def _vault(self, *args, data=None):
        if not self.vault_exe.exists():
            return 1, b''
        r = subprocess.run([str(self.vault_exe), *args], input=data,
                           stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        return r.returncode, r.stdout

    def _vault_get(self):
        rc, out = self._vault('get')
        if rc != 0 or not out.strip():
            return None
        try:
            d = json.loads(out.decode('utf-8', 'replace'))
        except ValueError:
            return None
        return d if d.get('ticket') else None

    def _vault_set(self, d):
        return self._vault('set', data=json.dumps(d).encode())[0] == 0

    def _vault_del(self):
        return self._vault('del')[0] == 0

    # --- one POST /v3/profiles/sessions; returns (status, parsed-json). Never logs the body. ---
    def _post(self, authorization, code=None, appid=APPID, body=b'{"rememberMe": true}'):
        headers = {
            'Content-Type': 'application/json',
            'Accept': 'application/json',
            'Ubi-AppId': appid,
            'Ubi-RequestedPlatformType': 'uplay',
            'User-Agent': UA,
            'Authorization': authorization,
        }
        if code is not None:
            headers['Ubi-2faCode'] = code
        req = urllib.request.Request(f'https://{HOST}/v3/profiles/sessions',
                                     data=body,
                                     headers=headers, method='POST')
        return self._send(req)

    def _open(self, req, timeout):
        https = urllib.request.HTTPSHandler(context=ssl.create_default_context())
        return urllib.request.build_opener(_NoRedirect(), https).open(req, timeout=timeout)

    def _send(self, req, timeout=30):
        try:
            try:
                with self._open(req, timeout) as resp:
                    return resp.status, self._json(resp.read())
            except urllib.error.HTTPError as e:
                return e.code, self._json(e.read())
        except (OSError, http.client.HTTPException) as e:      # URLError and timeouts are OSErrors
            raise Unreachable(f'no answer from {HOST}: {getattr(e, "reason", None) or type(e).__name__}') from None

    @staticmethod
    def _json(raw):
        try:
            obj = json.loads(raw.decode('utf-8', 'replace'))
        except ValueError:
            return {}
        return obj if isinstance(obj, dict) else {}

    @staticmethod
    def _why(status, obj):
        bits = [f'POST /v3/profiles/sessions: HTTP {status}']
        if status == 200:
            bits.append('but no session in the answer')
        if status == 401:
            bits.append('Ubisoft rejected the sign-in')
        if status == 429:
            bits.append('too many attempts, wait before trying again')
        if obj.get('errorCode') is not None:
            bits.append(f'error {obj["errorCode"]}')
        if status in (301, 302, 303, 307, 308):
            bits.append('redirected (app id not for real-account login?)')
        return ', '.join(bits)

    def _trade(self, obj):
        """Ask Ubisoft for a session under the game's own ID, as its sign-in page renews a ticket."""
        self.say(f'asking for a session under the game\'s own ID, {GAME_APPID[:8]}\u2026')
        status, new = self._post('ubi_v1 t=' + obj['ticket'], appid=GAME_APPID, body=b'')
        if status == 200 and new.get('ticket'):
            return new
        raise Failed('no session under the game\'s own ID: ' + self._why(status, new)
                     + (', asks for two-step' if new.get('twoFactorAuthenticationTicket') else ''))

    def _finish(self, obj):
        obj = self._trade(obj)
        missing = [k for k in NEEDED if not obj.get(k)]
        if missing:
            raise Failed('the session Ubisoft returned is missing ' + ', '.join(missing))
        uid = obj['profileId']
        name = ''.join(c for c in obj['nameOnPlatform'] if c.isprintable())     # one line for the game
        session = build_session(obj)
        self.say('signed in; have a Ubisoft session (ticket and keys not shown)')
        return f'user {uid} {name}\nsession {session}\nticket intercepted\n'

    def sign_in(self):
        """Pick the right door: a saved login if there is one, otherwise Ubisoft's page."""
        saved = self._vault_get()                  # {email, ticket, auto} or None
        while True:
            if not saved:
                return self._new_login()
            env = {'RSPLUS_SAVED_EMAIL': saved.get('email', ''), 'RSPLUS_AUTO': '1' if saved.get('auto') else ''}
            word = next((p.strip() for p in self._ask(self.remember_exe, env=env) if p.strip()), '')
            if word in ('remember', 'remember auto'):
                auto = word.endswith('auto')
                if auto != bool(saved.get('auto')):
                    saved['auto'] = auto
                    if not self._vault_set(saved):
                        self.say('could not update the saved login in the Keychain')
                try:
                    obj = self._use_ticket(saved)
                except Unreachable:
                    raise                          # the password would not get through either
                except Failed as e:
                    self.say(f'the saved login did not work ({e}); please sign in again')
                    saved = None
                else:
                    return self._finish(obj)       # outside the try: what fails now is not the saved login
            elif word == 'forget':
                self.logout()
                saved = None
            elif word == 'different':
                saved = None                       # keep the saved login until a new one is saved
            else:
                raise Failed('cancelled')

    def _use_ticket(self, saved):
        self.say('signing in with the saved login (no password, no two-step)')
        status, obj = self._post('rm_v1 t=' + saved['ticket'], appid=saved.get('appid', APPID))     # a token is for one app ID
        if status == 200 and obj.get('ticket'):
            rm = obj.get('rememberMeTicket')       # Ubisoft may hand back a fresh one; keep it current
            if rm and rm != saved['ticket']:
                if not self._vault_set({**saved, 'ticket': rm}):
                    self.say('could not update the saved login in the Keychain')
            return obj
        raise Failed(self._why(status, obj))

    def _new_login(self):
        """Ubisoft's page first. Each window has a button for the other one, and then gives None here."""
        while True:
            done = self._page_login() or self._password_login()
            if done:
                return done

    def _password_login(self):
        self.say('asking for the Ubisoft account in our own window')
        parts = self._ask(self.signin_exe, env={'RSPLUS_WEB': '1'})
        if parts and parts[0].strip() == 'web':
            return None
        if not parts or parts[0].strip() != 'login':
            raise Failed('no sign-in details given')
        email = parts[1] if len(parts) > 1 else ''
        password = parts[2] if len(parts) > 2 else ''
        save = len(parts) > 3 and parts[3].strip() == '1'
        auto = len(parts) > 4 and parts[4].strip() == '1'
        if not email or not password:
            raise Failed('no email or password given')
        authorization = 'Basic ' + base64.b64encode(f'{email}:{password}'.encode()).decode()
        parts[2] = password = ''                   # drop the password reference as soon as it is encoded
        self.say(f'signing in to {HOST} as app {APPID[:8]}\u2026')
        status, obj = self._post(authorization)
        authorization = ''
        if status == 200 and obj.get('ticket'):
            self._save_if(save, auto, email, obj)
            return self._finish(obj)
        two = obj.get('twoFactorAuthenticationTicket') if status == 200 else None
        if two:
            self.say('Ubisoft asks for a two-step verification code')
            code = next((p for p in self._ask(self.twofa_exe) if p.strip()), '').strip().replace(' ', '')
            if not code:
                raise Failed('no two-step code given')
            status, obj = self._post('ubi_2fa_v1 t=' + two, code=code)
            if status == 200 and obj.get('ticket'):
                self._save_if(save, auto, email, obj)
                return self._finish(obj)
        raise Failed(self._why(status, obj))

    def _page_login(self):
        """Ubisoft's own page. It gives the same kind of session as our own window does."""
        self.say(f"opening Ubisoft's sign-in page as app {WEB_APPID[:8]}\u2026")
        said = self._ask(self.web_exe, env={'RSPLUS_APPID': WEB_APPID})
        if said[0].strip() == 'own':
            return None
        try:
            got = json.loads(said[0])
            obj, remember = got['login'], got.get('remember') or {}
            if not obj['ticket']:
                raise KeyError
        except (ValueError, KeyError, TypeError, AttributeError):
            raise Failed("no session from Ubisoft's page") from None       # what it did say stays out of the log
        self.say("signed in on Ubisoft's page")
        if got.get('save'):
            rm = remember.get('rememberMeTicket') or self._ask_to_remember(obj)
            email = remember.get('email') or obj.get('email') or obj.get('nameOnPlatform') or ''
            self._save_if(True, got.get('auto'), email, {'rememberMeTicket': rm}, WEB_APPID)
        return self._finish(obj)

    def _ask_to_remember(self, obj):
        """The page asks for a remember-me token only with an e-mail sign-in. Ask once ourselves; without it, only the saving fails."""
        try:
            status, new = self._post('ubi_v1 t=' + obj['ticket'], appid=WEB_APPID)
        except Unreachable:
            return None
        return new.get('rememberMeTicket') if status == 200 else None

    def _save_if(self, save, auto, email, obj, appid=APPID):
        if not save:
            return
        rm = obj.get('rememberMeTicket')
        if not rm:
            self.say('Ubisoft returned no remember-me token, so this login was not saved')
            return
        entry = {'email': email, 'ticket': rm, 'auto': bool(auto)}
        if appid != APPID:
            entry['appid'] = appid
        if not self._vault_set(entry):
            self.say('the Keychain refused, so this login was not saved')
            return
        self.say('saved this login to the Keychain' + (', auto sign-in on' if auto else ''))

    def logout(self):
        """Forget the saved login on this Mac, and say whether that worked. Works with no window (launch.py --logout). Ubisoft has no
        request we know of that cancels the token itself: DELETE /v3/profiles/sessions answers 405 to it."""
        had = self._vault_get()
        gone = self._vault_del()
        if not gone:
            self.say('the Keychain refused: the saved login may still be there')
        else:
            self.say('forgot the saved login on this Mac' if had else 'no saved login could be read; nothing is saved now')
        return gone

    def pass_on(self, fd, first):
        """Give the game FIRST and whatever comes later (nothing, here). Owns FD."""
        def loop():
            with open(fd, 'w', encoding='utf-8', newline='\n') as f:
                line = first
                while line:
                    try:
                        f.write(line)
                        f.flush()
                    except OSError:
                        return
                    line = self.lines.get()
        threading.Thread(target=loop, daemon=True).start()
