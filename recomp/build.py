"""Build a PC program for the Mac: ./build.sh [workshop]

Two parts (native/pc_tables.h): program.dylib, the program itself, converted from the player's files, and the app,
which is only our code. A player's Mac makes the first; the second comes ready made (--library, --app: only one of them).

The inputs and the output folder come from local.env (see config.py):
RSPLUS_GAME     the game's files; unpack.py makes the program's image from its exe
RSPLUS_WORK     output; the Workshop's goes in its folder `workshop`
"""
import argparse
import concurrent.futures
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import subprocess

import datakey
import embedded
import imports
import lift
import programs
import runtime
import shards
import unpack
from config import FLAGS, LINK, LOGIN, NATIVE, SDK, UPSTREAM, path

UPSTREAM_C = ('win32_steam.c win32_eos.c win32_net.c win32_gdi.c '
              'win32_ucrt.c win32_compat.c win32_audio.c dxil_msl.c d3d12_metal.m '
              'win32_native_mac64.m').split()
OWN_C = 'pc_main.c pc_core.c pc_win.c pc_time.c pc_lang.c pc_app.c pc_net.c pc_audio.c pc_midi.c'.split()
FOR_LIBRARY = 'rt_call rt_finish rt_tailcall rt_seh_push rt_seh_pop'.split()       # what the converted code calls
EMBEDDED = {'workshop': ['Resources.zip']}      # files inside the exe
CLANG = ['clang', '-arch', 'arm64', '-mmacosx-version-min=14.4']      # for our own code; the waits need 14.4
FRAMEWORKS = 'Metal QuartzCore Foundation CoreGraphics CoreText AppKit AudioToolbox CoreAudio CoreMIDI AVFoundation ImageIO Accelerate'.split()


def abi(work):
    """What the app and a library must agree on: the machine state, the runtime's functions, and the tables between them."""
    h = hashlib.sha256()
    for f in (work / 'runtime/cpu64.h', work / 'runtime/runtime64.h', NATIVE / 'pc_tables.h'):
        h.update(f.read_bytes())
    return h.hexdigest()[:16]


def manifest(program, img, gen, table, work):
    """The library's own source: what the runtime must know about the image, and its functions: {address: end or 0}."""
    image, base = lift.Image(img), lift.BASE
    data, size, calls = image.thread_data()
    text = ['#include "runtime64.h"\n#include "pc_tables.h"\n#include "pc_imports.inc"\n#include "pc_exports.inc"\n#include "pc_dlls.inc"\n']
    text += [f'void fn_{x:x}(CPU64 *);\n' for x in sorted(table)]
    text += [f'static const RTModuleSpec module = {{"{program.exe}", "game.img", {base:#x}ULL, {len(image.data) + 0x3fff & ~0x3fff:#x}ULL, {base + data:#x}ULL, {size}, {size}, 0}};\n',
             'static const RTExportSpec exports[] = {\n']
    exports = image.exports()
    text += [f'{{"{name}", {base:#x}ULL, {base + x:#x}ULL}},\n' for name, x in exports]
    text += ['{0}};\nstatic const uint64_t inits[] = {\n', *(f'{base + x:#x}ULL,\n' for x in calls)]
    text += ['0};\nstatic const RTFuncEntry funcs[] = {\n', *(f'{{{x:#x}ULL,fn_{x:x},{end:#x}ULL}},\n' for x, end in sorted(table.items()))]
    text += ['{0,0,0}};\n#define N(a) sizeof a / sizeof *a\n__attribute__((visibility("default"))) const PcLibrary pc_library = {\n',
             f'    .abi = "{abi(work)}",\n', programs.layout(program, img),
             f'    .module = &module, .funcs = funcs, .n_funcs = {len(table)}, .exports = exports, .n_exports = {len(exports)}, .inits = inits, .n_inits = {len(calls)},\n'
             '    .imports = pc_imports, .n_imports = N(pc_imports), .by_addr = pc_exports, .stubs = pc_stubs, .n_stubs = N(pc_stubs), .dlls = pc_dlls, .n_dlls = N(pc_dlls)\n};\n']
    print(f'manifest: {len(table)} functions')
    write(gen / 'pc_manifest.c', ''.join(text))
    return gen / 'pc_manifest.c'


def write(path, text):
    if not (path.exists() and path.read_text() == text):
        path.write_text(text)


def own_sdl():
    parts = path('RSPLUS_PARTS', optional=True)
    return parts and parts / 'sdl/tool'


def sdl_flags(which):
    """The SDL2.framework that goes into the app and runs on older Macs too, or without RSPLUS_PARTS Homebrew's."""
    own = own_sdl()
    if not own:
        return subprocess.check_output(['pkg-config', which, 'sdl2'], text=True).split()
    return [f'-F{own}', *(['-framework', 'SDL2', '-Wl,-rpath,@executable_path/../Frameworks'] if which == '--libs' else [f'-I{own}/SDL2.framework/Headers'])]


