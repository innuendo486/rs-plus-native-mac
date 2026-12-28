"""Hold the guest's registers and flags in C local variables.

The lifted C keeps them in *c. Guest memory accesses are acquire loads and release
stores, so the compiler may not keep a value of *c in a machine register across one:
every `add` became a load and a store, and every comparison wrote six flags. Here a
function works on a local `Regs L`, whose address never escapes, and copies to and
from *c only where someone else looks: at calls, tail transfers and returns.

  spill   before such a point: the registers that may have changed since the last one
  reload  after a call, at the function's entry and where an exception resumes: the
          registers that are read before they are written

Both sets come from a data-flow pass over the function's lines. A spill counts as a
read, so a register is never stored before it was loaded or written.

Flags do not survive a call or a return in the Windows x64 convention. They are
handed over only at tail transfers, which also join the parts of a split function.

Loads and stores of vector registers use plain memory accesses, as the 16-byte ones
always did: a variable that threads synchronise on is accessed as an integer.
"""
import re

GPR = ['rax', 'rbx', 'rcx', 'rdx', 'rsi', 'rdi', 'rbp', 'rsp'] + [f'r{i}' for i in range(8, 16)]
FLAGS = ['cf', 'zf', 'sf', 'of', 'pf', 'af']
NAMES = GPR + [f'xmm[{i}]' for i in range(16)] + FLAGS
BIT = {n: 1 << i for i, n in enumerate(NAMES)}
RSP = BIT['rsp']
ALL_FLAGS = sum(BIT[f] for f in FLAGS)
LT = BIT['sf'] | BIT['of']          # L.lt mirrors sf != of and lives and dies with them
NO_CF = ALL_FLAGS & ~BIT['cf']

