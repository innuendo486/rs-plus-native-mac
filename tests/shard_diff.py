#!/usr/bin/env python3
"""Do the lifted functions behave the same after recomp/regs.py has rewritten them?

Picks functions from the lifted source (WORK/code), compiles each one twice (after
shards.rewrite, and after regs.cache_registers as well) and runs both on the same
made-up machine states. Guest memory is a 1 MB arena that every address is folded into,
and calls go to stubs that record the registers, xmm0-15 and a hash of memory, then
return made-up results. Functions are entered at the top, at return sites
(c->resume_at), at jump table cases (c->entry_rip) and, where they have one, through
the exception handler's sigsetjmp.

    python3 tests/shard_diff.py                      400 functions, about a minute
    python3 tests/shard_diff.py --count 2000 --seed 7
    python3 tests/shard_diff.py --functions fn_a,fn_b --state 12 --verbose
    python3 tests/shard_diff.py --selfcheck          breaks functions, expects to see it

Exit code 1 when anything differs. Only function names and register names are printed.
The game's code goes to WORK/difftest and is deleted afterwards (--keep keeps it).

Not covered: regs.direct_calls (the build applies it afterwards), other threads, and
real memory layouts. The stubs change only the registers a Windows callee may change
(--clobber-all changes all of them).
"""
import argparse
import bisect
import collections
import concurrent.futures
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'recomp'))
import config  # noqa: E402
import runtime  # noqa: E402
import shards  # noqa: E402

JOBS = 2
CFLAGS = ['-arch', 'arm64', '-O2', '-std=gnu11', '-w', '-fno-strict-aliasing', '-fwrapv', '-mno-outline',
          '-fno-caret-diagnostics']
FUNCTION = re.compile(rb'^(?:__attribute__\(\(optnone\)\) )?void (fn_[0-9a-f]+)\(CPU64 \* __restrict c\) \{\n', re.M)
CAUGHT = re.compile(rb'    if \(sigsetjmp\(_seh_jb, 0\) != 0\) \{\n.*?\n    \}\n', re.S)
CLOCK = b'__asm__ volatile("mrs %0, cntvct_el0" : "=r"(_t));'

# Goes into the private copy of cpu64.h in place of RT_ADDR and RT_PTR.
MEMORY = r'''
extern uint8_t *dt_arena;   /* 1 MB, slack, then one "touched" byte for each KB */
extern long dt_fuel;
void dt_out(void) __attribute__((noreturn, cold));
static __attribute__((always_inline)) inline uintptr_t dt_addr(uint64_t a, unsigned last) {
    a &= 0xFFFFF;
    if (__builtin_expect(--dt_fuel < 0, 0)) dt_out();
    dt_arena[0x110000 + (a >> 10)] = 1;
    dt_arena[0x110000 + ((a + last) >> 10)] = 1;
    return (uintptr_t)(dt_arena + a);
}
#define RT_ADDR(a) dt_addr((uint64_t)(a), 15)
#define RT_PTR(a)  ((void *)dt_addr((uint64_t)(a), 511))
'''

# Goes at the top of the private copy of runtime64.h.
TRAPS = r'''
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
void dt_abort(void) __attribute__((noreturn, cold));
void dt_random(void *p, size_t n);
uint64_t dt_clock(void);
#define abort() dt_abort()
#define fprintf(...) ((void)0)
#define fputs(...) ((void)0)
#define arc4random_buf(p, n) dt_random(p, n)
'''

