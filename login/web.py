"""Sign in to Ubisoft directly over HTTPS, with no Ubisoft Connect, Wine or Windows game.

This gives the native build a `/v3/profiles/sessions` object: a ubi_v1 ticket, sessionId,
sessionKey and the account's ids. native/pc_net.c answers the game's own session request with it.

The player types the email, password and (if the account has two-step) the code into small macOS
windows (signin.m and twofa.m, built as rsplus-signin and rsplus-2fa). This module
reads them from a pipe, POSTs them to public-ubiservices.ubi.com exactly as a Ubisoft client
would, keeps only the session the service returns, and overwrites the password once it is sent.
Nothing is written to disk, and no ticket, key or password is ever printed.

Why a non-Rocksmith+ app id: the game's own PC app id refuses a real account's password login
(307 to a Ubisoft test host, then 403 error 9999); Ubisoft's launcher app id is the one that
accepts email+password+two-step for real accounts. The open question this path exists to answer
is whether a session minted under that app id is accepted by the Rocksmith+ live backend; set
PC_UBI_APPID to try the game's own id, or any other, instead.
"""
import base64
import datetime
import json
import os
from pathlib import Path
import queue
import ssl
import subprocess
import threading
import urllib.error
import urllib.request


class Failed(Exception):
    pass


def build_session(f):
    """The /v3/profiles/sessions object the native build adopts, from the fields Ubisoft returned."""
    now = datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%S.%f')[:-3] + 'Z'
    return json.dumps({
        'platformType': 'uplay',
        'ticket': f['ticket'],
        'twoFactorAuthenticationTicket': None,
        'profileId': f.get('profileId', ''),
        'userId': f.get('userId') or f.get('profileId', ''),
        'nameOnPlatform': f.get('nameOnPlatform', 'Player'),
        'environment': 'Prod',
        'expiration': f.get('expiration', now),
        'spaceId': f.get('spaceId', ''),
        'clientIp': '0.0.0.0',
        'clientIpCountry': 'US',
        'serverTime': now,
        'sessionId': f['sessionId'],
        'sessionKey': f['sessionKey'],
        'rememberMeTicket': None,
    }, separators=(',', ':'))

# A Ubisoft app id whose authentication service accepts a real account's email+password login.
# Probed 2026-12-26 with throwaway creds: this one reaches credential validation at the production
# host (401 "Invalid credentials"), with no redirect to a test host. The old community id
# 39baebad... is now rejected (400 "Ubi-AppId header is invalid"); b8fde481/685a3038 give an
# empty 403 (looks anti-bot); 314d4fef has authentication disabled (403 error 1002). Override with
# PC_UBI_APPID to try another, e.g. the game's own PC app id.
APPID = os.environ.get('PC_UBI_APPID', 'f68a4bb5-608a-4ff2-8123-be8ef797e0a6')
HOST = os.environ.get('PC_UBI_HOST', 'public-ubiservices.ubi.com')
UA = os.environ.get('PC_UBI_UA', 'rsplus-native/0.1')      # honest; not a spoofed browser