HEADER = r'''
typedef struct {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp, r8, r9, r10, r11, r12, r13, r14, r15;
    Xmm128 xmm[16];
    uint8_t cf, zf, sf, of, pf, af, lt; /* lt: sf != of, "less" after a comparison */
} Regs;
#define LF static __attribute__((always_inline)) inline
#include <arm_neon.h>
typedef float v_f __attribute__((vector_size(16), aligned(4)));    typedef double v_df __attribute__((vector_size(16), aligned(4)));
typedef uint8_t v_b __attribute__((vector_size(16), aligned(4)));  typedef int8_t v_sb __attribute__((vector_size(16), aligned(4)));
typedef uint16_t v_w __attribute__((vector_size(16), aligned(4))); typedef int16_t v_sw __attribute__((vector_size(16), aligned(4)));
typedef uint32_t v_d __attribute__((vector_size(16), aligned(4))); typedef int32_t v_sd __attribute__((vector_size(16), aligned(4)));
typedef uint64_t v_q __attribute__((vector_size(16), aligned(4))); typedef int64_t v_sq __attribute__((vector_size(16), aligned(4)));
#define V(x, t) (*(t *)&(x))
LF Xmm128 l_sad(Xmm128 a, Xmm128 b) {
    uint64x2_t s = vpaddlq_u32(vpaddlq_u16(vpaddlq_u8(vabdq_u8(vld1q_u8(a.b), vld1q_u8(b.b)))));
    Xmm128 r; vst1q_u64(r.q, s); return r;
}
LF int64_t l_sx(uint64_t v, int bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }
LF uint64_t l_mask(int bits) { return bits == 64 ? ~0ULL : (1ULL << bits) - 1ULL; }
LF void l_result(Regs *c, uint64_t r, int bits) {
    c->zf = r == 0; c->sf = l_sx(r, bits) < 0; c->pf = calc_pf(r);
}
LF void l_push64(Regs *c, uint64_t v) { c->rsp -= 8; memcpy((void *)RT_ADDR(c->rsp), &v, 8); }
LF uint64_t l_pop64(Regs *c) { uint64_t v; memcpy(&v, (const void *)RT_ADDR(c->rsp), 8); c->rsp += 8; return v; }
LF uint64_t l_add(Regs *c, uint64_t a, uint64_t b, int bits) {
    a &= l_mask(bits); b &= l_mask(bits);
    uint64_t r = (a + b) & l_mask(bits);
    l_result(c, r, bits);
    c->cf = r < a; c->of = l_sx(~(a ^ b) & (a ^ r), bits) < 0; c->af = ((a ^ b ^ r) & 0x10) != 0;
    c->lt = c->sf != c->of;
    return r;
}
LF uint64_t l_sub(Regs *c, uint64_t a, uint64_t b, int bits) {
    a &= l_mask(bits); b &= l_mask(bits);
    uint64_t r = (a - b) & l_mask(bits);
    c->zf = a == b; c->sf = l_sx(r, bits) < 0; c->pf = calc_pf(r);
    c->cf = a < b; c->of = l_sx((a ^ b) & (a ^ r), bits) < 0; c->af = ((a ^ b ^ r) & 0x10) != 0;
    c->lt = l_sx(a, bits) < l_sx(b, bits);
    return r;
}
LF uint64_t l_adc(Regs *c, uint64_t a, uint64_t b, int bits) {
    uint64_t in = c->cf != 0;
    a &= l_mask(bits); b &= l_mask(bits);
    __uint128_t sum = (__uint128_t)a + b + in;
    uint64_t r = (uint64_t)sum & l_mask(bits);
    l_result(c, r, bits);
    c->cf = (sum >> bits) != 0; c->of = l_sx(~(a ^ b) & (a ^ r), bits) < 0; c->af = ((a ^ b ^ r) & 0x10) != 0;
    c->lt = c->sf != c->of;
    return r;
}
LF uint64_t l_sbb(Regs *c, uint64_t a, uint64_t b, int bits) {
    uint64_t in = c->cf != 0;
    a &= l_mask(bits); b &= l_mask(bits);
    __uint128_t sub = (__uint128_t)b + in;
    uint64_t r = (uint64_t)((__uint128_t)a - sub) & l_mask(bits);
    l_result(c, r, bits);
    c->cf = (__uint128_t)a < sub; c->of = l_sx((a ^ b) & (a ^ r), bits) < 0; c->af = ((a ^ b ^ r) & 0x10) != 0;
    c->lt = c->sf != c->of;
    return r;
}
LF uint64_t l_inc(Regs *c, uint64_t a, int bits) { uint8_t k = c->cf; uint64_t r = l_add(c, a, 1, bits); c->cf = k; return r; }
LF uint64_t l_dec(Regs *c, uint64_t a, int bits) { uint8_t k = c->cf; uint64_t r = l_sub(c, a, 1, bits); c->cf = k; return r; }
LF uint64_t l_logic(Regs *c, uint64_t r, int bits) {
    r &= l_mask(bits);
    l_result(c, r, bits);
    c->cf = 0; c->of = 0; c->af = 0; c->lt = c->sf;
    return r;
}
LF uint64_t l_shl(Regs *c, uint64_t a, uint64_t cnt, int bits) {
    a &= l_mask(bits); cnt &= bits == 64 ? 63U : 31U;
    if (cnt == 0) return a;
    uint64_t r = cnt >= (uint64_t)bits ? 0ULL : (a << cnt) & l_mask(bits);
    l_result(c, r, bits);
    c->cf = cnt <= (uint64_t)bits ? (uint8_t)((a >> (bits - cnt)) & 1ULL) : 0;
    if (cnt == 1) c->of = c->sf ^ c->cf;
    c->af = 0; c->lt = c->sf != c->of;
    return r;
}
LF uint64_t l_shr(Regs *c, uint64_t a, uint64_t cnt, int bits) {
    a &= l_mask(bits); cnt &= bits == 64 ? 63U : 31U;
    if (cnt == 0) return a;
    uint64_t r = cnt >= (uint64_t)bits ? 0ULL : a >> cnt;
    l_result(c, r, bits);
    c->cf = cnt <= (uint64_t)bits ? (uint8_t)((a >> (cnt - 1)) & 1ULL) : 0;
    if (cnt == 1) c->of = l_sx(a, bits) < 0;
    c->af = 0; c->lt = c->sf != c->of;
    return r;
}
LF uint64_t l_sar(Regs *c, uint64_t a, uint64_t cnt, int bits) {
    cnt &= bits == 64 ? 63U : 31U;
    if (cnt == 0) return a & l_mask(bits);
    int64_t s = l_sx(a, bits);
    uint64_t r;
    if (cnt >= (uint64_t)bits) { r = s < 0 ? l_mask(bits) : 0ULL; c->cf = s < 0; }
    else { r = (uint64_t)(s >> cnt) & l_mask(bits); c->cf = (uint8_t)((s >> (cnt - 1)) & 1); }
    l_result(c, r, bits);
    if (cnt == 1) c->of = 0;
    c->af = 0; c->lt = c->sf != c->of;
    return r;
}
LF uint64_t l_rol(Regs *c, uint64_t a, uint64_t cnt, int bits) {
    a &= l_mask(bits); cnt &= bits == 64 ? 63U : 31U;
    if (cnt == 0) return a;
    uint64_t rc = cnt % (uint64_t)bits, r = rc ? ((a << rc) | (a >> (bits - rc))) & l_mask(bits) : a;
    c->cf = (uint8_t)(r & 1ULL);
    if (cnt == 1) c->of = (l_sx(r, bits) < 0) ^ c->cf;
    c->lt = c->sf != c->of;
    return r;
}
LF uint64_t l_ror(Regs *c, uint64_t a, uint64_t cnt, int bits) {
    a &= l_mask(bits); cnt &= bits == 64 ? 63U : 31U;
    if (cnt == 0) return a;
    uint64_t rc = cnt % (uint64_t)bits, r = rc ? ((a >> rc) | (a << (bits - rc))) & l_mask(bits) : a;
    c->cf = l_sx(r, bits) < 0;
    if (cnt == 1) c->of = (l_sx(r, bits) < 0) ^ (l_sx(r << 1, bits) < 0);
    c->lt = c->sf != c->of;
    return r;
}
LF void l_ucomi_f(Regs *c, float a, float b) {
    int un = __builtin_isunordered(a, b);
    c->of = 0; c->sf = 0; c->af = 0; c->lt = 0; c->pf = un; c->zf = !__builtin_islessgreater(a, b); c->cf = !__builtin_isgreaterequal(a, b);
}
LF void l_ucomi_d(Regs *c, double a, double b) {
    int un = __builtin_isunordered(a, b);
    c->of = 0; c->sf = 0; c->af = 0; c->lt = 0; c->pf = un; c->zf = !__builtin_islessgreater(a, b); c->cf = !__builtin_isgreaterequal(a, b);
}
'''