HARNESS = r'''
#include "runtime64.h"
#undef abort
#undef fprintf
#undef fputs
#include <signal.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

typedef void (*Fn)(CPU64 *);
typedef struct {
    uint64_t addr; Fn old, new;
    const uint64_t *site, *ind, *seh; int nsite, nind, nseh;
} Case;
#include "cases.inc"

enum { RET = 1, FUEL, TIME, CRASH, TRAP };
enum { CALL = 1, TAIL };
enum { PLAIN, RESUME, INDIRECT };
#define BLOCKS 1025
#define MAXEV 400
#define DEPTH 8

typedef struct {
    int kind, depth;
    uint64_t target, ret, seh_fn, seh_rsp, hash, soft;
    uint64_t gpr[16];
    Xmm128 xmm[16];
    uint8_t flag[6];
} Ev;
typedef struct { int n, depth, pushes; Ev ev[MAXEV]; } Log;
typedef struct { uint64_t fn, rsp; sigjmp_buf *jb; } Push;

uint8_t *dt_arena;
long dt_fuel;
_Thread_local CPU64 *g_tls_cpu;

static uint8_t g_base[4][0x120000] __attribute__((aligned(16384)));
static uint8_t g_mem[2][4][0x120000] __attribute__((aligned(16384)));
static const uint8_t *g_from;
static Log g_log[2], *g_l;
static Push g_push[DEPTH];
static sigjmp_buf g_jb;
static volatile int g_on;
static uint64_t g_seed, g_case;
static const Case *g_c;
static int g_raise, g_raise2, g_diverge, g_how, g_clobber, g_verbose;
static uint64_t g_clock;

static uint64_t mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}
static uint64_t g_rs;
static uint64_t rnd(void) { return mix(g_rs++); }
static unsigned below(unsigned n) { return (unsigned)((rnd() >> 20) % n); }
static int percent(unsigned p) { return below(100) < p; }

static uint64_t pointer(void) { uint64_t r = rnd(); return 0x7100000000ULL | (r & (r >> 63 ? 0xFFFF0 : 0xFFFF8)); }
static float single(void) {
    static const float v[] = { 0, 1, -1, 0.5f, 2, -0.0f, 1e30f, 1e-30f, 255, 3.14159f };
    unsigned k = below(40);
    if (k < 10) return v[k];
    if (k == 10) return INFINITY;
    if (k == 11) return NAN;
    return (float)((int)below(200001) - 100000) / 512.0f;
}
static uint64_t bits_d(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static uint64_t bits_ff(float a, float b) { uint32_t u[2]; memcpy(u, &a, 4); memcpy(u + 1, &b, 4); return u[0] | (uint64_t)u[1] << 32; }

static uint64_t integer(void) {
    unsigned k = below(100);
    if (k < 34) return pointer();
    if (k < 56) return below(65);
    if (k < 68) return 0;
    if (k < 73) return 1;
    if (k < 79) return (uint64_t)-(int64_t)(1 + below(32));
    if (k < 84) return (uint32_t)-(int32_t)(1 + below(32));
    if (k < 92) return (uint32_t)rnd();
    if (k < 95) return bits_ff(single(), single());
    return rnd();
}
static void vector(Xmm128 *x) {
    unsigned k = below(20);
    if (k < 9) { x->q[0] = bits_ff(single(), single()); x->q[1] = bits_ff(single(), single()); }
    else if (k < 12) { x->q[0] = bits_ff(single(), 0); x->q[1] = 0; }
    else if (k < 14) { x->q[0] = bits_d(single()); x->q[1] = bits_d(single()); }
    else if (k < 15) { x->q[0] = x->q[1] = 0; }
    else if (k < 16) { x->q[0] = x->q[1] = ~0ULL; }
    else if (k < 18) { x->q[0] = integer(); x->q[1] = integer(); }
    else { x->q[0] = rnd(); x->q[1] = rnd(); }
}
static void flags(CPU64 *c) {
    uint64_t r = rnd() >> 13;
    c->cf = r & 1; c->zf = r >> 1 & 1; c->sf = r >> 2 & 1; c->of = r >> 3 & 1; c->pf = r >> 4 & 1; c->af = r >> 5 & 1;
}
static void all_registers(CPU64 *c) {
    uint64_t *g = &c->rax;
    for (int i = 0; i < 16; i++) g[i] = i && percent(8) ? g[below(i)] : integer();
    for (int i = 0; i < 16; i++) vector(&c->xmm[i]);
    c->rsp = 0x7100000000ULL | (0x80000 + (rnd() & 0x1FFF0) + 8);
    flags(c);
}

static void fill(int kind, uint8_t *to) {
    uint64_t *q = (uint64_t *)to;
    for (int i = 0; i < 0x110000 / 8; i++) {
        unsigned k = below(100);
        if (kind == 1 && k < 75) q[i] = 0;
        else if (kind == 2 && k < 70) q[i] = pointer();
        else if (kind == 3 && k < 60) q[i] = bits_ff(single(), single());
        else if (kind == 3 && k < 80) q[i] = below(16) | (uint64_t)below(16) << 32;
        else q[i] = integer();
    }
}

/* Two floats, with every NaN made the same. */
static uint64_t no_payload(uint64_t v) {
    uint32_t a = (uint32_t)v, b = (uint32_t)(v >> 32);
    if ((a & 0x7FFFFFFFU) > 0x7F800000U) a = 0x7FC00000U;
    if ((b & 0x7FFFFFFFU) > 0x7F800000U) b = 0x7FC00000U;
    return a | (uint64_t)b << 32;
}
static int nan_d(uint64_t v) { return (v & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL; }
static int differ(const void *a, const void *b, size_t n) {     /* 0 no, 1 only in NaNs, 2 yes */
    int worst = 0;
    for (size_t i = 0; i < n; i += 8) {
        uint64_t x, y;
        memcpy(&x, (const char *)a + i, 8); memcpy(&y, (const char *)b + i, 8);
        if (x == y) continue;
        if (no_payload(x) != no_payload(y) && !(nan_d(x) && nan_d(y))) return 2;
        worst = 1;
    }
    return worst;
}
static void hash_memory(Ev *e) {
    e->hash = e->soft = 0;
    for (int b = 0; b < BLOCKS; b++) {
        const uint8_t *p = dt_arena + b * 1024;
        if (!dt_arena[0x110000 + b] || !memcmp(p, g_from + b * 1024, 1024)) continue;
        uint64_t h = b, s = b;
        for (int i = 0; i < 128; i++) {
            uint64_t v; memcpy(&v, p + i * 8, 8);
            h = (h ^ v) * 0x9FB21C651E98DF25ULL; h ^= h >> 32;
            s = (s ^ no_payload(v)) * 0x9FB21C651E98DF25ULL; s ^= s >> 32;
        }
        e->hash += mix(h); e->soft += mix(s);
    }
}

static __attribute__((noreturn)) void leave(int why) { siglongjmp(g_jb, why); }
void dt_out(void) { leave(FUEL); }
void dt_abort(void) { leave(TRAP); }
uint64_t dt_clock(void) { return g_clock += 1000; }
void dt_random(void *p, size_t n) { for (size_t i = 0; i < n; i++) ((uint8_t *)p)[i] = (uint8_t)(dt_clock() * 0x9E3779B9U >> 24); }
static void on_signal(int s) {
    if (g_on) leave(s == SIGVTALRM ? TIME : CRASH);
    if (s != SIGVTALRM) _exit(9);
}

static Ev *record(CPU64 *c, int kind, uint64_t target) {
    if (g_l->n == MAXEV) leave(FUEL);
    if ((dt_fuel -= 50) < 0) leave(FUEL);
    Ev *e = &g_l->ev[g_l->n];
    e->kind = kind; e->target = target; e->ret = 0;
    e->depth = g_l->depth;
    e->seh_fn = g_l->depth ? g_push[g_l->depth - 1].fn : 0;
    e->seh_rsp = g_l->depth ? g_push[g_l->depth - 1].rsp : 0;
    memcpy(e->gpr, &c->rax, sizeof e->gpr);
    memcpy(e->xmm, c->xmm, sizeof e->xmm);
    memcpy(e->flag, &c->cf, 6);
    hash_memory(e);
    g_rs = mix(g_case ^ ((uint64_t)(g_l->n + 1) << 32));
    g_l->n++;
    return e;
}
void rt_call(CPU64 *c, uint64_t target) {
    Ev *e = record(c, CALL, target);
    int i = g_l->n - 1;
    if ((i == g_raise || i == g_raise2) && g_l->depth) {
        all_registers(c);
        c->seh_resume_rip = percent(8) ? 0x7100000123ULL : g_c->seh[below(g_c->nseh)];
        siglongjmp(*g_push[g_l->depth - 1].jb, 1);
    }
    uint64_t rip = pop64(c);
    e->ret = rip;
    if (i == g_diverge || g_clobber) {
        uint64_t sp = c->rsp;
        all_registers(c);
        c->rsp = sp;
    } else {
        c->rax = integer(); c->rcx = integer(); c->rdx = integer();
        c->r8 = integer(); c->r9 = integer(); c->r10 = integer(); c->r11 = integer();
        for (int k = 0; k < 6; k++) vector(&c->xmm[k]);
        flags(c);
    }
    if (i == g_diverge) {
        switch (g_how) {
        case 0: rip += 1; break;                        /* the frame still owns control */
        case 1: rip = pointer(); c->rsp -= 16; break;
        case 2: c->halted = 1; break;
        case 3: c->halted = 1; rip += 1; break;
        default: rip += 1; c->rsp += 64; break;         /* an outer frame owns it */
        }
    }
    c->rip = rip;
}
void rt_tailcall(CPU64 *c, uint64_t target) {
    record(c, TAIL, target);
    all_registers(c);       /* the callee has run: writing older values back is an error */
    c->rip = pointer();
}
int rt_seh_push(uint64_t fn, uint64_t rsp, sigjmp_buf *jb) {
    if (g_l->depth == DEPTH) leave(CRASH);
    g_push[g_l->depth] = (Push){ fn, rsp, jb };
    return g_l->depth++;
}
void rt_seh_pop(int slot) { g_l->depth = slot; }
void rt_setjmp_save(uint64_t va, sigjmp_buf *jb, const CPU64 *c) {}
uint64_t rt_mono_list_size_address(uint64_t object) { return object + 0x18; }

static void set_timer(int ms) {
    struct itimerval t = { .it_value = { ms / 1000, ms % 1000 * 1000 } };
    setitimer(ITIMER_VIRTUAL, &t, NULL);
}
static int run(Fn f, CPU64 *c, int side, int base, long fuel, int ms) {
    dt_arena = g_mem[side][base];
    g_from = g_base[base];
    g_l = &g_log[side];
    g_l->n = g_l->depth = 0;
    dt_fuel = fuel;
    g_clock = 0;
    g_tls_cpu = c;
    __asm__ volatile("msr fpcr, %0" : : "r"(1ULL << 25));   /* default NaN: no payloads to disagree on */
    int why = sigsetjmp(g_jb, 0);
    if (!why) {
        g_on = 1;
        set_timer(ms);
        f(c);
        why = RET;
    }
    g_on = 0;
    set_timer(0);
    __asm__ volatile("msr fpcr, %0" : : "r"(0ULL));
    return why;
}
static void reset(int base) {
    for (int s = 0; s < 2; s++) {
        uint8_t *m = g_mem[s][base];
        for (int b = 0; b < BLOCKS; b++)
            if (m[0x110000 + b]) { memcpy(m + b * 1024, g_base[base] + b * 1024, 1024); m[0x110000 + b] = 0; }
    }
}

/* What differs, as text. */
static char g_text[4096];
static int g_len, g_nan;
static void say(const char *f, ...) {
    va_list a; va_start(a, f);
    if (g_len < (int)sizeof g_text - 200) g_len += vsnprintf(g_text + g_len, 200, f, a);
    va_end(a);
}
static const char *const GPR[16] = { "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
static const char *const FLAG[6] = { "cf", "zf", "sf", "of", "pf", "af" };
static void number(const char *name, uint64_t a, uint64_t b) {
    if (a == b) return;
    if (g_verbose) say(" %s(%llx/%llx)", name, a, b); else say(" %s", name);
}
static void wide(const char *name, int i, const Xmm128 *a, const Xmm128 *b) {
    int d = differ(a, b, 16);
    if (d == 1) {
        g_nan = 1;
        if (g_verbose) printf("N %s%d(%llx:%llx/%llx:%llx)\n", name, i, a->q[1], a->q[0], b->q[1], b->q[0]);
    }
    if (d < 2) return;
    say(" %s%d", name, i);
    if (g_verbose) say("(%llx:%llx/%llx:%llx)", a->q[1], a->q[0], b->q[1], b->q[0]);
}
static int compare_events(int partly) {
    const Log *a = &g_log[0], *b = &g_log[1];
    int n = a->n < b->n ? a->n : b->n;
    for (int i = 0; i < n; i++) {
        const Ev *x = &a->ev[i], *y = &b->ev[i];
        int before = g_len;
        say("%s %d:", x->kind == CALL ? "call" : "tail call", i);
        int start = g_len;
        if (x->kind != y->kind) say(" kind");
        number("target", x->target, y->target);
        for (int k = 0; k < 16; k++) number(GPR[k], x->gpr[k], y->gpr[k]);
        for (int k = 0; k < 16; k++) wide("xmm", k, &x->xmm[k], &y->xmm[k]);
        if (x->kind == TAIL) for (int k = 0; k < 6; k++) number(FLAG[k], x->flag[k], y->flag[k]);
        if (x->hash != y->hash) { if (x->soft != y->soft) say(" memory"); else g_nan = 1; }
        if (x->kind != TAIL) {  /* a tail transfer happens after the function has left: see the count at exit */
            number("exception-frames", x->depth, y->depth);
            number("exception-frame's-function", x->seh_fn, y->seh_fn);
            number("exception-frame's-rsp", x->seh_rsp, y->seh_rsp);
        }
        if (!partly || i < n - 1) number("return-address", x->ret, y->ret);    /* the last call was cut short */
        if (g_len > start) return 1;
        g_len = before; g_text[g_len] = 0;
    }
    if (!partly && a->n != b->n) { say("exit: %d calls became %d", a->n, b->n); return 1; }
    return 0;
}
static int compare_memory(int base) {
    int bad = 0;
    for (int b = 0; b < BLOCKS; b++) {
        const uint8_t *x = g_mem[0][base], *y = g_mem[1][base];
        if (!x[0x110000 + b] && !y[0x110000 + b]) continue;
        int d = differ(x + b * 1024, y + b * 1024, 1024);
        if (d == 1) g_nan = 1;
        if (d == 2) bad = 1;
    }
    return bad;
}
static int g_flags;
static int compare_exit(const CPU64 *a, const CPU64 *b, int base) {
    say("exit:");
    int start = g_len;
    for (int k = 0; k < 16; k++) number(GPR[k], (&a->rax)[k], (&b->rax)[k]);
    number("rip", a->rip, b->rip);
    for (int k = 0; k < 32; k++) wide("xmm", k, &a->xmm[k], &b->xmm[k]);
    for (int k = 0; k < 32; k++) wide("ymm_hi", k, &a->ymm_hi[k], &b->ymm_hi[k]);
    for (int k = 0; k < 32; k++) { wide("zmm_hi2_", k, &a->zmm_hi2[k], &b->zmm_hi2[k]); wide("zmm_hi3_", k, &a->zmm_hi3[k], &b->zmm_hi3[k]); }
    if (memcmp(a->kreg, b->kreg, sizeof a->kreg)) say(" kreg");
    if (memcmp(a->mm, b->mm, sizeof a->mm)) say(" mm");
    if (differ(a->fpu, b->fpu, sizeof a->fpu) == 2 || a->fpu_top != b->fpu_top || a->fpu_sw != b->fpu_sw || a->fpu_cw != b->fpu_cw) say(" fpu");
    number("mxcsr", a->mxcsr, b->mxcsr);
    number("df", a->df, b->df);
    number("fs_base", a->fs_base, b->fs_base); number("gs_base", a->gs_base, b->gs_base);
    number("halted", a->halted, b->halted);
    number("resume_at", a->resume_at, b->resume_at);
    number("entry_rip", a->entry_rip, b->entry_rip);
    number("seh_resume_rip", a->seh_resume_rip, b->seh_resume_rip);
    if (compare_memory(base)) say(" memory");
    number("exception-frames", g_log[0].depth, g_log[1].depth);
    int n = g_log[0].n;
    if (!(n && g_log[0].ev[n - 1].kind == TAIL) && memcmp(&a->cf, &b->cf, 6)) g_flags = 1;
    return g_len > start;
}

/* Shared with the parent, so that a dead child costs one state only. */
typedef struct { int k, phase, deaths, same, fuel, time, crash, trap, bad, flags, nan, passed; uint8_t seen[1 << 16]; } Tally;
static Tally *g_t;

static int state_count(const Case *c, int n) {
    int more = (c->nsite < 150 ? c->nsite : 150) + (c->nind < 50 ? c->nind : 50);
    return n + more;
}
static void visited(uint64_t ret) {
    for (int i = 0; i < g_c->nsite && i < 1 << 16; i++) if (g_c->site[i] == ret) g_t->seen[i] = 1;
}
static void one_state(int index, int k, int states, long fuel) {
    const Case *c = g_c;
    static CPU64 init, s[2];
    g_case = mix(mix(g_seed) ^ c->addr * 0x9E3779B97F4A7C15ULL ^ (uint64_t)k << 40);
    g_rs = g_case;
    int base = below(4);
    memset(&init, 0, sizeof init);
    for (int i = 0; i < 32; i++) { vector(&init.xmm[i]); vector(&init.ymm_hi[i]); vector(&init.zmm_hi2[i]); vector(&init.zmm_hi3[i]); }
    all_registers(&init);
    for (int i = 0; i < 8; i++) { init.kreg[i] = integer(); init.mm[i] = integer(); init.fpu[i] = single(); }
    init.fpu_top = below(8);
    init.fpu_cw = 0x37F; init.mxcsr = 0x1F80;
    init.fs_base = pointer(); init.gs_base = pointer();
    init.rip = c->addr;

    /* The way in: half the states from the top, the others wherever this function allows. */
    int mode = PLAIN, turn = k / 2;
    if (k >= states) mode = k - states < (c->nsite < 150 ? c->nsite : 150) ? RESUME : INDIRECT;
    else if (k & 1) {
        if (c->nsite && c->nind) mode = turn & 1 ? RESUME : INDIRECT;
        else mode = c->nsite ? RESUME : c->nind ? INDIRECT : PLAIN;
    }
    int first = (int)(mix(g_seed ^ c->addr) % 100003);
    if (mode == RESUME) init.resume_at = init.rip = c->site[(first + (k >= states ? k - states : turn + 7919)) % c->nsite];
    if (mode == INDIRECT) init.entry_rip = init.rip = c->ind[(first + k * 31) % c->nind];
    if (k == 1) { mode = RESUME; init.entry_rip = 0; init.resume_at = 0x7100000123ULL; }     /* no such site */
    if (k == 3 && c->nind) { mode = INDIRECT; init.resume_at = 0; init.entry_rip = 0x7100000123ULL; }
    g_raise = c->nseh && percent(45) ? (int)below(1 + below(4)) : -1;
    g_raise2 = g_raise >= 0 && percent(30) ? g_raise + 1 + (int)below(3) : -1;
    g_diverge = percent(30) ? (int)below(1 + below(6)) : -1;
    g_how = below(6);

    s[0] = s[1] = init;
    static const char *const MODE[] = { "from the top", "at a return site", "at a jump table case" };
    int why[2] = { 0, 0 };
    g_t->phase = 0;
    why[0] = run(c->old, &s[0], 0, base, fuel, 40);
    if (why[0] != TIME) {
        g_t->phase = 1;
        why[1] = run(c->new, &s[1], 1, base, fuel * 2, g_t->bad < 3 ? 400 : 40);
    }
    g_t->phase = 2;
    if (mode == RESUME) visited(init.resume_at);
    for (int i = 0; i < g_log[0].n; i++) if (g_log[0].ev[i].kind == CALL) visited(g_log[0].ev[i].ret);

    g_len = g_nan = g_flags = 0; g_text[0] = 0;
    static const char *const WHY[] = { "", "returned", "used up its memory accesses", "did not end", "crashed", "hit a trap" };
    int bad = 0;
    if (why[0] == TIME) g_t->time++;
    else if (why[0] == FUEL) {              /* the calls made so far must still agree */
        bad = compare_events(1);
        if (!bad) g_t->fuel++;
    } else if (why[0] != why[1]) {
        bad = compare_events(1);
        if (!bad) { bad = 1; say("exit: the old one %s, the new one %s", WHY[why[0]], WHY[why[1]]); }
    } else if (why[0] == CRASH) {
        bad = compare_events(0);
        if (!bad) g_t->crash++;
    } else if (why[0] == TRAP) {
        bad = compare_events(0);
        if (!bad && compare_memory(base)) { bad = 1; say("trap: memory"); }
        if (!bad) g_t->trap++;
    } else {
        bad = compare_events(0) || compare_exit(&s[0], &s[1], base);
        if (!bad) g_t->same++;
        if (!bad && g_flags) g_t->flags++;
    }
    if (!bad && g_nan) g_t->nan++;
    if (bad && (g_t->bad++ < 3 || g_verbose)) {
        printf("D %d %d entered %s%s; %s\n", index, k, MODE[mode],
               g_raise >= 0 && g_raise < g_log[0].n ? ", exception" : "", g_text);
        fflush(stdout);
    }
    reset(base);
}

int main(int argc, char **argv) {
    g_seed = strtoull(argv[1], NULL, 10);
    int states = atoi(argv[2]), only = atoi(argv[3]), part = atoi(argv[4]), parts = atoi(argv[5]);
    g_verbose = atoi(argv[6]); g_clobber = atoi(argv[7]);
    long fuel = atol(argv[8]);
    for (int i = 0; i < 4; i++) {
        g_rs = mix(g_seed) + ((uint64_t)i << 50);
        fill(i, g_base[i]);
        memcpy(g_mem[0][i], g_base[i], sizeof g_base[i]);
        memcpy(g_mem[1][i], g_base[i], sizeof g_base[i]);
    }
    g_t = mmap(NULL, sizeof *g_t, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    for (int i = part; i < CASES; i += parts) {
        g_c = &g_cases[i];
        memset(g_t, 0, sizeof *g_t);
        int n = state_count(g_c, states);
        if (only >= 0) { g_t->k = only; n = only + 1; }
        while (g_t->k < n) {
            fflush(stdout);
            pid_t child = fork();
            if (child < 0) { perror("fork"); return 2; }
            if (!child) {
                struct rlimit lim = { 60, 60 };
                setrlimit(RLIMIT_CPU, &lim);
                struct sigaction sa = { .sa_handler = on_signal, .sa_flags = SA_NODEFER };
                int sig[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGVTALRM };
                for (int j = 0; j < 7; j++) sigaction(sig[j], &sa, NULL);
                for (; g_t->k < n; g_t->k++) one_state(i, g_t->k, states, fuel);
                fflush(stdout);
                _exit(0);
            }
            int st;
            waitpid(child, &st, 0);
            if (g_t->k < n) {
                if (g_t->phase == 1) { g_t->bad++; printf("D %d %d entered somewhere; exit: the new one ended the process\n", i, g_t->k); }
                else g_t->crash++;
                g_t->k++;
                if (++g_t->deaths == 5) { g_t->crash += n - g_t->k; break; }
            }
        }
        for (int j = 0; j < g_c->nsite && j < 1 << 16; j++) g_t->passed += g_t->seen[j];
        printf("F %d %d %d %d %d %d %d %d %d %d %d\n", i, g_t->same, g_t->fuel, g_t->time, g_t->crash, g_t->trap,
               g_t->bad, g_t->flags, g_t->nan, g_c->nsite, g_t->passed);
    }
    return 0;
}
'''


