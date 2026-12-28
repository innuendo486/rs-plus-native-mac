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

import regs
from config import FLAGS, SDK
from programs import BASE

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
/* The same in a function with an exception handler: its C frame stays until the rest has run, since what the rest
   calls may throw, and the handler then goes on in this frame. */
static inline void rt_diverged_here(CPU64 *c, uint64_t resume_sp) {
    if (!c->halted && c->rsp <= resume_sp) rt_call(c, c->rip);
}
/* rt_call() for a target whose C function is known. */
void rt_finish(CPU64 *c);
static __attribute__((always_inline)) inline void rt_direct(CPU64 *c, uint64_t target, void (*fn)(CPU64 *)) {
    c->rip = target;
    fn(c);
    if (__builtin_expect(c->tail_set != 0, 0)) rt_finish(c);
}
'''

FUNCTION = re.compile(rb'^(?:__attribute__\(\(optnone\)\) )?void fn_[0-9a-f]+\(CPU64 \* __restrict c\) \{\n', re.M)
CALL = re.compile(rb'^.*push64\(c, (0x[0-9a-f]+)ULL\); rt_call\(c, .*\n', re.M)
SEH = re.compile(rb'    if \(sigsetjmp\(_seh_jb, 0\) != 0\) \{\n.*?\n    \}\n', re.S)
SPAN = b'    uint64_t _ind_target = 0;\n'
LOCKED = re.compile(rb'__atomic_(?:exchange_n|compare_exchange_n|fetch_\w+)\([^;]*__ATOMIC_SEQ_CST\);')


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


def full_barriers(source):
    """On x86 a locked instruction is a full barrier. The arm64 one is not: a later load may
    still pass its store, and the game's queues depend on that never happening."""
    out, n = LOCKED.subn(lambda m: m[0] + b' __atomic_thread_fence(__ATOMIC_SEQ_CST);', source)
    if n != len(re.findall(rb'__atomic_(?:exchange|compare_exchange|fetch_)\w*\(', source)):
        raise ValueError('some locked instructions were not recognised')
    return out


def rewrite(source):
    def site(m):
        leave = m[2]
        if leave == b'return;':
            tail = b'{ rt_diverged(c, resume_sp); return; }'
        else:
            tail = b'{ rt_diverged_here(c, resume_sp); rt_seh_pop(_seh_slot); return; }'
        return b'if (__builtin_expect(c->halted || c->rip != ' + m[1] + b', 0)) ' + tail
    out, n = SITE.subn(site, source)
    left = out.count(b'rt_call(c, c->rip)')
    if left:
        raise ValueError(f'{left} call sites were not recognised')
    if b'\n    0\n' in out:
        raise ValueError('damaged shard: trap statements are missing')
    return resume_sites(full_barriers(out)), n


def text_shards(source):
    """The .json of every shard that lift.py made."""
    return sorted((source / 'lifted').glob('part[0-9][0-9][0-9][0-9].json'))


_JOB = {}       # in each worker process: what build() passed to all of them


def set_job(job):
    _JOB.update(job)


def compile_shard(src):
    """Returns the object's path and whether it had to be made."""
    dst = _JOB['out'] / src.name
    obj, stamp = dst.with_suffix('.o'), dst.with_suffix('.key')
    st = src.stat()
    key = f"{_JOB['abi']} {st.st_size} {st.st_mtime_ns}"
    if obj.exists() and stamp.exists():
        old, called, made = (stamp.read_text().split('\n') + ['', ''])[:3]
        if old == key and {'%x' % a for a in _JOB['hooks']}.isdisjoint(called.split()):
            return obj, False
    else:
        made = ''
    if 'names' not in _JOB:
        _JOB['names'] = _JOB['lifted'] - _JOB['hooks']
    text, used = regs.direct_calls(regs.cache_registers(rewrite(src.read_bytes())[0]), _JOB['names'])
    done = key + '\n' + b' '.join(sorted(used)).decode() + '\n'
    now = hashlib.sha256(_JOB['compiler'] + text).hexdigest()
    if made == now:                 # the scripts changed, but not what they make of this shard
        stamp.write_text(done + now)
        return obj, False
    dst.write_bytes(text)
    tmp = dst.with_suffix('.tmp')
    # Its messages may end in a log that a player shows others: without the lines of code, which are the game's.
    run = subprocess.run(['clang', *FLAGS, '-fno-caret-diagnostics', _JOB['opt'], '-I', _JOB['runtime'], '-c', dst, '-o', tmp], capture_output=True, text=True)
    if run.returncode:
        raise RuntimeError(f'clang ended with {run.returncode} for {dst}: {run.stderr[:4000]}')
    tmp.replace(obj)
    stamp.write_text(done + now)
    return obj, True


def every_25(done, of, new):
    if new and done % 25 == 0:
        print(f'shards {done}/{of}', flush=True)


def build(source, work, jobs, opt, lifted, hooks, progress=every_25):
    """Returns the object paths. Objects are reused while inputs are unchanged. hooks: functions that native code
    may replace, so nothing may call them by name. progress: called after each, with whether it had to be made."""
    out = work / 'lifted'
    out.mkdir(parents=True, exist_ok=True)
    runtime = work / 'runtime'
    abi = hashlib.sha256()
    for name in ('cpu64.h', 'runtime64.h'):
        abi.update((runtime / name).read_bytes())
    # Apple's small updates change no more than the numbers after the first: no reason to compile everything again
    abi.update(repr((opt, FLAGS[:-1])).encode() + re.search(rb'clang version \d+', subprocess.check_output(['clang', '--version']))[0])
    for path in sorted(SDK.glob('*.h')):
        abi.update(path.read_bytes())
    compiler = abi.digest()
    for path in (__file__, regs.__file__):
        abi.update(Path(path).read_bytes())
    abi.update(repr(sorted(lifted)).encode())
    abi = abi.hexdigest()
    sources = [p.with_suffix('.c') for p in text_shards(source)]
    if not sources:
        raise SystemExit(f'no lifted shards in {source}')
    # Processes: the rewriting is Python and takes as long as a sixth of the compiling.
    with concurrent.futures.ProcessPoolExecutor(jobs, initializer=set_job, initargs=(
            dict(out=out, runtime=runtime, abi=abi, compiler=compiler, opt=opt, lifted=lifted, hooks=hooks),)) as pool:
        objects, made = [], 0
        for i, (obj, new) in enumerate(pool.map(compile_shard, sources), 1):
            objects.append(obj)
            made += new
            progress(i, len(sources), new)
    print(f'shards: {made} of {len(sources)} compiled, the others were there', flush=True)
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
            a = text.index(b'/* Generated by build64.py in recomp_manifest.c */')
            last = b'extern const int          g_rt_is_win64;\n'
            assert text.count(last) == 1        # what these declare comes from the program's library instead
            text = text[:a] + b'#ifdef PC_APP\n#include "pc_tables.h"\n#endif\n' + text[text.index(last) + len(last):]
        if path.name == 'cpu64.h':
            mark = b'    uint64_t gs_base;\n'
            assert text.count(mark) == 1
            text = text.replace(mark, mark + b'    uint64_t resume_at; /* enter a function at this return site; 1: it has no such site */\n'
                                b'    uint64_t tail_to, tail_set; /* a tail transfer to make once the C frame has gone */\n'
                                b'    uint64_t odd_rsp;  /* rsp at the entry of a function that goes on in its second copy (regs.py) */\n')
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
    print(len(build(a.source, a.work, a.jobs, a.opt, set(entries(a.source)))), 'objects,', len(entries(a.source)), 'entries')