class WebSession:
    """sign_in() returns the first lines for the game; pass_on() feeds them to it through a pipe."""

    def __init__(self, signin_exe, twofa_exe, remember_exe, vault_exe, say=print):
        self.signin_exe = Path(signin_exe)
        self.twofa_exe = Path(twofa_exe)
        self.remember_exe = Path(remember_exe)
        self.vault_exe = Path(vault_exe)
        self.say = say
        self.lines = queue.Queue()     # launch.py's pass_on drains this; a web login sends nothing later

    # --- the small windows, each writes its fields to a pipe and nothing else ---
    def _ask(self, exe, env=None):
        if not exe.exists():
            raise Failed(f'{exe.name} is not built')
        full = dict(os.environ)
        if env:
            full.update(env)
        r, w = os.pipe()
        try:
            proc = subprocess.run([str(exe)], stdout=w, env=full)
        finally:
            os.close(w)
        with os.fdopen(r, 'rb') as f:
            data = f.read()
        if proc.returncode:
            raise Failed('cancelled')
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
        self._vault('set', data=json.dumps(d).encode())

    def _vault_del(self):
        self._vault('del')

    # --- one POST /v3/profiles/sessions; returns (status, parsed-json). Never logs the body. ---
    def _post(self, authorization, code=None):
        headers = {
            'Content-Type': 'application/json',
            'Accept': 'application/json',
            'Ubi-AppId': APPID,
            'User-Agent': UA,
            'Authorization': authorization,
        }
        if code is not None:
            headers['Ubi-2faCode'] = code
        req = urllib.request.Request(f'https://{HOST}/v3/profiles/sessions',
                                     data=json.dumps({'rememberMe': True}).encode(),
                                     headers=headers, method='POST')
        try:
            with urllib.request.urlopen(req, timeout=30, context=ssl.create_default_context()) as resp:
                return resp.status, self._json(resp.read())
        except urllib.error.HTTPError as e:
            return e.code, self._json(e.read())
        except urllib.error.URLError as e:
            raise Failed(f'could not reach {HOST}: {e.reason}')

    @staticmethod
    def _json(raw):
        try:
            return json.loads(raw.decode('utf-8', 'replace'))
        except ValueError:
            return {}

    @staticmethod
    def _why(status, obj):
        if status == 401:
            return 'Ubisoft rejected the sign-in (401)'
        if status == 429:
            return 'too many attempts, wait and try again (429)'
        bits = [f'HTTP {status}']
        if obj.get('errorCode') is not None:
            bits.append(f'error {obj["errorCode"]}')
        if status in (301, 302, 303, 307, 308):
            bits.append('redirected (app id not for real-account login?)')
        return ', '.join(bits)

    def _finish(self, obj):
        for need in ('ticket', 'sessionId', 'sessionKey'):
            if not obj.get(need):
                raise Failed(f'the session Ubisoft returned is missing {need}')
        uid = obj.get('profileId') or obj.get('userId') or ''
        name = obj.get('nameOnPlatform', 'Player')
        session = build_session(obj) 
        self.say('signed in; have a Ubisoft session (ticket and keys not shown)')
        return f'user {uid} {name}\nsession {session}\nticket intercepted\n'

    def sign_in(self):
        """Pick the right door: a saved login if there is one, otherwise email and password."""
        saved = self._vault_get()                  # {email, ticket, auto} or None
        while True:
            if not saved:
                return self._password_login()
            env = {'RSPLUS_SAVED_EMAIL': saved.get('email', ''), 'RSPLUS_AUTO': '1' if saved.get('auto') else ''}
            word = next((p.strip() for p in self._ask(self.remember_exe, env=env) if p.strip()), '')
            if word == 'remember':
                try:
                    return self._use_ticket(saved)
                except Failed as e:
                    self.say(f'the saved login did not work ({e}); please sign in again')
                    saved = None
            elif word == 'forget':
                self.logout(saved)
                saved = None
            elif word == 'different':
                saved = None                       # keep the saved login until a new one is saved
            else:
                raise Failed('cancelled')

    def _use_ticket(self, saved):
        self.say('signing in with the saved login (no password, no two-step)')
        status, obj = self._post('rm_v1 t=' + saved['ticket'])
        if status == 200 and obj.get('ticket'):
            rm = obj.get('rememberMeTicket')       # Ubisoft may hand back a fresh one; keep it current
            if rm and rm != saved['ticket']:
                self._vault_set({'email': saved.get('email', ''), 'ticket': rm, 'auto': saved.get('auto', False)})
            return self._finish(obj)
        raise Failed(self._why(status, obj))

    def _password_login(self):
        self.say('asking for the Ubisoft account')
        parts = self._ask(self.signin_exe, env={'RSPLUS_WEB': '1'})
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

    def _save_if(self, save, auto, email, obj):
        if not save:
            return
        rm = obj.get('rememberMeTicket')
        if not rm:
            self.say('Ubisoft returned no remember-me token, so this login was not saved')
            return
        self._vault_set({'email': email, 'ticket': rm, 'auto': bool(auto)})
        self.say('saved this login to the Keychain' + (', auto sign-in on' if auto else ''))

    def logout(self, saved=None):
        """Forget the saved login locally, and best-effort ask Ubisoft to end the remembered session.
        Works with no window, so it is reachable even when auto sign-in is on (launch.py --logout)."""
        if saved is None:
            saved = self._vault_get()
        self._vault_del()
        if saved and saved.get('ticket'):
            self._delete_session('rm_v1 t=' + saved['ticket'])
        self.say('forgot the saved login' + (' and asked Ubisoft to end the session' if saved else ' (none was saved)'))

    def _delete_session(self, authorization):
        req = urllib.request.Request(f'https://{HOST}/v3/profiles/sessions',
                                     headers={'Ubi-AppId': APPID, 'User-Agent': UA, 'Authorization': authorization},
                                     method='DELETE')
        try:
            with urllib.request.urlopen(req, timeout=15, context=ssl.create_default_context()):
                pass
        except (urllib.error.HTTPError, urllib.error.URLError, OSError):
            pass                                   # best effort; local forget already done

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