def substitute(text, old, new):
    if text.count(old) != 1:
        raise SystemExit(f'the runtime headers have changed: {old.splitlines()[0]!r} is not there once')
    return text.replace(old, new)


def private_headers(out):
    """The headers as recomp/build.py makes them, with guest memory redirected."""
    made = shards.prepare_headers(config.UPSTREAM, out)
    runtime.flags(made / 'cpu64.h')
    cpu = (made / 'cpu64.h').read_text()
    cpu = substitute(cpu, '#define RT_ADDR(a) ((uintptr_t)(a))\n#define RT_PTR(a)  ((void *)(uintptr_t)(a))\n', MEMORY)
    (out / 'cpu64.h').write_text(cpu)
    rt = (made / 'runtime64.h').read_text()
    (out / 'runtime64.h').write_text(substitute(rt, '#include "cpu64.h"\n', TRAPS + '#include "cpu64.h"\n'))


def split(text):
    """A shard's prologue, and each function's text."""
    marks = list(FUNCTION.finditer(text))
    bodies = {}
    for m, following in zip(marks, marks[1:] + [None]):
        part = text[m.start():following.start() if following else len(text)]
        bodies[m[1].decode()] = part[:part.rindex(b'\n}') + 2] + b'\n'
    return text[:marks[0].start()] if marks else text, bodies


