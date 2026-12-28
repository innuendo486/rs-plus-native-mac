/* Application-level services: the pieces of the pinned runtime this game does
   not use are left out of the link, and Ubisoft Connect reports itself absent. */
#include "pc_native.h"
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void rt_register_vulkan64(void) {}
void rt_register_cairo_pango_64(void) {}
void rt_register_v8_jsc_64(void) {}
void rt_register_libc64(void) {}
void rt_register_sdl2_64(void) {}
void rt_register_hostfxr_dotnet(void) {}
void rt_register_opengl(void) {}
RTShimFn mono_bridge_find_shim(const char *name, void **ud) { (void)name; (void)ud; return NULL; }

/* A message box means the program has something to say before it gives up.
   Print it and answer with the default button. */
static void w_MessageBox(CPU64 *c, void *ud) {
    char text[2048] = "", title[256] = "";
    if (ud) {
        if (c->rdx) win32_w16_to_u8(RT_PTR(c->rdx), text, sizeof text);
        if (c->r8) win32_w16_to_u8(RT_PTR(c->r8), title, sizeof title);
    } else {
        if (c->rdx) snprintf(text, sizeof text, "%s", (char *)RT_PTR(c->rdx));
        if (c->r8) snprintf(title, sizeof title, "%s", (char *)RT_PTR(c->r8));
    }
    fprintf(stderr, "[message box] %s: %s\n", title, text);
    /* An error dialog is where the game gives up; show the lifted call chain
       that led here, the same way the crash reporter does. */
    fprintf(stderr, "  guest return addresses on the stack:");
    for (int i = 0, k = 0; i < 400 && k < 48; i++) {
        uint64_t v = R64(c->rsp + i * 8);
        if (v - PC_WINDOWS < PC_IMAGE_SIZE) v = v - PC_WINDOWS + PC_IMAGE;
        if (v > PC_IMAGE + 0x1000 && v < PC_DATA)
            fprintf(stderr, "%s%llx", k++ % 8 ? " " : "\n   ", (unsigned long long)v);
    }
    fprintf(stderr, "\n");
    static const uint8_t first[] = { 1, 1, 3, 6, 6, 4, 2 };   /* OK OK Abort Yes Yes Retry Cancel */
    c->rax = first[(c->r9 & 15) < 7 ? c->r9 & 15 : 0];
}

/* An ordinary interactive, visible window station: WSF_VISIBLE set. */
static void w_GetUserObjectInformationW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t idx = (uint32_t)c->rdx, need = 0;
    const void *src = NULL;
    static const uint32_t flags[3] = { 0, 0, 1 };   /* fInherit, reserved, dwFlags=WSF_VISIBLE */
    static const uint16_t name[] = u"WinSta0";
    static const uint16_t type[] = u"Desktop";
    switch (idx) {
        case 1: src = flags; need = sizeof flags; break;    /* UOI_FLAGS */
        case 2: src = name; need = sizeof name; break;      /* UOI_NAME */
        case 3: src = type; need = sizeof type; break;      /* UOI_TYPE */
        default: win32_set_last_error(87); c->rax = 0; return;
    }
    if (win64_arg_i(c, 4)) W32(win64_arg_i(c, 4), need);
    if ((uint32_t)c->r9 < need || !c->r8) { win32_set_last_error(122); c->rax = 0; return; }
    memcpy(RT_PTR(c->r8), src, need);
    c->rax = 1;
}

extern uint32_t win32_current_tid(void);
/* ---- SendMessage ----
   A window procedure runs on the thread that made the window. A message sent from another
   thread waits until that thread asks for messages (or itself waits for an answer). */