def headers_of(folders):
    """A hash of all that a source of ours may include. The three tables about the game are only in its library."""
    h = hashlib.sha256()
    for d in folders:
        for f in sorted([*d.glob('*.h'), *d.glob('*.inc')]):
            if not f.name.startswith(('pc_imports', 'pc_exports', 'pc_dlls')):
                h.update(f.read_bytes())
    return h.digest()


def compile_all(sources, obj, includes, jobs, is_game):
    headers = headers_of(includes)
    sdl = sdl_flags('--cflags')

    def one(src):
        dst = obj / (src.name + '.o')
        flags = ['-O2', '-g', '-std=gnu11', '-w', '-Werror=implicit-function-declaration', '-fno-strict-aliasing',
                 '-fwrapv', *sdl, '-include', str(NATIVE / 'pc_ui.h'), '-DPC_APP', f'-DPC_GAME={int(is_game)}', *[f'-I{i}' for i in includes]]
        if src.suffix == '.m':
            flags.append('-fobjc-arc')      # upstream's Metal code keeps objects in plain struct fields
        key = hashlib.sha256(src.read_bytes() + headers + repr((CLANG, flags)).encode()).hexdigest()
        stamp = dst.with_suffix('.key')
        if not (dst.exists() and stamp.exists() and stamp.read_text() == key):
            r = subprocess.run([*CLANG, *flags, '-c', src, '-o', dst], capture_output=True, text=True)
            if r.returncode:
                raise SystemExit(f'{src}\n{r.stderr[:6000]}')
            stamp.write_text(key)
        return dst
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        return list(pool.map(one, sources))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('program', nargs='?', choices=programs.PROGRAMS, default='game')
    ap.add_argument('--jobs', type=int, default=6)
    ap.add_argument('--library', action='store_true')
    ap.add_argument('--app', action='store_true')
    ap.add_argument('--steps', action='store_true', help='for app/install.py: say `step NAME [DONE/OF]` all the way')
    a = ap.parse_args()
    program = programs.PROGRAMS[a.program]
    work = path('RSPLUS_WORK').resolve()
    if program is not programs.GAME:
        work = work / program.name
    work.mkdir(parents=True, exist_ok=True)
    shards.prepare_headers(UPSTREAM, work)
    runtime.flags(work / 'runtime/cpu64.h')
    if not a.app:
        print(library(program, work, a.jobs, a.steps))
    if not a.library:
        print(app(program, work, a.jobs))


def library(program, work, jobs, steps=False):
    def step(name, *part):
        if steps:
            print('step', name, *(['%d/%d' % part] if part else []), flush=True)

    step('unpack')
    gen = work / 'gen'
    gen.mkdir(exist_ok=True)
    img = work / 'game.img'
    exe = path('RSPLUS_GAME') / program.file
    program = programs.of(program.name, exe)
    key = hashlib.sha256(Path(unpack.__file__).read_bytes() + Path(programs.__file__).read_bytes() + repr((sorted(vars(program).items(), key=str), exe.stat()[6:9:2])).encode()).hexdigest()
    stamp = work / 'game.img.key'
    if not (img.exists() and stamp.exists() and stamp.read_text() == key):
        new = work / 'game.img.new'
        new.write_bytes(unpack.unpack(program, exe))
        new.replace(img)
        (work / 'sdfkey.txt').unlink(missing_ok=True)
        stamp.write_text(key)
    texts, done = work / 'sdfkey.txt', work / 'sdfkey.txt.key'
    now = hashlib.sha256(Path(datakey.__file__).read_bytes() + key.encode()).hexdigest()
    if program.name == 'game' and not (texts.exists() and done.exists() and done.read_text() == now):
        datakey.write(img.read_bytes(), (program.key, program.iv), texts)
        done.write_text(now)
    for name in EMBEDDED.get(program.name, ()):
        out, done = work / 'files' / name, work / 'files' / f'{name}.key'
        now = hashlib.sha256(Path(embedded.__file__).read_bytes() + key.encode()).hexdigest()
        if not (out.exists() and done.exists() and done.read_text() == now):
            out.parent.mkdir(exist_ok=True)
            out.write_bytes(embedded.find(img.read_bytes(), name))
            done.write_text(now)
    made = gen / 'pc_imports.key'
    now = hashlib.sha256(Path(imports.__file__).read_bytes() + key.encode()).hexdigest()
    if not (made.exists() and made.read_text() == now):
        imports.write(program, img.read_bytes(), gen)
        made.write_text(now)
    code = work / 'code'
    step('read')
    lift.run(img, code, progress=lambda *part: step('read', *part), leaves=imports.jumps(gen), seen=program.seen, entered=imports.returns(img.read_bytes(), gen))
    table = shards.entries(code)
    step('compile')
    shown = {'progress': lambda done, of, new: step('compile', done, of)} if steps else {}
    objects = shards.build(code, work, jobs, '-O2', set(table), {programs.BASE + a for a in program.places.values()}, **shown)
    step('link')
    tables = work / 'lifted/manifest.o'
    subprocess.check_call(['clang', *FLAGS, '-fno-caret-diagnostics', '-O1', '-fvisibility=hidden', '-I', work / 'runtime', '-I', NATIVE, '-I', gen,
                           '-c', manifest(program, img.read_bytes(), gen, table, work), '-o', tables])
    names, out = work / 'library.txt', work / 'program.dylib'
    names.write_text('\n'.join(map(str, [*objects, tables])))
    # What it needs of the runtime is found in the app when it is loaded.
    new = work / 'program.new'
    subprocess.check_call(['ld', *LINK, '-install_name', '@rpath/program.dylib', '-exported_symbol', '_pc_library', '-filelist', names, SDK / 'libSystem.tbd', '-o', new])
    new.replace(out)
    return out


