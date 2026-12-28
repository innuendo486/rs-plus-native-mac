"""Puts the app for players together: python3 app/build_app.py [--no-programs] [--release]

RSPLUS_WORK/dist/Rocksmith+ Native.app holds the window (main.m), our own programs (built by recomp/build.py --app), the
converter with what it needs. Nothing of the game: the player's own Steam app downloads that (steam.py), and it is
converted on their Mac (install.py).

RSPLUS_PARTS is the folder with the other projects' programs, each unpacked in PART/tool: python, capstone,
sdl. Where they come from: docs/parts.md.

--release also makes the two files of a GitHub release, the zip and its signature, for update.m. It needs RSPLUS_REPO
("owner/name") and RSPLUS_RELEASE_KEY, the private key's file, which must never be in the repository. To make one:
openssl ecparam -name prime256v1 -genkey -noout -out FILE
"""
import argparse
import base64
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recomp'))
from config import path  # noqa: E402

VERSION = '0.1.1'
NAME = 'Rocksmith+ Native'
OLDEST = '14.4'
CLANG = ['clang', '-arch', 'arm64', f'-mmacosx-version-min={OLDEST}', '-O2', '-Wall']
NOT_PYTHON = shutil.ignore_patterns('test', 'tests', 'idlelib', 'tkinter', 'turtle*', 'ensurepip', 'lib2to3', 'pydoc_data', 'site-packages', 'venv',
                                    'config-3*', '__pycache__', '_tkinter*', '_test*', 'pkgconfig', 'tcl*', 'tk*', 'itcl*', 'thread3*', 'libtcl*', '*.tbd.in', 'libpython3*')      # that one is in bin/python3 already
HELPERS = 'rsplus-signin rsplus-2fa rsplus-remember rsplus-vault rsplus-websignin'.split()


def copy(src, dst, ignore=None):
    dst.parent.mkdir(parents=True, exist_ok=True)
    if src.is_dir():
        shutil.copytree(src, dst, symlinks=True, ignore=ignore, dirs_exist_ok=True)
    else:
        shutil.copy2(src, dst, follow_symlinks=False)


def sign(what):
    subprocess.check_call(['codesign', '--force', '--sign', '-', what], stderr=subprocess.DEVNULL)


def project(to, parts):
    """The scripts, and the converter's decoder with its own Capstone."""
    hide = shutil.ignore_patterns('__pycache__', 'build_app.py', 'parts.py', 'newversion.py', 'places.py', 'main.m', 'update.*', 'icon.*', 'licences', 'workshop.svg', 'workshop.icns', '*.dylib')
    for name in ('app', 'recomp', 'native'):
        copy(ROOT / name, to / name, hide)
    copy(ROOT / 'login/web.py', to / 'login/web.py')
    upstream = 'third_party/x64-mac-recomp'
    for name in ('LICENSE', 'tools', 'runtime'):
        copy(ROOT / upstream / name, to / upstream / name, hide)
    build = to / upstream / 'build'
    build.mkdir(parents=True)
    copy(parts / 'capstone/tool/capstone/lib/libcapstone.dylib', build / 'libcapstone.dylib')
    subprocess.check_call(['install_name_tool', '-id', '@loader_path/libcapstone.dylib', build / 'libcapstone.dylib'], stderr=subprocess.DEVNULL)
    sign(build / 'libcapstone.dylib')
    subprocess.check_call([*CLANG, '-dynamiclib', '-I', parts / 'capstone/tool/capstone/include', ROOT / upstream / 'tools/x86dec.c',
                           build / 'libcapstone.dylib', '-install_name', '@loader_path/libx86dec.dylib', '-o', build / 'libx86dec.dylib'])


def vault(built, parts):
    """The Keychain helper. macOS knows it by its exact bytes and asks for the player's password when they change, so every
    release has the same file until its source changes."""
    kept = parts / 'own' / f"rsplus-vault-{hashlib.sha256((ROOT / 'login/vault.m').read_bytes()).hexdigest()[:12]}"
    if not kept.exists():
        copy(built, kept)
    return kept


def licences(to, parts):
    """The texts that must go along with other projects' programs (docs/parts.md)."""
    texts = {'x64-mac-recomp': ROOT / 'third_party/x64-mac-recomp/LICENSE',
             'Python': parts / 'python/tool/python/lib/python3.12/LICENSE.txt',
             'Capstone': next((parts / 'capstone/tool').glob('*.dist-info/LICENSE.TXT')),
             'SDL': next((parts / 'sdl/tool').rglob('License.txt'))}
    for name, text in texts.items():
        copy(text, to / f'{name}.txt')
    copy(ROOT / 'app/licences', to)         # of the libraries inside Python


