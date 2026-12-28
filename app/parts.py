"""Fetches the other projects' programs that go into the app (docs/parts.md) into RSPLUS_PARTS: python3 app/parts.py

Only for building the app that is released. About 30 MB, checked against the hashes here.
"""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recomp'))
from config import path  # noqa: E402

GITHUB = 'https://github.com/{}/releases/download/{}/{}'
PARTS = {
    'python': (GITHUB.format('astral-sh/python-build-standalone', '20261215', 'cpython-3.12.16+20261215-aarch64-apple-darwin-install_only_stripped.tar.gz'),
               '608715a9847420a9928bdf8d2fb8138b85fdd688880a5f957c25513160597255'),
    'sdl': (GITHUB.format('libsdl-org/SDL', 'release-2.32.10', 'SDL2-2.32.10.dmg'),
            '4a7ac31640d70214e848f994be8a12849c0f97918a7e6c2e27a40036166d1a7f'),
    'capstone': ('https://pypi.org/pypi/capstone/5.0.9/json capstone-5.0.9-py3-none-macosx_11_0_arm64.whl', None),       # PyPI says the hash
}


def fetch(name, folder):
    url, want = PARTS[name]
    if ' ' in url:
        index, file = url.split()
        with urllib.request.urlopen(index) as r:
            found = next(u for u in json.load(r)['urls'] if u['filename'] == file)
        url, want = found['url'], found['digests']['sha256']
    out = folder / url.rsplit('/', 1)[1]
    if not out.exists():
        folder.mkdir(parents=True, exist_ok=True)
        part = out.with_suffix('.part')
        with urllib.request.urlopen(url) as r, part.open('wb') as f:
            shutil.copyfileobj(r, f, 1 << 20)
        part.replace(out)
    with out.open('rb') as f:
        if hashlib.file_digest(f, 'sha256').hexdigest() != want:
            sys.exit(f'{out.name}: not the file we know')
    return out


def unpack(name, file, tool):
    tool.mkdir(parents=True)
    if file.suffix == '.gz':
        with tarfile.open(file) as t:
            t.extractall(tool, filter='data')
    elif file.suffix == '.dmg':
        at = tool.parent / 'image'
        at.mkdir(exist_ok=True)
        subprocess.check_call(['hdiutil', 'attach', '-quiet', '-nobrowse', '-readonly', '-mountpoint', at, file])
        try:
            shutil.copytree(at / 'SDL2.framework', tool / 'SDL2.framework', symlinks=True)
            shutil.copy(at / 'License.txt', tool)
        finally:
            subprocess.check_call(['hdiutil', 'detach', '-quiet', at])
    else:
        with zipfile.ZipFile(file) as z:
            z.extractall(tool)


def main():
    parts = path('RSPLUS_PARTS')
    for name in PARTS:
        tool = parts / name / 'tool'
        if not tool.exists():
            unpack(name, fetch(name, parts / name / 'download'), tool)
        print(name, 'ready')


if __name__ == '__main__':
    main()
