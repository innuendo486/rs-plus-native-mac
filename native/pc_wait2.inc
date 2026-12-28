/* ---- Threads ---- */
typedef struct { uint64_t fn, param; WinHandleObj *ho; uint64_t handle; } WinThreadStart;
static _Thread_local WinHandleObj *wh_self;
/* Windows priority to QoS. The default class ranks below everything the user waits for. */
_Thread_local int pc_realtime;                        /* pc_audio.c: real-time threads stay so */
static void priority_self(int p) {
    if (pc_realtime) return;
    pthread_set_qos_class_self_np(p >= 1 ? QOS_CLASS_USER_INTERACTIVE : p >= -1 ? QOS_CLASS_USER_INITIATED : QOS_CLASS_UTILITY, p == 1 ? -5 : 0);
}
void pc_priority_self(int p) { priority_self(p); }
static void wh_put_locked(WinHandleObj *o) { o->free_next = g_wh_free; g_wh_free = o; }     /* g_wh_mu held */
static void *win_thread_tramp(void *p) {
    WinThreadStart st = *(WinThreadStart *)p;
    free(p);
    pthread_mutex_lock(&g_wh_mu);
    while (st.ho->suspended > 0) pthread_cond_wait(&g_wh_start, &g_wh_mu);
    int priority = st.ho->priority;
    pthread_mutex_unlock(&g_wh_mu);
    wh_self = st.ho;
    priority_self(priority);
    CPU64 cpu;
    rt_init_thread_cpu(&cpu, 4 * 1024 * 1024);
    pc_thread_attach(&cpu);
    uint64_t r = rt_invoke_win64(&cpu, st.fn, st.param, 0, 0, 0, 0, 0);
    if (cpu.halted) r = (uint32_t)cpu.exit_code;
    rt_destroy_thread_cpu(&cpu);
    pthread_mutex_lock(&g_wh_mu);
    os_unfair_lock_lock(&st.ho->lock);
    if (st.ho->handle == st.handle) wh_signal(st.ho, 0);       /* unlocks */
    else { os_unfair_lock_unlock(&st.ho->lock); wh_put_locked(st.ho); }  /* closed while running: ours to give back */
    pthread_mutex_unlock(&g_wh_mu);
    return (void *)(uintptr_t)r;
}
static void w_CreateThread(CPU64 *c, void *ud) {
    (void)ud;
    WinHandleObj *o;
    uint64_t tid_out = win64_arg_i(c, 5), tid = 0, h = wh_new(WH_THREAD, 0, 1, 1, &o);
    WinThreadStart *st = malloc(sizeof *st);
    if (!h || !st) abort();
    *st = (WinThreadStart){ c->r8, c->r9, o, h };
    pthread_mutex_lock(&g_wh_mu);                              /* the thread waits here until its object is complete */
    o->suspended = (win64_arg_i(c, 4) & 4) != 0;
    if (pc_thread_create(&o->tid, win_thread_tramp, st)) abort();
    pthread_threadid_np(o->tid, &tid);
    pthread_mutex_unlock(&g_wh_mu);
    if (tid_out) W32(tid_out, (uint32_t)tid);
    c->rax = h;
}
static void w_ResumeThread(CPU64 *c, void *ud) {
    (void)ud;
    pthread_mutex_lock(&g_wh_mu);
    WinHandleObj *o = wh_lock(c->rcx);
    c->rax = 0;
    if (o) {
        if (o->kind == WH_THREAD && o->suspended > 0) { c->rax = (uint32_t)o->suspended--; pthread_cond_broadcast(&g_wh_start); }
        os_unfair_lock_unlock(&o->lock);
    }
    pthread_mutex_unlock(&g_wh_mu);
}
static void w_SetThreadPriority(CPU64 *c, void *ud) {
    (void)ud;
    int p = (int32_t)c->rdx;
    c->rax = 1;
    if (c->rcx == (uint64_t)-2LL) { if (wh_self) wh_self->priority = p; priority_self(p); return; }
    pthread_mutex_lock(&g_wh_mu);
    WinHandleObj *o = wh_lock(c->rcx);
    if (o) {
        o->priority = p;                                       /* read when it starts */
        if (o == wh_self) priority_self(p);                    /* macOS lets a thread set only its own class */
        os_unfair_lock_unlock(&o->lock);
    }
    pthread_mutex_unlock(&g_wh_mu);
}

