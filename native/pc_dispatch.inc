/* Included at the end of the generated runtime64.c, which owns the dispatch table.

   Three kinds of address have no lifted function:
     - an import stub: replaced by a native shim that adjusts the stack the way the
       stub would and calls the API implementation;
     - an address inside the protector's sections: run in Unicorn, sharing the real
       process memory, until control leaves those sections;
     - an address based on the image's Windows load address: the same byte, aliased.
*/
#include "pc_native.h"
#include "pc_imports.inc"
#include "pc_exports.inc"
#include "pc_dlls.inc"
#include <mach/mach_vm.h>
#include <mach-o/dyld.h>
#include <strings.h>
#include <sys/param.h>
#include <mach/mach_error.h>

int pc_trace;

/* ---- Recent API calls, per thread ---- */
#define RING 48
typedef struct { const char *name; uint64_t caller, a[4], rax; int done; } RingCall;
static _Thread_local RingCall ring[RING];
static _Thread_local unsigned ring_at;
void pc_ring_add(const char *name, uint64_t caller, const CPU64 *c) {
    RingCall *r = &ring[ring_at++ % RING];
    *r = (RingCall){ name, caller, { c->rcx, c->rdx, c->r8, c->r9 }, 0, 0 };
    if (pc_trace) fprintf(stderr, "[api] %s(%llx, %llx, %llx, %llx) from %llx\n", name ? name : "?",
                          (unsigned long long)c->rcx, (unsigned long long)c->rdx, (unsigned long long)c->r8,
                          (unsigned long long)c->r9, (unsigned long long)caller);
}
/* Calls nest through callbacks, so the result belongs to the last open entry. */
void pc_ring_result(uint64_t rax) {
    for (unsigned i = 1; i <= RING && i <= ring_at; i++) {
        RingCall *r = &ring[(ring_at - i) % RING];
        if (!r->done) { r->done = 1; r->rax = rax; return; }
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
    size_t lo = 0, hi = sizeof pc_exports / sizeof *pc_exports;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (pc_exports[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    if (lo == sizeof pc_exports / sizeof *pc_exports || pc_exports[lo].addr != addr) return 0;
    StubCall s = { 0 };
    pc_import_bind(&pc_exports[lo], &s);
    pthread_mutex_lock(&g_rt_mu);
    disp_insert(addr, SLOT_SHIM, NULL, s.fn, s.ud, pc_exports[lo].name);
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
    size_t n = sizeof pc_imports / sizeof *pc_imports, m = sizeof pc_stubs / sizeof *pc_stubs, missing = 0;
    StubCall *calls = calloc(m, sizeof *calls), *per = calloc(n, sizeof *per);
    if (!calls || !per) abort();
    for (size_t i = 0; i < n; i++) {
        missing += !pc_import_bind(&pc_imports[i], &per[i]);
        disp_insert(pc_imports[i].addr, SLOT_SHIM, NULL, per[i].fn, per[i].ud, pc_imports[i].name);
    }
    for (size_t i = 0; i < m; i++) {
        calls[i] = per[pc_stubs[i].import];
        calls[i].stub = &pc_stubs[i];
        disp_insert(pc_stubs[i].addr, SLOT_SHIM, NULL, pc_stub_shim, &calls[i], pc_imports[pc_stubs[i].import].name);
    }
    fprintf(stderr, "[boot] %zu imports through %zu stubs, %zu without an implementation\n", n, m, missing);
}

/* ---- DLL images, as data ---- */
#define DLLS (sizeof pc_dlls / sizeof *pc_dlls)
const PcDll *pc_dll_at(size_t i) { return i < DLLS ? &pc_dlls[i] : NULL; }
const PcDll *pc_dll_named(const char *name) {
    for (size_t i = 0; i < DLLS; i++) if (!strcasecmp(pc_dlls[i].name, name)) return &pc_dlls[i];
    return NULL;
}
static const PcDll *dll_of(uint64_t a) {
    for (size_t i = 0; i < DLLS; i++) if (a - pc_dlls[i].base < pc_dlls[i].size) return &pc_dlls[i];
    return NULL;
}
uint64_t pc_dll_export(const char *dll, const char *name) {
    const PcDll *d = pc_dll_named(dll);
    if (d) for (size_t i = 0; i < sizeof pc_exports / sizeof *pc_exports; i++)
        if (pc_exports[i].addr - d->base < d->size && !strcmp(pc_exports[i].name, name)) return pc_exports[i].addr;
    return 0;
}
static void pc_dlls_map(void) {
    const char *dir = getenv("PC_DLLS");
    char root[1024], path[1200];
    uint32_t cap = sizeof root - 8;
    if (!dir) { _NSGetExecutablePath(root, &cap); strcpy(strrchr(root, '/'), "/dlls"); dir = root; }
    for (size_t i = 0; i < DLLS; i++) {
        const PcDll *d = &pc_dlls[i];
        snprintf(path, sizeof path, "%s/%s", dir, d->name);
        int fd = open(path, O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st)) { fprintf(stderr, "[boot] missing %s\n", path); exit(1); }
        uint8_t *f = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        size_t len = ((size_t)d->size + 0x3fff) & ~0x3fffULL;
        uint8_t *m = mmap(RT_PTR(d->base), len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (f == MAP_FAILED || m != RT_PTR(d->base)) { fprintf(stderr, "[boot] cannot map %s at %llx\n", d->name, (unsigned long long)d->base); exit(1); }
        uint32_t pe = *(uint32_t *)(f + 0x3c);
        uint16_t n = *(uint16_t *)(f + pe + 6);
        uint8_t *sec = f + pe + 24 + *(uint16_t *)(f + pe + 20);
        memcpy(m, f, *(uint32_t *)(f + pe + 24 + 60));
        *(uint64_t *)(m + pe + 24 + 24) = d->base;
        for (int k = 0; k < n; k++, sec += 40) {
            uint32_t rva = *(uint32_t *)(sec + 12), raw = *(uint32_t *)(sec + 16), off = *(uint32_t *)(sec + 20);
            if (off < st.st_size && rva < d->size) memcpy(m + rva, f + off, MIN(MIN(raw, st.st_size - off), d->size - rva));
        }
        munmap(f, st.st_size);
        close(fd);
    }
}

/* Non-image memory captured alongside the image (protector heap arena, thread
   stacks, PEB/KUSER). The .vmp2 runtime slot holds an absolute pointer into this
   heap, so the lifted/virtualized protector code faults without it. Each run is
   mapped read/write at its original guest address (RT_PTR is identity for 64-bit).
   Format: 'PCRG' | u32 count | [ u64 addr, u64 len, len bytes ] * count.
   The ranges are remembered so the Unicorn fallback keeps emulating foreign code
   that lives here (the protector's runtime-generated VM handlers), instead of
   treating a call into it as an unmapped target. */
static struct { uint64_t lo, hi; } g_regions[2048];
static size_t g_region_count;
/* Regions in macOS's 4 GiB __PAGEZERO (KUSER_SHARED_DATA 0x7ffe0000, the PEB page
   0x400000) can't be mmap'd at their guest address natively. The Unicorn fallback
   has no PAGEZERO, so keep their captured bytes in a host buffer and map them into
   each emulator instance — timing (QPC) and PEB reads then see real data instead
   of faulting. Process-global in Windows, so one shared buffer across threads is
   correct. */
static struct { uint64_t addr, len; void *host; } g_uc_only[8];
static size_t g_uc_only_count;
static int in_region(uint64_t a) {
    for (size_t i = 0; i < g_region_count; i++) if (a >= g_regions[i].lo && a < g_regions[i].hi) return 1;
    for (size_t i = 0; i < g_uc_only_count; i++) if (a >= g_uc_only[i].addr && a < g_uc_only[i].addr + g_uc_only[i].len) return 1;
    return 0;
}
static void pc_regions_map(void) {
    const char *path = getenv("PC_REGIONS");
    char root[1024];
    uint32_t cap = sizeof root - 16;
    if (!path) { _NSGetExecutablePath(root, &cap); strcpy(strrchr(root, '/'), "/pc_regions.bin"); path = root; }
    int fd = open(path, O_RDONLY);
    if (fd < 0) { fprintf(stderr, "[boot] no regions file %s (skipping)\n", path); return; }
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return; }
    uint8_t *f = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (f == MAP_FAILED) { fprintf(stderr, "[boot] cannot read %s\n", path); return; }
    if (memcmp(f, "PCRG", 4)) { fprintf(stderr, "[boot] bad regions magic in %s\n", path); munmap(f, st.st_size); return; }
    uint32_t n = *(uint32_t *)(f + 4);
    uint8_t *p = f + 8, *endf = f + st.st_size;
    size_t ok = 0;
    for (uint32_t i = 0; i < n && p + 16 <= endf; i++) {
        uint64_t addr = *(uint64_t *)p, len = *(uint64_t *)(p + 8);
        uint8_t *data = p + 16;
        p = data + len;
        if (p > endf) break;
        /* never disturb the image or its alias: the capture excludes them, but guard anyway */
        if ((addr - PC_IMAGE < PC_IMAGE_SIZE) || (addr - PC_WINDOWS < PC_IMAGE_SIZE)) continue;
        void *want = RT_PTR(addr);
        size_t mlen = (len + 0xfffULL) & ~0xfffULL;
        void *m = mmap(want, mlen, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        if (m != want) {
            /* __PAGEZERO (guest addr < 4 GiB): hand it to the Unicorn fallback. */
            if (addr < 0x100000000ULL && g_uc_only_count < 8) {
                void *h = mmap(NULL, mlen, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
                if (h != MAP_FAILED) {
                    memcpy(h, data, len);
                    g_uc_only[g_uc_only_count].addr = addr; g_uc_only[g_uc_only_count].len = mlen;
                    g_uc_only[g_uc_only_count].host = h; g_uc_only_count++;
                    fprintf(stderr, "[boot] region 0x%llx (0x%llx): Unicorn-only (PAGEZERO)\n",
                            (unsigned long long)addr, (unsigned long long)len);
                    ok++; continue;
                }
            }
            fprintf(stderr, "[boot] region 0x%llx (0x%llx): mmap failed\n",
                                  (unsigned long long)addr, (unsigned long long)len); continue; }
        memcpy(m, data, len);
        if (g_region_count < 2048) { g_regions[g_region_count].lo = addr; g_regions[g_region_count].hi = addr + mlen; g_region_count++; }
        ok++;
    }
    munmap(f, st.st_size);
    fprintf(stderr, "[boot] mapped %zu/%u capture regions\n", ok, n);
}

/* ---- The protector's sections, in Unicorn ---- */
enum { UC_X86 = 4, UC_64 = 8, UC_HOOK_INSN = 2, UC_BLOCK = 8, UC_UNMAPPED = 0x70,
       UC_INS_CPUID = 113, UC_INS_RDTSC = 608, UC_INS_RDTSCP = 609, UC_REG_RAX = 35, UC_REG_RBX = 37, UC_REG_RDX = 40, UC_REG_RCX = 38, UC_REG_R8 = 106, UC_HOOK_CODE = 4 };
typedef void *Uc;
static int (*uc_open_)(int, int, Uc *);
static int (*uc_map_)(Uc, uint64_t, size_t, uint32_t, void *);
static int (*uc_write_)(Uc, int *, void *const *, int);
static int (*uc_read_)(Uc, int *, void **, int);
static int (*uc_start_)(Uc, uint64_t, uint64_t, uint64_t, size_t);
static int (*uc_stop_)(Uc);
static int (*uc_hook_)(Uc, size_t *, int, void *, void *, uint64_t, uint64_t, ...);
static int (*uc_reg_write_)(Uc, int, const void *);
static int (*uc_reg_read_)(Uc, int, void *);
static const char *(*uc_err_)(int);
static pthread_once_t uc_once = PTHREAD_ONCE_INIT;
static _Thread_local Uc uc_tls;
static _Thread_local int uc_from_text;
static _Thread_local uint64_t uc_left, uc_fault;
static uint64_t uc_runs;

static void uc_load(void) {
    char path[1024];
    uint32_t cap = sizeof path - 32;
    if (_NSGetExecutablePath(path, &cap)) abort();
    strcpy(strrchr(path, '/'), "/libunicorn.dylib");
    void *lib = dlopen(path, RTLD_NOW);
    if (!lib) { fprintf(stderr, "[vmp] %s\n", dlerror()); abort(); }
#define F(v, n) if (!(v = dlsym(lib, n))) abort()
    F(uc_open_, "uc_open"); F(uc_map_, "uc_mem_map_ptr"); F(uc_write_, "uc_reg_write_batch");
    F(uc_read_, "uc_reg_read_batch"); F(uc_start_, "uc_emu_start"); F(uc_stop_, "uc_emu_stop");
    F(uc_hook_, "uc_hook_add"); F(uc_err_, "uc_strerror");
    F(uc_reg_write_, "uc_reg_write"); F(uc_reg_read_, "uc_reg_read");
}
static uint64_t to_guest(uint64_t a) { return a - PC_WINDOWS < PC_IMAGE_SIZE ? a - PC_WINDOWS + PC_IMAGE : a; }
static int in_vmp(uint64_t a) { return a >= PC_VMP_LO && a < PC_VMP_HI; }

static _Thread_local uint64_t uc_tsc;
static void uc_on_rdtsc(Uc uc, void *ud) {
    (void)ud;
    uc_tsc += 0x40;
    uint64_t lo = uc_tsc & 0xffffffffULL, hi = uc_tsc >> 32;
    uc_reg_write_(uc, UC_REG_RAX, &lo);
    uc_reg_write_(uc, UC_REG_RDX, &hi);
    /* plain RDTSC writes only edx:eax; RCX must be left untouched (it may hold a
       live pointer the surrounding code still needs). Only RDTSCP sets ECX=aux. */
}
static void uc_on_rdtscp(Uc uc, void *ud) {
    uc_on_rdtsc(uc, ud);
    uint64_t z = 0;
    uc_reg_write_(uc, UC_REG_RCX, &z);   /* rdtscp aux: processor 0 */
}
static int vmprof_on = -1;
static _Thread_local uint64_t vmprof_cur, vmprof_blocks;
/* PC_VMPROF=1: where WinMain is, every three seconds, even when it never returns. */
static CPU64 *vmwatch_cpu;
static _Thread_local int vmwatch_me;
static volatile uint64_t vmwatch_in, vmwatch_at, vmwatch_since, vmwatch_blocks;
static int vmwatch_is_ret(uint64_t v) {
    if (v - PC_IMAGE < 0x1010 || v - PC_IMAGE >= 0x2d17000ULL) return 0;
    const uint8_t *p = (const uint8_t *)v;
    if (p[-5] == 0xe8) return 1;
    for (int n = 2; n <= 7; n++) if (p[-n] == 0xff && (p[-n + 1] & 0x38) == 0x10) return 1;
    return 0;
}
static void *vmwatch(void *arg) {
    (void)arg;
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for (;;) {
        sleep(3);
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), in = vmwatch_in, sp = vmwatch_cpu->rsp;
        char line[1024];
        int n = snprintf(line, sizeof line, "[watch] %llus %s %llx", (unsigned long long)((now - t0) / 1000000000),
                         in ? "emulating" : "lifted, last rip", (unsigned long long)(in ? in : to_guest(vmwatch_cpu->rip)));
        if (in) n += snprintf(line + n, sizeof line - n, " for %llu ms, %llu blocks, at %llx",
                              (unsigned long long)((now - vmwatch_since) / 1000000), (unsigned long long)vmwatch_blocks, (unsigned long long)vmwatch_at);
        n += snprintf(line + n, sizeof line - n, "; stack");
        for (int i = 0, k = 0; i < 1024 && k < 24; i++) {
            uint64_t v = 0;
            mach_vm_size_t got = 0;
            if (mach_vm_read_overwrite(mach_task_self(), sp + 8 * i, 8, (mach_vm_address_t)&v, &got) || got != 8) break;
            v = to_guest(v);
            if (vmwatch_is_ret(v)) { n += snprintf(line + n, sizeof line - n, " %llx", (unsigned long long)v); k++; }
        }
        fprintf(stderr, "%s\n", line);
    }
    return NULL;
}
void vmwatch_start(CPU64 *c) {
    pthread_t t;
    if (!getenv("PC_VMPROF")) return;
    vmwatch_cpu = c; vmwatch_me = 1;
    pthread_create(&t, NULL, vmwatch, NULL);
}
static void uc_on_block(Uc uc, uint64_t at, uint32_t size, void *ud) {
    if (vmwatch_me) { vmwatch_at = at; vmwatch_blocks++; }
    if (vmprof_on > 0 && !(++vmprof_blocks & 0xffffff))
        fprintf(stderr, "[vmprof] in %llx: %llu M blocks, now at %llx\n", (unsigned long long)vmprof_cur,
                (unsigned long long)(vmprof_blocks >> 20), (unsigned long long)at);
    (void)size; (void)ud;
    uint64_t g = to_guest(at);
    if (g == at && dll_of(at)) { uc_left = at; uc_stop_(uc); return; }
    /* Keep emulating only inside the code region (.text, <0x2d17000). If a computed
       jump wanders into the image's non-executable data (.rdata/.data) it is a bad
       target: stop here so control returns to rt_call, where the data-region triage
       turns it into a no-op instead of Unicorn executing data until it traps. */
    if (in_vmp(g) ? !disp_lookup(g)
                  : ((uc_from_text && g - PC_IMAGE < 0x2d17000ULL) || in_region(at)) && !disp_lookup(g)) return;
    uc_left = at;
    uc_stop_(uc);
}
/* Give the emulator the process's own memory, never a private copy. */
static _Thread_local uint64_t uc_fault_at, uc_fault_type;
static int uc_on_unmapped(Uc uc, int type, uint64_t at, int size, int64_t value, void *ud) {
    (void)size; (void)value; (void)ud;
    uc_fault_at = at; uc_fault_type = type;
    if (at < 0x400000) {
        /* Triage lever: a null/low-address dereference in emulated code (typically a
           config/registry/network object the empty environment left null). Back the
           low region with a shared zero scratch so the access reads 0 and startup
           proceeds, instead of faulting here. 4 MiB covers walks of large null
           structs (the engine's net/online init chases fields far from a null base). */
        static void *zpg;
        if (!zpg) zpg = mmap(NULL, 0x400000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (zpg && zpg != MAP_FAILED && !uc_map_(uc, 0, 0x400000, 7, zpg)) {
            static int said;
            if (!said) { said = 1; fprintf(stderr, "[null-deref] mapped a zero region at 0x0 (emulated null read/write)\n"); }
            return 1;
        }
    }
    mach_vm_address_t lo = at;
    mach_vm_size_t len = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj;
    if (mach_vm_region(mach_task_self(), &lo, &len, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &obj) ||
        lo > at || !(info.protection & VM_PROT_READ)) { uc_fault = at; return 0; }
    uint64_t chunk = at & ~0xffffffULL, a = lo > chunk ? lo : chunk, b = lo + len < chunk + 0x1000000 ? lo + len : chunk + 0x1000000;
    if (!uc_map_(uc, a, b - a, 7, (void *)(uintptr_t)a)) return 1;
    a = at & ~0x3fffULL;
    if (!uc_map_(uc, a, 0x4000, 7, (void *)(uintptr_t)a)) return 1;
    a = at & ~0xfffULL;
    if (!uc_map_(uc, a, 0x1000, 7, (void *)(uintptr_t)a)) return 1;
    uc_fault = at;
    return 0;
}

/* PC_VMLOG=1: keep the last eight-byte reads, to name a null global. */
static struct { uint64_t pc, at, v, last; } uc_reads[64];
static unsigned uc_nread;
static void uc_on_read(Uc uc, int type, uint64_t at, int size, int64_t value, void *ud) {
    (void)type; (void)value; (void)ud;
    uint64_t pc = 0;
    int id = 41;
    void *v = &pc;
    uint64_t g = to_guest(at), sp = g_tls_cpu->rsp;
    if (g - (sp - 0x8000) < 0x10000) return;                       /* stack */
    if (g >= PC_IMAGE + 0x5100000 && g < PC_VMP_HI) return;        /* vmp bytecode stream */
    uc_read_(uc, &id, &v, 1);
    if (uc_nread && uc_reads[(uc_nread - 1) % 64].pc == to_guest(pc)) { uc_reads[(uc_nread - 1) % 64].last = g; return; }
    uc_reads[uc_nread % 64].last = 0;
    uc_reads[uc_nread % 64].pc = to_guest(pc);
    uc_reads[uc_nread % 64].at = to_guest(at);
    uc_reads[uc_nread++ % 64].v = size == 8 ? R64(at) : size == 4 ? R32(at) : size == 2 ? R16(at) : R8(at);
}

/* PC_VMSTEP=1: ring buffer of the last instructions of the 0x700663688c vmp run,
   to find which instruction produces a bad pointer (e.g. rbx=0x10001). */
#define VMN 8192
#define VMMASK (VMN - 1)
static struct { uint64_t rip, rax, rbx, rcx, rdx, r8; } vmstep[VMN];
static unsigned vmstep_n;
static size_t vmstep_hook;
/* record where r8 transitions nonzero->zero, to find the failed load that NULLs it */
static struct { uint64_t rip, prev; } r8null[32];
static unsigned r8null_n;
static _Thread_local uint64_t vmstep_prev_r8;
static void uc_on_code(Uc uc, uint64_t at, uint32_t size, void *ud) {
    (void)size; (void)ud;
    unsigned i = vmstep_n++ & VMMASK;
    vmstep[i].rip = at;
    uc_reg_read_(uc, UC_REG_RAX, &vmstep[i].rax);
    uc_reg_read_(uc, UC_REG_RBX, &vmstep[i].rbx);
    uc_reg_read_(uc, UC_REG_RCX, &vmstep[i].rcx);
    uc_reg_read_(uc, UC_REG_RDX, &vmstep[i].rdx);
    uc_reg_read_(uc, UC_REG_R8, &vmstep[i].r8);
    if (vmstep[i].r8 == 0 && vmstep_prev_r8 != 0) {
        unsigned j = r8null_n++ & 31;
        r8null[j].rip = at; r8null[j].prev = vmstep_prev_r8;
    }
    vmstep_prev_r8 = vmstep[i].r8;
}

#define UC_REGS 38
static int uc_ids[UC_REGS] = { 35, 37, 38, 40, 43, 39, 36, 44, 106, 107, 108, 109, 110, 111, 112, 113, 41,
    250, 251, 253, 249, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 0 };
static void uc_bind(CPU64 *c, uint64_t *flags, void **v) {
    uint64_t *g[17] = { &c->rax, &c->rbx, &c->rcx, &c->rdx, &c->rsi, &c->rdi, &c->rbp, &c->rsp, &c->r8, &c->r9,
                        &c->r10, &c->r11, &c->r12, &c->r13, &c->r14, &c->r15, &c->rip };
    for (int i = 0; i < 17; i++) v[i] = g[i];
    v[17] = &c->fs_base; v[18] = &c->gs_base; v[19] = flags; v[20] = &c->mxcsr;
    for (int i = 0; i < 16; i++) v[21 + i] = &c->xmm[i];
}
/* PC_VMPROF=1: every 5 s, the entry points that spend the most time in the emulator, and all
   of them in vmprof.txt (target, calls, microseconds, where it left to, where it would return). */
#define VMPROF_N 65536
static struct { uint64_t target, left, calls, ns, ret; } vmprof[VMPROF_N];
static pthread_mutex_t vmprof_mu = PTHREAD_MUTEX_INITIALIZER;
static void vmprof_add(uint64_t target, uint64_t left, uint64_t ns, uint64_t ret) {
    static uint64_t next;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&vmprof_mu);
    unsigned i = (unsigned)(target * 0x9e3779b97f4a7c15ULL >> 48);
    static unsigned used;
    while (vmprof[i].target && vmprof[i].target != target) i = (i + 1) & (VMPROF_N - 1);
    if (!vmprof[i].target && ++used > 50000) {          /* never fill it: the probe above would not end */
        used--;
        i = 0;
        target = vmprof[0].target ? vmprof[0].target : 1;   /* the rest share one row */
    }
    vmprof[i].target = target; vmprof[i].left = left; vmprof[i].ret = ret; vmprof[i].calls++; vmprof[i].ns += ns;
    if (now > next) {
        next = now + 5000000000ULL;
        for (int k = 0; k < 8; k++) {
            int best = -1;
            static uint8_t done[VMPROF_N];
            if (!k) memset(done, 0, sizeof done);
            for (int j = 0; j < VMPROF_N; j++) if (vmprof[j].target && !done[j] && (best < 0 || vmprof[j].ns > vmprof[best].ns)) best = j;
            if (best < 0) break;
            done[best] = 1;
            fprintf(stderr, "[vmprof] %llx calls %llu total %llu ms, last left to %llx\n", (unsigned long long)vmprof[best].target,
                    (unsigned long long)vmprof[best].calls, (unsigned long long)(vmprof[best].ns / 1000000), (unsigned long long)vmprof[best].left);
        }
        FILE *f = fopen("vmprof.txt", "w");
        for (int j = 0; f && j < VMPROF_N; j++)
            if (vmprof[j].target) fprintf(f, "%llx %llu %llu %llx %llx\n", (unsigned long long)vmprof[j].target, (unsigned long long)vmprof[j].calls,
                                          (unsigned long long)(vmprof[j].ns / 1000), (unsigned long long)vmprof[j].left, (unsigned long long)vmprof[j].ret);
        if (f) fclose(f);
    }
    pthread_mutex_unlock(&vmprof_mu);
}
static int vmp_run(CPU64 *c, uint64_t target) {
    if (vmprof_on < 0) vmprof_on = getenv("PC_VMPROF") != NULL;
    pthread_once(&uc_once, uc_load);
    if (!uc_tls) {
        size_t h;
        if (uc_open_(UC_X86, UC_64, &uc_tls)) abort();
        /* The whole image and its alias, up front. */
        if (uc_map_(uc_tls, PC_IMAGE, PC_IMAGE_SIZE, 7, (void *)PC_IMAGE) ||
            uc_map_(uc_tls, PC_WINDOWS, PC_IMAGE_SIZE, 7, (void *)PC_WINDOWS)) abort();
        /* KUSER_SHARED_DATA / PEB: unmappable natively (PAGEZERO), live here instead. */
        for (size_t i = 0; i < g_uc_only_count; i++)
            if (uc_map_(uc_tls, g_uc_only[i].addr, g_uc_only[i].len, 7, g_uc_only[i].host)) abort();
        uc_hook_(uc_tls, &h, UC_BLOCK, (void *)uc_on_block, NULL, 1, 0);
        uc_hook_(uc_tls, &h, UC_UNMAPPED, (void *)uc_on_unmapped, NULL, 1, 0);
        uc_hook_(uc_tls, &h, UC_HOOK_INSN, (void *)uc_on_rdtsc, NULL, 1, 0, UC_INS_RDTSC);
        uc_hook_(uc_tls, &h, UC_HOOK_INSN, (void *)uc_on_rdtscp, NULL, 1, 0, UC_INS_RDTSCP);
        if (getenv("PC_VMLOG")) uc_hook_(uc_tls, &h, 1 << 10, (void *)uc_on_read, NULL, 1, 0);
    }
    uint64_t flags = 0x202 | c->cf | c->pf << 2 | c->af << 4 | c->zf << 6 | c->sf << 7 | c->df << 10 | c->of << 11;
    uint64_t from = target, sp = c->rsp;
    void *v[UC_REGS];
    uc_bind(c, &flags, v);
    c->rip = target;
    uc_left = 0; uc_fault = 0;
    uc_from_text = !in_vmp(to_guest(target));
    if (uc_from_text) {
        static uint64_t said[512];
        static int n;
        int i = 0;
        while (i < n && said[i] != target) i++;
        if (i == n && n == 511) { n++; fprintf(stderr, "[unlifted] 511 targets named; later ones are not logged\n"); }
        else if (i == n && n < 511) { said[n++] = target; fprintf(stderr, "[unlifted] .text %llx runs in the fallback\n", (unsigned long long)target); }
    }
    __atomic_add_fetch(&uc_runs, 1, __ATOMIC_RELAXED);
    if (getenv("PC_VMSTEP") && target == 0x700663688cULL && !vmstep_hook)
        uc_hook_(uc_tls, &vmstep_hook, UC_HOOK_CODE, (void *)uc_on_code, NULL, 1, 0);
    uc_write_(uc_tls, uc_ids, v, UC_REGS - 1);
    uint64_t t0 = vmprof_on ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0;
    uint64_t vmprof_ret = t0 ? R64(sp) : 0;
    if (t0) {
        vmprof_cur = target; vmprof_blocks = 0;
        if (in_vmp(to_guest(target))) fprintf(stderr, "[vmprof] enter %llx, return %llx\n", (unsigned long long)target, (unsigned long long)R64(c->rsp));
    }
    if (vmwatch_me) { vmwatch_blocks = 0; vmwatch_since = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); vmwatch_in = target; }
    int err = uc_start_(uc_tls, target, 0, 0, 0);
    if (vmwatch_me) vmwatch_in = 0;
    if (t0) vmprof_add(target, uc_left, clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0, vmprof_ret);
    uc_read_(uc_tls, uc_ids, v, UC_REGS - 1);
    c->cf = flags & 1; c->pf = flags >> 2 & 1; c->af = flags >> 4 & 1; c->zf = flags >> 6 & 1;
    c->sf = flags >> 7 & 1; c->df = flags >> 10 & 1; c->of = flags >> 11 & 1;
    if (!uc_left) {
        /* A jump to a DLL address faults on fetch. That is an ordinary exit. */
        uint64_t grip = to_guest(c->rip);
        if (disp_lookup(c->rip) || pc_export_bind(c->rip)) uc_left = c->rip;
        else if (c->rip == 0 || (grip >= PC_IMAGE + 0x2d17000ULL && grip < PC_VMP_LO)) {
            /* Unicorn exited to a null target, or followed a computed jump into the
               image's non-executable data region and faulted on a non-instruction
               byte. Either way it is a corrupt/unpopulated indirect target; treat it
               as a clean exit so rt_call's null/data-region triage no-ops it, instead
               of raising here. */
            uc_left = c->rip;
        } else {
            fprintf(stderr, "[vmp] %s at %llx (guest %llx), %s %llx size n/a (entered %llx, rsp %llx -> %llx)\n", uc_err_(err),
                    (unsigned long long)c->rip, (unsigned long long)to_guest(c->rip),
                    uc_fault_type == 16 ? "read" : uc_fault_type == 32 ? "write" : "fetch",
                    (unsigned long long)uc_fault_at, (unsigned long long)from,
                    (unsigned long long)sp, (unsigned long long)c->rsp);
            for (unsigned i = uc_nread > 64 ? uc_nread - 64 : 0; i < uc_nread; i++)
                fprintf(stderr, "  read %llx (to %llx) at %llx = %llx\n", (unsigned long long)uc_reads[i % 64].at, (unsigned long long)uc_reads[i % 64].last,
                        (unsigned long long)uc_reads[i % 64].pc, (unsigned long long)uc_reads[i % 64].v);
            if (vmstep_hook) {
                fprintf(stderr, "vmstep (last %u, oldest first):\n", vmstep_n < VMN ? vmstep_n : VMN);
                for (unsigned k = vmstep_n > VMN ? vmstep_n - VMN : 0; k < vmstep_n; k++) {
                    unsigned i = k & VMMASK;
                    fprintf(stderr, "  rip %llx  rax %llx rbx %llx rcx %llx rdx %llx r8 %llx\n",
                            (unsigned long long)vmstep[i].rip, (unsigned long long)vmstep[i].rax,
                            (unsigned long long)vmstep[i].rbx, (unsigned long long)vmstep[i].rcx,
                            (unsigned long long)vmstep[i].rdx, (unsigned long long)vmstep[i].r8);
                }
                fprintf(stderr, "r8 nonzero->zero transitions (oldest first):\n");
                for (unsigned k = r8null_n > 32 ? r8null_n - 32 : 0; k < r8null_n; k++)
                    fprintf(stderr, "  at rip %llx  (r8 was %llx)\n",
                            (unsigned long long)r8null[k & 31].rip, (unsigned long long)r8null[k & 31].prev);
            }
            raise(SIGTRAP);
        }
    }
    if (dll_of(uc_left) && !disp_lookup(uc_left) && !pc_export_bind(uc_left)) {
        fprintf(stderr, "[vmp] into the middle of %s+%llx from %llx\n", dll_of(uc_left)->name,
                (unsigned long long)(uc_left - dll_of(uc_left)->base), (unsigned long long)from);
        raise(SIGTRAP);
    }
    /* Protected code keeps the address it was entered at. Everything else has one. */
    c->rip = in_vmp(to_guest(uc_left)) ? uc_left : to_guest(uc_left);
    /* Popped past the entry: a return, which the caller checks against its return
       site. Otherwise the emulated code jumped or called out. */
    if (c->rsp <= sp) rt_tailcall(c, c->rip);
    if (pc_trace > 1) fprintf(stderr, "[vmp] %llx -> %llx\n", (unsigned long long)from, (unsigned long long)c->rip);
    return 1;
}

/* Three virtualised functions never finish here: after 50-70 M emulated blocks they
   jump to null. Return 0 at once with the stack intact; the first two callers ignore
   the result. PC_RUN_PROTECTED=1 runs them as before.
     0x700572e2fb  checksum callback on every archive chunk read (called through
                   the per-file callback at +0x5b0, from 0x70030ba74)
     0x70064c5d45  constructor step of the crash reporter's upload connection
                   (ConnectionManager::AddConnection, from 0x700261f8a2)
     0x7005735f65  compares the server certificate with Ubisoft's built-in pin, 0 = match
                   (from 0x7002a32bc8). It took 25 s, then "matched" only because the
                   null jump returns 0. OpenSSL has already checked the chain against
                   the system's roots, and curl checks the host name. */
static int skip_protected(CPU64 *c, uint64_t g) {
    static const struct { uint64_t at; const char *what; } skip[] = {
        { PC_IMAGE + 0x572e2fb, "archive chunk checksum" },
        { PC_IMAGE + 0x64c5d45, "crash reporter connection" },
        { PC_IMAGE + 0x5735f65, "certificate pin check, the normal certificate check remains" },
    };
    static int run = -1;
    static uint8_t said[3];
    if (run < 0) run = getenv("PC_RUN_PROTECTED") != NULL;
    if (run) return 0;
    for (int i = 0; i < 3; i++) if (g == skip[i].at) {
        if (!said[i]) { said[i] = 1; fprintf(stderr, "[skip] %s (%llx)\n", skip[i].what, (unsigned long long)g); }
        c->rax = 0;
        c->rip = pop64(c);
        return 1;
    }
    return 0;
}

/* ---- Return sites ----
   A lifted function that left its C frame (rt_diverged) gets control back at the
   instruction after a call. Enter the function there instead of emulating the rest of
   it; see shards.py. PC_NO_RESUME=1 turns this off, for comparison. */
static RTFuncEntry *resume_fns;
static int resume_off;
static int resume_cmp(const void *a, const void *b) {
    uint64_t x = ((const RTFuncEntry *)a)->addr, y = ((const RTFuncEntry *)b)->addr;
    return x < y ? -1 : x > y;
}
static void resume_init(void) {
    resume_off = getenv("PC_NO_RESUME") != NULL;
    resume_fns = malloc(g_rt_func_count * sizeof *resume_fns);
    if (!resume_fns) abort();
    memcpy(resume_fns, g_rt_funcs, g_rt_func_count * sizeof *resume_fns);
    qsort(resume_fns, g_rt_func_count, sizeof *resume_fns, resume_cmp);
}
static int pc_resume(CPU64 *c, uint64_t target) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, resume_init);
    if (resume_off) return 0;
    static _Thread_local struct { uint64_t at; const RTFuncEntry *f; } cache[4096];
    typeof(cache[0]) *hit = &cache[(target ^ target >> 12) & 4095];
    if (hit->at != target) {
        size_t lo = 0, hi = g_rt_func_count;            /* the last function that starts at or before target */
        while (lo < hi) { size_t m = (lo + hi) / 2; if (resume_fns[m].addr <= target) lo = m + 1; else hi = m; }
        hit->at = target;
        hit->f = lo ? &resume_fns[lo - 1] : NULL;
    }
    if (!hit->f) return 0;
    c->rip = target;
    c->resume_at = target;
    hit->f->fn(c);
    if (c->resume_at != 1) return 1;
    c->resume_at = 0;                                   /* no such return site in it */
    if (hit->at == target) hit->f = NULL;
    return 0;
}

