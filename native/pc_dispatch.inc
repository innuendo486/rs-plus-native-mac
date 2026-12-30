/* Included at the end of the generated runtime64.c, which owns the dispatch table.

   Three kinds of address have no lifted function:
     - an import stub: replaced by a native shim that adjusts the stack the way the
       stub would and calls the API implementation;
     - an address inside the protector's sections: a few are replaced or skipped, any other
       is logged and answers 0;
     - an address based on the image's Windows load address: the same byte, aliased.
*/
#include "pc_native.h"
#include <mach/mach_vm.h>
#include <mach-o/dyld.h>
#include <strings.h>
#include <sys/param.h>
#include <mach/mach_error.h>

int pc_trace;

/* ---- Recent API calls, per thread ---- */
#define RING 48
typedef struct { const char *name; uint64_t caller, a[4], rax; int done; uint64_t start; } RingCall;
static _Thread_local RingCall ring[RING];
static _Thread_local unsigned ring_at;
void pc_ring_add(const char *name, uint64_t caller, const CPU64 *c) {
    RingCall *r = &ring[ring_at++ % RING];
    *r = (RingCall){ name, caller, { c->rcx, c->rdx, c->r8, c->r9 }, 0, 0,
                     pc_audio_timing ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0 };
    if (pc_trace) fprintf(stderr, "[api] %s(%llx, %llx, %llx, %llx) from %llx\n", name ? name : "?",
                          (unsigned long long)c->rcx, (unsigned long long)c->rdx, (unsigned long long)c->r8,
                          (unsigned long long)c->r9, (unsigned long long)caller);
}
/* Calls nest through callbacks, so the result belongs to the last open entry. */
void pc_ring_result(uint64_t rax) {
    for (unsigned i = 1; i <= RING && i <= ring_at; i++) {
        RingCall *r = &ring[(ring_at - i) % RING];
        if (!r->done) {
            if (r->start) pc_audio_api(r->name, r->start);
            r->done = 1; r->rax = rax; return;
        }
    }
}
void pc_log_ring(CPU64 *c) {
    (void)c;
    unsigned n = ring_at < RING ? ring_at : RING;
    fprintf(stderr, "recent API calls, oldest first:\n");
    for (unsigned i = n; i; i--) {
        RingCall *r = &ring[(ring_at - i) % RING];
        fprintf(stderr, "  %-34s %llx %llx %llx %llx  from %llx", r->name ? r->name : "?",
                (unsigned long long)r->a[0], (unsigned long long)r->a[1], (unsigned long long)r->a[2],
                (unsigned long long)r->a[3], (unsigned long long)r->caller);
        if (r->done) fprintf(stderr, " = %llx\n", (unsigned long long)r->rax); else fprintf(stderr, " (open)\n");
    }
}

