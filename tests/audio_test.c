/* pc_audio.c against this Mac's real devices, called as PortAudio calls it. Silent (PC_AUDIO_MUTE).
   Every "guest" address here is a host address, so a thunk is just its function and argument. */
#include "pc_native.h"
#include <assert.h>
#include <dispatch/dispatch.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <unistd.h>
#include <os/lock.h>
#include <os/os_sync_wait_on_address.h>
#include <stdatomic.h>
#include <time.h>

typedef enum { WH_EVENT, WH_SEMAPHORE } WinHandleKind;
#include "pc_wait.inc"

extern void pc_audio_mixrt(int enable);
extern _Thread_local uint64_t pc_audio_grant;
extern _Thread_local int pc_realtime;
static void *signal_mixer(void *arg) {
    uint64_t h = *(uint64_t *)arg;
    for (unsigned i = 0; i < 2000; ++i) {
        WinHandleObj *o = wh_lock(h);
        if (o->head) { wh_signal(o, 1); return NULL; }
        os_unfair_lock_unlock(&o->lock);
        usleep(100);
    }
    abort();
}
static void check_mixer_wait(void) {
    uint64_t h = wh_new(WH_EVENT, 0, 1, 0, NULL);
    assert(h && !pc_realtime);
    pc_audio_queue(128, 128);
    assert(!pc_realtime);
    pc_audio_queue(64, 64);
    assert(pc_realtime == (!getenv("PC_AUDIO_MIXRT") || atoi(getenv("PC_AUDIO_MIXRT"))));
    pc_audio_queue(128, 128);
    assert(!pc_realtime);
    for (int rt = 1; rt >= 0; --rt) {
        pc_audio_mixrt(rt);
        pc_audio_queue(64, 64);
        assert(pc_audio_timing && pc_realtime == rt);
        pthread_t thread;
        uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        assert(!pthread_create(&thread, NULL, signal_mixer, &h));
        assert(!wait_handles_impl(&h, 1, 0, 2000));
        assert(pc_audio_grant >= start && pc_audio_grant <= clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
        pc_audio_api("WaitForSingleObject", start);
        assert(!pc_audio_grant);
        pthread_join(thread, NULL);
    }
    pc_audio_mixrt(1);
}

typedef struct { RTShimFn fn; void *ud; } Thunk;
static struct { const char *name; Thunk t; } shims[64];
static int nshims;
static _Atomic int events;
uint64_t rt_alloc_dynamic_thunk(const char *n, RTShimFn fn, void *ud) { (void)n; Thunk *t = malloc(sizeof *t); *t = (Thunk){fn, ud}; return (uint64_t)(uintptr_t)t; }
void rt_register_shim(const char *n, RTShimFn fn, void *ud) { shims[nshims].name = n; shims[nshims++].t = (Thunk){fn, ud}; }
RTShimFn rt_find_shim(const char *n, void **ud) {
    for (int i = nshims; i-- > 0;) if (!strcmp(shims[i].name, n)) { if (ud) *ud = shims[i].t.ud; return shims[i].t.fn; }
    return NULL;
}
void rt_init_thread_cpu(CPU64 *c, size_t s) { (void)c; (void)s; }
void pc_thread_attach(CPU64 *c) { (void)c; }
int pc_thread_create(pthread_t *t, void *(*fn)(void *), void *a) { return pthread_create(t, NULL, fn, a); }
static uint32_t call(RTShimFn fn, void *ud, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t f, uint64_t g);
uint64_t rt_invoke_win64(CPU64 *c, uint64_t f, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t g, uint64_t h) {
    CPU64 keep = *c;
    uint32_t r = call(((Thunk *)(uintptr_t)f)->fn, ((Thunk *)(uintptr_t)f)->ud, a, b, d, e, g, h);
    *c = keep;
    return r;
}
size_t win32_w16_to_u8(const uint16_t *w, char *o, size_t n) { size_t i = 0; for (; w[i] && i + 1 < n; i++) o[i] = (char)w[i]; o[i] = 0; return i; }
void pc_mic_permission(void) {}
_Thread_local int pc_realtime;
static _Atomic int out_events;
static dispatch_semaphore_t wake;
static void fake_set_event(CPU64 *c, void *ud) {
    (void)ud;
    assert(c->rcx == 0x77 || c->rcx == 0x78);
    if (c->rcx == 0x78) out_events++; else events++;
    if (wake) dispatch_semaphore_signal(wake);
}
static void fake_create(CPU64 *c, void *ud) { (void)ud; c->rax = 0x80040154; }

static float heard[48000];                       /* the start of an input stream, for the string test */
static uint32_t nheard;
static float level;                              /* the float argument of the volume calls */
static uint32_t call(RTShimFn fn, void *ud, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t f, uint64_t g) {
    CPU64 c = {0};
    c.xmm[1].f[0] = level;
    uint64_t st[8] = {0, 0, 0, 0, 0, f, g, 0};      /* return address, home space, arguments 5 and 6 */
    c.rcx = a; c.rdx = b; c.r8 = d; c.r9 = e; c.rsp = (uint64_t)(uintptr_t)st;
    fn(&c, ud);
    return (uint32_t)c.rax;
}
static uint32_t m(uint64_t obj, int slot, uint64_t b, uint64_t d, uint64_t e, uint64_t f, uint64_t g) {
    Thunk *t = (Thunk *)(uintptr_t)((uint64_t **)(uintptr_t)obj)[0][slot];
    return call(t->fn, t->ud, obj, b, d, e, f, g);
}
#define P(x) ((uint64_t)(uintptr_t)(x))
#define OK(x) do { uint32_t r_ = (x); if (r_) { printf("FAILED line %d: %s -> %08x\n", __LINE__, #x, r_); exit(1); } } while (0)
#define IS(x, want) do { uint32_t r_ = (x); if (r_ != (want)) { printf("FAILED line %d: %s -> %08x\n", __LINE__, #x, r_); exit(1); } } while (0)

static const uint8_t CLSID[16] = {0x95,3,0xDE,0xBC,0x2F,0xE5,0x7C,0x46,0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E};
static const uint8_t CLIENT3[16] = {7,0xEE,0xD4,0x7E,0x67,0x8E,0xD4,0x4C,0x8C,0x1A,0x2B,0x7A,0x59,0x87,0xAD,0x42};
static const uint8_t RENDER[16] = {0xFC,0xAC,0x94,0xF2,0x46,0x31,0x83,0x44,0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2};
static const uint8_t CAPTURE[16] = {0x64,0xBD,0xAD,0xC8,0x1E,0xE7,0xA0,0x48,0xA4,0xDE,0x18,0x5C,0x39,0x5C,0xD3,0x17};
static const uint8_t VOLUME[16] = {0x82,0x2C,0xDF,0x5C,0x1E,0x84,0x46,0x45,0x97,0x22,0x0C,0xF7,0x40,0x78,0x22,0x9A};
static const uint8_t ENDPOINT[16] = {0x88,0x97,0xE0,0x1B,0x94,0x68,0x89,0x40,0x85,0x86,0x9A,0x2A,0x6C,0x26,0x5A,0xC5};

static void format(uint8_t *w, int tag, int ch, uint32_t rate, int bits) {
    memset(w, 0, 40);
    uint16_t t = (uint16_t)tag, c = (uint16_t)ch, al = (uint16_t)(ch * bits / 8), b = (uint16_t)bits;
    uint32_t by = rate * al;
    memcpy(w, &t, 2); memcpy(w + 2, &c, 2); memcpy(w + 4, &rate, 4); memcpy(w + 8, &by, 4); memcpy(w + 12, &al, 2); memcpy(w + 14, &b, 2);
}
/* A second of one stream. The rate it moves at has to be the clock's. */
static void stream(uint64_t dev, int capture, uint32_t rate, int tag, int ch, int bits, int exclusive, int use_events) {
    uint8_t f[40];
    uint64_t cl = 0, svc = 0;
    uint32_t buf = 0;
    format(f, tag, ch, rate, bits);
    OK(m(dev, 3, P(CLIENT3), 0x17, 0, P(&cl), 0));
    OK(m(cl, 7, (uint64_t)exclusive, P(f), 0, 0, 0));
    IS(m(cl, 4, P(&buf), 0, 0, 0, 0), 0x88890001);                                   /* not initialized yet */
    OK(m(cl, 3, (uint64_t)exclusive, use_events ? 0x40000 : 0, 53334, P(NULL) + (exclusive ? 53334 : 0), P(f)));
    IS(m(cl, 3, 0, 0, 53334, 0, P(f)), 0x88890002);
    OK(m(cl, 4, P(&buf), 0, 0, 0, 0));
    if (use_events) { IS(m(cl, 10, 0, 0, 0, 0, 0), 0x88890014); OK(m(cl, 13, 0x77, 0, 0, 0, 0)); }
    IS(m(cl, 14, P(capture ? RENDER : CAPTURE), P(&svc), 0, 0, 0), 0x88890003);
    OK(m(cl, 14, P(capture ? CAPTURE : RENDER), P(&svc), 0, 0, 0));
    /* The client crosses to another thread and back; references must balance (checked at the end). */
    uint64_t stm = 0, twin = 0;
    void *u1, *u2;
    RTShimFn put = rt_find_shim("CoMarshalInterThreadInterfaceInStream", &u1), get = rt_find_shim("CoGetInterfaceAndReleaseStream", &u2);
    OK(call(put, u1, P(CLIENT3), cl, P(&stm), 0, 0, 0));
    OK(call(get, u2, stm, P(CLIENT3), P(&twin), 0, 0, 0));
    assert(twin == cl);
    IS(m(twin, 2, 0, 0, 0, 0, 0), 2);
    OK(call(put, u1, P(capture ? CAPTURE : RENDER), svc, P(&stm), 0, 0, 0));
    IS(m(stm, 2, 0, 0, 0, 0, 0), 0);                                                /* dropped unread */
    IS(call(put, u1, P(capture ? RENDER : CAPTURE), svc, P(&stm), 0, 0, 0), 0x80004002);
    /* As in straight(), let the device wake the audio thread. Polling an event
       stream with usleep can miss several buffers even at the right event rate. */
    int seen = 0;
    events = 0;
    if (use_events) wake = dispatch_semaphore_create(0);
    uint32_t task = call(rt_find_shim("AvSetMmThreadCharacteristicsA", NULL), NULL, P("Pro Audio"), 0, 0, 0, 0, 0);
    OK(m(cl, 10, 0, 0, 0, 0, 0));
    uint64_t total = 0, t0 = 0, t1 = 0, base = 0, start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    double peak = 0;
    int bad = 0;
    while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start < 1000000000ULL) {
        if (use_events && dispatch_semaphore_wait(wake, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC))) continue;
        uint32_t n = 0, fl = 0;
        uint64_t p = 0;
        if (capture) {
            OK(m(svc, 5, P(&n), 0, 0, 0, 0));
            if (n) {
                OK(m(svc, 3, P(&p), P(&n), P(&fl), 0, 0));
                if (total && (fl & 1)) bad++;
                for (uint32_t i = 0; i < n * (uint32_t)ch && tag == 3; i++) peak = fmax(peak, fabs(((float *)(uintptr_t)p)[i]));
                for (uint32_t i = 0; i < n && tag == 3 && nheard < 48000; i++) heard[nheard++] = ((float *)(uintptr_t)p)[i * (uint32_t)ch];
                OK(m(svc, 4, n, 0, 0, 0, 0));
            }
        } else {
            OK(m(cl, 6, P(&n), 0, 0, 0, 0));
            n = buf - n;
            if (exclusive && use_events) { if (events == seen) n = 0; else { seen = events; n = buf; } }
            if (n) {
                IS(m(svc, 3, buf + 1, P(&p), 0, 0, 0), 0x88890006);
                OK(m(svc, 3, n, P(&p), 0, 0, 0));
                memset((void *)(uintptr_t)p, 0, n * (size_t)(ch * bits / 8));
                OK(m(svc, 4, n, 0, 0, 0, 0));
            }
        }
        if (n) { t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); if (t1 - start > 300000000ULL) { if (!t0) { t0 = t1; base = 0; } else base += n; } total += n; }
        if (!use_events) usleep(500);
    }
    call(rt_find_shim("AvRevertMmThreadCharacteristics", NULL), NULL, task, 0, 0, 0, 0, 0);
    assert(t1 > t0 && t0);
    double got = base / ((t1 - t0) / 1e9);
    printf("%s %6u Hz x%d %2d-bit %s %s: buffer %4u, %.0f frames/s, %d events", capture ? "in " : "out", rate, ch, bits, exclusive ? "excl  " : "shared",
           use_events ? "events" : "polled", buf, got, events);
    if (capture && tag == 3) printf(", peak %.5f", peak);
    printf(bad ? ", %d gaps\n" : "\n", bad);
    if (fabs(got - rate) > rate * 0.03) { printf("FAILED: wrong speed\n"); exit(1); }
    if (use_events && events < 40) { printf("FAILED: too few events\n"); exit(1); }
    OK(m(cl, 11, 0, 0, 0, 0, 0));
    OK(m(cl, 12, 0, 0, 0, 0, 0));
    IS(m(svc, 2, 0, 0, 0, 0, 0), 1);
    IS(m(cl, 2, 0, 0, 0, 0, 0), 0);
    if (use_events) { dispatch_release(wake); wake = NULL; }
}