int rt_dyn_exec64(CPU64 *c, uint64_t target) {
    uint64_t g = to_guest(target);
    if (skip_protected(c, g)) return 1;
    /* Triage lever: an indirect call whose target is null, or lands in the image's
       non-executable data region (.rdata/.data, [0x2d17000, PC_VMP_LO)), is a
       corrupt or unpopulated function pointer reached deep in CRT/engine init.
       Rather than abort, treat it as a no-op returning 0 (Win64/SysV: the caller
       cleans the stack) so startup proceeds, logging each distinct site once. */
    if (target == 0 || (g >= PC_IMAGE + 0x2d17000ULL && g < PC_VMP_LO && !disp_lookup(g))) {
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
    /* Captured DLL/region code the game resolves and calls directly (e.g. XInput at
       0x400000, which GetProcAddress hands back as a raw export): run it in the fallback,
       where that region is mapped, instead of failing it as an unmapped call target. */
    if (in_region(target)) return vmp_run(c, target);
    if (g - PC_IMAGE < 0x1000 || g - PC_IMAGE >= PC_IMAGE_SIZE) return 0;
    if (g != target && !in_vmp(g)) { rt_tailcall(c, g); return 1; }
    if (g - PC_IMAGE < 0x2d17000ULL && pc_resume(c, g)) return 1;
    return vmp_run(c, target);
}

/* ---- Boot ---- */
/* The lifted code addresses the image at PC_IMAGE. Move the data sections'
   absolute pointers there once the protector is done with the original bytes. */
void pc_rebase_image(void) {
    uint64_t *p = RT_PTR(PC_IMAGE + 0x2d17000), *end = RT_PTR(PC_VMP_LO);
    size_t n = 0;
    for (; p < end; p++) if (*p - PC_WINDOWS < PC_IMAGE_SIZE) { *p = *p - PC_WINDOWS + PC_IMAGE; n++; }
    fprintf(stderr, "[boot] %zu image pointers rebased\n", n);
}
/* The protector's string decryptor (guest 0x700663688c) can't run in this runtime.
   WinMain calls it exactly twice, for the two strings of the SDF settings: the TOC
   key (32 chars, blob 0x70035b1890) and the IV (16 chars, blob 0x70035b18b8). The
   data mount decrypts sdf.sdftoc with them, so blank strings make the whole engine
   init fail silently. Hand back the game's own values from the key file that
   RSPLUS_SDFKEY in local.env names (PC_SDFKEY, set by launch.py; never in the repo and
   never logged). Callers read the text at [rax+3]. */
static char g_sdf_key[3 + 64], g_sdf_iv[3 + 64];
static void sdf_key_load(void) {
    const char *path = getenv("PC_SDFKEY");
    FILE *f = path ? fopen(path, "r") : NULL;
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "key=", 4)) snprintf(g_sdf_key + 3, 64, "%s", line + 4);
        if (!strncmp(line, "iv=", 3)) snprintf(g_sdf_iv + 3, 64, "%s", line + 3);
    }
    if (f) fclose(f);
    memset(line, 0, sizeof line);
    if (strlen(g_sdf_key + 3) == 32 && strlen(g_sdf_iv + 3) == 16) fprintf(stderr, "[boot] SDF key and IV loaded\n");
    else fprintf(stderr, "[boot] WARN: no usable SDF key file (PC_SDFKEY=%s): the data mount will fail\n",
                 path ? path : "unset");
}
static void w_stub_decrypt(CPU64 *c, void *ud) {
    (void)ud;
    static char empty[256];
    if (c->rcx == PC_IMAGE + 0x35b1890) c->rax = (uintptr_t)g_sdf_key;
    else if (c->rcx == PC_IMAGE + 0x35b18b8) c->rax = (uintptr_t)g_sdf_iv;
    else {
        fprintf(stderr, "[decrypt] WARN: unknown protected string 0x%llx from 0x%llx: returned empty\n",
                (unsigned long long)c->rcx, (unsigned long long)R64(c->rsp));
        c->rax = (uintptr_t)empty;
    }
}
/* Paired buffer-free for the stubbed decryptor (guest 0x70066368cd): callers do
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
static void w_force_ret1(CPU64 *c, void *ud) { (void)ud; c->rax = 1; }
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

/* --- UNISON probe (PC_PROBE): observe fn_7000af6650, the live-service init that
   dispatches through an object (rbx) whose callback slot [rbx+0x40] is null. Log the
   caller's return address and the object's fields, then run the original lifted body.
   Registered as a SHIM over the lifted slot; the body does its own ret, so we set
   skip_ret_pop to stop the dispatcher popping a second time. */