/* ---- Waits ---- */
static uint32_t wait_one(uint64_t h, uint32_t ms) {
    uint32_t r = wait_handles_impl(&h, 1, 0, ms);
    if (r) return r;
    WinHandleObj *o = WH_AT(h) < WH_MAX ? atomic_load_explicit(&g_wh_slots[WH_AT(h)], memory_order_acquire) : NULL;
    if (o && o->kind == WH_THREAD && (o = wh_lock(h))) {       /* let it finish leaving, once */
        int join = o->kind == WH_THREAD && !o->joined && !o->detached;
        pthread_t t = o->tid;
        if (join) o->joined = 1;
        os_unfair_lock_unlock(&o->lock);
        if (join) pthread_join(t, NULL);
    }
    return 0;
}
static void w_WaitForSingleObject(CPU64 *c, void *ud) { (void)ud; c->rax = wait_one(c->rcx, (uint32_t)c->rdx); }
static void w_SignalObjectAndWait(CPU64 *c, void *ud) {        /* PortAudio's thread start and stop */
    (void)ud;
    uint64_t wait = c->rdx, ms = c->r8;
    WinHandleObj *o = wh_lock(c->rcx);
    if (!o) { c->rax = 0xFFFFFFFFU; win32_set_last_error(6); return; }
    wh_signal(o, 1);
    c->rax = wait_one(wait, (uint32_t)ms);
}
static void w_WaitForMultipleObjects(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t n = (uint32_t)c->rcx;
    if (!n || n > 64 || !c->rdx) { c->rax = 0xFFFFFFFFU; return; }
    uint64_t h[64];
    memcpy(h, RT_PTR(c->rdx), n * 8);
    c->rax = wait_handles_impl(h, n, c->r8 != 0, (uint32_t)c->r9);
}
static void w_GetExitCodeThread(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = c->rdx != 0;
    if (!c->rdx) return;
    WinHandleObj *o = wh_lock(c->rcx);
    W32(c->rdx, o && o->kind == WH_THREAD && !o->count ? 259 : 0);
    if (o) os_unfair_lock_unlock(&o->lock);
}
static void w_CloseHandle(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = 1;
    if (win32_close_file_mapping(c->rcx)) return;
    int fd = win32_handle_to_fd(c->rcx);
    if (fd >= 0) { if (fd > 2) close(fd); return; }
    pthread_mutex_lock(&g_wh_mu);
    WinHandleObj *o = wh_lock(c->rcx);
    if (!o) { pthread_mutex_unlock(&g_wh_mu); return; }
    atomic_store_explicit(&g_wh_slots[WH_AT(c->rcx)], NULL, memory_order_release);
    int running = o->kind == WH_THREAD && !o->count;
    if (o->kind == WH_THREAD && !o->joined && !o->detached) { o->detached = 1; pthread_detach(o->tid); }
    Waiter *wake[WAKE_MAX];
    int n = 0;
    for (WaitNode *k; (k = o->head) && n < WAKE_MAX; ) {       /* waits on a closed handle end, as before */
        Waiter *w = k->w; uint32_t index = k->index;
        node_del(o, k);
        if (waiter_set(w, w->all ? W_RECHECK : W_GRANTED + index)) wake[n++] = w;
    }
    o->handle = 0;
    os_unfair_lock_unlock(&o->lock);
    wake_all(wake, n);
    if (!running) wh_put_locked(o);
    pthread_mutex_unlock(&g_wh_mu);
}

/* ---- MsgWaitForMultipleObjects ----
   Only the thread that owns the window has input. SDL finds events only when asked, so
   that thread asks every few milliseconds; a message sent from another thread ends the wait
   at once. Other threads just wait for the handles. */
#define INPUT_MS 4
int pc_is_window_thread(void);     /* pc_app.c */
int pc_sent_waiting(void);
static void pump_sdl_to_msgq(void);
static int g_msg_head, g_msg_tail;
static _Atomic uint64_t g_wh_sent;  /* auto-reset event: a sent message is queued */
static void msg_push(uint64_t hwnd, uint32_t wm, uint64_t wp, uint64_t lp);
void pc_msg_push(uint64_t hwnd, uint32_t wm, uint64_t wp, uint64_t lp) { msg_push(hwnd, wm, wp, lp); }
void pc_wake_window_thread(void) {
    uint64_t h = atomic_load(&g_wh_sent);
    WinHandleObj *o = h ? wh_lock(h) : NULL;
    if (o) wh_signal(o, 0);
}
static void w_MsgWaitForMultipleObjects(CPU64 *c, void *ud) {  /* (n, handles, all, ms, mask) */
    (void)ud;
    uint32_t n = (uint32_t)c->rcx, ms = (uint32_t)c->r9;
    uint64_t h[64];
    if (n > 62) { c->rax = 0xFFFFFFFFU; return; }
    if (n) memcpy(h, RT_PTR(c->rdx), n * 8);
    int all = c->r8 != 0;
    static atomic_int said;
    if (getenv("PC_STARTUP_TRACE") && atomic_fetch_add(&said, 1) < 3)
        fprintf(stderr, "[msg] wait for %u handles or input, %d ms, mask %#x, window thread %d\n", n, (int)ms, (uint32_t)win64_arg_i(c, 4), pc_is_window_thread());
    if (!pc_is_window_thread()) { c->rax = wait_handles_impl(h, n, all, ms); return; }
    if (!atomic_load(&g_wh_sent)) atomic_store(&g_wh_sent, wh_new(WH_EVENT, 0, 1, 0, NULL));
    h[n] = atomic_load(&g_wh_sent);
    uint64_t end = deadline_ns(ms);
    for (;;) {
        pump_sdl_to_msgq();
        if (g_msg_head != g_msg_tail || pc_sent_waiting()) { c->rax = n; return; }
        uint32_t slice = INPUT_MS;
        if (ms != UINT32_MAX) {
            uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            uint64_t left = ms && end > now ? (end - now + 999999) / 1000000 : 0;
            if (left < slice) slice = (uint32_t)left;
        }
        uint32_t r = wait_handles_impl(h, n + 1, 0, slice);    /* the game never asks for all here */
        if (r != 0x102) { c->rax = r; return; }
        if (!slice) { c->rax = 0x102; return; }
    }
}
/* win32_crt_extra.c registers stubs under some of these names later, so pc_register_core calls this. */
void pc_register_waits(void) {
    rt_register_shim("SetThreadPriority", w_SetThreadPriority, NULL);
    rt_register_shim("SignalObjectAndWait", w_SignalObjectAndWait, NULL);
    rt_register_shim("MsgWaitForMultipleObjects", w_MsgWaitForMultipleObjects, NULL);
}