typedef struct Sent { struct Sent *next; uint64_t hwnd, msg, wp, lp, result; int done; } Sent;
static Sent *sent_head, **sent_tail = &sent_head;
static pthread_mutex_t sent_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sent_cv = PTHREAD_COND_INITIALIZER;
static pthread_t window_thread;                 /* the game has one window thread */
static int window_made;
typedef struct { RTShimFn fn; void *ud; } Shim;
static uint64_t wndproc_call(CPU64 *c, uint64_t hwnd, uint64_t msg, uint64_t wp, uint64_t lp) {
    uint64_t fn = win32_get_wndproc(hwnd);
    return fn > 0x10000 ? rt_invoke_win64(c, fn, hwnd, msg, wp, lp, 0, 0) : 0;
}
static void sent_run(CPU64 *c) {                /* sent_mu held; window thread only */
    while (sent_head) {
        Sent *s = sent_head;
        if (!(sent_head = s->next)) sent_tail = &sent_head;
        pthread_mutex_unlock(&sent_mu);
        uint64_t r = wndproc_call(c, s->hwnd, s->msg, s->wp, s->lp);
        pthread_mutex_lock(&sent_mu);
        s->result = r;
        s->done = 1;
        pthread_cond_broadcast(&sent_cv);
    }
}
static void sent_check(CPU64 *c) {
    pthread_mutex_lock(&sent_mu);
    if (window_made && pthread_equal(window_thread, pthread_self())) sent_run(c);
    pthread_mutex_unlock(&sent_mu);
}
extern void pc_wake_window_thread(void);         /* pc_wait2.inc */
static void w_send_message(CPU64 *c, void *ud) {
    (void)ud;
    Sent s = { .hwnd = c->rcx, .msg = (uint32_t)c->rdx, .wp = c->r8, .lp = c->r9 };
    pthread_mutex_lock(&sent_mu);
    int here = !window_made || pthread_equal(window_thread, pthread_self());
    if (!here && win32_get_wndproc(s.hwnd)) {
        *sent_tail = &s;
        sent_tail = &s.next;
        pc_wake_window_thread();
        uint64_t t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        while (!s.done) pthread_cond_wait(&sent_cv, &sent_mu);
        t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t;
        static uint64_t total, worst;           /* under sent_mu */
        static unsigned n;
        total += t;
        if (t > worst) worst = t;
        if (++n % 500 == 0 && getenv("PC_STARTUP_TRACE")) {
            fprintf(stderr, "[msg] 500 messages from other threads waited %.3f ms on average, %.1f ms at most\n", total / 500e6, worst / 1e6);
            total = worst = 0;
        }
    }
    pthread_mutex_unlock(&sent_mu);
    c->rax = here ? wndproc_call(c, s.hwnd, s.msg, s.wp, s.lp) : s.result;
}
/* ---- PostMessage ----
   Queued here, because only the window thread may touch the runtime's message queue. */
typedef struct Posted { struct Posted *next; uint64_t hwnd, msg, wp, lp; uint32_t tid; } Posted;      /* tid: for that thread, 0: for the window */
static Posted *posted_head, **posted_tail = &posted_head;      /* sent_mu */
extern void win32_poll_audio_callbacks(CPU64 *c);
static uint32_t window_tid;
extern void pc_msg_push(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp);   /* pc_wait2.inc */
static void w_post_message(CPU64 *c, void *ud) {
    Posted *p = calloc(1, sizeof *p);
    if (!p) abort();
    *p = (Posted){ .hwnd = ud ? 0 : c->rcx, .msg = (uint32_t)c->rdx, .wp = c->r8, .lp = c->r9 };
    pthread_mutex_lock(&sent_mu);
    if (ud && (uint32_t)c->rcx != window_tid) p->tid = (uint32_t)c->rcx;      /* PostThreadMessage */
    *posted_tail = p;
    posted_tail = &p->next;
    pc_wake_window_thread();
    pthread_mutex_unlock(&sent_mu);
    c->rax = 1;
}
/* ---- Devices plugged in and out ----
   The game's window asks for these with RegisterDeviceNotification. It finds a keyboard without
   them, but does not open one that came after the start. */
static uint64_t device_window;                                 /* sent_mu */
static void w_register_device(CPU64 *c, void *ud) {
    pthread_mutex_lock(&sent_mu);
    device_window = ud ? 0 : c->rcx;                /* ud: Unregister */
    pthread_mutex_unlock(&sent_mu);
    c->rax = ud ? 1 : 0x44455631;
}
void pc_device_change(int came) {
    /* DEV_BROADCAST_DEVICEINTERFACE_A for the class every sound and MIDI device has, KSCATEGORY_AUDIO */
    static struct { uint32_t size, type, reserved, class[4]; char name[36]; } what = {
        sizeof what, 5, 0, { 0x6994ad04, 0x11d093ef, 0xa000cca3, 0x963122c9 }, "\\\\?\\USB#MIDI#keyboard" };
    pthread_mutex_lock(&sent_mu);
    for (int i = 0; device_window && i < 2; i++) {
        Posted *p = calloc(1, sizeof *p);
        if (!p) abort();
        /* WM_DEVICECHANGE: this one arrived or left, then: the devices changed */
        *p = (Posted){ .hwnd = device_window, .msg = 0x219, .wp = i ? 7 : came ? 0x8000 : 0x8004, .lp = i ? 0 : (uint64_t)(uintptr_t)&what };
        *posted_tail = p;
        posted_tail = &p->next;
    }
    if (device_window) pc_wake_window_thread();
    pthread_mutex_unlock(&sent_mu);
}
static void posted_deliver(void) {
    pthread_mutex_lock(&sent_mu);
    Posted *p = NULL, **end = &p;
    for (Posted **at = &posted_head; *at; ) {
        Posted *q = *at;
        if (q->tid) { at = &q->next; continue; }
        *at = q->next;
        if (posted_tail == &q->next) posted_tail = at;
        q->next = NULL;
        *end = q;
        end = &q->next;
    }
    pthread_mutex_unlock(&sent_mu);
    while (p) {
        Posted *next = p->next;
        pc_msg_push(p->hwnd, (uint32_t)p->msg, p->wp, p->lp);
        free(p);
        p = next;
    }
}
/* PeekMessage on another thread: (msg, hwnd, first, last, remove). */
static int posted_peek(CPU64 *c) {
    uint32_t me = (uint32_t)win32_current_tid();
    int found = 0;
    pthread_mutex_lock(&sent_mu);
    for (Posted **at = &posted_head; *at && !found; at = &(*at)->next) {
        Posted *q = *at;
        if (q->tid != me || ((c->r8 || c->r9) && (q->msg < (uint32_t)c->r8 || q->msg > (uint32_t)c->r9))) continue;
        found = 1;
        memset(RT_PTR(c->rcx), 0, 48);
        W32(c->rcx + 8, (uint32_t)q->msg); W64(c->rcx + 16, q->wp); W64(c->rcx + 24, q->lp);
        if (win64_arg_i(c, 4) & 1) {
            *at = q->next;
            if (posted_tail == &q->next) posted_tail = at;
            free(q);
        }
        break;
    }
    pthread_mutex_unlock(&sent_mu);
    return found;
}
/* These run whatever was sent to the window first, as on Windows. The runtime has one message
   queue, but on Windows every thread has its own: the game's main loop also asks for messages,
   and would take the window's away and drop them. */