INCLUDE = b'#include "runtime64.h"\n'
FUNCTION = re.compile(r'^((?:__attribute__\(\(optnone\)\) )?)void (fn_[0-9a-f]+)\(CPU64 \* __restrict c\) \{\n', re.M)
REG = re.compile(r'\bc->(' + '|'.join(GPR[::-1] + FLAGS) + r'|xmm\[(?:1[0-5]|\d)\])(?!\w)')
HELPER = re.compile(r'\b(?:f_(add|sub|adc|sbb|inc|dec|logic|shl|shr|sar|rol|ror|ucomi_f|ucomi_d)|(push64|pop64))\(c(?=[,)])')
BARE = re.compile(r'(?<![\w>.])c(?!\w|->)')
KNOWN = re.compile(r'\b(?:fn_[0-9a-f]+_caught|rt_call|rt_tailcall|rt_diverged(?:_here)?|fpu_st|fpu_push|fpu_pop|fpu_com)\(c(?=[,)])')
LABEL = re.compile(r'^\s*([LR]\w*):')
GOTO = re.compile(r'\bgoto (\w+);')
EACH = r'for \(int _i=0; _i<(?:2|4|8|16); _i\+\+\) (c->xmm\[\d+\])'
VECTOR = re.compile(EACH + r'\.(f|df|s?[bwdq])\[_i\] ([-+*/&|^]=) _s\.\2\[_i\];')
TO_FLOAT = re.compile(EACH + r'\.f\[_i\] = \(float\)_s\.sd\[_i\];')
SAD = re.compile(r'(\{ Xmm128 _s = [^;]*); uint16_t _s0 = 0, _s1 = 0; for \(int _i=0; _i<8; _i\+\+\) \{ int _d0 = \(int\)(c->xmm\[\d+\])\.b\[_i\] '
                 r'[^}]*\} \2\.q\[0\] = _s0; \2\.q\[1\] = _s1; \}')     # AVX has two on one line