/* ---- Imports ---- */
typedef struct { RTShimFn fn; void *ud; const PcStub *stub; } StubCall;
typedef struct { const PcImport *import; uint8_t said; } Missing;
static void pc_missing(CPU64 *c, void *ud) {
    Missing *m = ud;
    if (!__atomic_exchange_n(&m->said, 1, __ATOMIC_RELAXED))
        fprintf(stderr, "[missing] %s!%s(%llx, %llx, %llx, %llx) -> 0, from %llx\n", m->import->dll, m->import->name,
                (unsigned long long)c->rcx, (unsigned long long)c->rdx, (unsigned long long)c->r8,
                (unsigned long long)c->r9, (unsigned long long)R64(c->rsp));
    c->rax = 0;
}
static int pc_import_bind(const PcImport *i, StubCall *out) {
    char q[256];
    snprintf(q, sizeof q, "%s!%s", i->dll, i->name);
    out->fn = rt_find_shim(q, &out->ud);
    if (!out->fn) out->fn = rt_find_shim(i->name, &out->ud);
    if (out->fn) return 1;
    Missing *m = calloc(1, sizeof *m);
    m->import = i;
    out->fn = pc_missing;
    out->ud = m;
    return 0;
}
/* Any other export of a DLL the capture had loaded. */
static int pc_export_bind(uint64_t addr) {
    size_t lo = 0, hi = pc_lib->n_imports;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (pc_lib->by_addr[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    if (lo == pc_lib->n_imports || pc_lib->by_addr[lo].addr != addr) return 0;
    StubCall s = { 0 };
    pc_import_bind(&pc_lib->by_addr[lo], &s);
    pthread_mutex_lock(&g_rt_mu);
    disp_insert(addr, SLOT_SHIM, NULL, s.fn, s.ud, pc_lib->by_addr[lo].name);
    pthread_mutex_unlock(&g_rt_mu);
    return 1;
}
static void pc_stub_shim(CPU64 *c, void *ud) {
    const StubCall *s = ud;
    static const uint8_t slot[15] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    uint64_t ret = pop64(c);
    if (s->stub->form == PC_PCALL || s->stub->form == PC_PJMP) (&c->rax)[slot[s->stub->reg]] = pop64(c);
    if (s->stub->form == PC_CALL || s->stub->form == PC_PCALL) push64(c, ret + s->stub->delta);
    s->fn(c, s->ud);
}
static void pc_imports_install(void) {
    size_t n = pc_lib->n_imports, m = pc_lib->n_stubs, missing = 0;
    StubCall *calls = calloc(m, sizeof *calls), *per = calloc(n, sizeof *per);
    if (!calls || !per) abort();
    for (size_t i = 0; i < n; i++) {
        missing += !pc_import_bind(&pc_lib->imports[i], &per[i]);
        disp_insert(pc_lib->imports[i].addr, SLOT_SHIM, NULL, per[i].fn, per[i].ud, pc_lib->imports[i].name);
    }
    for (size_t i = 0; i < m; i++) {
        calls[i] = per[pc_lib->stubs[i].import];
        calls[i].stub = &pc_lib->stubs[i];
        disp_insert(pc_lib->stubs[i].addr, SLOT_SHIM, NULL, pc_stub_shim, &calls[i], pc_lib->imports[pc_lib->stubs[i].import].name);
    }
    fprintf(stderr, "[boot] %zu imports through %zu stubs, %zu without an implementation\n", n, m, missing);
}

/* ---- Windows' DLLs: only their names and addresses ----
   Every function in them is answered by a shim. The addresses are where the game's stubs
   point; a bare header is there in case something looks. No file of Microsoft's is used. */
#define DLLS (pc_lib->n_dlls)
const PcDll *pc_dll_at(size_t i) { return i < DLLS ? &pc_lib->dlls[i] : NULL; }
const PcDll *pc_dll_named(const char *name) {
    for (size_t i = 0; i < DLLS; i++) if (!strcasecmp(pc_lib->dlls[i].name, name)) return &pc_lib->dlls[i];
    return NULL;
}
static const PcDll *dll_of(uint64_t a) {
    for (size_t i = 0; i < DLLS; i++) if (a - pc_lib->dlls[i].base < pc_lib->dlls[i].size) return &pc_lib->dlls[i];
    return NULL;
}
uint64_t pc_dll_export(const char *dll, const char *name) {
    const PcDll *d = pc_dll_named(dll);
    if (d) for (size_t i = 0; i < pc_lib->n_imports; i++)
        if (pc_lib->by_addr[i].addr - d->base < d->size && !strcmp(pc_lib->by_addr[i].name, name)) return pc_lib->by_addr[i].addr;
    return 0;
}
static void pc_dlls_map(void) {
    for (size_t i = 0; i < DLLS; i++) {
        const PcDll *d = &pc_lib->dlls[i];
        size_t len = ((size_t)d->size + 0x3fff) & ~0x3fffULL;
        uint8_t *m = mmap(RT_PTR(d->base), len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), *pe = m + 0x80;
        if (m != RT_PTR(d->base)) { fprintf(stderr, "[boot] cannot map %s at %llx\n", d->name, (unsigned long long)d->base); exit(1); }
        memcpy(m, "MZ", 2);
        *(uint32_t *)(m + 0x3c) = 0x80;
        memcpy(pe, "PE\0", 4);
        *(uint16_t *)(pe + 4) = 0x8664;             /* x64, no sections */
        *(uint16_t *)(pe + 20) = 240;               /* optional header */
        *(uint16_t *)(pe + 22) = 0x2022;            /* DLL */
        *(uint16_t *)(pe + 24) = 0x20b;
        *(uint64_t *)(pe + 48) = d->base;
        *(uint32_t *)(pe + 80) = d->size;
        *(uint32_t *)(pe + 84) = 0x400;
        *(uint32_t *)(pe + 132) = 16;               /* data directories, all empty */
    }
}

static uint64_t to_guest(uint64_t a) { return a - PC_WINDOWS < PC_IMAGE_SIZE ? a - PC_WINDOWS + PC_IMAGE : a; }
static int in_vmp(uint64_t a) { return a >= PC_VMP_LO && a < PC_VMP_HI; }

/* Three virtualised functions never finish here: emulated, after 50-70 M blocks they
   jump to null. Return 0 at once with the stack intact; the first two callers ignore
   the result.
     ARCHIVE_CHECKSUM     checksum callback on every archive chunk read (called through
                   the per-file callback at +0x5b0, from 0x70030ba74)
     REPORTER_CONNECTION  constructor step of the crash reporter's upload connection
                   (ConnectionManager::AddConnection)
     CERTIFICATE_PIN      compares the server certificate with Ubisoft's built-in pin, 0 = match
                   It took 25 s, then "matched" only because the
                   null jump returns 0. OpenSSL has already checked the chain against
                   the system's roots, and curl checks the host name. */
static int skip_protected(CPU64 *c, uint64_t g) {
    if (!PC_GAME) return 0;
    static const struct { int place; const char *what; } skip[] = {
        { PC_ARCHIVE_CHECKSUM, "archive chunk checksum" },
        { PC_REPORTER_CONNECTION, "crash reporter connection" },
        { PC_CERTIFICATE_PIN, "certificate pin check, the normal certificate check remains" },
        { PC_TAMPER_CHECK, "whether to start the tamper check" },
    };
    static uint8_t said[sizeof skip / sizeof *skip];
    for (size_t i = 0; i < sizeof said; i++) if (g == pc_lib->places[skip[i].place]) {
        if (!said[i]) { said[i] = 1; fprintf(stderr, "[skip] %s (%llx)\n", skip[i].what, (unsigned long long)g); }
        c->rax = 0;
        c->rip = pop64(c);
        return 1;
    }
    return 0;
}

/* ---- Return sites ----
   A lifted function that left its C frame (rt_diverged) gets control back at the
   instruction after a call. Enter the function there; see shards.py. */
static RTFuncEntry *resume_fns;
static int resume_cmp(const void *a, const void *b) {
    uint64_t x = ((const RTFuncEntry *)a)->addr, y = ((const RTFuncEntry *)b)->addr;
    return x < y ? -1 : x > y;
}
static void resume_init(void) {
    resume_fns = malloc(g_rt_func_count * sizeof *resume_fns);
    if (!resume_fns) abort();
    memcpy(resume_fns, g_rt_funcs, g_rt_func_count * sizeof *resume_fns);
    qsort(resume_fns, g_rt_func_count, sizeof *resume_fns, resume_cmp);
}
static int pc_resume(CPU64 *c, uint64_t target) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, resume_init);
    static _Thread_local struct { uint64_t at; const RTFuncEntry *f; } cache[4096];
    typeof(cache[0]) *hit = &cache[(target ^ target >> 12) & 4095];
    if (hit->at != target) {
        size_t lo = 0, hi = g_rt_func_count;            /* the last function that starts at or before target */
        while (lo < hi) { size_t m = (lo + hi) / 2; if (resume_fns[m].addr <= target) lo = m + 1; else hi = m; }
        hit->at = target;
        hit->f = lo ? &resume_fns[lo - 1] : NULL;
    }
    /* A function that starts later, inside the right one, may not have the site: look further back.
       One that refuses has done nothing. */
    const RTFuncEntry *f = hit->f;
    for (int i = 0; i < 16 && f >= resume_fns; i++, f--) {
        hit->f = f;
        c->rip = target;
        c->resume_at = target;
        f->fn(c);
        if (c->resume_at != 1) return 1;
        c->resume_at = 0;                               /* no such return site in it */
    }
    hit->f = NULL;
    return 0;
}