static RTLiftedFn g_probe_af6650_orig;
static void w_probe_af6650(CPU64 *c, void *ud) {
    (void)ud;
    static int n = 0;
    if (n < 64) {
        uint64_t obj = c->rbx;
        fprintf(stderr, "[probe af6650] #%d ret=%llx rbx=%llx vt=%llx [+38]=%llx "
                        "[+40]=%llx [+48]=%llx rcx=%llx\n",
                n, (unsigned long long)R64(c->rsp), (unsigned long long)obj,
                (unsigned long long)R64(obj), (unsigned long long)R64(obj + 0x38),
                (unsigned long long)R64(obj + 0x40), (unsigned long long)R64(obj + 0x48),
                (unsigned long long)c->rcx);
        n++;
    }
    g_probe_af6650_orig(c);   /* original lifted body; it rets internally */
    c->skip_ret_pop = 1;      /* so the dispatcher does not pop the return again */
}

/* --- UNISON connection-state probe (PC_UNISON) and the fake-connected test (PC_FAKECONN).
   sub_70001148f0 drives the live-core resolve/connect helper and stores the resulting
   "connected?" bool at [rdi+0x70] (rdi = the UNISON client object); its own return value
   is read by its (indirect) caller, the retry loop. The probe logs that caller's return
   address (R64(rsp) at entry = the exact indirect call site) and the connection flag, so we
   can find the retry loop / boot gate that waits on it. PC_FAKECONN additionally forces the
   flag and the return to "connected" to test whether that single bool is the gate. */