SET = re.compile(r'\bSET(?:64|32)\((c->\w+), ')
SET_PART = re.compile(r'\bSET(?:8L|8H|16)\((c->\w+), ')
ZERO = re.compile(r'memset\(&(c->xmm\[\d+\]), ?0, ?16\);(?: \1\.\w+\[\d\] =(?!=))?|(c->xmm\[\d+\])\.q\[0\] = 0; \2\.q\[1\] = 0;')
ASSIGN = re.compile(r'(c->(?:\w+|xmm\[\d+\])) ?=(?!=)')
SIGNS = re.compile(r'c->[so]f ?=(?!=)')
PART = re.compile(r'(c->xmm\[\d+\])\.\w+\[\w+\]\s*(?:[-+*/&|^]|<<|>>)?=(?!=)|(c->\w+) ?(?:[-+*/&|^]|<<|>>)=')
WHOLE = re.compile(r'\bV\((c->xmm\[\d+\]), v_\w+\) (?:[-+*/&|^])?=')
ADDRESS = re.compile(r'&(c->(?:\w+|xmm\[\d+\]))')
EXIT = re.compile(r'rt_tailcall\(|fn_[0-9a-f]+_caught\(|return;')
PLAIN = re.compile(r'\b([RW])(8|16|32|64)\(')
SHIFTED = re.compile(r'\bf_(?:shl|shr|sar)\(c, [^;]*, 0x0*(?:[1-9a-f]|1[0-9a-f])ULL, \d+\)')
HELPER_FLAGS = {'inc': NO_CF, 'dec': NO_CF, 'shl': 0, 'shr': 0, 'sar': 0, 'rol': 0, 'ror': 0}


def members(mask):
    i = 0
    while mask:
        if mask & 1:
            yield NAMES[i]
        mask >>= 1
        i += 1


def spill(mask):
    return ''.join(f'c->{n} = L.{n}; ' for n in members(mask))


def reload(mask):
    s = ''.join(f'L.{n} = c->{n}; ' for n in members(mask))
    return s + 'L.lt = L.sf != L.of; ' if mask & LT else s


class Line:
    __slots__ = ('text', 'read', 'kill', 'write', 'kind', 'succ', 'dirty', 'live')


def mask_of(name, cached):
    return BIT.get(name[3:], 0) & cached


def analyse(text, cached):
    """What one line reads, certainly overwrites, and may change."""
    ln = Line()
    ln.text = text
    ln.kind = ''
    kill = part = read = passed = 0
    if 'c' not in text:
        ln.read = ln.kill = ln.write = 0
        return ln
    sure = 'if (' not in text and 'for (' not in text
    rest = text

    def target(m):
        nonlocal kill, part
        b = mask_of(m[1] or m[2], cached)
        if sure:
            kill |= b
        else:
            part |= b
        return ' '
    if '&c->' in rest or '.q[0] = 0; ' in rest:
        rest = ZERO.sub(target, rest)
        for m in ADDRESS.finditer(rest):
            part |= mask_of(m[1], cached)
    if 'V(' in rest:
        for m in WHOLE.finditer(rest):
            part |= mask_of(m[1], cached)
    if 'SET' in rest:
        rest = SET.sub(lambda m: target((None, m[1], None)), rest)
        for m in SET_PART.finditer(rest):
            part |= mask_of(m[1], cached)
    if '=' in rest:
        for m in PART.finditer(rest):
            part |= mask_of(m[1] or m[2], cached)
        rest = ASSIGN.sub(lambda m: target((None, m[1], None)), rest)
    for m in REG.finditer(rest):
        read |= BIT[m[1]] & cached
    for m in HELPER.finditer(rest):
        if m[2]:
            part |= RSP
            continue
        full = HELPER_FLAGS.get(m[1], ALL_FLAGS)
        if m[1] in ('shl', 'shr', 'sar') and SHIFTED.search(rest):
            full = ALL_FLAGS & ~BIT['of']
        if m[1] in ('adc', 'sbb'):
            read |= BIT['cf']
        if sure:
            kill |= full
            passed |= ALL_FLAGS & ~full     # kept as they are, or changed: not a use
        else:
            passed |= ALL_FLAGS
    ln.read = read | part
    ln.kill = kill
    ln.write = kill | part | passed
    return ln