int rt_dyn_exec64(CPU64 *c, uint64_t target) {
    uint64_t g = to_guest(target);
    if (skip_protected(c, g)) return 1;
    /* Triage lever: an indirect call whose target is null, or lands in the image's
       non-executable data region (.rdata/.data, [PC_DATA, PC_VMP_LO)), is a
       corrupt or unpopulated function pointer reached deep in CRT/engine init.
       Rather than abort, treat it as a no-op returning 0 (Win64/SysV: the caller
       cleans the stack) so startup proceeds, logging each distinct site once. */
    if (target == 0 || (g >= PC_DATA && g < PC_VMP_LO && !disp_lookup(g))) {
        uint64_t ret = R64(c->rsp);
        static uint64_t seen[256]; static int nseen;
        int dup = 0;
        for (int i = 0; i < nseen; i++) if (seen[i] == ret) { dup = 1; break; }
        if (!dup) {
            if (nseen < 256) seen[nseen++] = ret;
            fprintf(stderr, "[bad-call] target=0x%llx (null/data) return=0x%llx rcx=0x%llx rdx=0x%llx\n",
                    (unsigned long long)target, (unsigned long long)ret,
                    (unsigned long long)c->rcx, (unsigned long long)c->rdx);
            static int bt = -1;
            if (bt < 0) bt = getenv("PC_BADCALL_BT") != NULL;
            if (bt) {                                   /* exact call chain from the SEH frame stack (innermost first) */
                fprintf(stderr, "[bad-call]   chain:");
                for (int i = tls_seh_cnt - 1, shown = 0; i >= 0 && shown < 24; i--, shown++)
                    fprintf(stderr, " %llx", (unsigned long long)tls_seh[i].fn_addr);
                fprintf(stderr, "\n");
            }
        }
        c->rax = 0;
        c->rip = pop64(c);
        return 1;
    }
    if (g - PC_IMAGE < 0x1000 || g - PC_IMAGE >= PC_IMAGE_SIZE) return 0;
    if (g != target && !in_vmp(g)) { rt_tailcall(c, g); return 1; }
    if (g < PC_DATA && pc_resume(c, g)) return 1;
    static uint64_t said[256];
    static int n;
    int i = 0;
    while (i < n && said[i] != g) i++;
    if (i == n && n < 256) {
        said[n++] = g;
        fprintf(stderr, "[unconverted] %s %llx, for %llx\n", in_vmp(g) ? "protected function, answers 0:" : "no function at",
                (unsigned long long)g, (unsigned long long)R64(c->rsp));
    }
    if (!in_vmp(g)) raise(SIGTRAP);                     /* the middle of something: no answer would be right */
    c->rax = 0;
    c->rip = pop64(c);
    return 1;
}

