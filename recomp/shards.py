"""Stage 1 of the PC native build: rewrite and compile the lifted shards.

The lifted C (game-derived, private) comes from an earlier pc_full_build.py work
directory. This stage never edits that directory. It writes corrected copies to
WORK/lifted and compiles them against WORK/runtime.

The correction concerns calls that return somewhere other than the instruction
after the call. VMProtect replaces `call [import]` (6 bytes) with `call stub` (5
bytes) plus one junk byte, and the stub returns to ret+1. The old call site
continued there with a nested rt_call(), so a loop containing an import call
nested one level per iteration until the C stack ran out. Here the caller leaves
its C frame and hands the new address to the iterative dispatcher instead.

A caller that left its frame gets control back in the middle, at the instruction
after a call. Every function can therefore be entered at each of its return sites:
the dispatcher sets c->resume_at and calls the function (pc_resume in
pc_dispatch.inc). Without this, the rest of such a function ran in the emulator.
"""
import concurrent.futures
import hashlib
import json
from pathlib import Path
import re
import subprocess

SITE = re.compile(
    rb'while \(!c->halted && c->rip != (0x[0-9a-f]+ULL) && c->rsp <= resume_sp\) '
    rb'\{ rt_call\(c, c->rip\); \} if \(c->halted \|\| c->rip != \1\) '
    rb'(return;|\{ rt_seh_pop\(_seh_slot\); return; \})')

HELPER = '''
/* A call came back to an address other than its return site. If the guest stack
   shows that this frame still owns control, continue there as a tail transfer
   once the C frame has gone. Otherwise an outer frame owns it: just unwind. */
static inline void rt_diverged(CPU64 *c, uint64_t resume_sp) {
    if (!c->halted && c->rsp <= resume_sp) rt_tailcall(c, c->rip);
}
'''

FUNCTION = re.compile(rb'^(?:__attribute__\(\(optnone\)\) )?void fn_[0-9a-f]+\(CPU64 \* __restrict c\) \{\n', re.M)
CALL = re.compile(rb'^.*push64\(c, (0x[0-9a-f]+)ULL\); rt_call\(c, .*\n', re.M)
SEH = re.compile(rb'    if \(sigsetjmp\(_seh_jb, 0\) != 0\) \{\n.*?\n    \}\n', re.S)
SPAN = b'    uint64_t _ind_target = 0;\n'


def resumable(body):
    """One function's body with an entry at every return site."""
    sites = []

    def label(m):
        if m[1] in sites:
            return m[0]
        sites.append(m[1])
        return m[0] + b'R_' + m[1] + b':;\n'
    body = CALL.sub(label, body)
    if not sites:   # must refuse: running it from the start would be wrong
        return b'    if (__builtin_expect(c->resume_at != 0, 0)) { c->resume_at = 1; return; }\n' + body, 0
    seh = b'_seh_slot' in body
    if seh:
        at = SEH.search(body).end()
    else:
        at = len(SPAN) if body.startswith(SPAN) else 0
    leave = b'rt_seh_pop(_seh_slot); return;' if seh else b'return;'
    cases = b''.join(b'case %sULL: goto R_%s;\n' % (a, a) for a in sites)
    return (body[:at] + b'    if (__builtin_expect(c->resume_at != 0, 0)) {\n'
            b'        uint64_t _at = c->resume_at; c->resume_at = 0;\n        switch (_at) {\n' + cases +
            b'default: c->resume_at = 1; ' + leave + b'\n        }\n    }\n' + body[at:]), len(sites)


def resume_sites(source):
    starts = [m.end() for m in FUNCTION.finditer(source)]
    if len(starts) != source.count(b'(CPU64 * __restrict c) {'):
        raise ValueError('some functions were not recognised')
    if not starts:
        return source
    parts = [source[:starts[0]]]
    for a, b in zip(starts, starts[1:] + [len(source)]):
        parts.append(resumable(source[a:b])[0])
    return b''.join(parts)


def rewrite(source):
    def site(m):
        leave = m[2]
        if leave == b'return;':
            tail = b'{ rt_diverged(c, resume_sp); return; }'
        else:
            tail = b'{ rt_diverged(c, resume_sp); rt_seh_pop(_seh_slot); return; }'
        return b'if (__builtin_expect(c->halted || c->rip != ' + m[1] + b', 0)) ' + tail
    out, n = SITE.subn(site, source)
    left = out.count(b'rt_call(c, c->rip)')
    if left:
        raise ValueError(f'{left} call sites were not recognised')
    if b'\n    0\n' in out:
        raise ValueError('damaged shard: trap statements are missing')
    return resume_sites(out), n