CAUGHT = re.compile(r'    if \(sigsetjmp\(_seh_jb, 0\) != 0\) \{\n.*?\n    \}\n', re.S)
PUSH = re.compile(r'rt_seh_push\((0x[0-9a-f]+ULL), c->rsp, ')


DISPATCH = re.compile(r'\n(        case 0x[0-9a-f]+ULL: goto (L_\w+);)(?=\n)')
UNKNOWN = re.compile(r'        default: rt_tailcall\(c, _ind_target\); (return;|\{ rt_seh_pop\(_seh_slot\); return; \})')
STARTS = re.compile(r'^    (?:goto \w+;|\{ _ind_target = .*|(?!.*\bif \().*return; ?\}?|.*abort\(\);)\n(L_\w+):;$', re.M)


def split_odd_entries(name, attribute, body):
    """An exception can resume at any label, and the lifter lets a jump table reach any
    label too. That would tie every register to *c at every label. The odd entries go to a
    second, unconverted copy of the function; a jump table keeps the labels that are jumped
    to elsewhere or follow the end of a block."""
    seh, table = 'sigsetjmp' in body, 'L_ind_dispatch:' in body
    if not seh and not table:
        return '', body
    slow = fast = body
    if seh:
        slow, a = PUSH.subn(r'rt_seh_push(\1, _entry_rsp, ', slow)
        slow = slow.replace('if (sigsetjmp(_seh_jb, 0) != 0) {', 'if (sigsetjmp(_seh_jb, 0) != 0 || c->seh_resume_rip) {')
        fast, b = CAUGHT.subn('    if (sigsetjmp(_seh_jb, 0) != 0) { rt_seh_pop(_seh_slot); '
                              f'c->odd_rsp = _entry_rsp; {name}_caught(c); return; }}\n', fast)
        if a != 1 or b != 1 or slow.count('|| c->seh_resume_rip') != 1:
            raise ValueError(f'{name}: exception entry was not recognised')
    if table:
        at = fast.index('\nL_ind_dispatch:')
        code, switch = fast[:at], fast[at:]
        keep = set(GOTO.findall(code)) | set(STARTS.findall(code))
        switch = DISPATCH.sub(lambda m: '\n' + m[1] if m[2] in keep else '', switch)
        pop = 'rt_seh_pop(_seh_slot); ' if seh else ''
        inside = [int(a, 16) for a in re.findall(r'case (0x[0-9a-f]+)ULL', fast[at:])] or [1]
        switch, a = UNKNOWN.subn(
            f'        default: if (_ind_target - {min(inside):#x}ULL <= {max(inside) - min(inside):#x}ULL) {{ c->entry_rip = _ind_target; '
            f'{pop}c->odd_rsp = _entry_rsp; {name}_caught(c); return; }} {pop}rt_tailcall(c, _ind_target); return;', switch)
        if a != 1:
            raise ValueError(f'{name}: jump table was not recognised')
        fast = code + switch
    how = attribute.strip() or '__attribute__((noinline, cold, minsize))'
    return (f'static {how} void {name}_caught(CPU64 * __restrict c) {{\n'
            '    const uint64_t _entry_rsp = c->odd_rsp;\n' + slow,
            '    const uint64_t _entry_rsp = c->rsp;\n' + fast)


def vectors(t):
    """Loops over the lanes of a vector register. The common ones become one vector
    operation. The others index a copy: a lane chosen at run time would keep L in memory."""
    t = VECTOR.sub(r'V(\1, v_\2) \3 V(_s, v_\2);', t)
    t = TO_FLOAT.sub(r'V(\1, v_f) = __builtin_convertvector(V(_s, v_sd), v_f);', t)
    t = SAD.sub(r'\1; \2 = l_sad(\2, _s); }', t)
    if '_i++' not in t:
        return t
    used = sorted(set(re.findall(r'c->xmm\[(\d+)\]', t)))
    for i in used:
        t = t.replace(f'c->xmm[{i}]', f'_x{i}')
    return ('    { ' + ''.join(f'Xmm128 _x{i} = c->xmm[{i}]; ' for i in used) + t.strip() +
            ''.join(f' c->xmm[{i}] = _x{i};' for i in used) + ' }')