/* ---- Boot ---- */
/* The lifted code addresses the image at PC_IMAGE. Move the data sections'
   absolute pointers there once the protector is done with the original bytes. */
void pc_rebase_image(void) {
    uint64_t *p = RT_PTR(PC_DATA), *end = RT_PTR(PC_VMP_LO);
    size_t n = 0;
    for (; p < end; p++) if (*p - PC_WINDOWS < PC_IMAGE_SIZE) { *p = *p - PC_WINDOWS + PC_IMAGE; n++; }
    fprintf(stderr, "[boot] %zu image pointers rebased\n", n);
}
/* The protector took some texts out of the game, and its decryptor cannot run here. recomp/datakey.py read them from the
   player's copy into the file at PC_SDFKEY (set by launch.py; never in the repo, never logged): the key and IV of the data
   archive, without which the start fails silently, and more, such as the products that count as a subscription. A text is
   asked for by an address in the image, and callers read the answer from its fourth byte. */
static struct { uint64_t asked; char *text; } hidden_texts[1024];
static int hidden_count;
static void sdf_key_load(void) {
    const char *path = getenv("PC_SDFKEY");
    FILE *f = path ? fopen(path, "r") : NULL;
    static char line[2 * 5000 + 64];
    size_t key = 0, iv = 0;
    while (f && fgets(line, sizeof line, f)) {
        size_t n = strcspn(line, "\r\n");
        line[n] = 0;
        if (!strncmp(line, "key=", 4)) { key = n - 4; continue; }     /* these two are among the others too */
        if (!strncmp(line, "iv=", 3)) { iv = n - 3; continue; }
        char *hex;
        uint64_t asked = strtoull(line, &hex, 16);
        if (*hex++ != '=' || hidden_count == 1024) continue;
        size_t size = strlen(hex) / 2;
        char *text = calloc(1, 3 + size + 1);
        for (size_t i = 0; text && i < size; i++) text[3 + i] = (char)strtoul((char[]){ hex[2 * i], hex[2 * i + 1], 0 }, NULL, 16);
        hidden_texts[hidden_count].asked = PC_IMAGE + asked;
        hidden_texts[hidden_count++].text = text;
    }
    if (f) fclose(f);
    memset(line, 0, sizeof line);
    if (key == 32 && iv == 16 && hidden_count) fprintf(stderr, "[boot] SDF key and IV loaded, %d protected texts\n", hidden_count);
    else fprintf(stderr, "[boot] WARN: no usable SDF key file (PC_SDFKEY=%s): the data mount will fail\n",
                 path ? path : "unset");
}
static void w_stub_decrypt(CPU64 *c, void *ud) {
    (void)ud;
    static char empty[256];
    c->rax = (uintptr_t)empty;
    for (int i = 0; i < hidden_count; i++) if (hidden_texts[i].asked == c->rcx && hidden_texts[i].text) { c->rax = (uintptr_t)hidden_texts[i].text; return; }
    fprintf(stderr, "[decrypt] WARN: unknown protected string 0x%llx from 0x%llx: returned empty\n",
            (unsigned long long)c->rcx, (unsigned long long)R64(c->rsp));
}
/* Paired buffer-free for the stubbed decryptor: callers do
   mov rcx,rbx(=decrypt buffer); call. Since the decryptor now returns a shared
   static buffer, freeing it must be a no-op. */