/* A bass's low E, 41.2 Hz, and nothing beside it */
static void low_e(void) {
    double power[3];
    for (int k = 0; k < 3; k++) {
        double re = 0, im = 0, w = 2 * M_PI * 440 * pow(2, (27 + k - 69) / 12.0) / 48000;
        for (uint32_t i = 0; i < nheard; i++) { double h = 0.5 - 0.5 * cos(2 * M_PI * i / nheard); re += h * heard[i] * cos(w * i); im += h * heard[i] * sin(w * i); }
        power[k] = 4 * hypot(re, im) / nheard;
    }
    printf("test string: %.3f at 41.2 Hz, %.3f and %.3f a semitone off\n", power[1], power[0], power[2]);
    if (nheard < 40000 || power[1] < 0.05 || power[0] > power[1] / 5 || power[2] > power[1] / 5) { printf("FAILED: the test string\n"); exit(1); }
}

/* Input straight to output, exclusive and with events as the game does it, but with nothing in between. `latency 44100` asks for
   streams at that rate, which this Mac's devices, at 48 kHz, need as much converting for as another interface would. */
static uint32_t rate = 48000;
static uint64_t open_one(uint64_t dev, int capture, uint64_t event, uint32_t *buf, uint64_t *svc) {
    uint8_t f[40];
    uint64_t cl = 0;
    format(f, 3, capture ? 1 : 2, rate, 32);
    OK(m(dev, 3, P(CLIENT3), 0x17, 0, P(&cl), 0));
    const char *block = getenv("PC_AUDIO_BLOCK");
    uint32_t duration = block && !strcmp(block, "64") ? 13333 : 26667;  /* 100 ns units at 48 kHz */
    OK(m(cl, 3, 1, 0x40000, duration, duration, P(f)));
    OK(m(cl, 4, P(buf), 0, 0, 0, 0));
    OK(m(cl, 13, event, 0, 0, 0, 0));
    OK(m(cl, 14, P(capture ? CAPTURE : RENDER), P(svc), 0, 0, 0));
    return cl;
}
static _Atomic int measuring, pinged;
static int seconds;                              /* instead of clicks: only count what is lost, the first half not */
static int sustain, backlog;
static void *ping_main(void *n) {
    extern void pc_audio_ping(int);
    extern void pc_pluck(int, int);
    unsigned warmup = seconds ? (unsigned)seconds / 2 : 3;
    if (backlog) {
        pc_pluck(40, -20000);
        sleep(4);
        measuring = 1;
        sleep(12);
        pinged = 1;
        return NULL;
    }
    if (sustain) {
        /* Keep the input active so deliberate skips during silence don't mask starvation. */
        for (int i = 0; i < seconds * 4; ++i) {
            pc_pluck(40, 350);
            if (i == (int)warmup * 4) measuring = 1;
            usleep(250000);
        }
        pinged = 1;
        return NULL;
    }
    sleep(warmup);                                  /* let the input line up before the first click */
    measuring = 1;
    if (seconds) sleep((unsigned)seconds - warmup);
    else pc_audio_ping((int)(intptr_t)n);
    pinged = 1;
    return NULL;
}
static void straight(uint64_t in, uint64_t out) {
    static float hold[65536];
    wake = dispatch_semaphore_create(0);
    uint32_t nin, nout, n, fl, w = 0, r = 0;
    uint64_t si = 0, so = 0, p = 0, ci = open_one(in, 1, 0x77, &nin, &si), co = open_one(out, 0, 0x78, &nout, &so);
    int seen_in = events = 0, seen_out = out_events = 0, dry = 0, over = 0;
    int warming = 1, pause_reads = 0;
    float last = 0, jump = 0;
    if (backlog) assert(nin == 64 && nout == 64);
    pthread_t t;
    /* Prime the output and use the same scheduling as the game's audio thread. */
    OK(m(so, 3, nout, P(&p), 0, 0, 0));
    OK(m(so, 4, nout, 2, 0, 0, 0));
    uint32_t task = call(rt_find_shim("AvSetMmThreadCharacteristicsA", NULL), NULL, P("Pro Audio"), 0, 0, 0, 0, 0);
    OK(m(ci, 10, 0, 0, 0, 0, 0));
    OK(m(co, 10, 0, 0, 0, 0, 0));
    pthread_create(&t, NULL, ping_main, (void *)(intptr_t)8);
    while (!pinged) {
        dispatch_semaphore_wait(wake, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC));
        if (events != seen_in) {
            seen_in = events;
            while (!m(si, 3, P(&p), P(&n), P(&fl), 0, 0)) {
                if (backlog) pc_audio_callback(n, 1);
                for (uint32_t i = 0; i < n; i++) hold[(w + i) & 65535] = ((float *)(uintptr_t)p)[i];
                w += n;
                OK(m(si, 4, n, 0, 0, 0, 0));
            }
            if ((!backlog || warming) && w - r > nout * 2) { over += w - r - nout; r = w - nout; }
        }
        if (out_events != seen_out) {
            seen_out = out_events;
            OK(m(so, 3, nout, P(&p), 0, 0, 0));
            if (backlog) pc_audio_callback(nout, 0);
            if (pause_reads) {
                --pause_reads;                       /* mixer stall, capture keeps running */
                memset((void *)(uintptr_t)p, 0, nout * 8);
            } else {
                if (backlog) pc_audio_queue(nout, w - r);
                for (uint32_t i = 0; i < nout; i++) {
                    float v = r < w ? hold[r++ & 65535] : (dry++, 0);
                    if (backlog && !warming) jump = fmaxf(jump, fabsf(v - last));
                    last = v;
                    ((float *)(uintptr_t)p)[2 * i] = ((float *)(uintptr_t)p)[2 * i + 1] = v;
                }
            }
            OK(m(so, 4, nout, 0, 0, 0, 0));
        }
        if (warming && measuring) warming = 0, dry = over = 0, pause_reads = backlog;
    }
    OK(m(co, 11, 0, 0, 0, 0, 0)); OK(m(ci, 11, 0, 0, 0, 0, 0));
    call(rt_find_shim("AvRevertMmThreadCharacteristics", NULL), NULL, task, 0, 0, 0, 0, 0);
    pthread_join(t, NULL);
    if (backlog) {
        extern void pc_audio_depth(void);
        pc_audio_depth();
        printf("backlog: %d blocks injected, %u frames left, largest step %.6f\n", backlog, w-r, jump);
        /* 12 harmonics, each has peak slope 0.2 * 2*pi*82.41/48000. */
        assert(!dry && w-r <= nout && jump > 0.001f && jump < 0.027f);
    }
    printf("straight through: buffers of %u and %u frames, after warm-up %d frames missing, %d too many\n", nin, nout, dry, over);
    IS(m(si, 2, 0, 0, 0, 0, 0), 1); IS(m(so, 2, 0, 0, 0, 0, 0), 1);
    IS(m(ci, 2, 0, 0, 0, 0, 0), 0); IS(m(co, 2, 0, 0, 0, 0, 0), 0);
    dispatch_release(wake);
}

