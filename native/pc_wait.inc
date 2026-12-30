/* Events, semaphores, threads and waits, one small lock per object.
   A signal hands the object straight to the first waiter that can take it, as Windows
   does, so only that thread wakes. Objects are never freed, only reused: a pointer read
   from the table without a lock stays valid, and o->handle says whether it is still ours. */
enum { W_WAITING = 0, W_RECHECK = 1, W_TIMEOUT = 2, W_GRANTED = 16 };   /* W_GRANTED + index */
extern _Thread_local int pc_audio_timing;
extern _Thread_local uint64_t pc_audio_grant;
typedef struct Waiter { _Atomic uint32_t state; int all, timed; uint64_t grant; } Waiter;
typedef struct WaitNode { struct WaitNode *next, **prev; Waiter *w; uint32_t index; } WaitNode;   /* prev: NULL when not in a list */
typedef struct WinHandleObj {
    os_unfair_lock lock;
    WinHandleKind kind;
    uint64_t handle;                                   /* 0: closed */
    int32_t count, max;                                /* event and thread: 0 or 1 */
    int manual;                                        /* stays signaled: manual-reset event, thread */
    WaitNode *head, **tail;
    pthread_t tid;
    int joined, detached, suspended, fd, priority;
    struct WinHandleObj *free_next;
} __attribute__((aligned(128))) WinHandleObj;
#define WH_MAX 8192
static WinHandleObj *_Atomic g_wh_slots[WH_MAX];
/* Numbered as on Windows: multiples of 4, whose low two bits mean nothing. The game relies on
   it: with consecutive numbers it hung at start-up or not depending on how many came first. */
#define WH_HANDLE(at) (((uint64_t)(at) + 0x100) << 2)
#define WH_AT(h) (((uint64_t)(h) >> 2) - 0x100)
static pthread_mutex_t g_wh_mu = PTHREAD_MUTEX_INITIALIZER;   /* the table, the free list, thread start; never taken by a wait */
static pthread_cond_t g_wh_start = PTHREAD_COND_INITIALIZER;
static WinHandleObj *g_wh_free;
static uint32_t g_wh_next;

static uint64_t wh_new(WinHandleKind kind, int32_t count, int32_t max, int manual, WinHandleObj **out) {
    pthread_mutex_lock(&g_wh_mu);
    WinHandleObj *o = g_wh_free;
    if (o) g_wh_free = o->free_next;
    else if (posix_memalign((void **)&o, 128, sizeof *o)) abort();
    else memset(o, 0, sizeof *o);
    uint64_t h = 0;
    for (uint32_t i = 0; i < WH_MAX && !h; i++) {
        uint32_t at = (g_wh_next + i) % WH_MAX;
        if (atomic_load_explicit(&g_wh_slots[at], memory_order_relaxed)) continue;
        h = WH_HANDLE(at);
        g_wh_next = at + 1;
        os_unfair_lock_lock(&o->lock);
        o->kind = kind; o->count = count; o->max = max; o->manual = manual;
        o->head = NULL; o->tail = &o->head;
        o->joined = o->detached = o->suspended = o->priority = 0; o->fd = -1; o->handle = h;
        os_unfair_lock_unlock(&o->lock);
        atomic_store_explicit(&g_wh_slots[at], o, memory_order_release);
    }
    if (!h) { o->free_next = g_wh_free; g_wh_free = o; }
    pthread_mutex_unlock(&g_wh_mu);
    if (out) *out = o;
    return h;
}
/* The object, locked, or NULL. */
static WinHandleObj *wh_lock(uint64_t h) {
    if (WH_AT(h) >= WH_MAX) return NULL;
    WinHandleObj *o = atomic_load_explicit(&g_wh_slots[WH_AT(h)], memory_order_acquire);
    if (!o) return NULL;
    os_unfair_lock_lock(&o->lock);
    if (o->handle == (h & ~3ull)) return o;
    os_unfair_lock_unlock(&o->lock);
    return NULL;
}
static void node_add(WinHandleObj *o, WaitNode *n) { n->next = NULL; n->prev = o->tail; *o->tail = n; o->tail = &n->next; }
static void node_del(WinHandleObj *o, WaitNode *n) {
    if (!n->prev) return;
    *n->prev = n->next;
    if (n->next) n->next->prev = n->prev; else o->tail = n->prev;
    n->prev = NULL;
}
static int waiter_set(Waiter *w, uint32_t to) {
    uint32_t was = W_WAITING;
    return atomic_compare_exchange_strong_explicit(&w->state, &was, to, memory_order_acq_rel, memory_order_acquire);
}
/* o locked, just signaled. Gives it to waiters in order; collects whom to wake. */
#define WAKE_MAX 64
static int wh_grant(WinHandleObj *o, Waiter **wake) {
    int n = 0;
    for (WaitNode *k = o->head, *next; k && o->count > 0 && n < WAKE_MAX; k = next) {
        next = k->next;
        Waiter *w = k->w;
        if (w->all) { if (waiter_set(w, W_RECHECK)) wake[n++] = w; continue; }   /* it looks at all its objects itself */
        uint32_t index = k->index;
        node_del(o, k);                               /* k may be gone once the state is set */
        /* Only a single-object waiter can be timed. The object's lock serializes
           grants. Publish the timestamp before releasing the waiter. */
        if (w->timed) w->grant = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (waiter_set(w, W_GRANTED + index)) { wake[n++] = w; if (!o->manual) o->count--; }
    }
    return n;
}
static void wake_all(Waiter **wake, int n) { for (int i = 0; i < n; i++) os_sync_wake_by_address_any(&wake[i]->state, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE); }
/* o locked on entry, unlocked on return. */
static void wh_signal(WinHandleObj *o, int32_t add) {
    Waiter *wake[WAKE_MAX];
    if (o->kind == WH_SEMAPHORE) o->count += add; else o->count = 1;
    for (;;) {
        int n = o->head ? wh_grant(o, wake) : 0;
        int more = n == WAKE_MAX;                     /* the list is long: wake these, then go on */
        uint64_t h = o->handle;
        os_unfair_lock_unlock(&o->lock);
        wake_all(wake, n);
        if (!more || !(o = wh_lock(h))) return;
    }
}
/* Waiters outlive the wait: a late wake may still name one. */
static Waiter *waiter_mine(void) {
    static _Thread_local Waiter *mine;
    if (!mine && !(mine = calloc(1, 128))) abort();
    return mine;
}
static int waiter_sleep(Waiter *w, uint32_t ms, uint64_t end) {      /* 0: time is up */
    while (atomic_load_explicit(&w->state, memory_order_acquire) == W_WAITING) {
        if (ms == UINT32_MAX) { os_sync_wait_on_address(&w->state, W_WAITING, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE); continue; }
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (now >= end) return !waiter_set(w, W_TIMEOUT);
        os_sync_wait_on_address_with_timeout(&w->state, W_WAITING, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE, OS_CLOCK_MACH_ABSOLUTE_TIME, end - now);
    }
    return 1;
}
static uint64_t deadline_ns(uint32_t ms) { return ms && ms != UINT32_MAX ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + ms * 1000000ULL : 0; }
static void wh_take(WinHandleObj *o) { if (!o->manual) o->count--; }