static void w_stub_strfree(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = 0;
}
/* LdrRegisterDllNotification(Flags, Callback, Context, *Cookie): the game resolves
   it via its manual PE walk and calls it. In a static runtime no DLLs load/unload
   dynamically, so the callback never needs to fire: write a non-null cookie and
   return STATUS_SUCCESS. (A shim here also makes the game's GetProcAddress hand back
   a callable thunk instead of a raw DLL export at a stale base.) */
static void w_ldr_register_dll_notification(CPU64 *c, void *ud) {
    (void)ud;
    if (c->r9) W64(c->r9, 1);   /* *Cookie = 1 */
    c->rax = 0;                 /* STATUS_SUCCESS */
}
/* LdrUnregisterDllNotification(Cookie): the teardown counterpart. The game resolves
   and calls it with the cookie our register shim handed back; with no real callback
   registered there is nothing to undo, so just return STATUS_SUCCESS. Without this
   shim the raw ntdll export is an unmapped call target and aborts. */
static void w_ldr_unregister_dll_notification(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = 0;                 /* STATUS_SUCCESS */
}
/* Ubisoft Connect (upc_r2_loader64) minimal init probe. The engine's data system
   needs a valid UPC context to proceed; the generic missing-stub returned
   UPC_Result_Ok (0) but never wrote the out-param, so ContextCreate handed back a
   null context and every later UPC call (Update, InstallChunkListGet) ran on ctx=0.
   Hand back a non-null fake context so we can observe the next requirement. */
static uint64_t g_upc_ctx[128];
static void w_upc_context_create(CPU64 *c, void *ud) {
    (void)ud;
    /* The engine uses the RETURN VALUE as the context handle (it then passes rax as
       rcx to UPC_Update/UPC_InstallChunkListGet), so hand back the fake context in
       rax, not via the out-param. */
    if (c->rdx) W64(c->rdx, (uint64_t)(uintptr_t)g_upc_ctx);
    c->rax = (uint64_t)(uintptr_t)g_upc_ctx;
}
/* K32EnumProcessModules(hProcess, lphModule, cb, *lpcbNeeded): the default stub
   (w_u_ret0) returns 0 and leaves *lpcbNeeded UNSET, so the engine's dbghelp/
   StackWalk setup reads a garbage module count and blows the stack. Return the
   real loaded-module set (exe first, then the captured DLLs). */
