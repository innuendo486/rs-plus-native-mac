"""Build the native arm64 executable of the PC game: ./build.sh

The inputs and the output folder come from local.env (see config.py):
RSPLUS_LIFTED   the lifted code (read only)
RSPLUS_IMAGE    the unpacked, memory-layout image that was lifted
RSPLUS_WORK     output; imports.py has run into it first
RSPLUS_UNICORN  libunicorn.dylib, the emulator for code that is not lifted
"""
import argparse
import concurrent.futures
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import subprocess

import extra
import runtime
import shards
from config import LOGIN, NATIVE, UPSTREAM, path

SIZE = 0x9868000
UPSTREAM_C = ('win32_seh.c win32_steam.c win32_eos.c win32_net.c win32_gdi.c win32_godot.c '
              'win32_ucrt.c win32_compat.c win32_audio.c dxil_msl.c d3d12_metal.m '
              'win32_native_mac64.m').split()
OWN_C = 'pc_main.c pc_core.c pc_app.c pc_net.c pc_audio.c'.split()
FRAMEWORKS = 'Metal QuartzCore Foundation CoreGraphics CoreText AppKit AudioToolbox CoreAudio AVFoundation'.split()


def manifest(lifted, img, out, exe, more):
    """The function and import tables; more: functions from the extra lift."""
    old = (lifted / 'lifted/recomp_manifest.c').read_text()
    a, b = old.index('const RTImportSpec g_rt_imports[]'), old.index('const RTFuncEntry g_rt_funcs[]')
    tail = old[old.index('const RTDllInit g_rt_dll_inits[]'):]
    mod = old[old.index('const RTModuleSpec g_rt_modules[]'):a]
    mod = mod.replace('"unpacked.exe"', f'"{exe}"')
    s = mod.index('"/')
    mod = mod[:s] + f'"{img}"' + mod[mod.index('"', s + 1) + 1:]
    table = sorted((shards.entries(lifted) | more).items())
    new = out.with_suffix('.tmp')
    with new.open('w') as f:
        f.write('#include "runtime64.h"\n')
        f.writelines(f'void fn_{x:x}(CPU64 *);\n' for x, _ in table)
        f.write(mod + old[a:b] + 'const RTFuncEntry g_rt_funcs[] = {\n')
        f.writelines(f'{{{x:#x}ULL,fn_{x:x},{e or 0:#x}ULL}},\n' for x, e in table)
        f.write(f'{{0,0,0}}}};\nconst size_t g_rt_func_count = {len(table)};\n' + tail)
    if out.exists() and out.read_bytes() == new.read_bytes():
        new.unlink()
    else:
        new.replace(out)
    print(f'manifest: {len(table)} functions')