#define PC_UNISON_CONN_ADDR 0x70001077f0ULL   /* sub_70001077f0: the live-core resolve/connect helper (reached indirectly) */
static RTLiftedFn g_unison_conn_orig;
static void w_probe_unison_conn(CPU64 *c, void *ud) {
    (void)ud;
    static int n = 0;
    uint64_t ret = R64(c->rsp), rdi0 = c->rdi, rbx0 = c->rbx;
    g_unison_conn_orig(c);        /* original lifted body; rets internally */
    int fake = getenv("PC_FAKECONN") != NULL;
    if (fake) c->rax = 1;         /* force the attempt's return to "ok" (coarse gate test) */
    if (n < 48) {
        fprintf(stderr, "[unison conn] #%d caller-ret=%llx rax=%llx rdi=%llx rbx=%llx%s\n",
                n, (unsigned long long)ret, (unsigned long long)(c->rax & 0xff),
                (unsigned long long)rdi0, (unsigned long long)rbx0, fake ? " (forced ok)" : "");
        n++;
    }
    c->skip_ret_pop = 1;          /* body did its own ret; stop the dispatcher popping again */
}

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
    pc_regions_map();
    /* ntdll's RtlGetCurrentProcessorNumber uses RDPID when KUSER says the CPU has it;
       Unicorn can't decode RDPID, so clear that KUSER feature byte to force the RDTSCP
       path, which the rdtsc hook emulates (returning processor 0). */
    for (size_t i = 0; i < g_uc_only_count; i++)
        if (g_uc_only[i].addr == 0x7ffe0000ULL && g_uc_only[i].len > 0x296)
            ((uint8_t *)g_uc_only[i].host)[0x295] = 0;
    if (getenv("PC_NOPROXY")) {    /* blank the baked-in live-core proxylist default so the game
                                      has no live-core host to reach (test skip vs. direct path).
                                      The image pages are mapped max-prot READ, so plain mprotect(RW)
                                      is refused (EINVAL); mach_vm_protect with VM_PROT_COPY forces a
                                      copy-on-write break so we can patch the private copy. The lifted
                                      command-line parser reads the string at the PC_IMAGE address, but
                                      patch the PC_WINDOWS alias too in case a protector read goes there. */
        const uint64_t rva = 0x35b16b8ULL;      /* "Ibex-live-core.ubisoft.org" in .rdata */
        const mach_vm_address_t addrs[2] = { PC_IMAGE + rva, PC_WINDOWS + rva };
        for (int i = 0; i < 2; i++) {
            mach_vm_address_t pg = addrs[i] & ~0xfffULL;
            kern_return_t kr2 = mach_vm_protect(mach_task_self(), pg, 0x2000, FALSE,
                                                VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
            if (kr2 == KERN_SUCCESS) {
                *(volatile char *)addrs[i] = 0;
                mach_vm_protect(mach_task_self(), pg, 0x2000, FALSE, VM_PROT_READ);
                fprintf(stderr, "[noproxy] blanked live-core proxylist default at %#llx\n",
                        (unsigned long long)addrs[i]);
            } else {
                fprintf(stderr, "[noproxy] vm_protect(%#llx) failed: %s\n",
                        (unsigned long long)addrs[i], mach_error_string(kr2));
            }
        }
    }
    pc_register_core();
    pc_register_app();
    pc_register_net();
    pc_register_audio();
    /* Override/add shims BEFORE import binding so IAT-bound imports pick them up
       (rt_register_shim replaces an existing name). */
    rt_register_shim("K32EnumProcessModules", w_enum_process_modules, NULL);
    rt_register_shim("LdrRegisterDllNotification", w_ldr_register_dll_notification, NULL);
    rt_register_shim("LdrUnregisterDllNotification", w_ldr_unregister_dll_notification, NULL);
    rt_register_shim("UPC_ContextCreate", w_upc_context_create, NULL);
    if (getenv("PC_STARTUP_TRACE")) {
        const DispatchSlot *s = disp_lookup(0x7001ca4d70ULL);
        if (s && s->kind == SLOT_LIFTED) {
            g_login_wait_orig = s->lifted;
            disp_insert(0x7001ca4d70ULL, SLOT_SHIM, NULL, w_login_wait_trace, NULL, "login_wait_trace");
        }
        s = disp_lookup(0x70017a9160ULL);
        if (s && s->kind == SLOT_LIFTED) {
            g_error_dialog_orig = s->lifted;
            disp_insert(0x70017a9160ULL, SLOT_SHIM, NULL, w_error_dialog_trace, NULL, "error_dialog_trace");
        }
    }
    if (getenv("PC_PROBE")) {       /* install the UNISON init probe over the lifted slot */
        const DispatchSlot *s = disp_lookup(0x7000af6650ULL);
        if (s && s->kind == SLOT_LIFTED) {
            g_probe_af6650_orig = s->lifted;
            disp_insert(0x7000af6650ULL, SLOT_SHIM, NULL, w_probe_af6650, NULL, "probe_af6650");
            fprintf(stderr, "[probe] installed on fn_7000af6650\n");
        } else {
            fprintf(stderr, "[probe] fn_7000af6650 lifted slot missing (kind=%d)\n", s ? (int)s->kind : -1);
        }
    }
    if (getenv("PC_UNISON") || getenv("PC_FAKECONN")) {   /* probe/force the UNISON connection state */
        const DispatchSlot *s = disp_lookup(PC_UNISON_CONN_ADDR);
        if (s && s->kind == SLOT_LIFTED) {
            g_unison_conn_orig = s->lifted;
            disp_insert(PC_UNISON_CONN_ADDR, SLOT_SHIM, NULL, w_probe_unison_conn, NULL, "unison_conn");
            fprintf(stderr, "[unison] installed on sub_70001077f0%s\n",
                    getenv("PC_FAKECONN") ? " (fake-ok mode)" : "");
        } else {
            fprintf(stderr, "[unison] sub_70001077f0 lifted slot missing (kind=%d)\n", s ? (int)s->kind : -1);
        }
    }
    pc_imports_install();
    /* Replace the protected-string decryptor (inserted last so it wins over any
       import/export binding). */
    sdf_key_load();
    pthread_mutex_lock(&g_rt_mu);
    disp_insert(0x700663688cULL, SLOT_SHIM, NULL, w_stub_decrypt, NULL, "stub_decrypt_700663688c");
    disp_insert(0x70066368cdULL, SLOT_SHIM, NULL, w_stub_strfree, NULL, "stub_strfree_70066368cd");
    if (getenv("PC_GATEWAY")) {
        disp_insert(0x7002bdb380ULL, SLOT_LIFTED, pc_curl_setopt, NULL, NULL, NULL);
        disp_insert(0x7002b4b540ULL, SLOT_LIFTED, pc_http_header, NULL, NULL, NULL);
        disp_insert(0x7002b4b910ULL, SLOT_LIFTED, pc_http_body, NULL, NULL, NULL);
    }
    if (pc_signing_in()) disp_insert(0x7002ab5100ULL, SLOT_LIFTED, pc_auth_header, NULL, NULL, NULL);
    /* The game resolves APIs with its OWN virtualized GetModuleHandleA/GetProcAddress
       (0x700572ac4a / 0x700571fae5, manual PEB->Ldr + export walk). In the Unicorn
       fallback they mis-execute and return garbage bases (e.g. LdrRegisterDllNotification
       -> 0x7ff9d8434bf0, a FATAL unmapped call). Replace them with our own correct
       shims (same ABI), which also return callable thunks for DLLs mapped as data. */
    g_real_gmh = rt_find_shim("GetModuleHandleA", &g_real_gmh_ud);
    if (g_real_gmh) disp_insert(0x700572ac4aULL, SLOT_SHIM, NULL, w_game_gmh, NULL, "game_getmodulehandle");
    else fprintf(stderr, "[boot] WARN: no GetModuleHandleA shim for the game resolver\n");
    g_real_gpa = rt_find_shim("GetProcAddress", &g_real_gpa_ud);
    if (g_real_gpa) disp_insert(0x700571fae5ULL, SLOT_SHIM, NULL, w_game_gpa, NULL, "game_getprocaddress");
    else fprintf(stderr, "[boot] WARN: no GetProcAddress shim for the game resolver\n");
    /* DIAGNOSTIC (PC_FORCE_INIT_OK): WinMain (fn_70024b4e6d) calls the big engine-init
       fn_7000665410 and bails with exit(1) when it returns 0. Override it to return
       nonzero to observe what the success path (window/graphics bring-up) does next.
       This skips the real init, so the engine will run on uninitialized state — purely
       a probe to find the next milestone, never a shipping path. */
    if (getenv("PC_FORCE_INIT_OK")) {
        disp_insert(0x7000665410ULL, SLOT_SHIM, NULL, w_force_ret1, NULL, "FORCE_init_ok_7000665410");
        fprintf(stderr, "[boot] PC_FORCE_INIT_OK: forcing fn_7000665410 -> 1\n");
    }
    pthread_mutex_unlock(&g_rt_mu);
}

static void rt_crash_handler(int sig, siginfo_t *info, void *uctx) {
    static int busy;
    if (sig == SIGILL && uctx) {
        /* Unicorn 2.1.4 encodes a 32-bit rotate by 32 as EXTR Wd, Wn, Wm, #32,
           which does not exist. A full rotation is a copy. */
        struct __darwin_arm_thread_state64 *t = &((ucontext_t *)uctx)->uc_mcontext->__ss;
        uint32_t w = *(uint32_t *)t->__pc;
        if ((w & 0xffe0fc00u) == 0x13808000u && (w >> 5 & 31) == (w >> 16 & 31) && (w & 31) < 29 && (w >> 5 & 31) < 29) {
            t->__x[w & 31] = (uint32_t)t->__x[w >> 5 & 31];
            t->__pc += 4;
            return;
        }
    }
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
            if (v > PC_IMAGE + 0x1000 && v < PC_IMAGE + 0x2d17000) fprintf(stderr, "%s%llx", k++ % 8 ? " " : "\n  ", (unsigned long long)v);
        }
        fprintf(stderr, "\n");
    }
    void *bt[64];
    int n = backtrace(bt, 64);
    backtrace_symbols_fd(bt, n, STDERR_FILENO);
    _exit(128 + sig);
}