static void w_enum_process_modules(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t out = c->rdx, needed = c->r9;
    uint32_t cb = (uint32_t)c->r8;
    uint64_t bases[96]; int n = 0;
    bases[n++] = PC_WINDOWS;                               /* the exe (PEB->Ldr base) */
    for (size_t i = 0; pc_dll_at(i) && n < 96; i++) bases[n++] = pc_dll_at(i)->base;
    if (needed) W32(needed, (uint32_t)(n * 8));
    uint32_t room = cb / 8;
    for (int i = 0; i < n && (uint32_t)i < room; i++) W64(out + (uint64_t)i * 8, bases[i]);
    c->rax = 1;                                            /* nonzero = success */
}

/* The game's virtualized resolver calls are followed by a 0xCC (int3) anti-
   disassembly byte; the real vmp callee returns to retaddr+1 to skip it. Our
   replacement shims must do the same, or control lands on the int3. */
static RTShimFn g_real_gmh, g_real_gpa;
static void *g_real_gmh_ud, *g_real_gpa_ud;
static void skip_int3_ret(CPU64 *c) {
    uint64_t r = R64(c->rsp);
    if (R8(r) == 0xCC) W64(c->rsp, r + 1);
}
static void w_game_gmh(CPU64 *c, void *ud) { (void)ud; g_real_gmh(c, g_real_gmh_ud); skip_int3_ret(c); }
static void w_game_gpa(CPU64 *c, void *ud) { (void)ud; g_real_gpa(c, g_real_gpa_ud); skip_int3_ret(c); }

/* Steam RELEASE_1499933: observe the actual Ubiservices login failure, rather
   than assuming that the unrelated legacy core retries caused the dialog.
   Only enum values and code addresses are recorded; no account fields. */
static RTLiftedFn g_login_wait_orig, g_error_dialog_orig;
static RTLiftedFn g_session_getinfo_orig;
static void w_session_getinfo(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t easy = c->rdx, info = c->r8, out = c->r9;
    if (info == 0x200002 && out && pc_session_intercepted(easy)) {
        W32(out, 200);         /* CURLINFO_RESPONSE_CODE is a Win64 long (32 bits). */
        c->rax = 0;
        return;
    }
    g_session_getinfo_orig(c);
    c->skip_ret_pop = 1;
}
void pc_wrap_curl_getinfo(uint64_t target) {
    if (g_session_getinfo_orig) return;
    uint64_t addr = to_guest(target);
    pthread_mutex_lock(&g_rt_mu);
    const DispatchSlot *s = disp_lookup(addr);
    if (s && s->kind == SLOT_LIFTED) {
        g_session_getinfo_orig = s->lifted;
        disp_insert(addr, SLOT_SHIM, NULL, w_session_getinfo, NULL, "session_getinfo");
    } else fprintf(stderr, "[net] cannot bind the session response-code adapter\n");
    pthread_mutex_unlock(&g_rt_mu);
}
/* From now on calls of this function through its address go to `with`. Gives the function itself, or NULL. */
RTLiftedFn pc_watch(uint64_t addr, RTLiftedFn with) {
    addr = to_guest(addr);
    pthread_mutex_lock(&g_rt_mu);
    const DispatchSlot *s = disp_lookup(addr);
    RTLiftedFn was = s && s->kind == SLOT_LIFTED ? s->lifted : NULL;
    if (was) disp_insert(addr, SLOT_LIFTED, with, NULL, NULL, NULL);
    pthread_mutex_unlock(&g_rt_mu);
    return was;
}
static void w_login_wait_trace(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t self = c->rcx, job = R64(self + 0x28);
    static uint64_t last_job;
    static uint32_t last_phase = UINT32_MAX, last_state = UINT32_MAX;
    static int count;
    if (job && count < 64) {
        uint32_t phase = R32(job + 0xc), state = R32(job + 0x20);
        if (job != last_job || phase != last_phase || state != last_state) {
            fprintf(stderr, "[startup] login job=%llx vtable=%llx phase=%u state=%u error=%u\n",
                    (unsigned long long)job, (unsigned long long)R64(job),
                    phase, state, R32(job + 0x30));
            last_job = job; last_phase = phase; last_state = state; count++;
        }
    }
    g_login_wait_orig(c);
    c->skip_ret_pop = 1;
}
static void w_error_dialog_trace(CPU64 *c, void *ud) {
    (void)ud;
    fprintf(stderr, "[startup] error dialog caller=%llx category=%u code=%u\n",
            (unsigned long long)R64(c->rsp), (uint32_t)c->rdx, (uint32_t)c->r8);
    g_error_dialog_orig(c);
    c->skip_ret_pop = 1;
}