int main(int argc, char **argv) {
    int loopback = argc > 1 && !strcmp(argv[1], "loopback");
    setenv("PC_AUDIO_MUTE", "1", 1);
    if (!loopback) setenv("PC_AUDIO_CABLE", "1", 1);
    rt_register_shim("SetEvent", fake_set_event, NULL);
    rt_register_shim("CoCreateInstance", fake_create, NULL);
    extern void pc_register_audio(void);
    pc_register_audio();
    void *ud;
    RTShimFn create = rt_find_shim("CoCreateInstance", &ud);
    uint64_t en = 0, coll = 0, def[2] = {0, 0};
    IS(call(create, ud, P(CLIENT3), 0, 0, 0, P(&en), 0), 0x80040154);                /* others go to the old one */
    OK(call(create, ud, P(CLSID), 0, 0x17, 0, P(&en), 0));
    uint32_t n = 0;
    uint64_t cable = 0, first_input = 0;
    int as_cable = 0;
    OK(m(en, 3, 2, 1, P(&coll), 0, 0));
    OK(m(coll, 3, P(&n), 0, 0, 0, 0));
    for (uint32_t i = 0; i < n; i++) {
        uint64_t d = 0, ep = 0, id = 0, back = 0, st = 0;
        uint32_t flow = 9, state = 0, props = 0;
        OK(m(coll, 4, i, P(&d), 0, 0, 0));
        OK(m(d, 0, P(ENDPOINT), P(&ep), 0, 0, 0));
        OK(m(ep, 3, P(&flow), 0, 0, 0, 0));
        if (flow && !first_input) first_input = d;
        OK(m(d, 5, P(&id), 0, 0, 0, 0));
        OK(m(d, 6, P(&state), 0, 0, 0, 0));
        OK(m(en, 5, id, P(&back), 0, 0, 0));
        assert(back == d && flow < 2 && state == 1);
        OK(m(d, 4, 0, P(&st), 0, 0, 0));
        OK(m(st, 3, P(&props), 0, 0, 0, 0));
        for (uint32_t k = 0; k < props; k++) {
            uint8_t key[20], v[24];
            OK(m(st, 4, k, P(key), 0, 0, 0));
            OK(m(st, 5, P(key), P(v), 0, 0, 0));
            assert(R16(P(v)));
            if (k == 0 || k == 5) {                  /* its name, and where the game finds the USB ids */
                char s[128];
                win32_w16_to_u8((uint16_t *)(uintptr_t)R64(P(v) + 8), s, 128);
                if (!k && flow && !strcmp(s, "Rocksmith USB Guitar Adapter")) cable = d;
                if (k == 5 && cable == d) as_cable = strstr(s, "VID_12BA&PID_00FF") != NULL;
            }
            if (!k) { char s[128], ids[128]; win32_w16_to_u8((uint16_t *)(uintptr_t)R64(P(v) + 8), s, 128); win32_w16_to_u8((uint16_t *)(uintptr_t)id, ids, 128); printf("%s %s  %s\n", flow ? "in " : "out", ids, s); }
        }
    }
    if (!cable || !as_cable) { printf("FAILED: the Rocksmith cable is %s\n", cable ? "not known as one" : "not listed"); exit(1); }
    if (loopback) { stream(cable, 1, 48000, 3, 1, 32, 0, 1); low_e(); printf("all passed\n"); return 0; }
    IS(m(coll, 4, n, P(&def[0]), 0, 0, 0), 0x80070057);
    IS(m(coll, 2, 0, 0, 0, 0, 0), 0);
    OK(m(en, 4, 0, 1, P(&def[0]), 0, 0));
    if (first_input) {
        OK(m(en, 4, 1, 1, P(&def[1]), 0, 0));
        assert(def[1] == first_input);               /* the game may just choose the first entry */
    }
    if (argc > 1 && !strcmp(argv[1], "latency")) { if (argc > 2) rate = (uint32_t)atoi(argv[2]); OK(m(en, 4, 1, 1, P(&def[1]), 0, 0)); straight(def[1], def[0]); return 0; }
    if (argc > 1 && !strcmp(argv[1], "backlog")) {
        if (getenv("PC_AUDIO_STALLS") && atoi(getenv("PC_AUDIO_STALLS"))) check_mixer_wait();
        backlog = 12;
        OK(m(en, 4, 1, 1, P(&def[1]), 0, 0));
        straight(def[1], def[0]);
        return 0;
    }
    sustain = argc > 1 && !strcmp(argv[1], "sustain");
    if (sustain || (argc > 1 && !strcmp(argv[1], "drift"))) {
        OK(m(en, 4, 1, 1, P(&def[1]), 0, 0));
        seconds = argc > 2 ? atoi(argv[2]) : 50;
        if (seconds < 2 || seconds > 86400) return 2;
        straight(def[1], def[0]);
        return 0;
    }
    stream(def[0], 0, 48000, 3, 2, 32, 0, 1);
    stream(def[0], 0, 48000, 3, 2, 32, 0, 0);
    stream(def[0], 0, 44100, 1, 2, 16, 0, 1);
    stream(def[0], 0, 48000, 1, 2, 24, 1, 1);
    if (m(en, 4, 1, 1, P(&def[1]), 0, 0)) { printf("no input here\n"); return 0; }
    uint64_t vol = 0, none = 0;                     /* the game opens no input without this */
    float v = 0;
    IS(m(def[0], 3, P(VOLUME), 1, 0, P(&none), 0), 0x80004002);
    OK(m(def[1], 3, P(VOLUME), 1, 0, P(&vol), 0));
    OK(m(vol, 9, P(&v), 0, 0, 0, 0));
    assert(v == 1.0f);
    level = 0.5f;
    OK(m(vol, 7, 0, 0, 0, 0, 0));
    OK(m(vol, 9, P(&v), 0, 0, 0, 0));
    assert(v == 0.5f);
    OK(m(vol, 8, P(&v), 0, 0, 0, 0));
    assert(fabsf(v + 6.02f) < 0.01f);
    level = 1.5f;
    IS(m(vol, 7, 0, 0, 0, 0, 0), 0x80070057);
    level = NAN;
    IS(m(vol, 7, 0, 0, 0, 0, 0), 0x80070057);
    level = 1.0f;
    OK(m(vol, 7, 0, 0, 0, 0, 0));
    m(vol, 2, 0, 0, 0, 0, 0);
    stream(def[1], 1, 48000, 3, 1, 32, 0, 1);
    stream(def[1], 1, 48000, 3, 2, 32, 0, 0);
    stream(def[1], 1, 44100, 3, 1, 32, 0, 1);
    stream(def[1], 1, 48000, 1, 1, 16, 1, 1);
    extern void pc_pluck(int note, int ms);
    pc_pluck(28, 5000);                             /* a bass's low E, 41.2 Hz, and nothing beside it */
    nheard = 0;
    stream(def[1], 1, 48000, 3, 1, 32, 0, 1);
    low_e();
    stream(cable, 1, 48000, 3, 1, 32, 0, 1);
    stream(cable, 1, 48000, 1, 1, 16, 1, 1);
    printf("all passed\n");
}
