/* MIDI keyboards: the eight winmm.dll functions the game uses, on CoreMIDI. The game gets notes
   through a callback, as MIM_DATA. It asks for no system-exclusive buffers, so those are left out. */
#include "pc_native.h"
#include <CoreMIDI/CoreMIDI.h>
#include <dispatch/dispatch.h>
#include <pthread/qos.h>
#include <string.h>
#include <unistd.h>

enum { OK = 0, BAD_DEVICE = 2, NO_DRIVER = 6, BAD_HANDLE = 5, BAD_FLAG = 10, BAD_PARAMETER = 11 };
enum { MIM_OPEN = 0x3C1, MIM_CLOSE = 0x3C2, MIM_DATA = 0x3C3 };
#define OPEN_MAX_ 16
#define QUEUE 1024

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t wake;
    uint64_t handle, callback, instance, start;
    uint32_t device;
    int used, running, closing;
    MIDIPortRef port;
    MIDIEndpointRef source;
    pthread_t thread;
    struct { uint32_t data; uint64_t at; } q[QUEUE];
    unsigned put, get;
} In;
static In ins[OPEN_MAX_];
static pthread_mutex_t open_mu = PTHREAD_MUTEX_INITIALIZER;
static MIDIClientRef client;
static dispatch_semaphore_t client_made;
/* Which keyboards came and went since the last time, by the number macOS gives each. Main thread only. */
static SInt32 had[64];
static ItemCount nhad;
static void compare(int tell_game) {
    SInt32 now[64];
    ItemCount n = MIDIGetNumberOfSources();
    int came = 0, went = 0;
    if (n > 64) n = 64;
    for (ItemCount i = 0; i < n; i++) {
        now[i] = 0;
        MIDIObjectGetIntegerProperty(MIDIGetSource(i), kMIDIPropertyUniqueID, &now[i]);
        ItemCount k = 0;
        while (k < nhad && had[k] != now[i]) k++;
        came |= k == nhad;
    }
    for (ItemCount k = 0; k < nhad; k++) {
        ItemCount i = 0;
        while (i < n && now[i] != had[k]) i++;
        went |= i == n;
    }
    memcpy(had, now, n * sizeof *now);
    nhad = n;
    if (tell_game && went) pc_device_change(0);
    if (tell_game && came) pc_device_change(1);
}

/* CoreMIDI reports new and removed keyboards to the thread that made the first client, if it runs a
   run loop. That is the main thread. */