def convert(body, stats):
    """One function's body, or None when it uses something this pass does not know."""
    for m in BARE.finditer(body):
        start = body.rfind(' ', 0, m.start()) + 1
        if not (HELPER.match(body, _word(body, m.start())) or
                KNOWN.match(body, _word(body, m.start()))):
            what = 'unknown ' + re.sub(r'\d+', 'N', body[start:m.end() + 1].split('\n')[0][:30])
            stats[what] = stats.get(what, 0) + 1
            return None
    cached = (1 << len(NAMES)) - 1
    for i, n in enumerate(GPR):     # the lifter already holds these in locals of its own
        if '_r_' + n in body:
            cached &= ~(1 << i)
    if '_i++' in body:
        body = '\n'.join(vectors(t) if '_i++' in t else t for t in body.split('\n'))
    raw = body.split('\n')
    if raw[-2:] != ['}', '']:
        end = len(raw) - 1 - raw[::-1].index('}')
    else:
        end = len(raw) - 2
    tail = raw[end:]
    lines = [analyse(t, cached) for t in raw[:end]]
    n = len(lines)
    labels, blocks, close = {}, [], {}
    entry = 0
    for i, ln in enumerate(lines):
        t = ln.text
        m = LABEL.match(t)
        if m:
            labels[m[1]] = i
            if t.lstrip().startswith('R_'):
                ln.kind = 'resumed'
        if t.endswith('{'):
            blocks.append(i)
        elif t.strip() == '}':
            close[blocks.pop()] = i
        if 'rt_call(c, ' in t:
            ln.kind = 'call'
        elif 'return;' in t:
            ln.kind = 'exit'
        if 'c->resume_at != 0' in t:
            entry = i
    if blocks:
        return None
    # Registers are first loaded once the resume entries have branched off.
    entry = close[entry] if entry in close else entry
    if n and 'c->resume_at != 0' not in body:
        return None
    for ln in lines[:entry + 1]:        # these run before the registers are loaded
        ln.read = ln.kill = ln.write = 0
    lines[entry].kind = 'entry' if not lines[entry].kind == 'exit' else 'entry-exit'

    for i, ln in enumerate(lines):
        t = ln.text.strip()
        succ = [labels[g] for g in GOTO.findall(t)] if 'goto ' in t else []
        final = (t.startswith('goto ') or ('goto ' in t or 'return;' in t) and 'if (' not in t or
                 t.endswith('abort();')) and not t.startswith(('case ', 'default:'))
        if not final and i + 1 < n:
            succ.append(i + 1)
        if i in close and close[i] + 1 < n:
            succ.append(close[i] + 1)
        ln.succ = succ
        ln.dirty = 0
        ln.live = 0

    # Forward: which registers may differ from *c before each line.
    seen = bytearray(n)
    work = [0]
    seen[0] = 1
    while work:
        i = work.pop()
        ln = lines[i]
        out = 0 if ln.kind in ('call', 'entry', 'entry-exit') else ln.dirty | ln.write
        for s in ln.succ:
            d = lines[s].dirty
            if not seen[s] or d | out != d:
                seen[s] = 1
                lines[s].dirty = d | out
                work.append(s)

    # Backward: which registers are read before they are written, after each line.
    pred = [[] for _ in range(n)]
    for i, ln in enumerate(lines):
        for s in ln.succ:
            pred[s].append(i)

    def handed(ln):         # the registers this line copies to *c
        d = ln.dirty | ln.write
        return d if 'rt_tailcall(' in ln.text or '_caught(' in ln.text else d & ~ALL_FLAGS

    def live_in(ln):
        k = ln.kind
        if k == 'call':
            return ln.read | handed(ln) & ~ln.kill
        if k in ('resumed', 'entry', 'entry-exit'):
            return 0
        live = ln.read | ln.live & ~ln.kill
        return live | handed(ln) & ~ln.kill if k == 'exit' else live
    work = list(range(n))
    queued = bytearray(b'\1') * n
    while work:
        i = work.pop()
        queued[i] = 0
        v = live_in(lines[i])
        if v:
            for p in pred[i]:
                if lines[p].live | v != lines[p].live:
                    lines[p].live |= v
                    if not queued[p]:
                        queued[p] = 1
                        work.append(p)

    out = ['    Regs L;']
    for i, ln in enumerate(lines):
        t = ln.text
        k = ln.kind
        if not seen[i] and not LABEL.match(t):
            pass                # unreachable, but it must still compile
        if i <= entry:
            out.append(t + '\n    ' + reload(ln.live) if i == entry and ln.live else t)
            continue
        if SIGNS.search(t):
            t += ' L.lt = L.sf != L.of;'
        if 'xmm[' in t:
            t = PLAIN.sub(r'\1S\2(', t)
        t = HELPER.sub(lambda m: f'l_{m[1] or m[2]}(&L', t)
        t = t.replace('(c->sf != c->of)', '(L.lt)').replace('(c->sf == c->of)', '(!L.lt)')
        t = REG.sub(lambda m: ('L.' if BIT[m[1]] & cached else 'c->') + m[1], t)
        if k == 'call':
            t = t.replace('rt_call(c, ', spill(handed(ln)) + 'rt_call(c, ', 1)
        elif k == 'exit' and '_caught(' in t and 'default: ' in t:
            t = t.replace('default: ', 'default: ' + spill(handed(ln)), 1)
        elif k == 'exit' and handed(ln):
            t = EXIT.sub(lambda m: '{ ' + spill(handed(ln)) + 'return; }' if m[0] == 'return;'
                         else spill(handed(ln)) + m[0], t, count=1)
        elif k in ('resumed', 'entry', 'entry-exit') and ln.live:
            if k == 'resumed' and ln.live & ALL_FLAGS & ~BIT['af']:
                stats['flags live after a call'] = stats.get('flags live after a call', 0) + 1
                stats.setdefault('flag sites', []).append(LABEL.match(t)[1])
            t = t + '\n    ' + reload(ln.live)
        out.append(t)
    stats['converted'] = stats.get('converted', 0) + 1
    return '\n'.join(out + tail)


