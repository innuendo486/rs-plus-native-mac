"""Paths. They come from the environment or from the git-ignored local.env (see local.env.example)."""
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = ROOT / 'third_party/x64-mac-recomp'
NATIVE = ROOT / 'native'
LOGIN = ROOT / 'login'

_values = {}
if (ROOT / 'local.env').exists():
    for _line in (ROOT / 'local.env').read_text().splitlines():
        _name, _, _value = _line.partition('=')
        if _value and not _line.lstrip().startswith('#'):
            _values[_name.strip()] = _value.strip()


def path(name, optional=False):
    value = os.environ.get(name) or _values.get(name)
    if value:
        return Path(value).expanduser()
    if optional:
        return None
    sys.exit(f'{name} is not set: copy local.env.example to local.env and fill it in')


SDK = ROOT / 'recomp/sdk'
OLDEST = '13.0'         # the oldest macOS that the converted code is made for
# For the converted code, with Apple's clang and ld. It sees nothing of Apple's SDK, which is another one on every Mac.
FLAGS = [*f'-target arm64-apple-macos{OLDEST} -std=gnu11 -w -fno-strict-aliasing -fwrapv -mno-outline -fno-stack-protector'.split(),
         '-isysroot', '/nonexistent', '-nostdlibinc', '-isystem', str(SDK)]
LINK = ['-dylib', '-arch', 'arm64', '-platform_version', 'macos', OLDEST, OLDEST, '-undefined', 'dynamic_lookup']