static void w_pump(CPU64 *c, void *ud) {
    const Shim *next = ud;
    uint64_t rcx = c->rcx, rdx = c->rdx, r8 = c->r8, r9 = c->r9;
    if (window_made && !pthread_equal(window_thread, pthread_self())) {
        int found = c->rcx ? posted_peek(c) : 0;
        win32_poll_audio_callbacks(c);
        c->rax = found;
        return;
    }
    sent_check(c);
    posted_deliver();
    c->rcx = rcx; c->rdx = rdx; c->r8 = r8; c->r9 = r9;
    next->fn(c, next->ud);
}
/* For MsgWaitForMultipleObjects (pc_wait2.inc). */
int pc_is_window_thread(void) { return window_made && pthread_equal(window_thread, pthread_self()); }
int pc_sent_waiting(void) {
    pthread_mutex_lock(&sent_mu);
    int any = sent_head != NULL;
    for (Posted *p = posted_head; p && !any; p = p->next) any = !p->tid;
    pthread_mutex_unlock(&sent_mu);
    return any;
}
static void w_make_window(CPU64 *c, void *ud) {
    const Shim *next = ud;
    pthread_mutex_lock(&sent_mu);
    if (!window_made) { window_thread = pthread_self(); window_tid = (uint32_t)win32_current_tid(); }
    window_made = 1;
    pthread_mutex_unlock(&sent_mu);
    next->fn(c, next->ud);
}
static void wrap(const char *name, RTShimFn fn) {
    static Shim shims[8];
    static int n;
    Shim *s = &shims[n];
    if (n < 8 && (s->fn = rt_find_shim(name, &s->ud))) { n++; rt_register_shim(name, fn, s); }
}
static void send_message_register(void) {
    rt_register_shim("SendMessageA", w_send_message, NULL);
    rt_register_shim("SendMessageW", w_send_message, NULL);
    rt_register_shim("PostMessageA", w_post_message, NULL);
    rt_register_shim("PostMessageW", w_post_message, NULL);
    rt_register_shim("PostThreadMessageA", w_post_message, (void *)1);
    rt_register_shim("RegisterDeviceNotificationA", w_register_device, NULL);
    rt_register_shim("UnregisterDeviceNotification", w_register_device, (void *)1);
    wrap("PeekMessageA", w_pump);
    wrap("PeekMessageW", w_pump);
    wrap("CreateWindowExA", w_make_window);
    wrap("CreateWindowExW", w_make_window);
}

#if PC_GAME
/* ---- Starting Rocksmith Workshop ----
   The sandbox lets the game start nothing. It leaves a request in the run folder; the launcher starts the Workshop
   next to it and notes when it has been closed. */