CALLED = re.compile(rb'\brt_call\(c, 0x([0-9a-f]+)ULL\);')
LEFT = re.compile(rb'\brt_tailcall\(c, 0x([0-9a-f]+)ULL\); return;')


def direct_calls(text, lifted):
    """Call a known function by name instead of looking its address up. `lifted` leaves out
    the ones native code replaces at run time. A transfer to another function is a C tail call."""
    used = set()

    def call(m):
        if int(m[1], 16) not in lifted:
            return m[0]
        used.add(m[1])
        return b'rt_direct(c, 0x%sULL, fn_%s);' % (m[1], m[1])

    def leave(m):
        if int(m[1], 16) not in lifted:
            return m[0]
        used.add(m[1])
        return b'c->rip = 0x%sULL; __attribute__((musttail)) return fn_%s(c);' % (m[1], m[1])
    out = LEFT.sub(leave, CALLED.sub(call, text))
    names = b''.join(b'void fn_%s(CPU64 * __restrict c);\n' % a for a in sorted(used))
    return out.replace(INCLUDE, INCLUDE + names, 1), used


def _word(s, i):
    """Start of the function name in `name(c`, given the position of c."""
    i -= 1
    while i > 0 and (s[i - 1].isalnum() or s[i - 1] == '_'):
        i -= 1
    return i


def cache_registers(text, stats=None):
    stats = {} if stats is None else stats
    s = text.decode()
    starts = list(FUNCTION.finditer(s))
    if not starts:
        return text
    head = s[:starts[0].start()]
    if head.count(INCLUDE.decode()) != 1:
        raise ValueError('no runtime64.h include')
    parts = [head.replace(INCLUDE.decode(), INCLUDE.decode() + HEADER)]
    for m, following in zip(starts, starts[1:] + [None]):
        body = s[m.end():following.start() if following else len(s)]
        caught, fast = split_odd_entries(m[2], m[1], body)
        new = convert(fast, stats)
        if new is None:
            stats['left alone'] = stats.get('left alone', 0) + 1
            parts += [m[0], body]
        else:
            parts += [caught, m[0].replace(m[1], '') if m[1] else m[0], new]
    return ''.join(parts).encode()