/* Wait for all: every object is locked, in address order, before any is taken. */
static int all_take(WinHandleObj **o, const uint64_t *h, uint32_t n) {
    uint32_t i, ok = 1;
    for (i = 0; i < n; i++) if (o[i]) os_unfair_lock_lock(&o[i]->lock);
    for (i = 0; i < n; i++) if (o[i] && o[i]->handle == h[i] && o[i]->count <= 0) ok = 0;
    if (ok) for (i = 0; i < n; i++) if (o[i] && o[i]->handle == h[i]) wh_take(o[i]);
    for (i = n; i-- > 0; ) if (o[i]) os_unfair_lock_unlock(&o[i]->lock);
    return ok;
}
static uint32_t wait_all_objects(const uint64_t *handles, uint32_t n, uint32_t ms) {
    WinHandleObj *o[64]; uint64_t h[64]; WaitNode node[64];
    for (uint32_t i = 0; i < n; i++) {                /* unknown handles count as signaled, as before */
        WinHandleObj *x = WH_AT(handles[i]) < WH_MAX ? atomic_load_explicit(&g_wh_slots[WH_AT(handles[i])], memory_order_acquire) : NULL;
        uint32_t k = i;
        for (; k && o[k - 1] > x; k--) { o[k] = o[k - 1]; h[k] = h[k - 1]; }
        o[k] = x; h[k] = handles[i];
    }
    for (uint32_t i = 1; i < n; i++) if (o[i] && o[i] == o[i - 1]) { win32_set_last_error(87); return 0xFFFFFFFFU; }
    if (all_take(o, h, n)) return 0;
    if (!ms) return 0x102;
    uint64_t end = deadline_ns(ms);
    Waiter *w = waiter_mine();
    w->all = 1;
    atomic_store_explicit(&w->state, W_WAITING, memory_order_relaxed);
    for (uint32_t i = 0; i < n; i++) {
        node[i] = (WaitNode){ .w = w, .index = i };
        if (!o[i]) continue;
        os_unfair_lock_lock(&o[i]->lock);
        if (o[i]->handle == h[i]) node_add(o[i], &node[i]);
        os_unfair_lock_unlock(&o[i]->lock);
    }
    uint32_t r;
    for (;;) {
        atomic_store_explicit(&w->state, W_WAITING, memory_order_seq_cst);   /* before looking: a later signal is not lost */
        if (all_take(o, h, n)) { r = 0; break; }
        if (!waiter_sleep(w, ms, end)) { r = 0x102; break; }
    }
    for (uint32_t i = 0; i < n; i++) if (o[i]) {
        os_unfair_lock_lock(&o[i]->lock);
        node_del(o[i], &node[i]);
        os_unfair_lock_unlock(&o[i]->lock);
    }
    return r;
}
static uint32_t wait_handles_impl(const uint64_t *handles, uint32_t n, int all, uint32_t ms) {
    if (!n || n > 64) return 0xFFFFFFFFU;
    if (all && n > 1) return wait_all_objects(handles, n, ms);
    for (uint32_t i = 0; i < n; i++) {
        WinHandleObj *o = wh_lock(handles[i]);
        if (!o) return i;                             /* a mutex or unknown handle: signaled, as before */
        int got = o->count > 0;
        if (got) wh_take(o);
        os_unfair_lock_unlock(&o->lock);
        if (got) return i;
    }
    if (!ms) return 0x102;
    uint64_t end = deadline_ns(ms);
    WaitNode node[64]; WinHandleObj *o[64];
    Waiter *w = waiter_mine();
    w->all = 0;
    w->timed = n == 1 && pc_audio_timing;
    w->grant = 0;
    atomic_store_explicit(&w->state, W_WAITING, memory_order_relaxed);
    uint32_t added = 0;
    for (; added < n; added++) {
        WinHandleObj *x = o[added] = wh_lock(handles[added]);
        if (!x) { waiter_set(w, W_GRANTED + added); break; }
        if (x->count > 0) {                           /* signaled since: take it unless another object came first */
            if (waiter_set(w, W_GRANTED + added)) wh_take(x);
            os_unfair_lock_unlock(&x->lock);
            break;
        }
        node[added] = (WaitNode){ .w = w, .index = added };
        node_add(x, &node[added]);
        os_unfair_lock_unlock(&x->lock);
        if (atomic_load_explicit(&w->state, memory_order_relaxed) != W_WAITING) { added++; break; }
    }
    if (added == n) waiter_sleep(w, ms, end);
    uint32_t s = atomic_load_explicit(&w->state, memory_order_acquire);
    uint32_t got = s >= W_GRANTED ? s - W_GRANTED : UINT32_MAX;
    if (got == 0 && w->timed) pc_audio_grant = w->grant;
    for (uint32_t i = 0; i < added; i++) if (i != got) {        /* the granted node left its list already */
        os_unfair_lock_lock(&o[i]->lock);
        node_del(o[i], &node[i]);
        os_unfair_lock_unlock(&o[i]->lock);
    }
    return got == UINT32_MAX ? 0x102 : got;
}