static uint64_t workshop;                                      /* an event that stands for its process */
static void event_call(const char *name, CPU64 *t) { void *ud; RTShimFn fn = rt_find_shim(name, &ud); if (fn) fn(t, ud); }
static void *workshop_watch(void *arg) {
    static CPU64 t;
    (void)arg;
    pthread_setname_np("workshop");
    while (access("workshop-ended", F_OK)) usleep(300000);
    t.rcx = workshop;
    event_call("SetEvent", &t);
    fprintf(stderr, "[workshop] closed\n");
    return NULL;
}
static int workshop_start(const char *what, const char *args) {
    if ((!what || !strstr(what, "RSWorkshop.exe")) && (!args || !strstr(args, "RSWorkshop.exe"))) return 0;
    const char *language = args ? strstr(args, "-Language=") : NULL;
    int n = 0;
    if (language) while (language[n] && (isalnum((unsigned char)language[n]) || strchr("-_=", language[n]))) n++;
    static CPU64 t;
    if (!workshop) { memset(&t, 0, sizeof t); t.rdx = 1; event_call("CreateEventA", &t); workshop = t.rax; }
    memset(&t, 0, sizeof t); t.rcx = workshop;
    event_call("ResetEvent", &t);
    unlink("workshop-ended");
    FILE *f = fopen("workshop-start.new", "w");
    if (!f) return 0;
    fprintf(f, "%.*s\n", n, language ? language : "");
    fclose(f);
    if (rename("workshop-start.new", "workshop-start")) return 0;
    fprintf(stderr, "[workshop] asked for\n");
    pthread_t w;
    if (!pthread_create(&w, NULL, workshop_watch, NULL)) pthread_detach(w);
    return 1;
}
static void w_CreateProcess(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t info = win64_arg_i(c, 9);
    int ok = workshop_start(c->rcx ? RT_PTR(c->rcx) : NULL, c->rdx ? RT_PTR(c->rdx) : NULL);
    if (ok && info) { W64(info, workshop); W64(info + 8, workshop); W32(info + 16, 0x5753); W32(info + 20, 0x5754); }
    c->rax = (uint64_t)ok;
    if (!ok) win32_set_last_error(5);
}
/* A web page that the game wants to show is not opened. The log gets its host, to know which they are; never the rest. */
static void web_page(const char *s) {
    if (s && !strncmp(s, "http", 4)) fprintf(stderr, "[app] web page not opened: %.*s\n", (int)(strcspn(s + 8 * (strlen(s) > 8), "/?#") + 8), s);
}
static void w_ShellExecute(CPU64 *c, void *ud) {
    uint64_t page = ud ? R64(c->rcx + 24) : c->r8;
    if (page) web_page(RT_PTR(page));
    if (!ud) { c->rax = workshop_start(c->r8 ? RT_PTR(c->r8) : NULL, c->r9 ? RT_PTR(c->r9) : NULL) ? 42 : 5; return; }
    uint64_t i = c->rcx, what = R64(i + 24), args = R64(i + 32);
    int ok = workshop_start(what ? RT_PTR(what) : NULL, args ? RT_PTR(args) : NULL);
    W64(i + 56, ok ? 42 : 5);
    if (ok && R32(i + 4) & 0x40) W64(i + 104, workshop);
    c->rax = (uint64_t)ok;
    if (!ok) win32_set_last_error(5);
}
/* ---- The shop ----
   On Windows the game has Ubisoft Connect draw its shop over the game, and pays there. That is not here and will not be:
   the calls fail, as when there is no shop, and the player is told where to subscribe. */
static void w_no_shop(CPU64 *c, void *ud) {
    fprintf(stderr, "[shop] %s: refused\n", (const char *)ud);
    if (strcmp(ud, "UPC_StoreProductListGet")) pc_ui_no_shop();      /* that one only asks for the prices */
    else if (c->rdx) W64(c->rdx, 0);
    c->rax = (uint32_t)-6;                                      /* not found */
}
static void w_GetExitCodeProcess(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rcx != workshop || !workshop) { c->rax = 0; return; }
    W32(c->rdx, access("workshop-ended", F_OK) ? 259 : 0);     /* STILL_ACTIVE */
    c->rax = 1;
}
#endif

void pc_register_app(void) {
#if PC_GAME
    rt_register_shim("CreateProcessA", w_CreateProcess, NULL);
    rt_register_shim("ShellExecuteA", w_ShellExecute, NULL);
    rt_register_shim("ShellExecuteExA", w_ShellExecute, (void *)1);
    rt_register_shim("GetExitCodeProcess", w_GetExitCodeProcess, NULL);
    static const char *const shop[] = { "UPC_StoreCheckout", "UPC_StoreProductDetailsShow", "UPC_OverlayMicroAppShow", "UPC_StoreProductListGet" };
    for (int i = 0; i < 4; i++) rt_register_shim(shop[i], w_no_shop, (void *)shop[i]);
#endif
    rt_register_shim("GetUserObjectInformationW", w_GetUserObjectInformationW, NULL);
    rt_register_shim("GetUserObjectInformationA", w_GetUserObjectInformationW, NULL);
    rt_register_shim("MessageBoxA", w_MessageBox, NULL);
    rt_register_shim("MessageBoxW", w_MessageBox, (void *)1);
    rt_register_shim("MessageBoxExW", w_MessageBox, (void *)1);
    send_message_register();
}