def updates(needed):
    """Where the app looks for new versions, and the public half of the key that they are signed with."""
    repo, key = (path(x, optional=not needed) for x in ('RSPLUS_REPO', 'RSPLUS_RELEASE_KEY'))
    if not (repo and key):
        return {}
    if ROOT in key.resolve().parents:
        sys.exit('RSPLUS_RELEASE_KEY is inside the repository')
    der = subprocess.check_output(['openssl', 'ec', '-in', key, '-pubout', '-outform', 'DER'], stderr=subprocess.DEVNULL)
    return {'UpdateFrom': str(repo), 'UpdateKey': base64.b64encode(der[-65:]).decode()}


def release(bundle):
    out = bundle.parent / f'Rocksmith-Native-{VERSION}.zip'
    out.unlink(missing_ok=True)
    subprocess.check_call(['ditto', '-c', '-k', '--keepParent', bundle, out])
    subprocess.check_call(['openssl', 'dgst', '-sha256', '-sign', path('RSPLUS_RELEASE_KEY'), '-out', f'{out}.sig', out])
    print(out)


def private(bundle, *more):
    """Stops if this Mac's folders, and so its user's name, are named anywhere in the app."""
    names = [str(x).encode() for x in (Path.home(), ROOT, *more)]
    found = [f.relative_to(bundle) for f in bundle.rglob('*') if f.is_file() and not f.is_symlink() and any(n in f.read_bytes() for n in names)]
    if found:
        sys.exit(f'this Mac\'s paths are in {", ".join(map(str, found))}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--no-programs', action='store_true', help='take the programs that were built last')
    ap.add_argument('--release', action='store_true', help='also make the files of a GitHub release')
    a = ap.parse_args()
    work, parts = path('RSPLUS_WORK').resolve(), path('RSPLUS_PARTS').resolve()
    where_from = updates(a.release)
    stage = work / 'stage'                      # not in work itself: the app that is played may be another build
    if not a.no_programs:
        for program in ('game', 'workshop'):
            subprocess.check_call([sys.executable, ROOT / 'recomp/build.py', program, '--app', '--jobs', str(os.cpu_count())], env={**os.environ, 'RSPLUS_WORK': str(stage)})
    done = work / 'dist' / f'{NAME}.app'
    bundle = work / 'dist/new' / f'{NAME}.app'
    shutil.rmtree(bundle.parent, ignore_errors=True)
    inside, res = bundle / 'Contents', bundle / 'Contents/Resources'
    (inside / 'MacOS').mkdir(parents=True)
    res.mkdir()
    subprocess.check_call([*CLANG, '-fobjc-arc', '-Wextra', '-o', inside / 'MacOS' / NAME, ROOT / 'app/main.m', ROOT / 'app/update.m',
                           '-framework', 'Cocoa', '-framework', 'Security'])
    copy(stage / 'rsplus-native.app', res / 'apps/rsplus-native.app')
    copy(stage / 'workshop/rsplus-workshop.app', res / 'apps/rsplus-workshop.app')
    for name in ('rsplus-native', 'rsplus-workshop'):           # their debug records name this Mac's folders
        app = res / f'apps/{name}.app'
        subprocess.check_call(['strip', '-S', app / 'Contents/MacOS' / name], stderr=subprocess.DEVNULL)
        sign(app)
    for name in HELPERS:
        copy(vault(stage / name, parts) if name == 'rsplus-vault' else stage / name, res / 'apps' / name)
    project(res / 'project', parts)
    python = parts / 'python/tool/python'
    copy(python / 'lib', res / 'python/lib', NOT_PYTHON)
    (res / 'python/bin').mkdir()
    copy(python / 'bin/python3.12', res / 'python/bin/python3')
    copy(ROOT / 'app/icon.icns', res / 'icon.icns')
    licences(res / 'licences', parts)
    (inside / 'Info.plist').write_bytes(plistlib.dumps({
        'CFBundleIdentifier': 'local.rsplus.app', 'CFBundleName': NAME, 'CFBundleDisplayName': NAME, 'CFBundleExecutable': NAME,
        'CFBundlePackageType': 'APPL', 'CFBundleIconFile': 'icon', 'CFBundleVersion': VERSION, 'CFBundleShortVersionString': VERSION,
        'LSMinimumSystemVersion': OLDEST, 'LSArchitecturePriority': ['arm64'], 'NSHighResolutionCapable': True,
        'NSMicrophoneUsageDescription': 'Rocksmith+ listens to your guitar or microphone.', **where_from,
    }))
    private(bundle, work, parts)
    sign(bundle)
    subprocess.check_call(['codesign', '--verify', '--strict', bundle])
    if done.exists():
        shutil.rmtree(done)
    bundle.replace(done)
    bundle.parent.rmdir()
    print(done)
    if a.release:
        release(done)


if __name__ == '__main__':
    main()