static void w_CreateEventA(CPU64 *c, void *ud) { (void)ud; c->rax = wh_new(WH_EVENT, c->r8 != 0, 1, c->rdx != 0, NULL); }
static void w_CreateEventExA(CPU64 *c, void *ud) { (void)ud; c->rax = wh_new(WH_EVENT, (c->r8 & 2) != 0, 1, (c->r8 & 1) != 0, NULL); }
static void w_CreateSemaphoreA(CPU64 *c, void *ud) { (void)ud; c->rax = wh_new(WH_SEMAPHORE, (int32_t)c->rdx, (int32_t)c->r8 > 0 ? (int32_t)c->r8 : INT32_MAX, 0, NULL); }
static void w_SetEvent(CPU64 *c, void *ud) {
    (void)ud;
    WinHandleObj *o = wh_lock(c->rcx);
    if (o && o->kind == WH_EVENT) { wh_signal(o, 0); c->rax = 1; return; }
    if (o) os_unfair_lock_unlock(&o->lock);
    c->rax = 0;
}
static void w_ResetEvent(CPU64 *c, void *ud) {
    (void)ud;
    WinHandleObj *o = wh_lock(c->rcx);
    c->rax = o && o->kind == WH_EVENT;
    if (c->rax) o->count = 0;
    if (o) os_unfair_lock_unlock(&o->lock);
}
static void w_ReleaseSemaphore(CPU64 *c, void *ud) {
    (void)ud;
    int32_t add = (int32_t)c->rdx;
    WinHandleObj *o = wh_lock(c->rcx);
    c->rax = 0;
    if (!o) return;
    if (o->kind != WH_SEMAPHORE || add <= 0 || (int64_t)o->count + add > o->max) {
        os_unfair_lock_unlock(&o->lock);
        win32_set_last_error(298);                    /* ERROR_TOO_MANY_POSTS */
        return;
    }
    if (c->r8) W32(c->r8, (uint32_t)o->count);
    wh_signal(o, add);
    c->rax = 1;
}