def app(program, work, jobs):
    is_game = program is programs.GAME
    rt, gen, obj = work / 'runtime', work / 'gen', work / 'obj'
    obj.mkdir(exist_ok=True)
    runtime.prepare(rt, gen)
    write(gen / 'pc_abi.h', f'#define PC_ABI "{abi(work)}"\n')
    includes = [NATIVE, gen, work, rt]
    c = [gen / n for n in ('runtime64.c', 'win32_64.c', 'win32_crt_extra.c', 'win32_godot.c', 'win32_seh.c', 'd3d11_metal.m', 'dxbc_msl.c')]
    c += [rt / n for n in UPSTREAM_C] + [NATIVE / n for n in OWN_C] + sorted(NATIVE.glob('*.m'))
    objects = compile_all(c, obj, includes, jobs, is_game)
    libs = [x for x in sdl_flags('--libs') if x != '-lSDL2main']
    rsp = work / 'link.txt'
    rsp.write_text('\n'.join(map(str, objects)))
    name = 'rsplus-native' if is_game else f'rsplus-{program.name}'
    title = 'Rocksmith+ Native' if is_game else 'Rocksmith Workshop'
    exe = work / name
    subprocess.check_call([*CLANG, '-o', exe, f'@{rsp}', *libs, '-Wl,-stack_size,0x8000000',
                           *[f'-Wl,-exported_symbol,_{x}' for x in FOR_LIBRARY],
                           *[x for f in FRAMEWORKS for x in ('-framework', f)], '-lm', '-lpthread', '-ldl'])
    # AppKit and accessibility need bundle identity for the native window.
    contents = work / f'{name}.app/Contents'
    macos = contents / 'MacOS'
    macos.mkdir(parents=True, exist_ok=True)
    bundled = macos / name
    bundled.unlink(missing_ok=True)
    os.link(exe, bundled)
    (macos / 'libunicorn.dylib').unlink(missing_ok=True)       # an earlier build's
    (contents / 'Resources').mkdir(exist_ok=True)
    shutil.copyfile(NATIVE.parent / 'app' / ('icon.icns' if is_game else f'{program.name}.icns'), contents / 'Resources/icon.icns')
    pipelines = NATIVE.parent / 'app/pipelines.txt'
    if is_game and pipelines.exists():
        shutil.copyfile(pipelines, contents / 'Resources/pipelines.txt')
    (contents / 'Info.plist').write_bytes(plistlib.dumps({
        'CFBundleIdentifier': 'local.rsplus.native' if is_game else f'local.rsplus.{program.name}',
        'CFBundleName': title,
        'CFBundleDisplayName': title,
        'CFBundleExecutable': name,
        'CFBundlePackageType': 'APPL',
        'CFBundleIconFile': 'icon',
        'CFBundleVersion': '1',
        'NSHighResolutionCapable': True,
        'NSMicrophoneUsageDescription': 'Rocksmith+ listens to your guitar or microphone.',
    }))
    if own := own_sdl():
        shutil.rmtree(contents / 'Frameworks', ignore_errors=True)
        shutil.copytree(own / 'SDL2.framework', contents / 'Frameworks/SDL2.framework', symlinks=True, ignore=shutil.ignore_patterns('Headers'))
        sdl = contents / 'Frameworks/SDL2.framework/Versions/A/SDL2'
        subprocess.check_call(['lipo', sdl, '-thin', 'arm64', '-output', sdl])
    subprocess.check_call(['codesign', '--force', '--sign', '-', *([contents / 'Frameworks/SDL2.framework'] if own else []), contents.parent], stderr=subprocess.DEVNULL)
    subprocess.check_call(['touch', contents.parent])      # or macOS keeps showing the icon that it knew, or none
    if not is_game:
        return exe
    for name, tool in (('signin', 'rsplus-signin'), ('twofa', 'rsplus-2fa'), ('remember', 'rsplus-remember')):
        subprocess.check_call([*CLANG, '-O2', '-fobjc-arc', '-Wall', '-o', work / tool,
                               LOGIN / f'{name}.m', '-framework', 'Cocoa'])
    subprocess.check_call([*CLANG, '-O2', '-fobjc-arc', '-Wall', '-o', work / 'rsplus-websignin',
                           LOGIN / 'websignin.m', '-framework', 'Cocoa', '-framework', 'WebKit'])
    subprocess.check_call([*CLANG, '-O2', '-fobjc-arc', '-Wall', '-o', work / 'rsplus-vault',
                           LOGIN / 'vault.m', '-framework', 'Foundation', '-framework', 'Security'])
    return exe


if __name__ == '__main__':
    main()
