"""Generate an iterative tail dispatcher for the pinned static Win64 build."""
from pathlib import Path

def generate(runtime: Path, destination: Path):
    src=(runtime/'runtime64.c').read_text()
    start='void rt_call(CPU64 *c, uint64_t target) {'
    end='void rt_tailcall(CPU64 *c, uint64_t target) {\n    rt_call(c, target);\n}'
    assert src.count(start)==src.count(end)==1
    # A generated tail site immediately returns. Hold its target until the
    # current lifted frame has unwound. Normal nested calls retain their frame.
    src=src.replace(start,'''static _Thread_local CPU64 *pending_cpu;
static _Thread_local uint64_t pending_target;
static void dispatch_one(CPU64 *c, uint64_t target) {''').replace(end,'''void rt_tailcall(CPU64 *c, uint64_t target) {
    if (pending_cpu) abort();
    pending_target = target;
    pending_cpu = c;
}

void rt_call(CPU64 *c, uint64_t target) {
    for (;;) {
        dispatch_one(c, target);
        if (!pending_cpu) return;
        if (pending_cpu != c) abort();
        pending_cpu = NULL;
        if (c->halted) return;
        // A span default cannot resolve itself by dispatching the same
        // unsupported entry again. Preserve the runtime's failure behavior.
        if (pending_target == target && !rt_has_dispatch(target)) {
            if (rt_dyn_exec64(c, target)) { target = c->rip; continue; }
            fprintf(stderr, "Unresolved span entry 0x%llx\\n",(unsigned long long)target);
            abort();
        }
        target = pending_target;
    }
}''')
    # Resolution is immutable after rt_init. Cache only successful lookups
    # and keep the original shortest-span selection on every cold miss.
    src=src.replace('    const IndSpan *best = NULL;', '''    typedef struct { uint64_t key; const IndSpan *hit; } SpanCache;
    static _Thread_local SpanCache cached[8192];
    SpanCache *slot=&cached[(target ^ (target>>13)) & 8191];
    const IndSpan *best=slot->key==target ? slot->hit : NULL;''')
    src=src.replace('    for (size_t i = 0; i < g_ind_span_count; i++) {',
                    '    if (!best) for (size_t i = 0; i < g_ind_span_count; i++) {')
    src=src.replace('    uint64_t prev_guard = tls_miss_guard;', '''    slot->key=target;
    slot->hit=best;
    uint64_t prev_guard = tls_miss_guard;''')
    src=src.replace('        dispatch_one(c, target);',r'''        static _Thread_local uint64_t visits;
        if (g_trace && (++visits & 0x3fffff)==0)
            fprintf(stderr,"[progress] visits=%llu target=%llx rsp=%llx r9=%llx\n",
                (unsigned long long)visits,(unsigned long long)target,
                (unsigned long long)c->rsp,(unsigned long long)c->r9);
        dispatch_one(c, target);''')
    src=src.replace('    rt_call(c, target);\n    uint64_t ret = c->rax;',r'''    if (g_trace) fprintf(stderr,"[invoke] begin %llx\n",(unsigned long long)target);
    rt_call(c, target);
    if (g_trace) fprintf(stderr,"[invoke] returned %llx\n",(unsigned long long)target);
    uint64_t ret = c->rax;''')
    # PE prep uses an eight-byte guest address per import. Expose those
    # guest dispatch addresses as data, never native function pointers.
    anchor='    disp_init(g_rt_func_count + g_rt_import_count + 16384);'
    assert src.count(anchor)==1
    src=src.replace(anchor,'''    if (g_rt_is_win64 && g_rt_import_count) {
        const uint64_t base=0x7070000000ULL;
        const size_t page=(size_t)getpagesize();
        size_t bytes=0;
        for (size_t i=0;i<g_rt_import_count;i++) {
            uint64_t a=g_rt_imports[i].addr;
            if (a<base || a>=RT_DYN_THUNK_BASE || (a-base)%8) abort();
            if (bytes<a-base+8) bytes=a-base+8;
        }
        bytes=(bytes+page-1)&~(page-1);
        uint64_t *slots=map_exact_rw(base,bytes,"PE import slots");
        for (size_t i=0;i<g_rt_import_count;i++) {
            uint64_t a=g_rt_imports[i].addr;
            slots[(a-base)/8]=a;
        }
        if (mprotect(slots,bytes,PROT_READ)) abort();
    }
''' + anchor)
    shim='        s->shim(c, s->userdata);'
    assert src.count(shim)==1
    src=src.replace(shim,shim+r"""
        if (g_trace && !c->halted)
            fprintf(stderr,"[shim-result] %s rax=0x%llx\n",
                    s->name ? s->name : "?", (unsigned long long)c->rax);""")
    destination.write_text(src)


def window_station(runtime: Path, destination: Path):
    """Model the sandbox's non-inherited station without display surfaces."""
    src=(runtime/'win32_ucrt.c').read_text()
    old='REG("GetUserObjectInformationW", w_u_ret0)'
    anchor='static void w_u_ret0('
    assert src.count(anchor)==src.count(old)==1
    src=src.replace(old,'REG("GetUserObjectInformationW", station_info)')
    src=src.replace(anchor,r"""
extern void win32_set_last_error(uint32_t);
static void station_info(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = 0;
    // GetProcessWindowStation returns handle 1 in this runtime.
    if (c->rcx != 1) { win32_set_last_error(6); return; }
    if ((uint32_t)c->rdx != 1) { win32_set_last_error(87); return; }
    const uint32_t flags[3] = {0, 0, 0}; // UOI_FLAGS, no WSF_VISIBLE
    const uint32_t size = sizeof flags;
    uintptr_t needed = win64_arg_i(c, 4);
    if (needed) memcpy((void *)needed, &size, sizeof size);
    if ((uint32_t)c->r9 < size) { win32_set_last_error(122); return; }
    if (!c->r8) { win32_set_last_error(87); return; }
    memcpy((void *)(uintptr_t)c->r8, flags, size);
    c->rax = 1;
}

""" + anchor)
    destination.write_text(src)


def module_api(runtime: Path, destination: Path):
    """Reject NULL releases. Other modules remain pinned by the static runtime."""
    src=(runtime/'win32_64.c').read_text()
    old='static void w_FreeLibrary(CPU64 *c, void *ud)  { (void)ud; c->rax = 1; }'
    assert src.count(old)==1
    destination.write_text(src.replace(old, """static void w_FreeLibrary(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rcx) {
        win32_set_last_error(6); // ERROR_INVALID_HANDLE
        c->rax = 0;
        return;
    }
    c->rax = 1;
}"""))