static void place(int which, int kind, RTLiftedFn lifted, RTShimFn shim, const char *name) {
    uint64_t at = pc_lib->places[which];
    if (at) disp_insert(at, kind, lifted, shim, NULL, name);
    else fprintf(stderr, "[boot] WARN: place %d is not known in this version of the game\n", which);
}

#include "pc_audio_engine.inc"

/* What we replace inside the game itself. */
static void game_hooks(void) {
    audio_engine_hooks();
    /* Two imports the protector left as plain pointers, to where user32 was. */
    static const struct { int place; const char *name; } plain[] = { { PC_SEND_MESSAGE_A, "SendMessageA" }, { PC_SEND_MESSAGE_W, "SendMessageW" } };
    for (int i = 0; i < 2; i++) {
        void *ud = NULL;
        RTShimFn fn = rt_find_shim(plain[i].name, &ud);
        if (!fn) abort();
        disp_insert(R64(pc_lib->places[plain[i].place]), SLOT_SHIM, NULL, fn, ud, plain[i].name);
    }
    /* Replace the protected-string decryptor (inserted last so it wins over any
       import/export binding). */
    sdf_key_load();
    pthread_mutex_lock(&g_rt_mu);
    place(PC_DECRYPT, SLOT_SHIM, NULL, w_stub_decrypt, "stub_decrypt");
    place(PC_FREE_TEXT, SLOT_SHIM, NULL, w_stub_strfree, "stub_strfree");
    if (getenv("PC_GATEWAY")) {
        place(PC_CURL_SETOPT, SLOT_LIFTED, pc_curl_setopt, NULL, NULL);
        place(PC_HTTP_HEADER, SLOT_LIFTED, pc_http_header, NULL, NULL);
        place(PC_HTTP_BODY, SLOT_LIFTED, pc_http_body, NULL, NULL);
    }
    /* The game resolves APIs with its OWN virtualized GetModuleHandleA/GetProcAddress
       (a manual PEB->Ldr + export walk). Replace them with our own correct
       shims (same ABI), which also return callable thunks for DLLs mapped as data. */
    g_real_gmh = rt_find_shim("GetModuleHandleA", &g_real_gmh_ud);
    if (g_real_gmh) place(PC_GET_MODULE, SLOT_SHIM, NULL, w_game_gmh, "game_getmodulehandle");
    else fprintf(stderr, "[boot] WARN: no GetModuleHandleA shim for the game resolver\n");
    g_real_gpa = rt_find_shim("GetProcAddress", &g_real_gpa_ud);
    if (g_real_gpa) place(PC_GET_FUNCTION, SLOT_SHIM, NULL, w_game_gpa, "game_getprocaddress");
    else fprintf(stderr, "[boot] WARN: no GetProcAddress shim for the game resolver\n");
    pthread_mutex_unlock(&g_rt_mu);
}