TEXT = (0x7000001000, 0x7002d17000)


def text_shards(source):
    """Shards of the game's own .text. Code lifted from the VMProtect sections is
    mostly mis-decoded bytecode; those sections run in the fallback instead."""
    found = []
    for path in sorted((source / 'lifted').glob('part[0-9][0-9][0-9][0-9].json')):
        row = json.loads(path.read_text())
        inside = [TEXT[0] <= a < TEXT[1] for a, _, _ in row['entries']]
        if any(inside):
            if not all(inside):
                raise ValueError(f'{path} straddles the end of .text')
            found.append(path)
    return found


def build(source, work, jobs, opt):
    """Returns the object paths. Objects are reused while inputs are unchanged."""
    out = work / 'lifted'
    out.mkdir(parents=True, exist_ok=True)
    runtime = work / 'runtime'
    abi = hashlib.sha256()
    for name in ('cpu64.h', 'runtime64.h'):
        abi.update((runtime / name).read_bytes())
    abi.update(opt.encode())
    abi = abi.hexdigest()

    def one(src):
        dst = out / src.name
        obj = dst.with_suffix('.o')
        stamp = dst.with_suffix('.key')
        st = src.stat()
        key = f'{abi} {st.st_size} {st.st_mtime_ns} {hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}'
        if obj.exists() and stamp.exists() and stamp.read_text() == key:
            return obj, 0
        text, n = rewrite(src.read_bytes())
        dst.write_bytes(text)
        tmp = dst.with_suffix('.tmp')
        done = subprocess.run(['clang', '-arch', 'arm64', opt, '-std=gnu11', '-w', '-fno-strict-aliasing',
                               '-fwrapv', '-I', runtime, '-c', dst, '-o', tmp], capture_output=True, text=True)
        if done.returncode:
            raise RuntimeError(f'{dst}: {done.stderr[:2000]}')
        tmp.replace(obj)
        stamp.write_text(key)
        return obj, n

    sources = [p.with_suffix('.c') for p in text_shards(source)]
    if not sources:
        raise SystemExit(f'no lifted shards in {source}')
    objects, sites = [], 0
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for i, (obj, n) in enumerate(pool.map(one, sources), 1):
            objects.append(obj)
            sites += n
            if n and i % 25 == 0:
                print(f'shards {i}/{len(sources)}, {sites} call sites', flush=True)
    return objects


def entries(source):
    """Every lifted entry: address -> end of its indirect-jump span, or 0."""
    table = {}
    for path in text_shards(source):
        for addr, end, _ in json.loads(path.read_text())['entries']:
            table[addr] = end
    return table


def prepare_headers(upstream, work):
    """Copy the pinned runtime to WORK/runtime and add the call-site helper."""
    runtime = work / 'runtime'
    runtime.mkdir(parents=True, exist_ok=True)
    for path in sorted((upstream / 'runtime').iterdir()):
        text = path.read_bytes()
        if path.name == 'runtime64.h':
            mark = b'#endif /* ELF64_RECOMP_RUNTIME64_H */'
            assert text.count(mark) == 1
            text = text.replace(mark, HELPER.encode() + b'\n' + mark)
        if path.name == 'cpu64.h':
            mark = b'    uint64_t gs_base;\n'
            assert text.count(mark) == 1
            text = text.replace(mark, mark + b'    uint64_t resume_at; /* enter a function at this return site; 1: it has no such site */\n')
        dst = runtime / path.name
        if not dst.exists() or dst.read_bytes() != text:
            dst.write_bytes(text)
    return runtime


if __name__ == '__main__':
    import argparse
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('upstream', type=Path)
    ap.add_argument('source', type=Path)
    ap.add_argument('work', type=Path)
    ap.add_argument('--jobs', type=int, default=6)
    ap.add_argument('--opt', default='-O2')
    a = ap.parse_args()
    prepare_headers(a.upstream, a.work)
    print(len(build(a.source, a.work, a.jobs, a.opt)), 'objects,', len(entries(a.source)), 'entries')