static int ready(void) {
    if (!client_made) return 0;
    if (!client) {
        dispatch_semaphore_wait(client_made, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
        dispatch_semaphore_signal(client_made);
    }
    return client != 0;
}
static uint32_t count(void) { return ready() ? (uint32_t)MIDIGetNumberOfSources() : 0; }

static In *in_of(uint64_t h) {
    uint64_t i = (h - 0x4d494400) / 4;
    return i < OPEN_MAX_ && ins[i].used && ins[i].handle == h ? &ins[i] : NULL;
}
static void tell(CPU64 *c, In *in, uint32_t what, uint64_t data, uint64_t ms) {
    if (in->callback) rt_invoke_win64(c, in->callback, in->handle, what, in->instance, data, ms, 0);
}
/* The game's callback runs here, on a thread with a guest CPU, never on CoreMIDI's own. */
static void *in_main(void *arg) {
    In *in = arg;
    static _Thread_local CPU64 cpu;
    pthread_setname_np("pc-midi");
    rt_init_thread_cpu(&cpu, 1 << 20);
    pc_thread_attach(&cpu);
    pthread_mutex_lock(&in->mu);
    for (;;) {
        while (in->get == in->put && !in->closing) pthread_cond_wait(&in->wake, &in->mu);
        if (in->closing) break;
        uint32_t data = in->q[in->get % QUEUE].data;
        uint64_t at = in->q[in->get++ % QUEUE].at, ms = at > in->start ? (at - in->start) / 1000000 : 0;
        if (!in->running) continue;
        pthread_mutex_unlock(&in->mu);
        tell(&cpu, in, MIM_DATA, data, ms);
        pthread_mutex_lock(&in->mu);
    }
    pthread_mutex_unlock(&in->mu);
    rt_destroy_thread_cpu(&cpu);
    return NULL;
}
static void received(In *in, const MIDIEventList *list) {
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const MIDIEventPacket *p = &list->packet[0];
    pthread_mutex_lock(&in->mu);
    for (uint32_t i = 0; i < list->numPackets; i++, p = MIDIEventPacketNext(p))
        for (uint32_t k = 0; k < p->wordCount;) {
            uint32_t w = p->words[k], type = w >> 28;
            /* 1: clock and the like, 2: notes, controls, pitch. Bytes go from high to low; Windows wants the reverse. */
            if ((type == 1 || type == 2) && in->running && in->put - in->get < QUEUE) {
                in->q[in->put % QUEUE].data = (w >> 16 & 0xff) | (w & 0xff00) | (w & 0xff) << 16;
                in->q[in->put++ % QUEUE].at = now;
            }
            k += type <= 2 ? 1 : type <= 4 ? 2 : 4;     /* the protocol asked for has only these */
        }
    pthread_cond_signal(&in->wake);
    pthread_mutex_unlock(&in->mu);
}

static void w_num_devs(CPU64 *c, void *ud) { (void)ud; c->rax = count(); }

static void name_of(MIDIEndpointRef s, char out[32]) {
    CFStringRef n = NULL;
    memset(out, 0, 32);
    if (!MIDIObjectGetStringProperty(s, kMIDIPropertyDisplayName, &n) && n) {
        CFIndex used;
        CFStringGetBytes(n, CFRangeMake(0, CFStringGetLength(n)), kCFStringEncodingWindowsLatin1, '?', false, (UInt8 *)out, 31, &used);
        CFRelease(n);
    }
    if (!out[0]) strcpy(out, "MIDI keyboard");
}
static void w_dev_caps(CPU64 *c, void *ud) {
    (void)ud;
    /* The game asks for the long form. The identifiers are made from the number macOS gives each keyboard and keeps. */
    struct { uint16_t maker, product; uint32_t version; char name[32]; uint32_t support, maker_id[4], product_id[4], name_id[4]; }
        caps = { 1, 1, 0x100, "", 0, { 0x4e1cecd2, 0x463b1679, 0xbfa52fa7, 0xba6ec864 }, { 0 }, { 0 } };
    _Static_assert(sizeof caps == 92, "MIDIINCAPS2A");
    In *in = in_of(c->rcx);                             /* a handle will do too */
    uint32_t at = in ? in->device : (uint32_t)c->rcx, size = (uint32_t)c->r8;
    if (at >= count()) { c->rax = BAD_DEVICE; return; }
    if (!c->rdx) { c->rax = BAD_PARAMETER; return; }
    MIDIEndpointRef source = MIDIGetSource(at);
    name_of(source, caps.name);
    SInt32 id = 1;
    MIDIObjectGetIntegerProperty(source, kMIDIPropertyUniqueID, &id);
    for (int i = 0; i < 4; i++) { caps.product_id[i] = 0xabcc5a5e; caps.name_id[i] = 0x5a5eabcc; }
    caps.product_id[0] = caps.name_id[0] = (uint32_t)id;
    memcpy(RT_PTR(c->rdx), &caps, size < sizeof caps ? size : sizeof caps);
    c->rax = OK;
}
static void w_open(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t out = c->rcx, callback = c->r8, instance = c->r9;
    uint32_t at = (uint32_t)c->rdx, flags = (uint32_t)win64_arg_i(c, 4), kind = flags & 0x70000;
    if (!out) { c->rax = BAD_PARAMETER; return; }
    if (kind && kind != 0x30000) {                      /* a window, thread or event: the game has not been seen to ask */
        fprintf(stderr, "[midi] opened with flags %#x, which is not done\n", flags);
        c->rax = BAD_FLAG;
        return;
    }
    if (at >= count()) { fprintf(stderr, "[midi] no keyboard %u to open\n", at); c->rax = BAD_DEVICE; return; }
    pthread_mutex_lock(&open_mu);
    In *in = NULL;
    for (int i = 0; i < OPEN_MAX_ && !in; i++) if (!ins[i].used) in = &ins[i];
    if (!in) { pthread_mutex_unlock(&open_mu); c->rax = NO_DRIVER; return; }
    memset(in, 0, sizeof *in);
    pthread_mutex_init(&in->mu, NULL);
    pthread_cond_init(&in->wake, NULL);
    in->handle = 0x4d494400 + 4 * (uint64_t)(in - ins);
    in->callback = kind ? callback : 0;
    in->instance = instance;
    in->device = at;
    in->source = MIDIGetSource(at);
    if (MIDIInputPortCreateWithProtocol(client, CFSTR("Rocksmith+"), kMIDIProtocol_1_0, &in->port, ^(const MIDIEventList *l, void *u) {
            (void)u;
            received(in, l);
        }) || MIDIPortConnectSource(in->port, in->source, NULL)) {
        if (in->port) MIDIPortDispose(in->port);
        pthread_mutex_unlock(&open_mu);
        fprintf(stderr, "[midi] macOS did not open keyboard %u\n", at);
        c->rax = NO_DRIVER;
        return;
    }
    if (pc_thread_create(&in->thread, in_main, in)) abort();
    in->used = 1;
    pthread_mutex_unlock(&open_mu);
    char name[32];
    name_of(in->source, name);
    fprintf(stderr, "[midi] opened %s\n", name);
    W64(out, in->handle);
    tell(c, in, MIM_OPEN, 0, 0);
    c->rax = OK;
}
static void run(In *in, int on) {
    pthread_mutex_lock(&in->mu);
    if (on && !in->running) in->start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!on) in->get = in->put;
    in->running = on;
    pthread_mutex_unlock(&in->mu);
}
static void w_run(CPU64 *c, void *ud) {
    In *in = in_of(c->rcx);
    if (in) run(in, ud != NULL);
    c->rax = in ? OK : BAD_HANDLE;
}
static void w_close(CPU64 *c, void *ud) {
    (void)ud;
    pthread_mutex_lock(&open_mu);
    In *in = in_of(c->rcx);
    if (!in || in->closing) { pthread_mutex_unlock(&open_mu); c->rax = BAD_HANDLE; return; }
    run(in, 0);
    MIDIPortDispose(in->port);
    pthread_mutex_lock(&in->mu);
    in->closing = 1;
    pthread_cond_signal(&in->wake);
    pthread_mutex_unlock(&in->mu);
    pthread_mutex_unlock(&open_mu);
    /* From its own callback it cannot wait for itself. The slot is then never used again. */
    int own = pthread_equal(in->thread, pthread_self());
    if (own) pthread_detach(in->thread); else pthread_join(in->thread, NULL);
    tell(c, in, MIM_CLOSE, 0, 0);
    pthread_mutex_lock(&open_mu);
    in->handle = 0;
    if (!own) in->used = 0;
    pthread_mutex_unlock(&open_mu);
    c->rax = OK;
}
static void w_id(CPU64 *c, void *ud) {
    (void)ud;
    In *in = in_of(c->rcx);
    if (in && c->rdx) W32(c->rdx, in->device);
    c->rax = !in ? BAD_HANDLE : c->rdx ? OK : BAD_PARAMETER;
}
/* A virtual keyboard, for tests with no instrument (pc_drive.m). It appears with the first call; note 0 plays nothing. */
void pc_midi_test(int note, int ms) {
    static MIDIEndpointRef key;
    if (!ready() || (!key && MIDISourceCreateWithProtocol(client, CFSTR("Test keyboard"), kMIDIProtocol_1_0, &key))) return;
    for (int on = 1; note > 0 && on >= 0; on--) {
        MIDIEventList l;
        uint32_t w = 0x20000000u | (on ? 0x90u : 0x80u) << 16 | (uint32_t)(note & 127) << 8 | (on ? 100 : 0);
        MIDIEventListAdd(&l, sizeof l, MIDIEventListInit(&l, kMIDIProtocol_1_0), 0, 1, &w);
        MIDIReceivedEventList(key, &l);
        if (on) usleep((useconds_t)ms * 1000);
    }
}
void pc_register_midi(void) {
    client_made = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
        OSStatus e = MIDIClientCreateWithBlock(CFSTR("Rocksmith+"), &client, ^(const MIDINotification *n) {
            if (n->messageID != kMIDIMsgSetupChanged) return;
            compare(1);
            fprintf(stderr, "[midi] %u keyboards\n", (unsigned)nhad);
        });
        compare(0);
        fprintf(stderr, "[midi] %u keyboards%s\n", (unsigned)nhad, e ? ", but no access to them" : "");
        dispatch_semaphore_signal(client_made);
    });
    rt_register_shim("midiInGetNumDevs", w_num_devs, NULL);
    rt_register_shim("midiInGetDevCapsA", w_dev_caps, NULL);
    rt_register_shim("midiInGetID", w_id, NULL);
    rt_register_shim("midiInOpen", w_open, NULL);
    rt_register_shim("midiInStart", w_run, (void *)1);
    rt_register_shim("midiInStop", w_run, NULL);
    rt_register_shim("midiInReset", w_run, NULL);
    rt_register_shim("midiInClose", w_close, NULL);
}