def entries(body):
    """The addresses a function can be entered at, as the hexadecimal text in its code."""
    caught = CAUGHT.search(body)
    at = body.rfind(b'\nL_ind_dispatch:')
    find = lambda part, label: re.findall(rb'case (0x[0-9a-f]+ULL): goto ' + label + rb'_', part)
    return (find(body, b'R'), find(body[at:], b'L') if at >= 0 and b'c->entry_rip != 0' in body else [],
            find(caught[0], b'L') if caught else [])


class Unit:
    """Functions of one shard, compiled together: the old text and the new text."""
    def __init__(self, tag, names, old, new, source):
        self.tag, self.names, self.old, self.new = tag, names, old, new
        self.entries = {n: entries(source[n]) for n in names}
        self.error = None

    def compile(self, out):
        for side, text in (('old', self.old), ('new', self.new)):
            prefix = f' {self.tag}{side}_fn_'.encode()
            text = FUNCTION.sub(lambda m: m[0].replace(b' fn_', prefix), text).replace(CLOCK, b'_t = dt_clock();')
            c = out / f'{self.tag}{side}.c'
            c.write_bytes(text)
            r = subprocess.run(['clang', *CFLAGS, '-I', out, '-c', c, '-o', c.with_suffix('.o')], capture_output=True, text=True)
            if r.returncode:
                first = next((l for l in r.stderr.splitlines() if 'error:' in l), 'the compiler failed')
                self.error = f'the {side} version does not compile: {first.split("error:")[-1].strip()[:120]}'
                return


