/* kernel32/ntdll pieces the pinned runtime lacks or only pretends to have:
   locks that live in the guest's own memory, reserve/commit memory, completion
   ports with overlapped files, and the ntdll names kernel32 forwards to. */
#include "pc_native.h"
#include <pthread/qos.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <malloc/malloc.h>
#include <os/os_sync_wait_on_address.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SHIM(n) static void n(CPU64 *c, void *ud)
#define U(x) ((void)(x))
extern uint32_t win32_current_tid(void);

static void wait32(uint32_t *p, uint32_t seen, uint32_t ms) {
    if (ms == UINT32_MAX) os_sync_wait_on_address(p, seen, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE);
    else os_sync_wait_on_address_with_timeout(p, seen, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE,
                                              OS_CLOCK_MACH_ABSOLUTE_TIME, (uint64_t)ms * 1000000ULL);
}
static uint64_t now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL; }

/* ---- CRITICAL_SECTION: state in LockCount (0 free, 1 held, 2 contended) ---- */
typedef struct {
    uint64_t debug;
    uint32_t state, depth;
    uint64_t owner, semaphore, spin;
} GuestCs;
_Static_assert(sizeof(GuestCs) == 40, "RTL_CRITICAL_SECTION");

static void cs_init(GuestCs *s) { memset(s, 0, sizeof *s); s->debug = UINT64_MAX; }
static int cs_try(GuestCs *s) {
    uint64_t me = win32_current_tid();
    if (__atomic_load_n(&s->owner, __ATOMIC_RELAXED) == me) { s->depth++; return 1; }
    uint32_t zero = 0;
    if (!__atomic_compare_exchange_n(&s->state, &zero, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    __atomic_store_n(&s->owner, me, __ATOMIC_RELAXED);
    s->depth = 1;
    return 1;
}
static void cs_enter(GuestCs *s) {
    uint64_t me = win32_current_tid();
    if (__atomic_load_n(&s->owner, __ATOMIC_RELAXED) == me) { s->depth++; return; }
    int got = 0;
    for (int i = 0; i < 100 && !got; i++) {
        uint32_t zero = 0;
        got = !__atomic_load_n(&s->state, __ATOMIC_RELAXED) &&
              __atomic_compare_exchange_n(&s->state, &zero, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
        if (!got) __asm__ volatile("isb");           /* about 10 ns */
    }
    if (!got) while (__atomic_exchange_n(&s->state, 2, __ATOMIC_ACQUIRE) != 0) wait32(&s->state, 2, UINT32_MAX);
    __atomic_store_n(&s->owner, me, __ATOMIC_RELAXED);
    s->depth = 1;
}
static void cs_leave(GuestCs *s) {
    if (--s->depth) return;
    __atomic_store_n(&s->owner, 0, __ATOMIC_RELAXED);
    if (__atomic_exchange_n(&s->state, 0, __ATOMIC_RELEASE) == 2)
        os_sync_wake_by_address_any(&s->state, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
}
SHIM(w_cs_init)  { U(ud); cs_init(RT_PTR(c->rcx)); c->rax = 1; }
SHIM(w_cs_enter) { U(ud); cs_enter(RT_PTR(c->rcx)); c->rax = 0; }
SHIM(w_cs_try)   { U(ud); c->rax = cs_try(RT_PTR(c->rcx)); }
SHIM(w_cs_leave) { U(ud); cs_leave(RT_PTR(c->rcx)); c->rax = 0; }
SHIM(w_ret0)     { U(ud); c->rax = 0; }
SHIM(w_ret1)     { U(ud); c->rax = 1; }

/* ---- SRWLOCK: bit 31 writer, bit 30 waiters, rest reader count ---- */
#define SRW_W 0x80000000u
#define SRW_Q 0x40000000u
static int srw_try(uint32_t *p, int exclusive) {
    uint32_t v = __atomic_load_n(p, __ATOMIC_RELAXED);
    for (;;) {
        if (exclusive ? (v & ~SRW_Q) != 0 : (v & SRW_W) != 0) return 0;
        if (__atomic_compare_exchange_n(p, &v, exclusive ? v | SRW_W : v + 1, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    }
}
static void srw_lock(uint32_t *p, int exclusive) {
    for (int i = 0; ; i++) {
        if (srw_try(p, exclusive)) return;
        if (i < 64) { __asm__ volatile("yield"); continue; }
        uint32_t v = __atomic_load_n(p, __ATOMIC_RELAXED);
        if (exclusive ? !(v & ~SRW_Q) : !(v & SRW_W)) continue;
        if (!(v & SRW_Q) && !__atomic_compare_exchange_n(p, &v, v | SRW_Q, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
        wait32(p, v | SRW_Q, UINT32_MAX);
    }
}
static void srw_unlock(uint32_t *p, int exclusive) {
    uint32_t v = __atomic_load_n(p, __ATOMIC_RELAXED), n;
    do {
        n = exclusive ? v & ~SRW_W : v - 1;
        if (!(n & ~SRW_Q)) n = 0;
    } while (!__atomic_compare_exchange_n(p, &v, n, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    if (!n && (v & SRW_Q)) os_sync_wake_by_address_all(p, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
}
SHIM(w_srw_init) { U(ud); W64(c->rcx, 0); }
SHIM(w_srw_lock)   { srw_lock(RT_PTR(c->rcx), ud != NULL); }
SHIM(w_srw_try)    { c->rax = srw_try(RT_PTR(c->rcx), ud != NULL); }
SHIM(w_srw_unlock) { srw_unlock(RT_PTR(c->rcx), ud != NULL); }

/* ---- CONDITION_VARIABLE: a sequence number ---- */
SHIM(w_cv_wake) {
    uint32_t *p = RT_PTR(c->rcx);
    __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST);
    if (ud) os_sync_wake_by_address_all(p, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
    else    os_sync_wake_by_address_any(p, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
}
static int cv_wait(uint32_t *p, uint32_t seen, uint32_t ms) {
    uint64_t end = now_ms() + ms;
    while (__atomic_load_n(p, __ATOMIC_SEQ_CST) == seen) {
        uint32_t left = UINT32_MAX;
        if (ms != UINT32_MAX) {
            uint64_t t = now_ms();
            if (t >= end) return 0;
            left = (uint32_t)(end - t);
        }
        wait32(p, seen, left);
    }
    return 1;
}
SHIM(w_cv_sleep_cs) {
    U(ud);
    uint32_t *p = RT_PTR(c->rcx), seen = __atomic_load_n(p, __ATOMIC_SEQ_CST);
    GuestCs *s = RT_PTR(c->rdx);
    cs_leave(s);
    int ok = cv_wait(p, seen, (uint32_t)c->r8);
    cs_enter(s);
    if (!ok) win32_set_last_error(1460);
    c->rax = ok;
}
SHIM(w_cv_sleep_srw) {
    U(ud);
    uint32_t *p = RT_PTR(c->rcx), seen = __atomic_load_n(p, __ATOMIC_SEQ_CST);
    uint32_t *s = RT_PTR(c->rdx);
    int exclusive = !((uint32_t)c->r9 & 1);
    srw_unlock(s, exclusive);
    int ok = cv_wait(p, seen, (uint32_t)c->r8);
    srw_lock(s, exclusive);
    if (!ok) win32_set_last_error(1460);
    c->rax = ok;
}

/* ---- Interlocked SLIST: {head, depth} under a small lock per address ---- */
static pthread_mutex_t slist_mu[64];
static pthread_mutex_t *slist_lock(uint64_t a) { return &slist_mu[(a >> 4) & 63]; }
SHIM(w_slist_init) { U(ud); W64(c->rcx, 0); W64(c->rcx + 8, 0); }
SHIM(w_slist_push) {
    U(ud);
    pthread_mutex_t *m = slist_lock(c->rcx);
    pthread_mutex_lock(m);
    uint64_t old = R64(c->rcx);
    W64(c->rdx, old); W64(c->rcx, c->rdx); W64(c->rcx + 8, R64(c->rcx + 8) + 1);
    pthread_mutex_unlock(m);
    c->rax = old;
}
SHIM(w_slist_pop) {
    U(ud);
    pthread_mutex_t *m = slist_lock(c->rcx);
    pthread_mutex_lock(m);
    uint64_t e = R64(c->rcx);
    if (e) { W64(c->rcx, R64(e)); W64(c->rcx + 8, R64(c->rcx + 8) - 1); }
    pthread_mutex_unlock(m);
    c->rax = e;
}

/* ---- Heap ---- */
SHIM(w_heap_alloc) {
    U(ud);
    size_t n = c->r8 ? c->r8 : 1;
    void *p = (c->rdx & 8) ? calloc(1, n) : malloc(n);
    if (!p) win32_set_last_error(8);
    c->rax = (uintptr_t)p;
}
SHIM(w_heap_free) { U(ud); free(RT_PTR(c->r8)); c->rax = 1; }
SHIM(w_heap_realloc) {
    U(ud);
    void *old = RT_PTR(c->r8);
    size_t n = c->r9 ? c->r9 : 1, had = malloc_size(old);
    if (c->rdx & 0x10) { c->rax = had >= n ? c->r8 : 0; return; }   /* IN_PLACE_ONLY */
    uint8_t *p = realloc(old, n);
    if (p && (c->rdx & 8) && n > had) memset(p + had, 0, n - had);
    c->rax = (uintptr_t)p;
}
SHIM(w_heap_size) { U(ud); c->rax = c->r8 ? malloc_size(RT_PTR(c->r8)) : UINT64_MAX; }

/* ---- Virtual memory. Host pages are 16 KiB, guest pages 4 KiB: commits round out. ---- */
#define VM_COMMIT  0x1000u
#define VM_RESERVE 0x2000u
#define VM_PAGE    0x3fffULL
typedef struct { uint64_t base, size; } Region;
static Region *regions;
static size_t region_n, region_cap;
static pthread_mutex_t vm_mu = PTHREAD_MUTEX_INITIALIZER;
static Region *region_of(uint64_t a) {
    for (size_t i = 0; i < region_n; i++) if (a - regions[i].base < regions[i].size) return &regions[i];
    return NULL;
}
static int vm_prot(uint32_t page) {
    switch (page & 0xff) {
        case 0x01: return PROT_NONE;
        case 0x02: case 0x10: case 0x20: return PROT_READ;
        default: return PROT_READ | PROT_WRITE;
    }
}
SHIM(w_VirtualAlloc) {
    U(ud);
    uint64_t want = c->rcx, size = c->rdx;
    uint32_t type = (uint32_t)c->r8, page = (uint32_t)c->r9;
    c->rax = 0;
    if (!size || !(type & (VM_COMMIT | VM_RESERVE))) { win32_set_last_error(87); return; }
    pthread_mutex_lock(&vm_mu);
    Region *r = want ? region_of(want) : NULL;
    if (r && !(type & VM_RESERVE)) {
        uint64_t lo = want & ~VM_PAGE, hi = (want + size + VM_PAGE) & ~VM_PAGE;
        /* Never narrow protection: a neighbouring guest page may share the host page. */
        int ok = want + size <= r->base + r->size &&
                 !mprotect(RT_PTR(lo), hi - lo, vm_prot(page) | PROT_READ | PROT_WRITE);
        pthread_mutex_unlock(&vm_mu);
        if (ok) c->rax = want & ~0xfffULL; else win32_set_last_error(487);
        return;
    }
    if (want && !(type & VM_RESERVE)) { pthread_mutex_unlock(&vm_mu); win32_set_last_error(487); return; }
    uint64_t len = (size + VM_PAGE) & ~VM_PAGE, align = 0x10000;
    int prot = (type & VM_COMMIT) ? PROT_READ | PROT_WRITE : PROT_NONE;
    if (want) {
        void *p = mmap(RT_PTR(want & ~0xffffULL), len, prot, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED || (uintptr_t)p != (want & ~0xffffULL)) {
            if (p != MAP_FAILED) munmap(p, len);
            pthread_mutex_unlock(&vm_mu); win32_set_last_error(487); return;
        }
        c->rax = (uintptr_t)p;
    } else {
        uint8_t *p = mmap(NULL, len + align, prot, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) { pthread_mutex_unlock(&vm_mu); win32_set_last_error(8); return; }
        uint8_t *a = (uint8_t *)(((uintptr_t)p + align - 1) & ~(align - 1));
        if (a > p) munmap(p, a - p);
        if (a + len < p + len + align) munmap(a + len, p + align - a);
        c->rax = (uintptr_t)a;
    }
    if (region_n == region_cap) regions = realloc(regions, (region_cap = region_cap ? region_cap * 2 : 256) * sizeof *regions);
    regions[region_n++] = (Region){ c->rax, len };
    pthread_mutex_unlock(&vm_mu);
}
SHIM(w_VirtualFree) {
    U(ud);
    c->rax = 0;
    pthread_mutex_lock(&vm_mu);
    Region *r = region_of(c->rcx);
    if (r && ((uint32_t)c->r8 & 0x8000)) {
        munmap(RT_PTR(r->base), r->size);
        *r = regions[--region_n];
        c->rax = 1;
    } else if (r && ((uint32_t)c->r8 & 0x4000)) {
        /* Only whole host pages inside the range can really go. */
        uint64_t lo = (c->rcx + VM_PAGE) & ~VM_PAGE, hi = (c->rcx + c->rdx) & ~VM_PAGE;
        if (!c->rdx) { lo = r->base; hi = r->base + r->size; }
        if (hi > lo) mmap(RT_PTR(lo), hi - lo, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        c->rax = 1;
    } else win32_set_last_error(487);
    pthread_mutex_unlock(&vm_mu);
}

/* ---- Completion ports ---- */
#define PORT_BASE 0x60000ULL
#define PORT_MAX  64
typedef struct Packet { struct Packet *next; uint64_t key, ov; uint32_t bytes, error; } Packet;
typedef struct { int used; pthread_mutex_t mu; pthread_cond_t cv; Packet *head, **tail; } Port;
static Port ports[PORT_MAX];
static struct { uint8_t port, overlapped; uint64_t key; } files[0x10000];
static pthread_mutex_t port_mu = PTHREAD_MUTEX_INITIALIZER;

static Port *port_of(uint64_t h) {
    return h - PORT_BASE < PORT_MAX && ports[h - PORT_BASE].used ? &ports[h - PORT_BASE] : NULL;
}
static void port_post(Port *p, uint64_t key, uint64_t ov, uint32_t bytes, uint32_t error) {
    Packet *k = malloc(sizeof *k);
    *k = (Packet){ NULL, key, ov, bytes, error };
    pthread_mutex_lock(&p->mu);
    *p->tail = k; p->tail = &k->next;
    pthread_cond_signal(&p->cv);
    pthread_mutex_unlock(&p->mu);
}
SHIM(w_CreateIoCompletionPort) {
    U(ud);
    uint64_t file = c->rcx, port = c->rdx;
    if (!port) {
        pthread_mutex_lock(&port_mu);
        int i = 0;
        while (i < PORT_MAX && ports[i].used) i++;
        if (i == PORT_MAX) { pthread_mutex_unlock(&port_mu); c->rax = 0; win32_set_last_error(8); return; }
        Port *p = &ports[i];
        pthread_mutex_init(&p->mu, NULL); pthread_cond_init(&p->cv, NULL);
        p->head = NULL; p->tail = &p->head; p->used = 1;
        pthread_mutex_unlock(&port_mu);
        port = PORT_BASE + i;
    }
    if (file != WIN32_INVALID_HANDLE) {
        int fd = pc_is_socket(file) ? (int)file : win32_handle_to_fd(file);
        if (fd < 0) { fprintf(stderr, "[iocp] handle 0x%llx is not a file\n", (unsigned long long)file); c->rax = 0; win32_set_last_error(6); return; }
        files[fd].key = c->r8;
        files[fd].port = (uint8_t)(port - PORT_BASE + 1);
    }
    c->rax = port;
}
/* An operation on a socket has ended (pc_net.c). */
void pc_queue_done(int fd, uint64_t ov, uint32_t bytes, uint32_t error) {
    W64(ov, error ? 0xC0000001u : 0);
    W64(ov + 8, bytes);
    if (files[fd].port) port_post(&ports[files[fd].port - 1], files[fd].key, ov, bytes, error);
}
SHIM(w_GetQueuedCompletionStatus) {
    U(ud);
    Port *p = port_of(c->rcx);
    uint32_t ms = (uint32_t)win64_arg_i(c, 4);
    c->rax = 0;
    if (!p) { win32_set_last_error(6); return; }
    struct timespec until;
    if (ms != UINT32_MAX) {
        clock_gettime(CLOCK_REALTIME, &until);
        uint64_t ns = until.tv_nsec + (uint64_t)(ms % 1000) * 1000000ULL;
        until.tv_sec += ms / 1000 + ns / 1000000000ULL; until.tv_nsec = ns % 1000000000ULL;
    }
    pthread_mutex_lock(&p->mu);
    while (!p->head) {
        int rc = ms == UINT32_MAX ? pthread_cond_wait(&p->cv, &p->mu) : pthread_cond_timedwait(&p->cv, &p->mu, &until);
        if (rc == ETIMEDOUT && !p->head) {
            pthread_mutex_unlock(&p->mu);
            W64(c->r9, 0); win32_set_last_error(258); return;
        }
    }
    Packet *k = p->head;
    if (!(p->head = k->next)) p->tail = &p->head;
    pthread_mutex_unlock(&p->mu);
    W32(c->rdx, k->bytes); W64(c->r8, k->key); W64(c->r9, k->ov);
    c->rax = !k->error;
    if (k->error) win32_set_last_error(k->error);
    free(k);
}
SHIM(w_PostQueuedCompletionStatus) {
    U(ud);
    Port *p = port_of(c->rcx);
    if (p) port_post(p, c->r8, c->r9, (uint32_t)c->rdx, 0);
    c->rax = p != NULL;
}

/* ---- Files ---- */
static RTShimFn up_open[2], up_close, up_set_event, up_reset_event;
SHIM(w_CreateFile) {
    int wide = ud != NULL;
    uint32_t flags = (uint32_t)win64_arg_i(c, 5);
    char path[1024], host[1024];
    if (wide) win32_w16_to_u8(RT_PTR(c->rcx), path, sizeof path);
    else snprintf(path, sizeof path, "%s", (const char *)RT_PTR(c->rcx));
    up_open[wide](c, NULL);
    win32_path_to_posix(path, host, sizeof host);
    int fd = win32_handle_to_fd(c->rax);
    if (fd >= 0) { files[fd].port = 0; files[fd].key = 0; files[fd].overlapped = (flags >> 30) & 1; }
    static int shown;
    if (pc_trace || fd < 0 || shown++ < 200)
        fprintf(stderr, "[file] open %s -> %s%s\n", path, fd < 0 ? "missing " : "ok", fd < 0 ? host : "");
}
static void transfer(CPU64 *c, int writing) {
    int fd = c->rcx == 2 ? 1 : c->rcx == 3 ? 2 : win32_handle_to_fd(c->rcx);
    uint64_t ov = win64_arg_i(c, 4), n = (uint32_t)c->r8;
    void *buf = RT_PTR(c->rdx);
    c->rax = 0;
    if (fd < 0) { win32_set_last_error(6); return; }
    uint64_t event = 0;
    off_t at = 0;
    if (ov) {
        at = (off_t)R64(ov + 16);
        event = R64(ov + 24);
        if (event & ~1ULL) { uint64_t keep = c->rcx; c->rcx = event & ~1ULL; up_reset_event(c, NULL); c->rcx = keep; }
        W64(ov, 0x103);
    }
    uint64_t done = 0;
    uint32_t error = 0;
    while (done < n) {
        ssize_t k = ov ? (writing ? pwrite(fd, buf + done, n - done, at + done) : pread(fd, buf + done, n - done, at + done))
                       : (writing ? write(fd, buf + done, n - done) : read(fd, buf + done, n - done));
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) { error = 1117; break; }
        if (!k) break;
        done += k;
    }
    if (!error && ov && !writing && n && !done) error = 38;       /* ERROR_HANDLE_EOF */
    if (c->r9) W32(c->r9, (uint32_t)done);
    if (ov) {
        W64(ov + 8, done);
        __atomic_store_n((uint64_t *)RT_PTR(ov), error == 38 ? 0xC0000011ULL : error ? 0xC0000185ULL : 0, __ATOMIC_RELEASE);
        if (event & ~1ULL) { c->rcx = event & ~1ULL; up_set_event(c, NULL); }
        if (files[fd].port && !(event & 1) && !error) port_post(&ports[files[fd].port - 1], files[fd].key, ov, (uint32_t)done, 0);
    }
    if (error) win32_set_last_error(error);
    c->rax = !error;
}
SHIM(w_ReadFile)  { U(ud); transfer(c, 0); }
SHIM(w_WriteFile) { U(ud); transfer(c, 1); }
SHIM(w_GetOverlappedResult) {
    U(ud);
    uint64_t status = R64(c->rdx);
    W32(c->r8, (uint32_t)R64(c->rdx + 8));
    c->rax = status == 0;
    if (status) win32_set_last_error(status == 0x103 ? 996 : status == 0xC0000011ULL ? 38 : 1117);
}
SHIM(w_CloseHandle) {
    U(ud);
    Port *p = port_of(c->rcx);
    if (p) { p->used = 0; c->rax = 1; return; }
    int fd = win32_handle_to_fd(c->rcx);
    if (fd >= 0) { files[fd].port = 0; files[fd].key = 0; }
    up_close(c, NULL);
}

/* ---- Small ones ---- */
SHIM(w_identity) { U(ud); c->rax = c->rcx; }
/* These end the process, whichever thread asks. Upstream's end only the thread, with the locks it holds. */
SHIM(w_ExitProcess) {
    U(ud);
    int code = (int)c->rcx;
    fprintf(stderr, "[boot] the program ended itself with %d\n", code);
    pc_log_ring(c);
    exit(code);
}
SHIM(w_TerminateProcess) {      /* (process, code): nothing else runs, as on Windows */
    U(ud);
    if (c->rcx != ~0ULL) { win32_set_last_error(5); c->rax = 0; return; }       /* another process, such as the Workshop: access denied */
    fprintf(stderr, "[boot] the program terminated itself with %#x\n", (uint32_t)c->rdx);
    pc_log_ring(c);
    fflush(stderr);
    _exit((int)c->rdx);
}
SHIM(w_ExitUserThread) { U(ud); c->exit_code = (int)c->rcx; c->halted = 1; }
SHIM(w_GetComputerNameEx) {
    int wide = ud != NULL;
    static const char name[] = "RSPLUS-MAC";
    uint32_t cap = R32(c->r8), n = sizeof name - 1;
    if (!c->rdx || cap <= n) { W32(c->r8, n + 1); win32_set_last_error(234); c->rax = 0; return; }
    if (wide) win32_u8_to_w16(name, RT_PTR(c->rdx), cap); else memcpy(RT_PTR(c->rdx), name, n + 1);
    W32(c->r8, n); c->rax = 1;
}
SHIM(w_SysWinDir) {
    U(ud);
    static const char dir[] = "C:\\Windows";
    if (c->rcx && (uint32_t)c->rdx >= sizeof dir) { memcpy(RT_PTR(c->rcx), dir, sizeof dir); c->rax = sizeof dir - 1; }
    else c->rax = sizeof dir;
}
SHIM(w_fiber) {
    fprintf(stderr, "[fiber] %s is not implemented\n", (const char *)ud);
    pc_log_ring(c);
    abort();
}
/* Anti-debug queries, answered as a clean process: these gate the protector's
   oblivious tamper exit, not game logic (see docs/pc-themida.md). */
SHIM(w_NtQueryInformationProcess) {
    U(ud);
    uint32_t cls = (uint32_t)c->rdx;
    uint64_t out = c->r8, len = c->r9, ret = win64_arg_i(c, 4);
    uint32_t wrote = 0;
    c->rax = 0;                                  /* STATUS_SUCCESS */
    switch (cls) {
        case 0x07: if (len >= 8) { W64(out, 0); wrote = 8; } break;           /* ProcessDebugPort: none */
        case 0x1e: if (len >= 4) { W32(out, 1); wrote = 4; } break;           /* ProcessDebugFlags: not debugged */
        case 0x1f: if (len >= 8) { W64(out, 0); wrote = 8; } c->rax = 0xC0000353ULL; break; /* ProcessDebugObjectHandle: STATUS_PORT_NOT_SET */
        default: c->rax = 0xC0000003ULL; break;  /* STATUS_INVALID_INFO_CLASS: let another shim try */
    }
    if (ret && wrote) W32(ret, wrote);
}
SHIM(w_NtSetInformationThread) {
    U(ud);
    c->rax = (uint32_t)c->rdx == 0x11 ? 0xC0000003ULL : 0;   /* HideFromDebugger: harmless no-op success? no: fail so it's ignored */
}
SHIM(w_NtQuerySystemInformation) {
    U(ud);
    /* SystemKernelDebuggerInformation (0x23): not present, not enabled. */
    if ((uint32_t)c->rcx == 0x23 && c->rdx && c->r8 >= 2) { W8(c->rdx, 0); W8(c->rdx + 1, 1); if (win64_arg_i(c,4)) W32(win64_arg_i(c,4),2); c->rax = 0; return; }
    c->rax = 0xC0000003ULL;
}
/* The registry is empty here. Say so, rather than succeeding with no data. */
SHIM(w_reg_missing) { U(ud); c->rax = 2; }
SHIM(w_pdh_none) { U(ud); c->rax = 0x800007D0ULL; }

/* GetFileInformationByHandleEx(hFile, FileInformationClass, lpBuf, dwSize):
   the engine's SDF mount opens sdf.sdftoc then calls this with FileStandardInfo to
   read the file size; the old w_ret_0 stub returned FALSE and left the buffer unset,
   so the mount concluded the data was unreadable and WinMain bailed with exit(1).
   Fill the classes the engine uses from fstat. */
static void w_file_info_ex(CPU64 *c, void *ud) {
    (void)ud;
    int fd = win32_handle_to_fd(c->rcx);
    uint32_t cls = (uint32_t)c->rdx;
    uint64_t buf = c->r8;
    uint32_t size = (uint32_t)win64_arg_i(c, 3);
    struct stat st;
    if (fd < 0 || !buf || fstat(fd, &st) != 0) { win32_set_last_error(6U /* ERROR_INVALID_HANDLE */); c->rax = 0; return; }
    uint64_t ctime = ((uint64_t)st.st_ctime + 11644473600ULL) * 10000000ULL;
    uint64_t atime = ((uint64_t)st.st_atime + 11644473600ULL) * 10000000ULL;
    uint64_t mtime = ((uint64_t)st.st_mtime + 11644473600ULL) * 10000000ULL;
    uint32_t attr = S_ISDIR(st.st_mode) ? 0x10U : 0x80U;
    switch (cls) {
    case 0: /* FileBasicInfo (40 bytes): 4x FILETIME + attributes */
        if (size < 40) { win32_set_last_error(234U); c->rax = 0; return; }
        memset((void *)(uintptr_t)buf, 0, 40);
        W64(buf + 0, ctime); W64(buf + 8, atime); W64(buf + 16, mtime); W64(buf + 24, ctime);
        W32(buf + 32, attr);
        break;
    case 1: /* FileStandardInfo (24 bytes): AllocationSize, EndOfFile, NumberOfLinks, ... */
        if (size < 24) { win32_set_last_error(234U); c->rax = 0; return; }
        memset((void *)(uintptr_t)buf, 0, 24);
        W64(buf + 0, (uint64_t)st.st_size);   /* AllocationSize */
        W64(buf + 8, (uint64_t)st.st_size);   /* EndOfFile      */
        W32(buf + 16, 1);                      /* NumberOfLinks  */
        /* DeletePending (20) and Directory (21) left 0 by memset for a regular file */
        break;
    default: /* unhandled class: zero the buffer and report success optimistically */
        if (size) memset((void *)(uintptr_t)buf, 0, size);
        break;
    }
    win32_set_last_error(0);
    c->rax = 1;
}

/* avrt.dll. The game's PortAudio drops its WASAPI backend, and then calls through
   the null it left behind, unless all six exist. A thread that asks for a multimedia
   class gets the macOS equivalent; ordering groups have nothing to order. */
static void w_AvRtCreateThreadOrderingGroup(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rcx) W64(c->rcx, 0x41565247);
    c->rax = 1;
}
static void w_avrt_true(CPU64 *c, void *ud) { (void)ud; c->rax = 1; }

/* XInput reads a dozen SDL controller values per call; make one trip to the UI thread. */
static RTShimFn up_xinput[4];
SHIM(w_xinput) { RTShimFn fn = up_xinput[(uintptr_t)ud]; pc_ui_sync(^{ fn(c, NULL); }); }

static void alias(const char *name, const char *target) {
    void *ud = NULL;
    RTShimFn fn = rt_find_shim(target, &ud);
    if (fn) rt_register_shim(name, fn, ud); else fprintf(stderr, "[core] no %s for %s\n", target, name);
}

/* The upstream Find* implementation shares an unsynchronised handle table.
   Menu asset workers enumerate concurrently; duplicate slot allocation caused
   FindClose to close another worker's DIR and crash in closedir. */
static pthread_mutex_t find_mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { const char *name; RTShimFn fn; void *ud; } FindCall;
static void w_find_serialized(CPU64 *c, void *ud) {
    FindCall *call = ud;
    pthread_mutex_lock(&find_mu);
    call->fn(c, call->ud);
    pthread_mutex_unlock(&find_mu);
}

/* RtlGetVersion(RTL_OSVERSIONINFO[EX]W *): the same 10.0.19045 that GetVersionEx and
   the PEB report. The EX form adds the service
   pack, suite mask and product type (VER_NT_WORKSTATION) after szCSDVersion. */
/* The game lists its modules at the start of every song by asking about one region after another
   until there are no more. Upstream always said there was one more, so each song left a thread
   that never ended. No region is called an image: the list stays empty, as before. */
#define USER_END 0x7ffffffeffffULL
static void w_VirtualQueryEx(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t at = c->rdx & ~0xfffULL, out = c->r8;
    if (!out || c->r9 < 48 || at >= USER_END) { c->rax = 0; return; }
    mach_vm_address_t start = at;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (mach_vm_region(mach_task_self(), &start, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &object) || start > USER_END) {
        start = USER_END + 1;
        size = 0;
    }
    memset((void *)(uintptr_t)out, 0, 48);
    W64(out, at);
    if (start > at) {
        W64(out + 24, start - at);
        W32(out + 32, 0x10000);                      /* MEM_FREE */
        W32(out + 36, 0x01);                         /* PAGE_NOACCESS */
    } else {
        W64(out + 8, start);
        W32(out + 16, 0x04);                         /* PAGE_READWRITE */
        W64(out + 24, start + size - at);
        W32(out + 32, 0x1000);                       /* MEM_COMMIT */
        W32(out + 36, info.protection & VM_PROT_WRITE ? 0x04 : info.protection & VM_PROT_READ ? 0x02 : 0x01);
        W32(out + 40, 0x20000);                      /* MEM_PRIVATE */
    }
    c->rax = 48;
}
static void w_RtlGetVersion(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t size = R32(c->rcx);
    memset(RT_PTR(c->rcx + 4), 0, (size == 0x11c ? 0x11c : 0x114) - 4);
    W32(c->rcx + 4, 10);
    W32(c->rcx + 12, 19045);
    W32(c->rcx + 16, 2);             /* VER_PLATFORM_WIN32_NT */
    if (size == 0x11c) W8(c->rcx + 0x11a, 1);
    c->rax = 0;                      /* STATUS_SUCCESS */
}

void pc_register_core(void) {
    extern void pc_register_waits(void);
    pc_register_waits();
#define R(n, f, u) rt_register_shim(n, f, (void *)(uintptr_t)(u))
    static FindCall finds[] = {
        {"FindFirstFileA"}, {"FindFirstFileW"}, {"FindFirstFileExA"}, {"FindFirstFileExW"},
        {"FindNextFileA"}, {"FindNextFileW"}, {"FindClose"}
    };
    for (size_t i = 0; i < sizeof finds / sizeof *finds; i++) {
        finds[i].fn = rt_find_shim(finds[i].name, &finds[i].ud);
        if (!finds[i].fn) abort();
        rt_register_shim(finds[i].name, w_find_serialized, &finds[i]);
    }
    R("RtlGetVersion", w_RtlGetVersion, 0);
    R("VirtualQueryEx", w_VirtualQueryEx, 0);
    R("AvRtCreateThreadOrderingGroup", w_AvRtCreateThreadOrderingGroup, 0);
    R("AvRtDeleteThreadOrderingGroup", w_avrt_true, 0);
    R("AvRtWaitOnThreadOrderingGroup", w_avrt_true, 0);
    R("AvSetMmThreadPriority", w_avrt_true, 0);
    R("GetFileInformationByHandleEx", w_file_info_ex, 0);
    static const struct { const char *name; int fn; } xinput[] = {
        {"XInputGetState", 0}, {"XInputGetStateEx", 0}, {"xinput1_4.dll!#100", 0}, {"xinput1_3.dll!#100", 0},
        {"xinput1_3.dll!#2", 0}, {"xinput9_1_0.dll!#100", 0}, {"XInputSetState", 1}, {"xinput1_3.dll!#3", 1},
        {"XInputGetCapabilities", 2}, {"XInputGetBatteryInformation", 3}};
    static const char *const xinput_up[] = {"XInputGetState", "XInputSetState", "XInputGetCapabilities", "XInputGetBatteryInformation"};
    for (int i = 0; i < 4; i++) if (!(up_xinput[i] = rt_find_shim(xinput_up[i], NULL))) abort();
    for (size_t i = 0; i < sizeof xinput / sizeof *xinput; i++) R(xinput[i].name, w_xinput, xinput[i].fn);
#define R2(k, r, f, u) R(k, f, u); R(r, f, u)
    for (int i = 0; i < 64; i++) pthread_mutex_init(&slist_mu[i], NULL);
    up_open[0] = rt_find_shim("CreateFileA", NULL);
    up_open[1] = rt_find_shim("CreateFileW", NULL);
    up_close = rt_find_shim("CloseHandle", NULL);
    up_set_event = rt_find_shim("SetEvent", NULL);
    up_reset_event = rt_find_shim("ResetEvent", NULL);
    if (!up_open[0] || !up_open[1] || !up_close || !up_set_event || !up_reset_event) abort();

    R2("InitializeCriticalSection", "RtlInitializeCriticalSection", w_cs_init, 0);
    R("InitializeCriticalSectionAndSpinCount", w_cs_init, 0);
    R("InitializeCriticalSectionEx", w_cs_init, 0);
    R2("EnterCriticalSection", "RtlEnterCriticalSection", w_cs_enter, 0);
    R2("TryEnterCriticalSection", "RtlTryEnterCriticalSection", w_cs_try, 0);
    R2("LeaveCriticalSection", "RtlLeaveCriticalSection", w_cs_leave, 0);
    R2("DeleteCriticalSection", "RtlDeleteCriticalSection", w_ret0, 0);
    R2("SetCriticalSectionSpinCount", "RtlSetCriticalSectionSpinCount", w_ret0, 0);
    R2("InitializeSRWLock", "RtlInitializeSRWLock", w_srw_init, 0);
    R2("AcquireSRWLockExclusive", "RtlAcquireSRWLockExclusive", w_srw_lock, 1);
    R2("AcquireSRWLockShared", "RtlAcquireSRWLockShared", w_srw_lock, 0);
    R2("TryAcquireSRWLockExclusive", "RtlTryAcquireSRWLockExclusive", w_srw_try, 1);
    R2("TryAcquireSRWLockShared", "RtlTryAcquireSRWLockShared", w_srw_try, 0);
    R2("ReleaseSRWLockExclusive", "RtlReleaseSRWLockExclusive", w_srw_unlock, 1);
    R2("ReleaseSRWLockShared", "RtlReleaseSRWLockShared", w_srw_unlock, 0);
    R2("InitializeConditionVariable", "RtlInitializeConditionVariable", w_srw_init, 0);
    R2("WakeConditionVariable", "RtlWakeConditionVariable", w_cv_wake, 0);
    R2("WakeAllConditionVariable", "RtlWakeAllConditionVariable", w_cv_wake, 1);
    R("SleepConditionVariableCS", w_cv_sleep_cs, 0);
    R("SleepConditionVariableSRW", w_cv_sleep_srw, 0);
    R2("InitializeSListHead", "RtlInitializeSListHead", w_slist_init, 0);
    R2("InterlockedPushEntrySList", "RtlInterlockedPushEntrySList", w_slist_push, 0);
    R2("InterlockedPopEntrySList", "RtlInterlockedPopEntrySList", w_slist_pop, 0);
    R2("HeapAlloc", "RtlAllocateHeap", w_heap_alloc, 0);
    R2("HeapFree", "RtlFreeHeap", w_heap_free, 0);
    R2("HeapReAlloc", "RtlReAllocateHeap", w_heap_realloc, 0);
    R2("HeapSize", "RtlSizeHeap", w_heap_size, 0);
    R("VirtualAlloc", w_VirtualAlloc, 0);
    R("VirtualFree", w_VirtualFree, 0);
    R("CreateIoCompletionPort", w_CreateIoCompletionPort, 0);
    R("GetQueuedCompletionStatus", w_GetQueuedCompletionStatus, 0);
    R("PostQueuedCompletionStatus", w_PostQueuedCompletionStatus, 0);
    R("CreateFileA", w_CreateFile, 0);
    R("CreateFileW", w_CreateFile, 1);
    R("ReadFile", w_ReadFile, 0);
    R("WriteFile", w_WriteFile, 0);
    R("GetOverlappedResult", w_GetOverlappedResult, 0);
    R("GetOverlappedResultEx", w_GetOverlappedResult, 0);
    R("CloseHandle", w_CloseHandle, 0);
    R2("EncodePointer", "RtlEncodePointer", w_identity, 0);
    R2("DecodePointer", "RtlDecodePointer", w_identity, 0);
    R2("ExitThread", "RtlExitUserThread", w_ExitUserThread, 0);
    R2("ExitProcess", "RtlExitUserProcess", w_ExitProcess, 0);
    R("TerminateProcess", w_TerminateProcess, 0);
    alias("RtlAddVectoredExceptionHandler", "AddVectoredExceptionHandler");
    alias("RtlRemoveVectoredExceptionHandler", "RemoveVectoredExceptionHandler");
    alias("NtdllDefWindowProc_W", "DefWindowProcW");
    R("NtQueryInformationProcess", w_NtQueryInformationProcess, 0);
    R("NtSetInformationThread", w_NtSetInformationThread, 0);
    R("NtQuerySystemInformation", w_NtQuerySystemInformation, 0);
    R("GetComputerNameExA", w_GetComputerNameEx, 0);
    R("GetComputerNameExW", w_GetComputerNameEx, 1);
    R("GetSystemWindowsDirectoryA", w_SysWinDir, 0);
    static const char *const fibers[] = { "CreateFiber", "ConvertThreadToFiber", "SwitchToFiber", "DeleteFiber", "ConvertFiberToThread" };
    for (int i = 0; i < 5; i++) R(fibers[i], w_fiber, fibers[i]);
    static const char *const reg[] = { "RegOpenKeyA", "RegOpenKeyExA", "RegEnumKeyA", "RegEnumValueA", "RegQueryValueExA" };
    for (int i = 0; i < 5; i++) R(reg[i], w_reg_missing, 0);
    R("RegCloseKey", w_ret0, 0);
    static const char *const pdh[] = { "PdhOpenQueryA", "PdhAddCounterA", "PdhCollectQueryData", "PdhGetFormattedCounterValue" };
    for (int i = 0; i < 4; i++) R(pdh[i], w_pdh_none, 0);
    R("PdhCloseQuery", w_ret0, 0);
    (void)w_ret1;
}