def compile_all(sources, obj, includes, jobs):
    headers = hashlib.sha256()
    for d in includes[:3]:
        for h in sorted([*d.glob('*.h'), *d.glob('*.inc')]):
            headers.update(h.read_bytes())
    sdl = subprocess.check_output(['pkg-config', '--cflags', 'sdl2'], text=True).split()

    def one(src):
        dst = obj / (src.name + '.o')
        flags = ['-O2', '-g', '-std=gnu11', '-w', '-Werror=implicit-function-declaration', '-fno-strict-aliasing',
                 '-fwrapv', *sdl, '-include', str(NATIVE / 'pc_ui.h'), *[f'-I{i}' for i in includes]]
        if src.suffix == '.m':
            flags.append('-fobjc-arc')      # upstream's Metal code keeps objects in plain struct fields
        key = hashlib.sha256(src.read_bytes() + headers.digest() + repr(flags).encode()).hexdigest()
        stamp = dst.with_suffix('.key')
        if not (dst.exists() and stamp.exists() and stamp.read_text() == key):
            r = subprocess.run(['clang', '-arch', 'arm64', *flags, '-c', src, '-o', dst], capture_output=True, text=True)
            if r.returncode:
                raise SystemExit(f'{src}\n{r.stderr[:6000]}')
            stamp.write_text(key)
        return dst
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        return list(pool.map(one, sources))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--exe', default='Rocksmith+.exe', help="the module name the game sees")
    ap.add_argument('--jobs', type=int, default=6)
    ap.add_argument('--no-link', action='store_true')
    a = ap.parse_args()
    lifted, image, work = path('RSPLUS_LIFTED'), path('RSPLUS_IMAGE'), path('RSPLUS_WORK').resolve()
    unicorn = path('RSPLUS_UNICORN')
    rt, gen, obj = work / 'runtime', work / 'gen', work / 'obj'
    obj.mkdir(parents=True, exist_ok=True)
    shards.prepare_headers(UPSTREAM, work)
    runtime.prepare(rt, gen)
    img = work / 'game.img'
    if not img.exists() or img.stat().st_size != SIZE:
        raw = image.read_bytes()
        img.write_bytes(raw + bytes(SIZE - len(raw)))
    man = gen / 'pc_manifest.c'
    manifest(lifted, img, man, a.exe, extra.lift(UPSTREAM, lifted, work))
    includes = [NATIVE, gen, work, rt]
    c = [gen / n for n in ('runtime64.c', 'win32_64.c', 'win32_crt_extra.c', 'd3d11_metal.m',
                              'dxbc_msl.c', 'pc_manifest.c')]
    c += [rt / n for n in UPSTREAM_C] + [NATIVE / n for n in OWN_C] + sorted(NATIVE.glob('*.m'))
    objects = compile_all(c, obj, includes, a.jobs)
    if a.no_link:
        return
    objects += shards.build(lifted, work, a.jobs, '-O2') + extra.build(work, '-O2')
    libs = [x for x in subprocess.check_output(['pkg-config', '--libs', 'sdl2'], text=True).split() if x != '-lSDL2main']
    rsp = work / 'link.txt'
    rsp.write_text('\n'.join(map(str, objects)))
    exe = work / 'rsplus-native'
    subprocess.check_call(['clang', '-arch', 'arm64', '-o', exe, f'@{rsp}', *libs, '-Wl,-stack_size,0x8000000',
                           *[x for f in FRAMEWORKS for x in ('-framework', f)], '-lm', '-lpthread', '-ldl'])
    # AppKit and accessibility need bundle identity for the native window.
    contents = work / 'rsplus-native.app/Contents'
    macos = contents / 'MacOS'
    macos.mkdir(parents=True, exist_ok=True)
    bundled = macos / 'rsplus-native'
    bundled.unlink(missing_ok=True)
    os.link(exe, bundled)
    for resource in ('dlls', 'pc_regions.bin', 'libunicorn.dylib'):
        link = macos / resource
        link.unlink(missing_ok=True)
        link.symlink_to('../../../' + resource)
    (contents / 'Info.plist').write_bytes(plistlib.dumps({
        'CFBundleIdentifier': 'local.rsplus.native',
        'CFBundleName': 'Rocksmith+ Native',
        'CFBundleDisplayName': 'Rocksmith+ Native',
        'CFBundleExecutable': 'rsplus-native',
        'CFBundlePackageType': 'APPL',
        'CFBundleVersion': '1',
        'NSHighResolutionCapable': True,
        'NSMicrophoneUsageDescription': 'Rocksmith+ listens to your guitar or microphone.',
    }))
    for name, exe in (('signin', 'rsplus-signin'), ('twofa', 'rsplus-2fa'), ('remember', 'rsplus-remember')):
        subprocess.check_call(['clang', '-arch', 'arm64', '-O2', '-fobjc-arc', '-Wall', '-o', work / exe,
                               LOGIN / f'{name}.m', '-framework', 'Cocoa'])
    subprocess.check_call(['clang', '-arch', 'arm64', '-O2', '-fobjc-arc', '-Wall', '-o', work / 'rsplus-vault',
                           LOGIN / 'vault.m', '-framework', 'Foundation', '-framework', 'Security'])
    shutil.copyfile(unicorn, work / 'libunicorn.dylib')
    print(exe)


if __name__ == '__main__':
    main()