def before(head, bodies):
    """These functions as they were built before regs.py: what the new version must match."""
    return shards.rewrite(head + b'\n'.join(bodies))[0]


def share(total, parts):
    return [total // parts + (i < total % parts) for i in range(parts)]


def find_functions(paths, names):
    """Shards hold rising addresses, so the first function of each tells where to look."""
    first = []
    for p in paths:
        with p.open('rb') as f:
            m = FUNCTION.search(f.read(1 << 16))
        first.append(int(m[1][3:], 16) if m else -1)
    order = sorted(range(len(paths)), key=first.__getitem__)
    starts = [first[i] for i in order]
    where = collections.defaultdict(list)
    for n in names:
        i = bisect.bisect_right(starts, int(n[3:], 16)) - 1
        where[paths[order[max(i, 0)]]].append(n)
    return where


# ---- deliberate mistakes, for --selfcheck ----

def every(pattern, new):
    return lambda body: re.subn(pattern, new, body)


def in_caught(body):
    m = CAUGHT.search(body)
    if not m:
        return body, 0
    part, n = re.subn(rb'(case 0x[0-9a-f]+ULL: )goto (L_\w+);', rb'\1{ c->rdi ^= 1; goto \2; }', m[0])
    return body[:m.start()] + part + body[m.end():], n


def most_used(pattern, new):
    """Break one register's copies everywhere in the function: the register copied most."""
    def change(body):
        found = collections.Counter(m[1] for m in re.finditer(pattern, body))
        if not found:
            return body, 0
        reg = found.most_common(1)[0][0]
        return re.sub(pattern, lambda m: m.expand(new) if m[1] == reg else m[0], body), found[reg]
    return change


END = rb'(?=c->rip = pop64\(c\);)'
MISTAKES = {
    'a register changed at return': every(END, b'c->rbx ^= 8; '),
    'an xmm register changed at return': every(END, b'c->xmm[7].d[3] ^= 1; '),
    'a stale argument at a call': every(rb'(?<= )rt_call\(c, ', b'c->rdx += 1; rt_call(c, '),
    'a result lost after a call': every(rb'(?<= )rt_call\((c, [^;]*)\);', rb'{ uint64_t _k = c->rax; rt_call(\1); c->rax = _k; }'),
    'a flag changed at a tail call': every(rb'(?<= )rt_tailcall\(c, ', b'c->zf ^= 1; rt_tailcall(c, '),
    'a register written back after a tail call': every(rb'(?<= )rt_tailcall\(([^;]*)\);', rb'{ uint64_t _k = c->rbx; rt_tailcall(\1); c->rbx = _k; }'),
    'stores that never happen': every(rb'\bWS?64\(', b'(void)('),
    'a register changed at a return site': every(rb'(case 0x[0-9a-f]+ULL: )goto (R_\w+);', rb'\1{ c->rsi ^= 1; goto \2; }'),
    'a register changed at an exception': in_caught,
    'a register changed at a jump table entry': every(rb'_ind_target = c->entry_rip;', b'_ind_target = c->entry_rip; c->rdi ^= 1;'),
    'continuing in a frame that is gone': every(rb'rt_diverged\(c, resume_sp\)', b'rt_diverged(c, resume_sp + 4096)'),
    'halted ignored after a call': every(rb'c->halted \|\| ', b''),
    'an exception frame left behind': every(rb'rt_seh_pop\(_seh_slot\);', b';'),
    'a crash': every(END, b'*(volatile int *)8 = 0; '),
    'an endless loop': every(END, b'for (;;) __asm__ volatile(""); '),
    'the process ending': every(END, b'{ extern void _exit(int); _exit(0); } '),
}
# These need the rewritten code, and are compared with the rewritten code.
REWRITTEN = {
    'a register not stored before a call or exit': most_used(rb'\bc->(\w+|xmm\[\d+\]) = L\.\1; ', b''),
    'a register not loaded again': most_used(rb'\bL\.(\w+|xmm\[\d+\]) = c->\1; ', rb'L.\1 = c->\1; ((uint8_t *)&L.\1)[0] ^= 1; '),
}


def selfcheck_units(paths, rng, transform, each=6):
    units, planned = [], {}
    wanted = {k: each for k in MISTAKES}
    if transform:
        wanted.update({k: 2 * each for k in REWRITTEN})
    for i, path in enumerate(paths):
        head, bodies = split(path.read_bytes())
        names = sorted(n for n in bodies if len(bodies[n]) < 40000)
        rng.shuffle(names)
        names = names[:400]
        head, bodies = split(before(head, [bodies[n] for n in names]))
        used, broken, again = {}, {}, {}
        for name in names:
            for kind in rng.sample(list(wanted), len(wanted)):
                if not wanted[kind]:
                    continue
                if kind in MISTAKES:
                    new, n = MISTAKES[kind](bodies[name])
                    if not n:
                        continue
                    broken[name] = new
                    planned[f's{i}', name] = kind
                else:
                    if sum(k == kind for (t, _), k in planned.items() if t == f'r{i}') >= 3:
                        continue
                    again[name] = kind
                    planned[f'r{i}', name] = kind
                wanted[kind] -= 1
                used[name] = 1
                break
            if len(used) >= 25:
                break
        controls = [n for n in names if n not in used][:4]
        for n in controls:
            planned[f's{i}', n] = None
        chosen = [n for n in names if n in broken or n in controls]
        if chosen:
            units.append(Unit(f's{i}', chosen, head + b'\n'.join(bodies[n] for n in chosen),
                              head + b'\n'.join(broken.get(n, bodies[n]) for n in chosen), bodies))
        if again:
            old = transform(head + b'\n'.join(bodies[n] for n in again))
            new = old
            for n, kind in list(again.items()):
                part = split(new)[1][n]
                changed, count = REWRITTEN[kind](part)
                if count:
                    new = new.replace(part, changed, 1)
                else:
                    del again[n], planned[f'r{i}', n]
                    wanted[kind] += 1
            if again:
                units.append(Unit(f'r{i}', list(again), old, new, bodies))
        if not any(wanted.values()):
            break
    return units, planned


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--count', type=int, default=400, help='how many functions (400)')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--functions', help='these functions only: fn_a,fn_b')
    ap.add_argument('--shard', help='only from this shard: NNNN')
    ap.add_argument('--states', type=int, default=50, help='states for each function, and one more for each return site (50)')
    ap.add_argument('--state', type=int, default=-1, help='run this state only')
    ap.add_argument('--fuel', type=int, default=30000, help='memory accesses before a run is given up (30000)')
    ap.add_argument('--max-size', type=int, default=200000, help='skip functions with more C text than this (200000)')
    ap.add_argument('--clobber-all', action='store_true', help='calls change every register except rsp')
    ap.add_argument('--identity', action='store_true', help='compare the old code with itself')
    ap.add_argument('--selfcheck', action='store_true', help='break functions on purpose and expect to see it')
    ap.add_argument('--verbose', action='store_true', help='print values, and every differing state')
    ap.add_argument('--keep', action='store_true', help='keep the generated files')
    a = ap.parse_args()
    began = time.time()
    os.nice(5)

    transform = None
    stats = {}
    if not a.identity:
        try:
            import regs
            transform = lambda text: regs.cache_registers(text, stats)
        except ModuleNotFoundError as e:
            if e.name != 'regs':
                raise
    if a.identity or not transform:
        print('comparing the old code with ITSELF: ' + ('--identity' if a.identity else 'recomp/regs.py does not exist'))

    work = config.path('RSPLUS_WORK')
    source = config.path('RSPLUS_WORK') / 'code'
    paths = [p.with_suffix('.c') for p in shards.text_shards(source)]
    if a.shard:
        paths = [p for p in paths if p.stem == 'part' + a.shard.zfill(4)]
    if not paths:
        raise SystemExit('no such shard' if a.shard else f'no lifted shards in {source}')
    rng = random.Random(a.seed)
    (work / 'difftest').mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='run-', dir=work / 'difftest'))
    failures, too_big, planned = [], [], {}
    try:
        private_headers(out)
        pool = concurrent.futures.ThreadPoolExecutor(JOBS)
        if a.selfcheck:
            units, planned = selfcheck_units(rng.sample(paths, min(len(paths), 16)), rng, transform)
            list(pool.map(lambda u: u.compile(out), units))
        else:
            if a.functions:
                names = [n if n.startswith('fn_') else 'fn_' + n for n in a.functions.split(',') if n]
                plan = [(p, n) for p, n in find_functions(paths, names).items()]
            else:
                files = min(len(paths), max(1, min(a.count, 8), a.count // 10))
                plan = list(zip(rng.sample(paths, files), share(a.count, files)))
            seeds = [rng.random() for _ in plan]

            def one(i):
                path, what = plan[i]
                head, bodies = split(path.read_bytes())
                if isinstance(what, int):
                    names = sorted(n for n in bodies if len(bodies[n]) <= a.max_size)
                    too_big.extend(n for n in bodies if len(bodies[n]) > a.max_size)
                    names = random.Random(seeds[i]).sample(names, min(what, len(names)))
                else:
                    names = [n for n in what if n in bodies]
                    failures.extend(f'{n}: not found' for n in what if n not in bodies)
                if not names:
                    return None
                old = before(head, [bodies[n] for n in names])
                bodies = split(old)[1]
                try:
                    new = transform(old) if transform else old
                    unit = Unit(f'u{i}', names, old, new, bodies)
                    left = set(names) - set(split(new)[1])
                    if left:
                        unit.error = f'{len(left)} functions are missing from the new text'
                except Exception as e:  # noqa: BLE001 - someone else's module, any failure is a finding
                    unit = Unit(f'u{i}', names, old, old, bodies)
                    unit.error = f'cache_registers failed: {type(e).__name__}: {str(e)[:120]}'
                if not unit.error:
                    unit.compile(out)
                return unit
            units = [u for u in pool.map(one, range(len(plan))) if u]
        for u in units:
            if u.error:
                failures.append(f'{", ".join(u.names[:4])}{" ..." if len(u.names) > 4 else ""}: {u.error}')
        units = [u for u in units if not u.error]
        cases = [(u, n) for u in units for n in u.names]
        compiled = time.time()

        inc = []
        for i, (u, n) in enumerate(cases):
            inc.append(f'void {u.tag}old_{n}(CPU64 *); void {u.tag}new_{n}(CPU64 *);')
            for kind, values in zip(('site', 'ind', 'seh'), u.entries[n]):
                inc.append(f'static const uint64_t {kind}{i}[] = {{ {", ".join([v.decode() for v in values] or ["0"])} }};')
        inc.append(f'#define CASES {len(cases)}\nstatic const Case g_cases[] = {{')
        for i, (u, n) in enumerate(cases):
            r, d, s = u.entries[n]
            inc.append(f'{{ 0x{n[3:]}ULL, {u.tag}old_{n}, {u.tag}new_{n}, site{i}, ind{i}, seh{i}, {len(r)}, {len(d)}, {len(s)} }},')
        (out / 'cases.inc').write_text('\n'.join(inc + ['{0} };', '']))
        (out / 'harness.c').write_text(HARNESS)
        objects = [out / f'{u.tag}{side}.o' for u in units for side in ('old', 'new')]
        (out / 'objects').write_text('\n'.join(f'"{o}"' for o in objects))
        r = subprocess.run(['clang', *CFLAGS, '-I', out, '-o', out / 'harness', out / 'harness.c', f'@{out / "objects"}'],
                           capture_output=True, text=True)
        if r.returncode:
            raise SystemExit('the test program does not build: ' + r.stderr[:1500])
        arg = [out / 'harness', a.seed, a.states, a.state]
        rest = [int(a.verbose), int(a.clobber_all), a.fuel]
        running = [subprocess.Popen([*map(str, arg + [i, JOBS] + rest)], stdout=subprocess.PIPE, text=True) for i in range(JOBS)]
        lines = [l for text in pool.map(lambda p: p.communicate()[0], running) for l in text.splitlines()]
        if any(p.returncode for p in running):
            raise SystemExit('the test program failed')
    finally:
        if a.keep:
            print('files:', out)
        else:
            shutil.rmtree(out, ignore_errors=True)

    rows, details = {}, collections.defaultdict(list)
    for l in lines:
        if l.startswith('F '):
            i, *v = map(int, l.split()[1:])
            rows[i] = dict(zip(('same', 'fuel', 'time', 'crash', 'trap', 'bad', 'flags', 'nan', 'sites', 'passed'), v))
        elif l.startswith('D '):
            _, i, k, text = l.split(' ', 3)
            details[int(i)].append((int(k), text))
        elif l.startswith('N '):
            print('only NaN bits differ:', l[2:])
    if len(rows) != len(cases):
        raise SystemExit(f'only {len(rows)} of {len(cases)} functions gave a result')
    total = {k: sum(r[k] for r in rows.values()) for k in next(iter(rows.values()), {'same': 0})}

    if a.selfcheck:
        return report_selfcheck(cases, rows, details, planned, failures, transform, began)

    for i in sorted(details):
        for k, text in details[i]:
            print(f'DIFFERENT {cases[i][1]} seed {a.seed} state {k}, {text}')
    for f in failures:
        print('FAILED', f)
    if not rows:
        return 1
    bad = [i for i in rows if rows[i]['bad']]
    ran = [i for i in rows if rows[i]['same'] or rows[i]['trap'] or rows[i]['bad']]
    why = collections.Counter(max(('fuel', 'time', 'crash'), key=rows[i].get) for i in rows if i not in set(ran))
    text = {'fuel': 'used up their memory accesses', 'time': 'did not end', 'crash': 'crashed in both'}
    print(f'{len(ran)} of {len(rows)} functions compared, {len(rows) - len(ran)} skipped'
          + ''.join(f'; {n} {text[k]} in every state' for k, n in why.items()))
    print(f'states: {total["same"]} the same to the end, {total["trap"]} the same up to a trap instruction, {total["bad"]} different; '
          + 'skipped: ' + ', '.join(f'{total[k]} {text[k]}' for k in text))
    if total['sites']:
        print(f'return sites entered or returned to: {total["passed"]} of {total["sites"]}')
    if too_big:
        print(f'{len(too_big)} functions of these shards were never candidates: more than {a.max_size} bytes of C (--max-size)')
    if transform:
        print('regs.py:', ', '.join(f'{k} {v}' for k, v in stats.items() if isinstance(v, int)))
    flagged = [cases[i][1] for i in rows if rows[i]['flags']]
    if flagged:
        print(f'note: flags differ at a plain return in {len(flagged)} functions ({total["flags"]} states), as expected if they are dropped there: '
              + ', '.join(flagged[:3]) + (' ...' if len(flagged) > 3 else ''))
    nans = [cases[i][1] for i in rows if rows[i]['nan']]
    if nans:
        print(f'note: {len(nans)} functions differ only in bits that read as NaN, counted as equal; small negative '
              f'integers in memory look the same, so check these: {", ".join(nans[:8])}')
    print(f'{"DIFFERENT" if bad or failures else "ok"}: {len(bad)} functions differ, {len(failures)} failures; '
          f'{compiled - began:.0f} s to compile, {time.time() - began:.0f} s in all')
    return 1 if bad or failures else 0


def report_selfcheck(cases, rows, details, planned, failures, transform, began):
    seen, tried, false = collections.Counter(), collections.Counter(), []
    missed = collections.defaultdict(list)
    for i, (u, n) in enumerate(cases):
        kind = planned[u.tag, n]
        if kind is None:
            tried[None] += 1
            if rows[i]['bad']:
                false.append(n)
            continue
        tried[kind] += 1
        if rows[i]['bad']:
            seen[kind] += 1
        else:
            missed[kind].append(n)
    ok = not false and not failures
    for kind in [*MISTAKES, *(REWRITTEN if transform else [])]:
        good = tried[kind] and seen[kind] * 2 > tried[kind]
        ok = ok and bool(good)
        print(f'{"ok  " if good else "FAIL"} {kind}: seen in {seen[kind]} of {tried[kind]}'
              + (f'; not in {", ".join(missed[kind][:4])}' if missed[kind] else ''))
    print(f'{"FAIL" if false else "ok  "} left as they were: {tried[None] - len(false)} of {tried[None]} the same')
    for f in failures:
        print('FAILED', f)
    print(f'selfcheck {"passed" if ok else "FAILED"} in {time.time() - began:.0f} s'
          + (' (a mistake in code that no state reaches, or in a value nobody reads, is not seen)' if missed else ''))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