void pc_boot(void) {
    const char *t = getenv("PC_TRACE");
    pc_trace = t ? atoi(t) : 0;
    /* One set of pages at both addresses, so the protector's absolute pointers
       and the lifted code see the same memory. */
    mach_vm_address_t at = PC_WINDOWS;
    vm_prot_t cur, max;
    kern_return_t kr = mach_vm_remap(mach_task_self(), &at, (PC_IMAGE_SIZE + 0x3fff) & ~0x3fffULL, 0,
                                     VM_FLAGS_FIXED, mach_task_self(), PC_IMAGE, FALSE, &cur, &max, VM_INHERIT_NONE);
    if (kr || at != PC_WINDOWS) { fprintf(stderr, "[boot] cannot alias the image: %s\n", mach_error_string(kr)); exit(1); }
    pc_dlls_map();
    pc_register_core();
    pc_register_win();
    pc_register_app();
    pc_register_draw();
#if !PC_GAME
    pc_register_window();
#endif
    pc_register_net();
    pc_register_audio();
    pc_register_midi();
    /* Override/add shims BEFORE import binding so IAT-bound imports pick them up
       (rt_register_shim replaces an existing name). */
    rt_register_shim("K32EnumProcessModules", w_enum_process_modules, NULL);
    rt_register_shim("LdrRegisterDllNotification", w_ldr_register_dll_notification, NULL);
    rt_register_shim("LdrUnregisterDllNotification", w_ldr_unregister_dll_notification, NULL);
    rt_register_shim("UPC_ContextCreate", w_upc_context_create, NULL);
    if (PC_GAME && getenv("PC_STARTUP_TRACE")) {
        const DispatchSlot *s = disp_lookup(pc_lib->places[PC_LOGIN_WAIT]);
        if (s && s->kind == SLOT_LIFTED) {
            g_login_wait_orig = s->lifted;
            place(PC_LOGIN_WAIT, SLOT_SHIM, NULL, w_login_wait_trace, "login_wait_trace");
        }
        s = disp_lookup(pc_lib->places[PC_ERROR_DIALOG]);
        if (s && s->kind == SLOT_LIFTED) {
            g_error_dialog_orig = s->lifted;
            place(PC_ERROR_DIALOG, SLOT_SHIM, NULL, w_error_dialog_trace, "error_dialog_trace");
        }
    }
    pc_watch_register();
    pc_imports_install();
    if (PC_GAME) game_hooks();
}

static void rt_crash_handler(int sig, siginfo_t *info, void *uctx) {
    static int busy;
    if (__atomic_exchange_n(&busy, 1, __ATOMIC_SEQ_CST)) { for (;;) pause(); }
    ucontext_t *uc = uctx;
    fprintf(stderr, "\n=== %s, address %p, host pc %llx, thread %u%s ===\n", strsignal(sig), info ? info->si_addr : NULL,
            uc ? (unsigned long long)uc->uc_mcontext->__ss.__pc : 0, pthread_mach_thread_np(pthread_self()),
            pthread_main_np() ? " (main)" : "");
    if (uc) {
        uint32_t w[12] = { 0 };
        mach_vm_size_t got = 0;
        mach_vm_read_overwrite(mach_task_self(), uc->uc_mcontext->__ss.__pc - 32, 48, (mach_vm_address_t)w, &got);
        fprintf(stderr, "host code:");
        for (int i = 0; i < 12; i++) fprintf(stderr, " %08x", w[i]);
        fprintf(stderr, "\n");
    }
    CPU64 *c = g_tls_cpu;
    if (c) {
        static const char *const n[] = { "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10",
                                         "r11", "r12", "r13", "r14", "r15", "rip" };
        for (int i = 0; i < 17; i++)
            fprintf(stderr, " %3s %-16llx%s", n[i], (unsigned long long)(&c->rax)[i], i % 4 == 3 ? "\n" : "");
        fprintf(stderr, "\n");
        pc_log_ring(c);
        fprintf(stderr, "guest return addresses on the stack:");
        for (int i = 0, k = 0; i < 400 && k < 40; i++) {
            uint64_t v = 0;
            mach_vm_size_t got = 0;
            if (mach_vm_read_overwrite(mach_task_self(), c->rsp + i * 8, 8, (mach_vm_address_t)&v, &got)) break;
            v = to_guest(v);
            if (v > PC_IMAGE + 0x1000 && v < PC_DATA) fprintf(stderr, "%s%llx", k++ % 8 ? " " : "\n  ", (unsigned long long)v);
        }
        fprintf(stderr, "\n");
    }
    void *bt[64];
    int n = backtrace(bt, 64);
    backtrace_symbols_fd(bt, n, STDERR_FILENO);
    _exit(128 + sig);
}
