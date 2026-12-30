/* WASAPI and MMDevice on the CoreAudio HAL.

   The game's PortAudio wants IAudioClient3 on Windows 10 and later, one endpoint per
   device and direction, shared or exclusive streams, polled or event driven. Every Mac
   device is offered. The game can pick a channel only with ASIO, so an input with more
   than one gets a mono endpoint per channel: "NAME (Input 3)" in the game's own list.

   Output: AUHAL pulls from a ring that ReleaseBuffer fills (AUHAL converts the rate).
   Input: an IOProc fills a ring that GetBuffer reads, through an AudioConverter only if
   the device doesn't run at the stream's rate. The device's own rate is left alone.
   The I/O threads take no lock and call no game code: they wake a pump thread, which
   signals the stream's event.

   PC_AUDIO_INPUT, PC_AUDIO_OUTPUT  part of a device's name: the default endpoint
   PC_AUDIO_CHANNEL                 the default channel of an input with several
   PC_AUDIO_BUFFER                  how many frames the devices work with at a time (default 64)
   PC_AUDIO_LINEUP=0                do not line the input up with the output (to_drop())
   PC_AUDIO_DRIFT                   for tests: the input's clock runs so many millionths fast
   PC_AUDIO_METER=1                 levels, fill and dropouts every two seconds
   PC_AUDIO_MIXRT=0                 leave the 64-frame mixer at its original priority
   PC_AUDIO_STALLS=1                time the mixer's waits with the 64-frame meter
   PC_AUDIO_MUTE=1                  runs everything but writes silence to the device
   PC_AUDIO_MUTE=probe              muted Home clicks, then monitor live playing with the test driver */
#include "pc_native.h"
#include "pc_audio_queue.h"
#include "pc_audio_ping.h"
#include "pc_audio_monitor.h"
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <os/workgroup.h>
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#define S_FALSE_                 1u
#define E_NOTIMPL_               0x80004001u
#define E_NOINTERFACE_           0x80004002u
#define E_POINTER_               0x80004003u
#define E_INVALIDARG_            0x80070057u
#define E_NOTFOUND_              0x80070490u
#define AC_NOT_INITIALIZED       0x88890001u
#define AC_ALREADY_INITIALIZED   0x88890002u
#define AC_WRONG_ENDPOINT        0x88890003u
#define AC_DEVICE_INVALIDATED    0x88890004u
#define AC_NOT_STOPPED           0x88890005u
#define AC_BUFFER_TOO_LARGE      0x88890006u
#define AC_OUT_OF_ORDER          0x88890007u
#define AC_UNSUPPORTED_FORMAT    0x88890008u
#define AC_INVALID_SIZE          0x88890009u
#define AC_EVENT_NOT_EXPECTED    0x88890011u
#define AC_EVENT_NOT_SET         0x88890014u
#define AC_ENDPOINT_FAILED       0x8889000Fu
#define AC_BUFFER_EMPTY          0x08890001u
#define FLAG_EVENT               0x00040000u
#define FLAG_LOOPBACK            0x00020000u
#define MIX_RATE                 48000u
#define LEAD                     64u        /* 1.3 ms for the game to answer in */
#define RING                     65536u     /* frames, a power of two: 1.4 s at 48 kHz */
#define MAX_IO                   4096u

typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } Guid;
typedef struct { Guid fmt; uint32_t pid; } Key;
static int same(uint64_t va, const Guid *g) { return va && !memcmp((const void *)(uintptr_t)va, g, sizeof *g); }

static const Guid IID_Unknown   = {0x00000000, 0x0000, 0x0000, {0xC0,0,0,0,0,0,0,0x46}};
static const Guid CLSID_Enum    = {0xBCDE0395, 0xE52F, 0x467C, {0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
static const Guid IID_Enum      = {0xA95664D2, 0x9614, 0x4F35, {0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
static const Guid IID_Device    = {0xD666063F, 0x1587, 0x4E43, {0x81,0xF1,0xB9,0x48,0xE8,0x07,0x36,0x3F}};
static const Guid IID_Endpoint  = {0x1BE09788, 0x6894, 0x4089, {0x85,0x86,0x9A,0x2A,0x6C,0x26,0x5A,0xC5}};
static const Guid IID_Coll      = {0x0BD7A1BE, 0x7A1A, 0x44DB, {0x83,0x97,0xCC,0x53,0x92,0x38,0x7B,0x5E}};
static const Guid IID_Store     = {0x886D8EEB, 0x8CF2, 0x4446, {0x8D,0x02,0xCD,0xBA,0x1D,0xBD,0xCF,0x99}};
static const Guid IID_Client[3] = {{0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}},
                                   {0x726778CD, 0xF60A, 0x4EDA, {0x82,0xDE,0xE4,0x76,0x10,0xCD,0x78,0xAA}},
                                   {0x7ED4EE07, 0x8E67, 0x4CD4, {0x8C,0x1A,0x2B,0x7A,0x59,0x87,0xAD,0x42}}};
static const Guid IID_Render    = {0xF294ACFC, 0x3146, 0x4483, {0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};
static const Guid IID_Capture   = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4,0xDE,0x18,0x5C,0x39,0x5C,0xD3,0x17}};
static const Guid IID_Volume    = {0x5CDF2C82, 0x841E, 0x4546, {0x97,0x22,0x0C,0xF7,0x40,0x78,0x22,0x9A}};
static const Guid IID_Clock     = {0xCD63314F, 0x3FBA, 0x4A1B, {0x81,0x2C,0xEF,0x96,0x35,0x87,0x28,0xE7}};

static const Key KEYS[] = {
    {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80,0x20,0x67,0xD1,0x46,0xA8,0x50,0xE0}}, 14},   /* friendly name */
    {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80,0x20,0x67,0xD1,0x46,0xA8,0x50,0xE0}}, 2},    /* description */
    {{0x026E516E, 0xB814, 0x414B, {0x83,0xCD,0x85,0x6D,0x6F,0xEF,0x48,0x22}}, 2},    /* the adapter's name */
    {{0xF19F064D, 0x082C, 0x4E27, {0xBC,0x73,0x68,0x82,0xA1,0xBB,0x8E,0x4C}}, 0},    /* device format */
    {{0x1DA5D803, 0xD492, 0x4EDD, {0x8C,0x23,0xE0,0xC0,0xFF,0xEE,0x7F,0x0E}}, 0},    /* form factor */
    {{0xB3F8FA53, 0x0004, 0x438E, {0x90,0x03,0x51,0xA4,0x6E,0x13,0x9B,0xFC}}, 2},    /* device path: the game reads VID_ and PID_ here */
};
enum { K_NAME, K_DESC, K_ADAPTER, K_FORMAT, K_FORM, K_PATH, K_COUNT };

/* ---- devices ---- */
typedef struct Endpoint {
    const uint64_t *vt, *vt_ep, *vt_store, *vt_vol;     /* IMMDevice, IMMEndpoint, IPropertyStore, IAudioEndpointVolume */
    struct Endpoint *next;                      /* never freed: the game keeps pointers */
    AudioObjectID dev;
    _Atomic float volume;                       /* inputs: what the game set, 0 to 1. Ours alone, not the Mac's */
    atomic_int muted;
    int capture, channel, channels, live, usb, virt, builtin;   /* channel: 0 = the first ones, else 1.. */
    uint32_t vid, pid;
    char uid[256], name[128], id[64];
} Endpoint;

static uint64_t vt_enum[9], vt_coll[5], vt_dev[7], vt_ep[4], vt_store[8], vt_vol[21], vt_client[21], vt_render[5], vt_capture[6], vt_clock[6];
static struct { const uint64_t *vt; } the_enum;
static pthread_mutex_t dev_mu = PTHREAD_MUTEX_INITIALIZER;     /* the list, the listeners' registrations */
static Endpoint *endpoints;
static atomic_int devices_changed = 1;
static uint64_t notify_clients[16];
static dispatch_semaphore_t notify_sem;
static uint32_t io_frames = 64;
static atomic_uint engine_calls[2], engine_frames[2];
static AudioQueue mixer = { .frames = UINT32_MAX };
static atomic_int trim_queue = 1;
static atomic_int catchup = 1;
static int game64, meter, probe;
static atomic_int mute;
static LevelHistory levels[2];
static atomic_uint depths[34];                       /* 0..31, 32 or more, unknown */
#include "pc_audio_stalls.inc"
void pc_audio_trim(int enabled) { atomic_store(&trim_queue, enabled); } /* test driver */
void pc_audio_catchup(int enabled) { atomic_store(&catchup, enabled); }
void pc_audio_depth(void) {                           /* test driver, off the audio threads */
    if (!meter) return;
    if (trace_stalls) stall_counts();
    char line[512];
    int n = snprintf(line, sizeof line, "[audio] depth: %u %u", atomic_load(&mixer.trims), atomic_load(&mixer.recoveries));
    for (unsigned i = 0; i < 34; ++i)
        n += snprintf(line + n, sizeof line - n, " %u", atomic_load(&depths[i]));
    fprintf(stderr, "%s\n", line);
}
void pc_audio_queue(unsigned requested, unsigned available) {
    if (game64) mixer_policy(requested);
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (trace_stalls && requested == 64) mixer_interval(now, available);
    queue_read(&mixer, requested, available, now);
    if (meter && requested == 64) {
        unsigned bin = available == UINT32_MAX ? 33 : available >= 2048 ? 32 : available / 64;
        atomic_fetch_add_explicit(&depths[bin], 1, memory_order_relaxed);
    }
}
void pc_audio_callback(unsigned frames, int capture) {
    atomic_store_explicit(&engine_frames[capture], frames, memory_order_relaxed);
    atomic_fetch_add_explicit(&engine_calls[capture], 1, memory_order_relaxed);
}
static int line_up = 1;                              /* PC_AUDIO_LINEUP=0: leave the streams as they started */
static RTShimFn set_event;

static bool hal(AudioObjectID o, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, void *out, UInt32 size) {
    AudioObjectPropertyAddress a = {sel, scope, 0};
    return o && AudioObjectGetPropertyData(o, &a, 0, NULL, &size, out) == noErr;
}
static uint32_t hal_u32(AudioObjectID o, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope) {
    UInt32 v = 0;
    return hal(o, sel, scope, &v, sizeof v) ? v : 0;
}
static void hal_str(AudioObjectID o, AudioObjectPropertySelector sel, char *out, size_t max) {
    CFStringRef s = NULL;
    out[0] = 0;
    if (!hal(o, sel, kAudioObjectPropertyScopeGlobal, &s, sizeof s) || !s) return;
    if (!CFStringGetCString(s, out, (CFIndex)max, kCFStringEncodingUTF8)) out[0] = 0;
    CFRelease(s);
}
static AudioObjectPropertyScope scope_of(int capture) { return capture ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput; }
static int hal_channels(AudioObjectID dev, int capture) {
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreamConfiguration, scope_of(capture), 0};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, NULL, &size) || !size) return 0;
    AudioBufferList *l = calloc(1, size);
    int n = 0;
    if (l && !AudioObjectGetPropertyData(dev, &a, 0, NULL, &size, l))
        for (UInt32 i = 0; i < l->mNumberBuffers; i++) n += (int)l->mBuffers[i].mNumberChannels;
    free(l);
    return n;
}
static double hal_rate(AudioObjectID dev) {
    double r = 0;
    return hal(dev, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, &r, sizeof r) && r > 0 ? r : MIX_RATE;
}
/* What the device adds, in its own frames: latency, safety offset, first stream */
static uint32_t hal_latency(AudioObjectID dev, int capture) {
    AudioObjectPropertyScope s = scope_of(capture);
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreams, s, 0};
    AudioStreamID st[32];
    UInt32 size = sizeof st, n = hal_u32(dev, kAudioDevicePropertyLatency, s) + hal_u32(dev, kAudioDevicePropertySafetyOffset, s);
    if (!AudioObjectGetPropertyData(dev, &a, 0, NULL, &size, st) && size >= sizeof st[0])
        n += hal_u32(st[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal);
    return n;
}

/* The same id for the same device and channel in every launch: the profile remembers it. */
static void make_id(Endpoint *e) {
    uint64_t h[2] = {14695981039346656037ULL, 1099511628211ULL * 7};
    char s[300];
    int n = snprintf(s, sizeof s, "%s/%d/%d", e->uid, e->capture, e->channel);
    for (int k = 0; k < 2; k++) for (int i = 0; i < n; i++) h[k] = (h[k] ^ (uint8_t)s[i]) * 1099511628211ULL;
    snprintf(e->id, sizeof e->id, "{0.0.%d.00000000}.{%08x-%04x-%04x-%04x-%012llx}", e->capture, (uint32_t)(h[0] >> 32),
             (uint32_t)(h[0] >> 16) & 0xffff, (uint32_t)h[0] & 0xffff, (uint32_t)(h[1] >> 48), (unsigned long long)(h[1] & 0xffffffffffffULL));
}
#define CABLE "Rocksmith USB Guitar Adapter"
static void add_endpoint(AudioObjectID dev, const char *uid, const char *name, int capture, int channel, int channels) {
    Endpoint *e = endpoints, **tail = &endpoints;
    for (; e; tail = &e->next, e = e->next) if (e->capture == capture && e->channel == channel && !strcmp(e->uid, uid)) break;
    if (!e) {
        if (!(e = calloc(1, sizeof *e))) return;
        e->vt = vt_dev; e->vt_ep = vt_ep; e->vt_store = vt_store; e->vt_vol = vt_vol;
        atomic_init(&e->volume, 1.0f);
        e->capture = capture; e->channel = channel;
        snprintf(e->uid, sizeof e->uid, "%s", uid);
        make_id(e);
        *tail = e;
    }
    uint32_t t = hal_u32(dev, kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal);
    e->usb = t == kAudioDeviceTransportTypeUSB || t == kAudioDeviceTransportTypeThunderbolt || t == kAudioDeviceTransportTypeFireWire;
    e->virt = t == kAudioDeviceTransportTypeVirtual;
    e->builtin = t == kAudioDeviceTransportTypeBuiltIn;
    if (channel) snprintf(e->name, sizeof e->name, "%.100s (Input %d)", name, channel);
    else snprintf(e->name, sizeof e->name, "%.120s", name);
    /* AppleUSBAudio's model UID ends in :VID:PID */
    char model[256];
    hal_str(dev, kAudioDevicePropertyModelUID, model, sizeof model);
    size_t n = strlen(model);
    e->vid = e->pid = 0;
    if (t == kAudioDeviceTransportTypeUSB && n > 10 && model[n - 5] == ':' && model[n - 10] == ':') sscanf(model + n - 9, "%4x:%4x", &e->vid, &e->pid);
    /* The Rocksmith cable, also by its name alone: a virtual device called that stands in for one. */
    if (capture && !e->vid && strstr(name, CABLE)) { e->vid = 0x12BA; e->pid = 0x00FF; e->usb = 1; e->virt = 0; }
    if (capture && e->vid == 0x12BA && e->pid == 0x00FF && !strstr(name, CABLE)) snprintf(e->name, sizeof e->name, CABLE);
    e->dev = dev; e->channels = channels; e->live = 1;
}
static void refresh_locked(void) {
    if (!atomic_exchange(&devices_changed, 0)) return;
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectID ids[64];
    UInt32 size = sizeof ids;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, ids)) { atomic_store(&devices_changed, 1); return; }
    for (Endpoint *e = endpoints; e; e = e->next) e->live = 0;
    for (UInt32 i = 0; i < size / sizeof ids[0]; i++) {
        char uid[256], name[128];
        hal_str(ids[i], kAudioDevicePropertyDeviceUID, uid, sizeof uid);
        hal_str(ids[i], kAudioObjectPropertyName, name, sizeof name);
        if (!uid[0] || hal_u32(ids[i], kAudioDevicePropertyIsHidden, kAudioObjectPropertyScopeGlobal)) continue;
        int out = hal_channels(ids[i], 0), in = hal_channels(ids[i], 1);
        if (out) add_endpoint(ids[i], uid, name, 0, 0, 2);
        if (in && strstr(name, CABLE)) add_endpoint(ids[i], uid, name, 1, 0, 1);      /* one string signal, also from a stereo stand-in */
        else if (in > 1) for (int c = 1; c <= in && c <= 64; c++) add_endpoint(ids[i], uid, name, 1, c, 1);
        else if (in) add_endpoint(ids[i], uid, name, 1, 0, in);
    }
}
static int default_channel(const Endpoint *e) {
    const char *s = getenv("PC_AUDIO_CHANNEL");
    if (s && atoi(s) > 0) return atoi(s);
    if (strcasestr(e->name, "UR22mkII")) return 2;  /* the input with the Hi-Z switch */
    return strstr(e->name, "HX Stomp") ? 5 : 1;       /* 5: its dry guitar over USB */
}
/* PC_AUDIO_INPUT/OUTPUT, else (input) an interface before the Mac's own microphone, else the Mac's default. */
static Endpoint *default_endpoint(int capture) {
    const char *want = getenv(capture ? "PC_AUDIO_INPUT" : "PC_AUDIO_OUTPUT");
    AudioObjectID def = hal_u32(kAudioObjectSystemObject, capture ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice,
                                kAudioObjectPropertyScopeGlobal);
    Endpoint *best = NULL;
    int score = -1;
    for (Endpoint *e = endpoints; e; e = e->next) {
        if (!e->live || e->capture != capture) continue;
        int s = 0;
        if (want && *want && strcasestr(e->name, want)) s += 100;
        /* A driver can report an unknown transport for the Mac's chosen interface.
           A gamepad microphone on USB must not outrank it. */
        if (capture && (e->usb || (e->dev == def && !e->builtin && !e->virt))) s += 20;
        if (e->dev == def) s += 10;
        if (e->channel && e->channel == default_channel(e)) s += 1;
        if (e->virt && e->dev != def) s -= 1;
        if (s > score) { score = s; best = e; }
    }
    return best;
}

/* ---- small COM helpers ---- */
static uint64_t utf16(const char *s) {               /* CoTaskMemFree is free() */
    CFStringRef c = CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
    if (!c) c = CFStringCreateWithCString(NULL, "Audio device", kCFStringEncodingUTF8);
    CFIndex n = CFStringGetLength(c);
    uint16_t *w = calloc((size_t)n + 1, 2);
    if (w) CFStringGetCharacters(c, CFRangeMake(0, n), w);
    CFRelease(c);
    return (uint64_t)(uintptr_t)w;
}
static void put_format(uint8_t *w, uint32_t rate, int ch) {      /* WAVEFORMATEXTENSIBLE, float */
    static const uint8_t flt[16] = {3,0,0,0, 0,0, 0x10,0, 0x80,0, 0,0xAA,0,0x38,0x9B,0x71};
    uint16_t tag = 0xFFFE, n = (uint16_t)ch, align = (uint16_t)(ch * 4), bits = 32, cb = 22;
    uint32_t bytes = rate * align, mask = ch == 1 ? 4 : 3;
    memcpy(w, &tag, 2); memcpy(w + 2, &n, 2); memcpy(w + 4, &rate, 4); memcpy(w + 8, &bytes, 4); memcpy(w + 12, &align, 2);
    memcpy(w + 14, &bits, 2); memcpy(w + 16, &cb, 2); memcpy(w + 18, &bits, 2); memcpy(w + 20, &mask, 4); memcpy(w + 24, flt, 16);
}
static uint64_t mix_format(const Endpoint *e) {
    uint8_t *w = calloc(1, 40);
    if (w) put_format(w, MIX_RATE, e->channels);
    return (uint64_t)(uintptr_t)w;
}
static void com_one(CPU64 *c, void *ud) { (void)ud; c->rax = 1; }      /* AddRef/Release of what is never freed */
static void com_ok(CPU64 *c, void *ud) { (void)ud; c->rax = 0; }
static void com_notimpl(CPU64 *c, void *ud) { (void)ud; c->rax = E_NOTIMPL_; }
static void answer(CPU64 *c, uint64_t obj) {
    if (!c->r8) { c->rax = E_POINTER_; return; }
    W64(c->r8, obj);
    c->rax = obj ? 0 : E_NOINTERFACE_;
}

/* ---- IMMDevice, IMMEndpoint, IPropertyStore: three faces of one Endpoint ---- */
#define FACE(c, field) ((Endpoint *)(uintptr_t)((c)->rcx - offsetof(Endpoint, field)))
static void device_qi(CPU64 *c, void *ud) {
    Endpoint *e = !ud ? FACE(c, vt) : ud == (void *)1 ? FACE(c, vt_ep) : FACE(c, vt_store);
    uint64_t r = 0;
    if (same(c->rdx, &IID_Endpoint)) r = (uint64_t)(uintptr_t)&e->vt_ep;
    else if (ud == (void *)2) r = same(c->rdx, &IID_Store) || same(c->rdx, &IID_Unknown) ? c->rcx : 0;
    else if (same(c->rdx, &IID_Device) || same(c->rdx, &IID_Unknown)) r = (uint64_t)(uintptr_t)&e->vt;
    answer(c, r);
}
/* IAudioEndpointVolume of an input. The game's PortAudio insists on it: without it an input
   opens, closes and shows "Connection timed out". */
static void vol_qi(CPU64 *c, void *ud) { (void)ud; answer(c, same(c->rdx, &IID_Volume) || same(c->rdx, &IID_Unknown) ? c->rcx : 0); }
static void vol_channels(CPU64 *c, void *ud) { (void)ud; if (c->rdx) W32(c->rdx, 1); c->rax = c->rdx ? 0 : E_POINTER_; }
static void vol_set(CPU64 *c, void *ud) {            /* ud: 1 in decibels, 2 for one channel */
    Endpoint *e = FACE(c, vt_vol);
    int how = (int)(uintptr_t)ud;
    if (how & 2 && (uint32_t)c->rdx) { c->rax = E_INVALIDARG_; return; }
    float v = c->xmm[how & 2 ? 2 : 1].f[0];
    if (how & 1) v = v >= -96.0f && v <= 0.0f ? (v <= -96.0f ? 0.0f : powf(10.0f, v / 20.0f)) : -1.0f;
    if (!(v >= 0.0f && v <= 1.0f)) { c->rax = E_INVALIDARG_; return; }
    if (v != atomic_exchange(&e->volume, v)) fprintf(stderr, "[audio] the game set the level of %s to %.3f\n", e->name, v);
    c->rax = 0;
}
static void vol_get(CPU64 *c, void *ud) {
    int how = (int)(uintptr_t)ud;
    uint64_t out = how & 2 ? c->r8 : c->rdx;
    if (how & 2 && (uint32_t)c->rdx) { c->rax = E_INVALIDARG_; return; }
    if (!out) { c->rax = E_POINTER_; return; }
    float v = atomic_load(&FACE(c, vt_vol)->volume);
    if (how & 1) v = v > 0.0000159f ? 20.0f * log10f(v) : -96.0f;
    memcpy((void *)(uintptr_t)out, &v, 4);
    c->rax = 0;
}
static void vol_set_mute(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = atomic_exchange(&FACE(c, vt_vol)->muted, (uint32_t)c->rdx != 0) == ((uint32_t)c->rdx != 0) ? S_FALSE_ : 0;
}
static void vol_get_mute(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W32(c->rdx, (uint32_t)atomic_load(&FACE(c, vt_vol)->muted));
    c->rax = c->rdx ? 0 : E_POINTER_;
}
static void vol_support(CPU64 *c, void *ud) { (void)ud; if (c->rdx) W32(c->rdx, 0); c->rax = c->rdx ? 0 : E_POINTER_; }
static void vol_range(CPU64 *c, void *ud) {          /* (lowest, highest, step), in decibels */
    (void)ud;
    if (!c->rdx || !c->r8 || !c->r9) { c->rax = E_POINTER_; return; }
    const float r[3] = {-96.0f, 0.0f, 0.5f};
    memcpy((void *)(uintptr_t)c->rdx, &r[0], 4); memcpy((void *)(uintptr_t)c->r8, &r[1], 4); memcpy((void *)(uintptr_t)c->r9, &r[2], 4);
    c->rax = 0;
}
static void client_new(CPU64 *c, Endpoint *e, uint64_t ppv);
static void device_activate(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t ppv = win64_arg_i(c, 4);
    if (!ppv) { c->rax = E_POINTER_; return; }
    W64(ppv, 0);
    for (int i = 0; i < 3; i++) if (same(c->rdx, &IID_Client[i])) { client_new(c, FACE(c, vt), ppv); return; }
    if (same(c->rdx, &IID_Volume) && FACE(c, vt)->capture) { W64(ppv, (uint64_t)(uintptr_t)&FACE(c, vt)->vt_vol); c->rax = 0; return; }
    c->rax = E_NOINTERFACE_;
}
static void device_store(CPU64 *c, void *ud) { (void)ud; answer(c, (uint64_t)(uintptr_t)&FACE(c, vt)->vt_store); }
static void device_id(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    W64(c->rdx, utf16(FACE(c, vt)->id));
    c->rax = 0;
}
static void device_state(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    pthread_mutex_lock(&dev_mu);
    refresh_locked();
    W32(c->rdx, FACE(c, vt)->live ? 1 : 8);          /* ACTIVE, UNPLUGGED */
    pthread_mutex_unlock(&dev_mu);
    c->rax = 0;
}
static void endpoint_flow(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    W32(c->rdx, (uint32_t)FACE(c, vt_ep)->capture);
    c->rax = 0;
}
static int has_key(const Endpoint *e, int k) { return k != K_PATH || e->vid; }
static void store_count(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    W32(c->rdx, K_COUNT - !has_key(FACE(c, vt_store), K_PATH));
    c->rax = 0;
}
static void store_at(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t i = (uint32_t)c->rdx;
    if (i >= K_COUNT || !has_key(FACE(c, vt_store), (int)i) || !c->r8) { c->rax = E_INVALIDARG_; return; }
    memcpy((void *)(uintptr_t)c->r8, &KEYS[i], sizeof(Key));
    c->rax = 0;
}
static void store_get(CPU64 *c, void *ud) {
    (void)ud;
    Endpoint *e = FACE(c, vt_store);
    uint64_t v = c->r8;
    if (!c->rdx || !v) { c->rax = E_POINTER_; return; }
    memset((void *)(uintptr_t)v, 0, 24);
    int k = 0;
    while (k < K_COUNT && memcmp((const void *)(uintptr_t)c->rdx, &KEYS[k], sizeof(Key))) k++;
    c->rax = 0;                                      /* an absent property is S_OK and VT_EMPTY */
    if (k == K_COUNT || !has_key(e, k)) return;
    if (k == K_FORMAT) { W16(v, 65); W32(v + 8, 40); W64(v + 16, mix_format(e)); return; }                      /* VT_BLOB */
    if (k == K_FORM) { W16(v, 19); W32(v + 8, e->capture ? (e->usb ? 2 : 4) : (e->builtin ? 1 : 3)); return; }  /* VT_UI4 */
    char path[96];
    snprintf(path, sizeof path, "{1}.USB\\VID_%04X&PID_%04X&MI_00", e->vid, e->pid);
    W16(v, 31);                                      /* VT_LPWSTR */
    W64(v + 8, utf16(k == K_PATH ? path : e->name));
}

/* ---- IMMDeviceCollection, IMMDeviceEnumerator ---- */
typedef struct { const uint64_t *vt; atomic_int refs; uint32_t n; Endpoint *e[]; } Collection;
#define SELF(T, c) ((T *)(uintptr_t)(c)->rcx)
static void coll_qi(CPU64 *c, void *ud) {
    (void)ud;
    int ok = same(c->rdx, &IID_Coll) || same(c->rdx, &IID_Unknown);
    if (ok) atomic_fetch_add(&SELF(Collection, c)->refs, 1);
    answer(c, ok ? c->rcx : 0);
}
static void coll_add(CPU64 *c, void *ud) { (void)ud; c->rax = (uint32_t)atomic_fetch_add(&SELF(Collection, c)->refs, 1) + 1; }
static void coll_rel(CPU64 *c, void *ud) {
    (void)ud;
    Collection *l = SELF(Collection, c);
    int left = atomic_fetch_sub(&l->refs, 1) - 1;
    if (!left) free(l);
    c->rax = (uint32_t)left;
}
static void coll_count(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    W32(c->rdx, SELF(Collection, c)->n);
    c->rax = 0;
}
static void coll_item(CPU64 *c, void *ud) {
    (void)ud;
    Collection *l = SELF(Collection, c);
    if (!c->r8) { c->rax = E_POINTER_; return; }
    W64(c->r8, 0);
    if ((uint32_t)c->rdx >= l->n) { c->rax = E_INVALIDARG_; return; }
    W64(c->r8, (uint64_t)(uintptr_t)l->e[(uint32_t)c->rdx]);
    c->rax = 0;
}
static void enum_qi(CPU64 *c, void *ud) { (void)ud; answer(c, same(c->rdx, &IID_Enum) || same(c->rdx, &IID_Unknown) ? c->rcx : 0); }
static void enum_list(CPU64 *c, void *ud) {          /* (flow, state mask, out) */
    (void)ud;
    uint32_t flow = (uint32_t)c->rdx, mask = (uint32_t)c->r8, n = 0;
    if (!c->r9) { c->rax = E_POINTER_; return; }
    pthread_mutex_lock(&dev_mu);
    refresh_locked();
    for (Endpoint *e = endpoints; e; e = e->next) n++;
    Collection *l = calloc(1, sizeof *l + n * sizeof l->e[0]);
    l->vt = vt_coll;
    atomic_init(&l->refs, 1);
    /* the default first: some lists in the game take the first entry when none is remembered */
    Endpoint *first[2] = {default_endpoint(0), default_endpoint(1)};
    for (int pass = 0; pass < 2; pass++)
        for (Endpoint *e = endpoints; e; e = e->next)
            if ((flow == 2 || (int)flow == e->capture) && (mask & (e->live ? 1u : 8u)) && (e == first[e->capture]) == !pass) l->e[l->n++] = e;
    pthread_mutex_unlock(&dev_mu);
    W64(c->r9, (uint64_t)(uintptr_t)l);
    c->rax = 0;
}
static void enum_default(CPU64 *c, void *ud) {       /* (flow, role, out) */
    (void)ud;
    if (!c->r9) { c->rax = E_POINTER_; return; }
    if ((uint32_t)c->rdx > 1) { W64(c->r9, 0); c->rax = E_INVALIDARG_; return; }
    pthread_mutex_lock(&dev_mu);
    refresh_locked();
    Endpoint *e = default_endpoint((int)c->rdx);
    pthread_mutex_unlock(&dev_mu);
    W64(c->r9, (uint64_t)(uintptr_t)e);
    c->rax = e ? 0 : E_NOTFOUND_;
}
static void enum_get(CPU64 *c, void *ud) {           /* (id, out) */
    (void)ud;
    char id[128] = "";
    if (!c->rdx || !c->r8) { c->rax = E_POINTER_; return; }
    win32_w16_to_u8((const uint16_t *)(uintptr_t)c->rdx, id, sizeof id);
    pthread_mutex_lock(&dev_mu);
    refresh_locked();
    Endpoint *e = endpoints;
    while (e && strcasecmp(e->id, id)) e = e->next;
    pthread_mutex_unlock(&dev_mu);
    W64(c->r8, (uint64_t)(uintptr_t)e);
    c->rax = e ? 0 : E_NOTFOUND_;
}
static void enum_notify(CPU64 *c, void *ud) {        /* Register, or (ud) Unregister */
    c->rax = ud ? E_NOTFOUND_ : 0;
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    pthread_mutex_lock(&dev_mu);
    for (int i = 0; i < 16; i++) {
        if (ud ? notify_clients[i] != c->rdx : notify_clients[i] != 0) continue;
        notify_clients[i] = ud ? 0 : c->rdx;
        c->rax = 0;
        break;
    }
    pthread_mutex_unlock(&dev_mu);
}

/* ---- streams ---- */
/* Reads a stream a little faster or slower than it comes: 16 points of a windowed sinc, 8 frames of delay. */
typedef struct { float last[16][2]; double at, faster; } Bend;
typedef struct Client {
    const uint64_t *vt, *vt_svc, *vt_clock;          /* IAudioClient3; IAudioRender/CaptureClient; IAudioClock */
    atomic_int refs;
    Endpoint *ep;
    int ready, exclusive, loop_error;
    atomic_int running, gone;
    uint32_t rate, ch, bits, flt, align, flags, buffer, period, latency;
    int src;                                         /* first device channel, 0-based */
    uint64_t event;
    /* The ring: stereo float (one channel twice for a mono input). Total frames ever, one writer each. */
    float (*ring)[2];
    _Atomic uint64_t wr, rd;
    uint8_t *lin;                                    /* what GetBuffer hands out */
    _Atomic uint32_t drop;                           /* exclusive input: whole buffers to lose, see to_drop() */
    atomic_int recovering;                           /* pending or draining, one block at a time */
    unsigned lag;                                    /* capture reader only, in 1/512 frames */
    LevelAccum level;
    _Atomic uint64_t from;                           /* exclusive input: first frame of the buffer the game was last told of */
    _Atomic uint64_t loud_ns;                        /* input: when it was last not silent */
    uint64_t look_at, moved_at, spare_at;
    float hum;                                       /* the input's level when nothing is played */
    int lined_up, spare;
    Bend follow, test;                               /* exclusive input: to the output's clock, see follow() */
    double drift;                                    /* what of it is steady */
    uint64_t followed;
    atomic_int following;
    uint32_t lead, dry_seen;                         /* exclusive output: frames left when the game is asked for more */
    uint32_t held;                                   /* frames of an open GetBuffer */
    int packet, glitch;
    AudioUnit unit;
    AudioDeviceIOProcID proc;
    AudioObjectID dev;
    AudioConverterRef conv;
    const float (*conv_in)[2];
    UInt32 conv_n;
    pthread_t pump;
    int pumping;
    atomic_int stop_pump;
    dispatch_semaphore_t wake;
    _Atomic uint64_t clock_frames, clock_ns, clock_seq;
    _Atomic uint32_t dry, over, peak, calls;         /* meter */
    _Atomic uint32_t overload, gaps;                 /* meter: cycles CoreAudio was late for, or left out */
    double next_t;
    float (*tmp)[2], (*tmp2)[2];
    struct Client *next;
    uint64_t put_seen;
    uint64_t put_ns[1024];                           /* output: when the game wrote these 16 frames */
    _Atomic uint64_t hw_ns;                          /* input: when frame 0 would have been at the hardware */
    double dev_rate, pluck_at;                  /* the test string: seconds since it was plucked */
    unsigned pluck_seen;
} Client;
static Client *clients;
static pthread_mutex_t client_mu = PTHREAD_MUTEX_INITIALIZER;

static void note_peak(Client *a, float v) {
    uint32_t p = (uint32_t)(fabsf(v) * 1e6f);
    if (p > atomic_load_explicit(&a->peak, memory_order_relaxed)) atomic_store_explicit(&a->peak, p, memory_order_relaxed);
}
static uint32_t fill(Client *a) { return (uint32_t)(atomic_load_explicit(&a->wr, memory_order_acquire) - atomic_load_explicit(&a->rd, memory_order_acquire)); }

static OSStatus on_overload(AudioObjectID dev, UInt32 n, const AudioObjectPropertyAddress *p, void *ref) {
    (void)dev; (void)n; (void)p;
    atomic_fetch_add_explicit(&((Client *)ref)->overload, 1, memory_order_relaxed);
    return noErr;
}
static void note_time(Client *a, const AudioTimeStamp *t, UInt32 frames) {
    if (!(t->mFlags & kAudioTimeStampSampleTimeValid)) return;
    if (a->next_t && fabs(t->mSampleTime - a->next_t) > 0.5) atomic_fetch_add_explicit(&a->gaps, 1, memory_order_relaxed);
    a->next_t = t->mSampleTime + frames;
}

/* The delay from input to output, for tests (pc_drive.m: ping): short clicks in place of the input, and the output after
   each one added up, so that music, which has nothing to do with them, averages out. Times are the devices' own: when a
   frame was or will be at the hardware. What the hardware adds beyond that is only what it reports (hal_latency). */
#define PING_SPAN 24000                              /* frames of output looked at after a click: half a second */
static struct {
    atomic_int left;                                 /* clicks to go; 0: off */
    _Atomic uint64_t at;                             /* the last click, ns */
    uint64_t next;
    double sum[PING_SPAN], held_in, held_out;        /* of the output; ns from hardware to game, game to hardware */
    unsigned clicks, n_in, n_out;
    AudioClick detail[CLICK_LIMIT];
    atomic_uint index;
} ping;
static _Atomic uint64_t came_in;                     /* when the last frame of what it was told of was there, ns */
static _Atomic double came_ns;                       /* from there, likewise */
static _Atomic uint64_t told_in, gap_from;           /* when the game was last told of input; start of the measured events, ns */
static _Atomic double gap_ns;                        /* from there to asking it for output, on average */
static uint64_t host_ns(uint64_t t) {
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return (uint64_t)((double)t * tb.numer / tb.denom);
}
static void ping_in(Client *a, const AudioTimeStamp *t, UInt32 frames) {
    uint64_t now = host_ns(t->mHostTime);
    for (UInt32 i = 0; i < frames; i++) {
        uint64_t at = now + (uint64_t)(i * 1e9 / a->dev_rate);
        if (at >= ping.next && atomic_load(&ping.left) > 1) {
            if (ping.clicks < CLICK_LIMIT) ping.detail[ping.clicks].queued = atomic_load(&mixer.frames);
            atomic_store(&ping.index, ping.clicks);
            atomic_store(&ping.at, at);
            ping.clicks++;
            ping.next = at + 600000000 + arc4random_uniform(50000000);
            atomic_fetch_sub(&ping.left, 1);
        }
        double s = (double)(at - atomic_load(&ping.at)) / 1e9;
        a->tmp[i][0] = a->tmp[i][1] = s < 0.02 ? (float)(0.6 * cos(2 * M_PI * 660 * s) * (1 - s / 0.02)) : 0;
    }
}
static void ping_out(const float (*out)[2], uint64_t at, UInt32 frames, double rate) {
    uint64_t from = atomic_load(&ping.at);
    if (!from || at < from) return;
    size_t k = (size_t)((double)(at - from) * rate / 1e9 + 0.5);
    unsigned j = atomic_load(&ping.index);
    for (UInt32 i = 0; i < frames && k + i < PING_SPAN; i++) {
        ping.sum[k + i] += out[i][0];
        size_t bin = (k + i) / CLICK_FRAMES;
        if (j < CLICK_LIMIT && bin < CLICK_BINS && rate == MIX_RATE) {
            float *p = &ping.detail[j].peak[bin];
            *p = fmaxf(*p, fabsf(out[i][0]));
        }
    }
}

static OSStatus render_cb(void *ref, AudioUnitRenderActionFlags *af, const AudioTimeStamp *ts, UInt32 bus, UInt32 n, AudioBufferList *io) {
    Client *a = ref;
    (void)bus;
    note_time(a, ts, n);
    float (*out)[2] = io->mBuffers[0].mData;
    uint32_t have = fill(a), take = have < n ? have : n;
    uint64_t rd = atomic_load_explicit(&a->rd, memory_order_relaxed);
    if (take && atomic_load_explicit(&ping.left, memory_order_relaxed)) {
        uint64_t put = a->put_ns[(rd / 16) & 1023];
        if (put != a->put_seen) { a->put_seen = put; ping.held_out += (double)(host_ns(ts->mHostTime) - put); ping.n_out++; }
    }
    for (uint32_t i = 0; i < take; i++) {
        const float *s = a->ring[(rd + i) & (RING - 1)];
        out[i][0] = s[0]; out[i][1] = s[1];
        if (meter) { note_peak(a, s[0]); note_peak(a, s[1]); }
    }
    memset(out + take, 0, (n - take) * sizeof out[0]);
    if (atomic_load_explicit(&ping.left, memory_order_relaxed)) ping_out((const float (*)[2])out, host_ns(ts->mHostTime), n, a->rate);
    if (probe && a->exclusive && a->rate == MIX_RATE)
        level_feed(&levels[1], &a->level, out, n, host_ns(ts->mHostTime));
    int silent = atomic_load_explicit(&mute, memory_order_relaxed);
    if (silent) memset(out, 0, n * sizeof out[0]);
    if (silent || !take) *af |= kAudioUnitRenderAction_OutputIsSilence;
    if (take < n && atomic_load_explicit(&a->running, memory_order_relaxed)) atomic_fetch_add_explicit(&a->dry, 1, memory_order_relaxed);
    atomic_store_explicit(&a->rd, rd + take, memory_order_release);
    atomic_fetch_add_explicit(&a->clock_seq, 1, memory_order_acq_rel);
    atomic_store_explicit(&a->clock_frames, rd + take, memory_order_release);
    atomic_store_explicit(&a->clock_ns, clock_gettime_nsec_np(CLOCK_MONOTONIC), memory_order_release);
    atomic_fetch_add_explicit(&a->clock_seq, 1, memory_order_acq_rel);
    atomic_fetch_add_explicit(&a->calls, 1, memory_order_relaxed);
    dispatch_semaphore_signal(a->wake);
    return noErr;
}
static float bend_at[257][16];
static double test_drift;
static double kaiser(double x) {                     /* the window, 1 in the middle, to -1 and 1 */
    double sum = 1, top = 1, q = x * x < 1 ? 7.5 * 7.5 / 4 * (1 - x * x) : 0, p = 1, t = 1;
    for (int k = 1; k < 30; k++) { p *= q / (k * k); t *= 7.5 * 7.5 / 4 / (k * k); sum += p; top += t; }
    return sum / top;
}
static void bend_set_up(void) {
    const char *t = getenv("PC_AUDIO_DRIFT");
    if (t) test_drift = atof(t) / 1e6;
    for (int f = 0; f <= 256; f++) {
        double sum = 0, v[16];
        for (int i = 0; i < 16; i++) {
            double x = i - 7 - f / 256.0, w = kaiser(x / 8);
            sum += v[i] = (x ? sin(M_PI * x) / (M_PI * x) : 1) * w;
        }
        for (int i = 0; i < 16; i++) bend_at[f][i] = (float)(v[i] / sum);
    }
}
static UInt32 bend(Bend *b, float (*d)[2], UInt32 n, UInt32 max) {     /* in place: gives back how many frames there are now */
    static float x[16 + MAX_IO * 4][2], y[MAX_IO * 4][2];               /* one input stream at a time is followed, on its I/O thread */
    UInt32 made = 0;
    memcpy(x, b->last, sizeof b->last);
    memcpy(x + 16, d, n * sizeof d[0]);
    for (; (UInt32)b->at < n && made < max; b->at += 1 + b->faster) {
        UInt32 i = (UInt32)b->at;
        double f = (b->at - i) * 256;
        int k = (int)f;
        float part = (float)(f - k), l = 0, r = 0;
        for (int j = 0; j < 16; j++) {
            float w = bend_at[k][j] + part * (bend_at[k + 1][j] - bend_at[k][j]);
            l += w * x[i + 1 + (UInt32)j][0]; r += w * x[i + 1 + (UInt32)j][1];
        }
        y[made][0] = l; y[made++][1] = r;
    }
    b->at -= n;
    memcpy(b->last, x + n, sizeof b->last);
    memcpy(d, y, made * sizeof d[0]);
    return made;
}
static OSStatus conv_feed(AudioConverterRef cv, UInt32 *n, AudioBufferList *io, AudioStreamPacketDescription **d, void *ref) {
    Client *a = ref;
    (void)cv; (void)d;
    if (*n > a->conv_n) *n = a->conv_n;
    io->mBuffers[0].mData = (void *)a->conv_in;
    io->mBuffers[0].mDataByteSize = *n * 8;
    a->conv_in += *n; a->conv_n -= *n;
    return *n ? noErr : 'more';                      /* keeps what it has, asks again next time */
}
/* A plucked string in place of the input, for tests with no instrument (pc_drive.m). NOTE is a MIDI
   number: 28 is a bass's low E, 40 a guitar's. After the first one the input is silent between notes. */
static atomic_uint pluck_count;
static atomic_int pluck_note, pluck_ms;
void pc_pluck(int note, int ms) {
    if (probe) return;                               /* only muted clicks, then live input */
    atomic_store(&pluck_note, note);
    atomic_store(&pluck_ms, ms);
    atomic_fetch_add(&pluck_count, 1);
}
static void pluck(Client *a, unsigned count, UInt32 frames) {
    if (a->pluck_seen != count) { a->pluck_seen = count; a->pluck_at = 0; }
    double w = 2 * M_PI * 440 * pow(2, (atomic_load(&pluck_note) - 69) / 12.0), end = atomic_load(&pluck_ms) / 1000.0, t = a->pluck_at;
    double decay = end < 0 ? 0 : t;                  /* negative duration for a sustained test note */
    end = fabs(end);
    float gain[12];
    int parts = 0;
    for (; parts < 12 && w * (parts + 1) < M_PI * 10000; parts++) gain[parts] = (float)(0.2 / (parts + 1) * exp(-decay * (0.8 + 0.5 * parts)));
    for (UInt32 i = 0; i < frames; i++, t += 1 / a->dev_rate) {
        double v = 0, shape = fmin(1, t / 0.002) * (t < end ? 1 : fmax(0, 1 - (t - end) / 0.02));
        if (shape > 0) for (int k = 0; k < parts; k++) v += gain[k] * sin(w * (k + 1) * t);
        a->tmp[i][0] = a->tmp[i][1] = (float)(v * shape);
    }
    a->pluck_at = t;
}
/* The writer never waits: a reader that fell behind skips ahead in capture_next(). */
static OSStatus capture_proc(AudioObjectID dev, const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *inTime,
                             AudioBufferList *outd, const AudioTimeStamp *outTime, void *ref) {
    Client *a = ref;
    (void)dev; (void)now; (void)outd; (void)outTime;
    const float *src[2] = {NULL, NULL};
    UInt32 step[2] = {1, 1}, frames = 0;
    int second = a->ep->channels > 1 ? a->src + 1 : a->src, base = 0;
    for (UInt32 b = 0; b < in->mNumberBuffers; b++) {
        int n = (int)in->mBuffers[b].mNumberChannels;
        if (n > 0 && in->mBuffers[b].mData) {
            for (int k = 0; k < 2; k++) {
                int want = k ? second : a->src;
                if (want >= base && want < base + n) { src[k] = (const float *)in->mBuffers[b].mData + (want - base); step[k] = (UInt32)n; }
            }
            frames = in->mBuffers[b].mDataByteSize / (UInt32)(n * 4);
        }
        base += n;
    }
    if (!src[0] || !src[1] || !frames) return noErr;
    note_time(a, inTime, frames);
    if (frames > MAX_IO) frames = MAX_IO;
    for (UInt32 i = 0; i < frames; i++) { a->tmp[i][0] = src[0][i * step[0]]; a->tmp[i][1] = src[1][i * step[1]]; }
    unsigned plucked = atomic_load_explicit(&pluck_count, memory_order_relaxed);
    if (plucked) pluck(a, plucked, frames);
    if (atomic_load_explicit(&ping.left, memory_order_relaxed)) ping_in(a, inTime, frames);
    if (probe && a->exclusive && a->dev_rate == MIX_RATE)
        level_feed(&levels[0], &a->level, a->tmp, frames, host_ns(inTime->mHostTime));
    float most = 0;
    for (UInt32 i = 0; i < frames; i++) most = fmaxf(most, fabsf(a->tmp[i][0]));
    a->hum += (most - a->hum) * (most < a->hum ? 1 : 0.0003f);
    if (most > fmaxf(0.002f, fminf(0.02f, a->hum * 3))) atomic_store_explicit(&a->loud_ns, clock_gettime_nsec_np(CLOCK_UPTIME_RAW), memory_order_relaxed);
    const float (*data)[2] = (const float (*)[2])a->tmp;
    UInt32 n = frames;
    if (a->conv) {
        a->conv_in = data; a->conv_n = frames;
        AudioBufferList l = {1, {{2, MAX_IO * 8 * 4, a->tmp2}}};
        n = MAX_IO * 4;
        AudioConverterFillComplexBuffer(a->conv, conv_feed, a, &n, &l, NULL);
        data = (const float (*)[2])a->tmp2;
    }
    if (a->exclusive && test_drift) { a->test.faster = -test_drift; n = bend(&a->test, (float (*)[2])data, n, MAX_IO); }
    if (atomic_load_explicit(&a->following, memory_order_acquire)) n = bend(&a->follow, (float (*)[2])data, n, MAX_IO);
    uint64_t wr = atomic_load_explicit(&a->wr, memory_order_relaxed);
    for (UInt32 i = 0; i < n; i++) {
        float *d = a->ring[(wr + i) & (RING - 1)];
        d[0] = data[i][0]; d[1] = data[i][1];
        if (meter) { note_peak(a, d[0]); note_peak(a, d[1]); }
    }
    atomic_store_explicit(&a->hw_ns, host_ns(inTime->mHostTime) - (uint64_t)((double)wr * 1e9 / a->rate), memory_order_relaxed);
    atomic_store_explicit(&a->wr, wr + n, memory_order_release);
    atomic_fetch_add_explicit(&a->clock_seq, 1, memory_order_acq_rel);
    atomic_store_explicit(&a->clock_frames, wr + n, memory_order_release);
    atomic_store_explicit(&a->clock_ns, clock_gettime_nsec_np(CLOCK_MONOTONIC), memory_order_release);
    atomic_fetch_add_explicit(&a->clock_seq, 1, memory_order_acq_rel);
    atomic_fetch_add_explicit(&a->calls, 1, memory_order_relaxed);
    dispatch_semaphore_signal(a->wake);
    return noErr;
}

/* One-way test transition. Ordinary muted runs stay muted. No clicks once
   the driver has returned the interface to the player. */
static uint64_t monitor_at;
static void monitor_levels(uint64_t bin) {
    LevelMatch m = level_match(levels, bin);
    fprintf(stderr, "[audio] envelope: lag %d peak %.3f other %.3f valid %u\n", m.bin, m.peak, m.other, m.valid);
}
void pc_audio_monitor(void) {
    if (!probe || !atomic_load(&mute) || atomic_load(&ping.left) || !ping.clicks || atomic_load(&pluck_count)) return;
    usleep(1000000);
    pc_audio_depth();
    monitor_at = host_ns(mach_absolute_time()) / 500000 + WINDOW_BINS;
    atomic_store(&mute, 0);
    fprintf(stderr, "[audio] monitoring live guitar\n");
}
void pc_audio_monitor_tick(void) {
    if (!monitor_at) return;
    uint64_t now = host_ns(mach_absolute_time()) / 500000;
    if (now < monitor_at + 100) return;
    monitor_levels(monitor_at);
    pc_audio_depth();
    monitor_at += WINDOW_BINS;
}

/* COUNT clicks, then where the time went. The start of the answer is the first place that stands out of what is there without one. */
void pc_audio_ping(int count) {
    if (probe && !atomic_load(&mute)) return;
    memset(ping.sum, 0, sizeof ping.sum);
    memset(ping.detail, 0, sizeof ping.detail);
    ping.held_in = ping.held_out = 0; ping.clicks = ping.n_in = ping.n_out = 0; ping.next = 0;
    atomic_store(&ping.at, 0);
    atomic_store(&ping.left, count + 1);
    for (int i = 0; i < count * 7 + 20 && atomic_load(&ping.left) > 1; i++) usleep(100000);
    usleep(600000);
    atomic_store(&ping.left, 0);
    usleep(50000);
    if (probe) monitor_levels(host_ns(mach_absolute_time()) / 500000 - 100);
    if (meter) {
        for (unsigned j = 0; j < ping.clicks && j < CLICK_LIMIT; ++j) {
            const AudioClick *d = &ping.detail[j];
            int bin = click_onset(d);
            fprintf(stderr, "[audio] click %u: onset %.1f ms, mixer %d frames before read\n",
                    j+1, bin < 0 ? -1.0 : bin * 0.5, d->queued == UINT32_MAX ? -1 : (int)d->queued);
        }
    }
    double rate = 48000, most = 0, noise = 0;
    int first = -1;
    for (int i = PING_SPAN * 3 / 4; i < PING_SPAN; i++) noise = fmax(noise, fabs(ping.sum[i]));
    for (int i = 0; i < PING_SPAN; i++) if (fabs(ping.sum[i]) > most) most = fabs(ping.sum[i]);
    for (int i = 0; i < PING_SPAN && first < 0; i++) if (fabs(ping.sum[i]) > fmax(noise * 2, most / 4)) first = i;
    double in = ping.n_in ? ping.held_in / ping.n_in / 1e6 : 0, out = ping.n_out ? ping.held_out / ping.n_out / 1e6 : 0, all = first * 1e3 / rate;
    if (!ping.clicks || most < noise * 3 || most == 0) fprintf(stderr, "[audio] ping: %u clicks, no answer (%.4f against %.4f)\n", ping.clicks, most, noise);
    else fprintf(stderr, "[audio] ping: %.1f ms = input %.1f + game %.1f + output %.1f (gap %.2f; %u clicks, %.4f against %.4f); the devices report their own delay when opened\n",
                 all, in, all - in - out, out, atomic_load(&gap_ns) / 1e6, ping.clicks, most / ping.clicks, noise / ping.clicks);
}
/* Real-time for a thread that works a little every period (the pump, the game's audio threads). */
static kern_return_t time_constraint(double period_ms, double work_ms, double limit_ms) {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    double t = 1e6 * tb.denom / tb.numer;
    thread_time_constraint_policy_data_t p = {(uint32_t)(period_ms * t), (uint32_t)(work_ms * t), (uint32_t)(limit_ms * t), 1};
    return thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}
static void realtime(double period_ms, double work_ms, double limit_ms) {
    kern_return_t rc = time_constraint(period_ms, work_ms, limit_ms);
    if (!rc) pc_realtime = 1;
    if (rc) fprintf(stderr, "[audio] no real-time scheduling: %d\n", rc);
}
/* The device's workgroup: macOS schedules its members as one job with the device's deadline. */
static _Thread_local struct { os_workgroup_t wg; os_workgroup_join_token_s token; } joined;
static _Thread_local int pro_audio;
static void leave_device(void) {
    if (!joined.wg) return;
    os_workgroup_leave(joined.wg, &joined.token);
    os_release(joined.wg);
    joined.wg = NULL;
}
static void join_device(AudioObjectID dev) {
    AudioObjectPropertyAddress p = {kAudioDevicePropertyIOThreadOSWorkgroup, kAudioObjectPropertyScopeGlobal, 0};
    os_workgroup_t wg = NULL;
    UInt32 size = sizeof wg;
    leave_device();
    if (AudioObjectGetPropertyData(dev, &p, 0, NULL, &size, &wg) || !wg) return;
    if (os_workgroup_join(wg, &joined.token)) os_release(wg);
    else joined.wg = wg;
}
static atomic_int skip_frames;
void pc_audio_skip(int frames) { atomic_store(&skip_frames, frames); }          /* for tests: input the game never gets */
/* The game takes input when it makes output, a whole buffer at a time. How long a buffer waits for that depends on how the two
   streams happened to start, and the game may hold one more than it needs: 25 to 31 ms in all with the same settings. So
   a moment after the input opens some of it is dropped: first device cycles, until a buffer is ready just before output is asked
   for, then whole buffers, which takes away the spare one. (Dropped with none to spare, the game waits for the next and goes on as
   before. The other order can leave the spare.) Devices with clocks of their own drift apart: see follow(). */
#define SPARE                    2                   /* whole buffers dropped */
#define JUST_BEFORE              500000.0            /* ns; at 500 the game still gets it in time */
static void note_gap(Client *a, uint64_t now) {      /* on the output's pump */
    static double x, y, u, v;
    static uint64_t from;
    static int n;
    double whole = a->buffer * 1e9 / a->rate, turn = 2 * M_PI * (double)(now - atomic_load(&told_in)) / whole;
    if (!n) { x = y = u = v = 0; from = now; }
    x += cos(turn); y += sin(turn);
    turn = 2 * M_PI * (double)(now - atomic_load(&came_in)) / whole;
    u += cos(turn); v += sin(turn);
    if (++n < 100) return;
    n = 0;
    turn = atan2(y, x) / (2 * M_PI);
    atomic_store(&gap_ns, (turn < 0 ? turn + 1 : turn) * whole);
    atomic_store(&came_ns, atan2(v, u) / (2 * M_PI) * whole);
    atomic_store(&gap_from, from);
}
/* A USB cable for the guitar and the Mac's speakers have a clock each, and even 50 millionths between them would cost a buffer
   once a minute. So the input is read as much faster or slower as keeps each buffer's last frame coming in the same short time
   before it is needed: a device cycle, which the frame may have to wait for the end of, and JUST_BEFORE. */
static atomic_uint out_dev;                          /* what the game's exclusive output plays on */
static int own_clock(AudioObjectID in, AudioObjectID out) {
    if (test_drift) return 1;
    if (!in || !out || in == out) return 0;
    uint32_t i = hal_u32(in, kAudioDevicePropertyClockDomain, kAudioObjectPropertyScopeGlobal);
    return !i || i != hal_u32(out, kAudioDevicePropertyClockDomain, kAudioObjectPropertyScopeGlobal);
}
static void follow(Client *a) {                      /* on the input's pump */
    uint64_t from = atomic_load(&gap_from);
    if (from <= a->moved_at || from == a->followed) return;         /* measured before the last change, or known */
    double t = a->followed > a->moved_at ? (double)(from - a->followed) / 1e9 : 0, whole = a->buffer * 1e9 / a->rate;
    double off = remainder(atomic_load(&came_ns) - JUST_BEFORE - a->period * 1e9 / a->rate, whole) / 1e9;
    a->followed = from;
    if (t > 0 && t < 2) a->drift = fmax(-5e-4, fmin(5e-4, a->drift + off * t / 36));       /* settles in about ten seconds */
    a->follow.faster = a->drift + off / 3;           /* at most a cent and a half */
}
static uint32_t to_drop(Client *a, uint64_t now) {   /* on the input's pump */
    if (atomic_load(&a->recovering)) return 0;
    if (!a->look_at) { a->look_at = now + 1500000000; return 0; }
    int observed = a->buffer == 64 && a->dev == atomic_load(&out_dev) && a->rate == MIX_RATE &&
                   a->dev_rate == MIX_RATE && atomic_load(&trim_queue) && atomic_load(&mixer.reads);
    if (observed && a->lined_up) {
        a->spare = 0;
        int active = game64 && atomic_load(&catchup) && !atomic_load(&a->following) && !test_drift;
        if (atomic_load(&a->drop)) return 0;
        int action = queue_action(&mixer, now, atomic_load(&a->loud_ns), active);
        if (action == QUEUE_RECOVER) atomic_store(&a->recovering, 1);
        if (action != QUEUE_KEEP) return a->buffer;
    }
    if (a->lined_up && !a->spare && atomic_load(&a->following)) follow(a);
    if (now < a->look_at) return 0;
    if (a->spare) { a->spare--; a->look_at = now + 300000000; return a->buffer; }
    a->look_at = now + 100000000;
    if (atomic_load(&gap_from) <= a->moved_at || (a->lined_up && now - atomic_load(&a->loud_ns) < 500000000)) return 0;
    if (!a->spare_at) a->spare_at = now;
    double gap = atomic_load(&gap_ns), step = a->period * 1e9 / a->rate, whole = a->buffer * 1e9 / a->rate;
    double early = fmod(gap - JUST_BEFORE + whole, whole) / step;
    uint32_t n = (uint32_t)early * a->period;
    a->look_at = now + 1000000000;
    if (a->lined_up && (early < 1.2 || atomic_load(&a->following))) {         /* near enough */
        if (observed) return 0;
        if (now - a->spare_at < 3000000000) return 0;
        a->spare_at = now;                           /* one may have come back while the game was busy loading */
        return a->buffer;
    }
    fprintf(stderr, "[audio] in  %s: ready %.2f ms before it is needed, now %.2f\n", a->ep->name, gap / 1e6, fmod(gap / 1e6 - n * 1e3 / a->rate + whole / 1e6, whole / 1e6));
    if (!a->lined_up && own_clock(a->dev, atomic_load(&out_dev))) {
        fprintf(stderr, "[audio] in  %s: has a clock of its own, follows the output's\n", a->ep->name);
        atomic_store_explicit(&a->following, 1, memory_order_release);
    }
    a->lined_up = 1; a->spare = SPARE; a->moved_at = now; a->look_at = now + 300000000;
    return n;
}
static void *pump_main(void *ref) {
    Client *a = ref;
    pthread_setname_np("pc-audio-pump");
    double period = 1000.0 * io_frames / MIX_RATE;
    realtime(period, 0.1, fmin(period, 0.5));
    join_device(a->dev);
    if (a->exclusive && !a->ep->capture) atomic_store(&out_dev, a->dev);
    static __thread CPU64 cpu;                       /* SetEvent reads rcx only */
    uint64_t beat = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), exclusive_mark = 0;
    while (!atomic_load(&a->stop_pump)) {
        dispatch_semaphore_wait(a->wake, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC));
        int ready = 1;
        if (a->exclusive) {                          /* one event per whole buffer */
            uint64_t wr = atomic_load(&a->wr);
            if (a->ep->capture) {                    /* mark: what earlier events announced */
                if (!exclusive_mark || wr + a->buffer < exclusive_mark) exclusive_mark = wr;
                else if (wr > exclusive_mark + 3ull * a->buffer) exclusive_mark += ((wr - exclusive_mark) / a->buffer - 1) * a->buffer;     /* buffers still begin where they did */
                ready = wr >= exclusive_mark + a->buffer;
                if (ready) {
                    atomic_store(&a->from, exclusive_mark);
                    exclusive_mark += a->buffer;
                    uint32_t drop = (uint32_t)atomic_exchange(&skip_frames, 0);
                    if (!drop && (a->flags & FLAG_EVENT) && line_up) drop = to_drop(a, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
                    if (drop) {                      /* this buffer is not told of; the next is whole that much later */
                        atomic_store(&a->drop, drop / a->buffer * a->buffer);
                        exclusive_mark += drop;
                    }
                }
            } else {                                 /* mark: where the buffer of the last event ends */
                uint32_t left = fill(a), dry = atomic_load(&a->dry);
                if (dry != a->dry_seen) {            /* it came too late: ask earlier from now on */
                    a->dry_seen = dry;
                    if (wr && a->lead < a->buffer) { a->lead = a->lead + a->period < a->buffer ? a->lead + a->period : a->buffer; fprintf(stderr, "[audio] out %s: asks %u frames ahead now\n", a->ep->name, a->lead); }
                }
                ready = left <= a->lead && (wr >= exclusive_mark || !left || exclusive_mark - wr > a->buffer);
                if (ready) exclusive_mark = wr + a->buffer;
            }
        }
        if (a->event && ready && (atomic_load(&a->running) || atomic_load(&a->gone)) && !atomic_load(&a->stop_pump)) {
            if (a->exclusive) {
                uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                if (a->ep->capture) { atomic_store(&came_in, now - (uint64_t)((int64_t)(atomic_load(&a->wr) - exclusive_mark) * 1000000000 / (int64_t)a->rate)); atomic_store(&told_in, now); }
                else if (atomic_load(&told_in)) note_gap(a, now);
            }
            cpu.rcx = a->event;
            set_event(&cpu, NULL);
        }
        uint64_t t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (meter && t - beat > 2000000000ULL) {
            beat = t;
            int input = !!a->ep->capture;
            if (input && trace_stalls) report_gap();
            if (input && atomic_load(&mixer.reads))
                fprintf(stderr, "[audio] mixer: %u frames before read, %u reads, %u short, %u trims, %u recoveries, %d busy\n",
                        atomic_load(&mixer.frames), atomic_load(&mixer.reads), atomic_load(&mixer.short_reads),
                        atomic_load(&mixer.trims), atomic_load(&mixer.recoveries), atomic_load(&a->recovering));
            if (atomic_load(&engine_calls[input]))
                fprintf(stderr, "[audio] engine %s callback %u frames, %u calls since launch\n",
                        input ? "input" : "output", atomic_load(&engine_frames[input]), atomic_load(&engine_calls[input]));
            fprintf(stderr, "[audio] %s %s: peak %.4f, fill %u of %u, %u cycles; since opened: %u dropouts, %u skipped, %u gaps, %u overloads\n", a->ep->capture ? "in " : "out", a->ep->name,
                    atomic_exchange(&a->peak, 0) / 1e6, fill(a), a->buffer, atomic_exchange(&a->calls, 0), atomic_load(&a->dry), atomic_load(&a->over),
                    atomic_load(&a->gaps), atomic_load(&a->overload));
            if (atomic_load(&a->following)) fprintf(stderr, "[audio] in  %s: read %+.0f millionths faster, in %.2f ms before it is needed\n", a->ep->name, a->follow.faster * 1e6, remainder(atomic_load(&came_ns), a->buffer * 1e9 / a->rate) / 1e6);
        }
    }
    leave_device();
    return NULL;
}

static int parse_format(uint64_t f, uint32_t *rate, uint32_t *ch, uint32_t *bits, uint32_t *flt, uint32_t *align) {
    if (!f) return 0;
    uint16_t tag = R16(f);
    *ch = R16(f + 2); *rate = R32(f + 4); *align = R16(f + 12); *bits = R16(f + 14);
    if (tag == 0xFFFE) tag = (uint16_t)R32(f + 24);
    *flt = tag == 3;
    if (tag != 1 && tag != 3) return 0;
    if (*flt ? *bits != 32 : *bits != 16 && *bits != 24 && *bits != 32) return 0;
    return *ch >= 1 && *ch <= 2 && *rate >= 8000 && *rate <= 192000 && *align == *ch * *bits / 8;
}
static AudioStreamBasicDescription stereo(double rate) {
    return (AudioStreamBasicDescription){rate, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked, 8, 1, 8, 2, 32, 0};
}
static const AudioObjectPropertyAddress overload_prop = {kAudioDeviceProcessorOverload, kAudioObjectPropertyScopeGlobal, 0};
static const AudioObjectPropertyAddress rate_prop = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, 0};
static OSStatus on_devices(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *ref);
static void close_device(Client *a) {
    if (a->ep->capture) AudioObjectRemovePropertyListener(a->dev, &rate_prop, on_devices, a);
    if (meter) AudioObjectRemovePropertyListener(a->dev, &overload_prop, on_overload, a);
    if (a->unit) { AudioOutputUnitStop(a->unit); AudioUnitUninitialize(a->unit); AudioComponentInstanceDispose(a->unit); a->unit = NULL; }
    if (a->proc) { AudioDeviceStop(a->dev, a->proc); AudioDeviceDestroyIOProcID(a->dev, a->proc); a->proc = NULL; }
    if (a->conv) { AudioConverterDispose(a->conv); a->conv = NULL; }
}
static OSStatus open_device(Client *a) {
    AudioObjectPropertyAddress bf = {kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, 0};
    if (a->ep->capture) AudioObjectAddPropertyListener(a->dev, &rate_prop, on_devices, a);       /* another program can change it: mark_gone */
    double rate = a->dev_rate = hal_rate(a->dev);
    UInt32 want = io_frames, size = sizeof want;
    /* Some devices refuse 16 frames. Try the next size before using the device's current one. */
    if (AudioObjectSetPropertyData(a->dev, &bf, 0, NULL, size, &want) && want == 16) {
        want = 32;
        AudioObjectSetPropertyData(a->dev, &bf, 0, NULL, size, &want);
    }
    uint32_t actual = hal_u32(a->dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal);
    a->period = (uint32_t)ceil((actual ? actual : want) * a->rate / rate);
    a->latency = (uint32_t)(hal_latency(a->dev, a->ep->capture) * a->rate / rate) + a->period;
    AudioStreamBasicDescription f = stereo(a->rate), d = stereo(rate);
    OSStatus rc;
    if (a->ep->capture) {
        if (rate != a->rate && (rc = AudioConverterNew(&d, &f, &a->conv))) return rc;
        return AudioDeviceCreateIOProcID(a->dev, capture_proc, a, &a->proc);
    }
    AudioComponentDescription cd = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent comp = AudioComponentFindNext(NULL, &cd);
    UInt32 max = MAX_IO;
    AURenderCallbackStruct cb = {render_cb, a};
    if (!comp) return -1;
    if ((rc = AudioComponentInstanceNew(comp, &a->unit))) return rc;
    if ((rc = AudioUnitSetProperty(a->unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &a->dev, sizeof a->dev))) return rc;
    if ((rc = AudioUnitSetProperty(a->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f))) return rc;
    AudioUnitSetProperty(a->unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &max, sizeof max);
    if ((rc = AudioUnitSetProperty(a->unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb))) return rc;
    return AudioUnitInitialize(a->unit);
}

static void client_new(CPU64 *c, Endpoint *e, uint64_t ppv) {
    Client *a = calloc(1, sizeof *a);
    a->vt = vt_client; a->vt_svc = e->capture ? vt_capture : vt_render; a->vt_clock = vt_clock;
    atomic_init(&a->refs, 1);
    a->ep = e;
    a->src = e->channel ? e->channel - 1 : 0;
    pthread_mutex_lock(&client_mu);
    a->next = clients; clients = a;
    pthread_mutex_unlock(&client_mu);
    W64(ppv, (uint64_t)(uintptr_t)a);
    c->rax = 0;
}
static void client_free(Client *a) {
    pthread_mutex_lock(&client_mu);
    for (Client **p = &clients; *p; p = &(*p)->next) if (*p == a) { *p = a->next; break; }
    pthread_mutex_unlock(&client_mu);
    atomic_store(&a->running, 0);
    close_device(a);
    if (a->pumping) { atomic_store(&a->stop_pump, 1); dispatch_semaphore_signal(a->wake); pthread_join(a->pump, NULL); }
    if (a->ready) fprintf(stderr, "[audio] closed %s: %u dropouts, %u skipped\n", a->ep->name, atomic_load(&a->dry), atomic_load(&a->over));
    if (a->wake) dispatch_release(a->wake);
    free(a->ring); free(a->lin); free(a->tmp); free(a->tmp2); free(a);
}
/* ud: which face the call came through */
static Client *client_of(CPU64 *c, void *ud) {
    size_t off = !ud ? offsetof(Client, vt) : ud == (void *)1 ? offsetof(Client, vt_svc) : offsetof(Client, vt_clock);
    return (Client *)(uintptr_t)(c->rcx - off);
}
static uint64_t client_face(Client *a, uint64_t iid) {
    if (same(iid, &IID_Unknown)) return (uint64_t)(uintptr_t)&a->vt;
    for (int i = 0; i < 3; i++) if (same(iid, &IID_Client[i])) return (uint64_t)(uintptr_t)&a->vt;
    return 0;
}
static uint64_t service_face(Client *a, uint64_t iid) {
    if (same(iid, a->ep->capture ? &IID_Capture : &IID_Render)) return (uint64_t)(uintptr_t)&a->vt_svc;
    return same(iid, &IID_Clock) ? (uint64_t)(uintptr_t)&a->vt_clock : 0;
}
static void client_qi(CPU64 *c, void *ud) {
    Client *a = client_of(c, ud);
    uint64_t r = ud ? service_face(a, c->rdx) : 0;
    if (!r) r = client_face(a, c->rdx);
    if (r && c->r8) atomic_fetch_add(&a->refs, 1);
    answer(c, r);
}
static void client_add(CPU64 *c, void *ud) { c->rax = (uint32_t)atomic_fetch_add(&client_of(c, ud)->refs, 1) + 1; }
static void client_rel(CPU64 *c, void *ud) {
    Client *a = client_of(c, ud);
    int left = atomic_fetch_sub(&a->refs, 1) - 1;
    if (!left) client_free(a);
    c->rax = (uint32_t)left;
}

static void initialize(CPU64 *c, Client *a, int exclusive, uint32_t flags, uint64_t hns, uint64_t fmt) {
    uint32_t rate, ch, bits, flt, align;
    if (a->ready) { c->rax = AC_ALREADY_INITIALIZED; return; }
    if (flags & FLAG_LOOPBACK) { c->rax = AC_WRONG_ENDPOINT; return; }
    if (!parse_format(fmt, &rate, &ch, &bits, &flt, &align)) { c->rax = AC_UNSUPPORTED_FORMAT; return; }
    pthread_mutex_lock(&dev_mu);
    refresh_locked();
    int live = a->ep->live;
    a->dev = a->ep->dev;
    pthread_mutex_unlock(&dev_mu);
    if (!live) { c->rax = AC_DEVICE_INVALIDATED; return; }
    a->rate = rate; a->ch = ch; a->bits = bits; a->flt = flt; a->align = align; a->flags = flags; a->exclusive = exclusive;
    a->ring = calloc(RING, sizeof a->ring[0]);
    a->lin = calloc(RING, 8);
    a->tmp = calloc(MAX_IO, sizeof a->tmp[0]);
    a->tmp2 = calloc(MAX_IO * 4, sizeof a->tmp2[0]);
    a->wake = dispatch_semaphore_create(0);
    extern void pc_mic_permission(void);
    if (a->ep->capture) pc_mic_permission();
    OSStatus rc = open_device(a);
    if (rc) {
        fprintf(stderr, "[audio] cannot open %s: %d\n", a->ep->name, (int)rc);
        close_device(a);
        free(a->ring); free(a->lin); free(a->tmp); free(a->tmp2); dispatch_release(a->wake);
        a->ring = NULL; a->lin = NULL; a->tmp = a->tmp2 = NULL; a->wake = NULL;
        c->rax = AC_ENDPOINT_FAILED;
        return;
    }
    uint32_t want = (uint32_t)((hns * rate + 5000000) / 10000000), least = a->period * (exclusive ? 1 : 3);
    a->buffer = want < least ? least : want > RING / 4 ? RING / 4 : want;
    /* Minimum: give the game two 16-frame cycles. Keep the usual margin for rate conversion
       and larger device buffers. pump_main adds a cycle each time the game is late. */
    uint32_t lead = io_frames == 16 && a->period == 16 && rate == MIX_RATE && a->dev_rate == rate ? 32 : LEAD;
    a->lead = a->period > lead ? a->period : lead;
    if (a->lead > a->buffer) a->lead = a->buffer;
    a->ready = 1;
    if (meter) AudioObjectAddPropertyListener(a->dev, &overload_prop, on_overload, a);
    a->pumping = pc_thread_create(&a->pump, pump_main, a) == 0;
    fprintf(stderr, "[audio] %s %s: %u Hz (device %.0f) x%u %u-bit%s, %s, %s, buffer %u, device period %u, device latency %u frames\n",
            a->ep->capture ? "in " : "out", a->ep->name, rate, hal_rate(a->dev), ch, bits, flt ? " float" : "", exclusive ? "exclusive" : "shared",
            flags & FLAG_EVENT ? "events" : "polled", a->buffer, a->period, a->latency);
    c->rax = 0;
}
static void client_init(CPU64 *c, void *ud) {        /* (mode, flags, duration, periodicity, format, session) */
    (void)ud;
    initialize(c, SELF(Client, c), (uint32_t)c->rdx == 1, (uint32_t)c->r8, c->r9, win64_arg_i(c, 5));
}
static void client_init3(CPU64 *c, void *ud) {       /* (flags, period in frames, format, session) */
    (void)ud;
    uint64_t f = c->r9, rate = f ? R32(f + 4) : 0;
    initialize(c, SELF(Client, c), 0, (uint32_t)c->rdx, rate ? (uint64_t)(uint32_t)c->r8 * 2 * 10000000 / rate : 0, f);
}
#define READY(a) do { if (!(a)->ready) { c->rax = AC_NOT_INITIALIZED; return; } \
                      if (atomic_load(&(a)->gone)) { c->rax = AC_DEVICE_INVALIDATED; return; } } while (0)
static void client_bufsize(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    READY(a);
    if (c->rdx) W32(c->rdx, a->buffer);
    c->rax = c->rdx ? 0 : E_POINTER_;
}
static void client_latency(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    READY(a);
    if (c->rdx) W64(c->rdx, (uint64_t)a->latency * 10000000 / a->rate);
    c->rax = c->rdx ? 0 : E_POINTER_;
}
/* An input that fell more than its buffer behind goes on with the newest data. */
static uint32_t capture_next(Client *a) {
    uint32_t have = fill(a), drop = atomic_load(&a->drop);
    if (drop && have >= drop + a->buffer) {
        if (atomic_load(&a->recovering)) a->lag = RECOVERY_LENGTH;
        atomic_fetch_sub(&a->drop, drop);
        atomic_fetch_add_explicit(&a->rd, drop, memory_order_acq_rel);
        have -= drop;
    }
    if (a->exclusive && (a->flags & FLAG_EVENT)) {   /* read from where the pump lets a buffer begin */
        uint64_t from = atomic_load(&a->from), rd = atomic_load(&a->rd);
        uint32_t off = from > rd ? (uint32_t)((from - rd) % a->buffer) : 0;
        if (off && have >= off + a->buffer) { atomic_fetch_add_explicit(&a->rd, off, memory_order_acq_rel); have -= off; }
    }
    if (have > a->buffer * (a->exclusive ? 2 : 1) + a->period) {
        uint32_t skip = a->exclusive ? (have / a->buffer - 1) * a->buffer : have - a->period;
        atomic_fetch_add_explicit(&a->rd, skip, memory_order_acq_rel);
        atomic_fetch_add_explicit(&a->over, 1, memory_order_relaxed);
        a->glitch = 1;
        have -= skip;
    }
    return have < a->buffer ? have : a->buffer;
}
static void client_padding(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    READY(a);
    uint32_t n = fill(a);
    if (!a->ep->capture && a->exclusive && (a->flags & FLAG_EVENT)) n = a->buffer;
    if (c->rdx) W32(c->rdx, n > a->buffer ? a->buffer : n);
    c->rax = c->rdx ? 0 : E_POINTER_;
}
static void client_supported(CPU64 *c, void *ud) {   /* (mode, format, closest) */
    (void)ud;
    Client *a = SELF(Client, c);
    uint32_t r, ch, b, f, al;
    if (c->r9) W64(c->r9, 0);
    if (!c->r8) { c->rax = E_POINTER_; return; }
    if (parse_format(c->r8, &r, &ch, &b, &f, &al)) { c->rax = 0; return; }
    if ((uint32_t)c->rdx == 1 || !c->r9) { c->rax = AC_UNSUPPORTED_FORMAT; return; }
    W64(c->r9, mix_format(a->ep));
    c->rax = S_FALSE_;
}
static void client_mix(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W64(c->rdx, mix_format(SELF(Client, c)->ep));
    c->rax = c->rdx ? 0 : E_POINTER_;
}
/* Shared mode's real 10 ms would come back as latency: PortAudio never buffers less than the default period. */
static void client_period(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W64(c->rdx, (uint64_t)io_frames * 2 * 10000000 / MIX_RATE);
    if (c->r8) W64(c->r8, (uint64_t)io_frames * 10000000 / MIX_RATE);
    c->rax = 0;
}
static void client_start(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    READY(a);
    if (atomic_load(&a->running)) { c->rax = AC_NOT_STOPPED; return; }
    if ((a->flags & FLAG_EVENT) && !a->event) { c->rax = AC_EVENT_NOT_SET; return; }
    if (a->ep->capture) {
        atomic_store(&a->rd, atomic_load(&a->wr));
        a->lag = 0;
        atomic_store(&a->drop, 0);
        atomic_store(&a->recovering, 0);
    }
    a->next_t = 0;
    if (pro_audio) join_device(a->dev);              /* the thread that starts a stream also serves it */
    atomic_store(&a->running, 1);
    OSStatus rc = a->unit ? AudioOutputUnitStart(a->unit) : AudioDeviceStart(a->dev, a->proc);
    if (rc) {
        atomic_store(&a->running, 0);
        fprintf(stderr, "[audio] cannot start %s: %d\n", a->ep->name, (int)rc);
        c->rax = AC_ENDPOINT_FAILED;
        return;
    }
    c->rax = 0;
}
static void client_stop(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    if (!a->ready) { c->rax = AC_NOT_INITIALIZED; return; }
    int was = atomic_exchange(&a->running, 0);
    leave_device();
    if (was) { if (a->unit) AudioOutputUnitStop(a->unit); else AudioDeviceStop(a->dev, a->proc); }
    c->rax = was ? 0 : S_FALSE_;
}
static void client_reset(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    READY(a);
    if (atomic_load(&a->running)) { c->rax = AC_NOT_STOPPED; return; }
    atomic_store(&a->wr, 0); atomic_store(&a->rd, 0);
    atomic_store(&a->clock_frames, 0);
    a->held = 0;
    c->rax = 0;
}
static void client_event(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    READY(a);
    if (!c->rdx) { c->rax = E_INVALIDARG_; return; }
    if (!(a->flags & FLAG_EVENT)) { c->rax = AC_EVENT_NOT_EXPECTED; return; }
    a->event = c->rdx;
    c->rax = 0;
}
static void client_service(CPU64 *c, void *ud) {
    (void)ud;
    Client *a = SELF(Client, c);
    READY(a);
    uint64_t r = service_face(a, c->rdx);
    if (r && c->r8) atomic_fetch_add(&a->refs, 1);
    if (!r && c->rdx && c->r8) {
        W64(c->r8, 0);
        c->rax = same(c->rdx, &IID_Render) || same(c->rdx, &IID_Capture) ? AC_WRONG_ENDPOINT : E_NOINTERFACE_;
        return;
    }
    answer(c, r);
}
static void client_offload(CPU64 *c, void *ud) { (void)ud; if (c->r8) W32(c->r8, 0); c->rax = c->r8 ? 0 : E_POINTER_; }
static void client_periods3(CPU64 *c, void *ud) {    /* (format, default, unit, min, max), in frames */
    (void)ud;
    uint64_t max = win64_arg_i(c, 5), min = win64_arg_i(c, 4);
    if (c->r8) W32(c->r8, io_frames * 2);
    if (c->r9) W32(c->r9, io_frames);
    if (min) W32(min, io_frames);
    if (max) W32(max, 480 / io_frames * io_frames > io_frames * 2 ? 480 / io_frames * io_frames : io_frames * 2);
    c->rax = 0;
}
static void client_current3(CPU64 *c, void *ud) {    /* (format, frames) */
    (void)ud;
    if (c->rdx) W64(c->rdx, mix_format(SELF(Client, c)->ep));
    if (c->r8) W32(c->r8, io_frames * 2);
    c->rax = 0;
}

/* ---- IAudioRenderClient, IAudioCaptureClient, IAudioClock ---- */
static float load(const uint8_t *p, uint32_t bits, uint32_t flt) {
    if (flt) { float v; memcpy(&v, p, 4); return v; }
    if (bits == 16) { int16_t v; memcpy(&v, p, 2); return v / 32768.0f; }
    if (bits == 24) return (float)((int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0);
    int32_t v; memcpy(&v, p, 4); return (float)(v / 2147483648.0);
}
static void store(uint8_t *p, float v, uint32_t bits, uint32_t flt) {
    if (flt) { memcpy(p, &v, 4); return; }
    double d = v < -1 ? -1 : v > 1 ? 1 : v;
    if (bits == 16) { int16_t s = (int16_t)lrint(d * 32767); memcpy(p, &s, 2); return; }
    int32_t s = (int32_t)lrint(d * 2147483647.0);
    if (bits == 24) { p[0] = (uint8_t)(s >> 8); p[1] = (uint8_t)(s >> 16); p[2] = (uint8_t)(s >> 24); return; }
    memcpy(p, &s, 4);
}
static void render_get(CPU64 *c, void *ud) {         /* (frames, data) */
    Client *a = client_of(c, ud);
    uint32_t n = (uint32_t)c->rdx;
    READY(a);
    if (!c->r8) { c->rax = E_POINTER_; return; }
    W64(c->r8, 0);
    if (a->held) { c->rax = AC_OUT_OF_ORDER; return; }
    /* An exclusive event stream always fills a whole buffer while the last one plays. */
    uint32_t cap = a->buffer * (a->exclusive ? 2 : 1), f = fill(a);
    if (n > a->buffer || (!a->exclusive && n > cap - (f < cap ? f : cap))) { c->rax = AC_BUFFER_TOO_LARGE; return; }
    a->held = n;
    W64(c->r8, (uint64_t)(uintptr_t)a->lin);
    c->rax = 0;
}
static void render_release(CPU64 *c, void *ud) {     /* (frames, flags) */
    Client *a = client_of(c, ud);
    uint32_t n = (uint32_t)c->rdx, silent = (uint32_t)c->r8 & 2;
    READY(a);
    if (!n) { a->held = 0; c->rax = 0; return; }
    if (!a->held) { c->rax = AC_OUT_OF_ORDER; return; }
    if (n > a->held) { c->rax = AC_INVALID_SIZE; return; }
    a->held = 0;
    uint32_t cap = a->buffer * (a->exclusive ? 2 : 1), step = a->bits / 8;
    if (fill(a) + n > cap) { atomic_fetch_add(&a->over, 1); c->rax = 0; return; }     /* exclusive only: a third buffer */
    uint64_t wr = atomic_load_explicit(&a->wr, memory_order_relaxed), now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for (uint64_t k = wr / 16; k <= (wr + n - 1) / 16; k++) a->put_ns[k & 1023] = now;
    float peak = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = a->lin + i * a->align;
        float *d = a->ring[(wr + i) & (RING - 1)];
        d[0] = silent ? 0 : load(p, a->bits, a->flt);
        d[1] = silent ? 0 : a->ch > 1 ? load(p + step, a->bits, a->flt) : d[0];
        if (trace_stalls) peak = fmaxf(peak, fmaxf(fabsf(d[0]), fabsf(d[1])));
    }
    if (trace_stalls && n == 64 && a->exclusive && peak < 0.000001f) atomic_fetch_add(&blank_blocks, 1);
    atomic_store_explicit(&a->wr, wr + n, memory_order_release);
    c->rax = 0;
}
static void capture_get(CPU64 *c, void *ud) {        /* (data, frames, flags, position, time) */
    Client *a = client_of(c, ud);
    uint64_t pos = win64_arg_i(c, 4), when = win64_arg_i(c, 5);
    READY(a);
    if (!c->rdx || !c->r8 || !c->r9) { c->rax = E_POINTER_; return; }
    if (a->packet) { c->rax = AC_OUT_OF_ORDER; return; }
    uint32_t n = capture_next(a), step = a->bits / 8;
    W64(c->rdx, 0); W32(c->r8, n); W32(c->r9, 0);
    if (a->exclusive && (a->flags & FLAG_EVENT) && n < a->buffer) n = 0;
    if (!n) { W32(c->r8, 0); c->rax = AC_BUFFER_EMPTY; return; }
    uint64_t rd = atomic_load_explicit(&a->rd, memory_order_relaxed);
    if (atomic_load_explicit(&ping.left, memory_order_relaxed)) {
        ping.held_in += (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - atomic_load(&a->hw_ns)) - (double)rd * 1e9 / a->rate; ping.n_in++;
    }
    const float gain = atomic_load(&a->ep->muted) ? 0.0f : atomic_load(&a->ep->volume);
    for (uint32_t i = 0; i < n; i++) {
        const float *s = a->ring[(rd + i) & (RING - 1)];
        float sample[2];
        if (a->lag > i) {
            recover_frame(a->ring, RING - 1, rd + i, a->lag - i, sample);
            s = sample;
        }
        uint8_t *p = a->lin + i * a->align;
        store(p, s[0] * gain, a->bits, a->flt);
        if (a->ch > 1) store(p + step, s[1] * gain, a->bits, a->flt);
    }
    W64(c->rdx, (uint64_t)(uintptr_t)a->lin);
    W32(c->r9, a->glitch ? 1 : 0);                   /* DATA_DISCONTINUITY */
    a->glitch = 0;
    if (pos) W64(pos, rd);
    if (when) W64(when, clock_gettime_nsec_np(CLOCK_MONOTONIC) / 100 - (uint64_t)n * 10000000 / a->rate);
    a->packet = 1; a->held = n;
    c->rax = 0;
}
static void capture_release(CPU64 *c, void *ud) {
    Client *a = client_of(c, ud);
    uint32_t n = (uint32_t)c->rdx;
    READY(a);
    if (!a->packet) { c->rax = n ? AC_OUT_OF_ORDER : 0; return; }
    if (n && n != a->held) { c->rax = AC_INVALID_SIZE; return; }
    a->packet = 0; a->held = 0;
    if (n && a->lag) {
        a->lag = n < a->lag ? a->lag - n : 0;
        if (!a->lag) atomic_store(&a->recovering, 0);
    }
    atomic_fetch_add_explicit(&a->rd, n, memory_order_acq_rel);
    c->rax = 0;
}
static void capture_size(CPU64 *c, void *ud) {
    Client *a = client_of(c, ud);
    READY(a);
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    uint32_t n = a->packet ? a->held : capture_next(a);
    if (a->exclusive && (a->flags & FLAG_EVENT) && n < a->buffer) n = 0;
    W32(c->rdx, n);
    c->rax = 0;
}
static void clock_freq(CPU64 *c, void *ud) {
    Client *a = client_of(c, ud);
    READY(a);
    if (c->rdx) W64(c->rdx, a->rate);
    c->rax = c->rdx ? 0 : E_POINTER_;
}
static void clock_pos(CPU64 *c, void *ud) {
    Client *a = client_of(c, ud);
    READY(a);
    if (!c->rdx) { c->rax = E_POINTER_; return; }
    uint64_t f, t, s;
    int tries = 0;
    do {
        s = atomic_load_explicit(&a->clock_seq, memory_order_acquire);
        f = atomic_load_explicit(&a->clock_frames, memory_order_acquire);
        t = atomic_load_explicit(&a->clock_ns, memory_order_acquire);
    } while (((s & 1) || s != atomic_load_explicit(&a->clock_seq, memory_order_acquire)) && ++tries < 100);
    W64(c->rdx, f);
    if (c->r8) W64(c->r8, t / 100);
    c->rax = 0;
}
static void clock_traits(CPU64 *c, void *ud) { (void)ud; if (c->rdx) W32(c->rdx, 0); c->rax = 0; }

/* ---- devices coming and going ---- */
static void mark_gone(void) {
    pthread_mutex_lock(&dev_mu);
    refresh_locked();
    pthread_mutex_unlock(&dev_mu);
    pthread_mutex_lock(&client_mu);
    for (Client *a = clients; a; a = a->next) {
        int there = a->ready && a->ep->live && a->ep->dev == a->dev;
        /* As on Windows, a stream does not outlive its device's rate. Core Audio converts what is played, but not what is recorded. */
        int other = there && a->ep->capture && hal_rate(a->dev) != a->dev_rate;
        if (a->ready && (!there || other) && !atomic_exchange(&a->gone, 1)) {
            fprintf(stderr, other ? "[audio] %s has another sample rate now\n" : "[audio] %s was unplugged\n", a->ep->name);
            dispatch_semaphore_signal(a->wake);
        }
    }
    pthread_mutex_unlock(&client_mu);
}
/* The game's IMMNotificationClient is called on this thread, which has a guest CPU of its own. */
static void *notify_main(void *arg) {
    (void)arg;
    static CPU64 cpu;
    pthread_setname_np("pc-audio-devices");
    rt_init_thread_cpu(&cpu, 1 << 20);
    pc_thread_attach(&cpu);
    char def[2][64] = {"", ""};
    enum { MAX = 128 };
    static struct { Endpoint *e; int live; } seen[MAX];
    int known = 0;
    for (int first = 1;; first = 0) {
        if (!first) {
            dispatch_semaphore_wait(notify_sem, DISPATCH_TIME_FOREVER);
            usleep(200000);                          /* a device shows up in several steps */
            while (!dispatch_semaphore_wait(notify_sem, DISPATCH_TIME_NOW)) {}
            atomic_store(&devices_changed, 1);
            mark_gone();
        }
        struct { Endpoint *e; int kind; } todo[MAX + 2];        /* 0 added/active, 1 unplugged, 2 default */
        uint64_t to[16];
        int n = 0;
        pthread_mutex_lock(&dev_mu);
        refresh_locked();
        for (Endpoint *e = endpoints; e; e = e->next) {
            int i = 0;
            while (i < known && seen[i].e != e) i++;
            if (i == known) { if (known == MAX) break; seen[known].e = e; seen[known++].live = 0; }
            if (seen[i].live != e->live) { seen[i].live = e->live; todo[n].e = e; todo[n++].kind = !e->live; }
        }
        for (int f = 0; f < 2; f++) {
            Endpoint *e = default_endpoint(f);
            if (e && strcmp(def[f], e->id)) { snprintf(def[f], sizeof def[f], "%s", e->id); todo[n].e = e; todo[n++].kind = 2; }
        }
        memcpy(to, notify_clients, sizeof to);
        pthread_mutex_unlock(&dev_mu);
        if (first) continue;
        for (int i = 0; i < n; i++) for (int k = 0; k < 16; k++) {
            if (!to[k]) continue;
            uint64_t vt = R64(to[k]), id = utf16(todo[i].e->id);
            if (todo[i].kind == 2)
                for (int role = 0; role < 3; role++) rt_invoke_win64(&cpu, R64(vt + 6 * 8), to[k], (uint64_t)todo[i].e->capture, (uint64_t)role, id, 0, 0);
            else rt_invoke_win64(&cpu, R64(vt + 3 * 8), to[k], id, todo[i].kind ? 8 : 1, 0, 0, 0);
            free((void *)(uintptr_t)id);
        }
    }
    return NULL;
}
static OSStatus on_devices(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *ref) {
    (void)o; (void)n; (void)a; (void)ref;
    atomic_store(&devices_changed, 1);
    dispatch_semaphore_signal(notify_sem);
    return noErr;
}

/* ---- set up ---- */
static RTShimFn next_create;
static void *next_create_ud;
static void set_up(void) {
#define T(vt, i, name, fn, ud) vt[i] = rt_alloc_dynamic_thunk(name, fn, (void *)(uintptr_t)(ud))
#define UNKNOWN(vt, name, qi, add, rel, ud) T(vt, 0, name "::QueryInterface", qi, ud); T(vt, 1, name "::AddRef", add, ud); T(vt, 2, name "::Release", rel, ud)
    UNKNOWN(vt_enum, "IMMDeviceEnumerator", enum_qi, com_one, com_one, 0);
    T(vt_enum, 3, "IMMDeviceEnumerator::EnumAudioEndpoints", enum_list, 0);
    T(vt_enum, 4, "IMMDeviceEnumerator::GetDefaultAudioEndpoint", enum_default, 0);
    T(vt_enum, 5, "IMMDeviceEnumerator::GetDevice", enum_get, 0);
    T(vt_enum, 6, "IMMDeviceEnumerator::RegisterEndpointNotificationCallback", enum_notify, 0);
    T(vt_enum, 7, "IMMDeviceEnumerator::UnregisterEndpointNotificationCallback", enum_notify, 1);
    UNKNOWN(vt_coll, "IMMDeviceCollection", coll_qi, coll_add, coll_rel, 0);
    T(vt_coll, 3, "IMMDeviceCollection::GetCount", coll_count, 0);
    T(vt_coll, 4, "IMMDeviceCollection::Item", coll_item, 0);
    UNKNOWN(vt_dev, "IMMDevice", device_qi, com_one, com_one, 0);
    T(vt_dev, 3, "IMMDevice::Activate", device_activate, 0);
    T(vt_dev, 4, "IMMDevice::OpenPropertyStore", device_store, 0);
    T(vt_dev, 5, "IMMDevice::GetId", device_id, 0);
    T(vt_dev, 6, "IMMDevice::GetState", device_state, 0);
    UNKNOWN(vt_ep, "IMMEndpoint", device_qi, com_one, com_one, 1);
    T(vt_ep, 3, "IMMEndpoint::GetDataFlow", endpoint_flow, 0);
    UNKNOWN(vt_vol, "IAudioEndpointVolume", vol_qi, com_one, com_one, 0);
    T(vt_vol, 3, "IAudioEndpointVolume::RegisterControlChangeNotify", com_ok, 0);
    T(vt_vol, 4, "IAudioEndpointVolume::UnregisterControlChangeNotify", com_ok, 0);
    T(vt_vol, 5, "IAudioEndpointVolume::GetChannelCount", vol_channels, 0);
    T(vt_vol, 6, "IAudioEndpointVolume::SetMasterVolumeLevel", vol_set, 1);
    T(vt_vol, 7, "IAudioEndpointVolume::SetMasterVolumeLevelScalar", vol_set, 0);
    T(vt_vol, 8, "IAudioEndpointVolume::GetMasterVolumeLevel", vol_get, 1);
    T(vt_vol, 9, "IAudioEndpointVolume::GetMasterVolumeLevelScalar", vol_get, 0);
    T(vt_vol, 10, "IAudioEndpointVolume::SetChannelVolumeLevel", vol_set, 3);
    T(vt_vol, 11, "IAudioEndpointVolume::SetChannelVolumeLevelScalar", vol_set, 2);
    T(vt_vol, 12, "IAudioEndpointVolume::GetChannelVolumeLevel", vol_get, 3);
    T(vt_vol, 13, "IAudioEndpointVolume::GetChannelVolumeLevelScalar", vol_get, 2);
    T(vt_vol, 14, "IAudioEndpointVolume::SetMute", vol_set_mute, 0);
    T(vt_vol, 15, "IAudioEndpointVolume::GetMute", vol_get_mute, 0);
    for (int i = 16; i < 19; i++) T(vt_vol, i, "IAudioEndpointVolume::VolumeStep", com_notimpl, 0);
    T(vt_vol, 19, "IAudioEndpointVolume::QueryHardwareSupport", vol_support, 0);
    T(vt_vol, 20, "IAudioEndpointVolume::GetVolumeRange", vol_range, 0);
    UNKNOWN(vt_store, "IPropertyStore", device_qi, com_one, com_one, 2);
    T(vt_store, 3, "IPropertyStore::GetCount", store_count, 0);
    T(vt_store, 4, "IPropertyStore::GetAt", store_at, 0);
    T(vt_store, 5, "IPropertyStore::GetValue", store_get, 0);
    T(vt_store, 6, "IPropertyStore::SetValue", com_notimpl, 0);
    T(vt_store, 7, "IPropertyStore::Commit", com_ok, 0);
    UNKNOWN(vt_client, "IAudioClient", client_qi, client_add, client_rel, 0);
    static const struct { const char *name; RTShimFn fn; } m[] = {
        {"Initialize", client_init}, {"GetBufferSize", client_bufsize}, {"GetStreamLatency", client_latency}, {"GetCurrentPadding", client_padding},
        {"IsFormatSupported", client_supported}, {"GetMixFormat", client_mix}, {"GetDevicePeriod", client_period}, {"Start", client_start},
        {"Stop", client_stop}, {"Reset", client_reset}, {"SetEventHandle", client_event}, {"GetService", client_service},
        {"IsOffloadCapable", client_offload}, {"SetClientProperties", com_ok}, {"GetBufferSizeLimits", com_notimpl},
        {"GetSharedModeEnginePeriod", client_periods3}, {"GetCurrentSharedModeEnginePeriod", client_current3}, {"InitializeSharedAudioStream", client_init3}};
    static char names[18][64];
    for (int i = 0; i < 18; i++) {
        snprintf(names[i], sizeof names[i], "IAudioClient::%s", m[i].name);
        T(vt_client, i + 3, names[i], m[i].fn, 0);
    }
    UNKNOWN(vt_render, "IAudioRenderClient", client_qi, client_add, client_rel, 1);
    T(vt_render, 3, "IAudioRenderClient::GetBuffer", render_get, 1);
    T(vt_render, 4, "IAudioRenderClient::ReleaseBuffer", render_release, 1);
    UNKNOWN(vt_capture, "IAudioCaptureClient", client_qi, client_add, client_rel, 1);
    T(vt_capture, 3, "IAudioCaptureClient::GetBuffer", capture_get, 1);
    T(vt_capture, 4, "IAudioCaptureClient::ReleaseBuffer", capture_release, 1);
    T(vt_capture, 5, "IAudioCaptureClient::GetNextPacketSize", capture_size, 1);
    UNKNOWN(vt_clock, "IAudioClock", client_qi, client_add, client_rel, 2);
    T(vt_clock, 3, "IAudioClock::GetFrequency", clock_freq, 2);
    T(vt_clock, 4, "IAudioClock::GetPosition", clock_pos, 2);
    T(vt_clock, 5, "IAudioClock::GetCharacteristics", clock_traits, 2);
#undef UNKNOWN
#undef T
    the_enum.vt = vt_enum;
    /* Property changes come on the HAL's own thread, not on a run loop the game doesn't have. */
    CFRunLoopRef none = NULL;
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyRunLoop, kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, sizeof none, &none);
    static const AudioObjectPropertySelector watch[] = {kAudioHardwarePropertyDevices, kAudioHardwarePropertyDefaultInputDevice, kAudioHardwarePropertyDefaultOutputDevice};
    for (int i = 0; i < 3; i++) {
        a.mSelector = watch[i];
        AudioObjectAddPropertyListener(kAudioObjectSystemObject, &a, on_devices, NULL);
    }
    pthread_t t;
    if (!pc_thread_create(&t, notify_main, NULL)) pthread_detach(t);
    pthread_mutex_lock(&dev_mu);
    refresh_locked();
    Endpoint *in = default_endpoint(1), *out = default_endpoint(0);
    fprintf(stderr, "[audio] default output %s, default input %s\n", out ? out->name : "none", in ? in->name : "none");
    for (Endpoint *e = endpoints; e; e = e->next)
        fprintf(stderr, "[audio]   %s %s%s\n", e->capture ? "in " : "out", e->name, e->vid ? " (USB)" : "");
    pthread_mutex_unlock(&dev_mu);
}
static void w_create_instance(CPU64 *c, void *ud) {
    (void)ud;
    if (!same(c->rcx, &CLSID_Enum)) { next_create(c, next_create_ud); return; }
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, set_up);
    uint64_t ppv = win64_arg_i(c, 4);
    if (ppv) W64(ppv, (uint64_t)(uintptr_t)&the_enum);
    c->rax = ppv ? 0 : E_POINTER_;
}
/* PortAudio passes its interfaces to its own thread through a marshalling stream. All threads share
   one apartment here, so the stream only has to keep the interface and its reference. */
typedef struct { const uint64_t *vt; atomic_int refs; _Atomic uint64_t obj; } Marshal;
static uint64_t vt_marshal[14];
static void guest_release(CPU64 *c, uint64_t obj) { if (obj) rt_invoke_win64(c, R64(R64(obj) + 16), obj, 0, 0, 0, 0, 0); }
static void marshal_qi(CPU64 *c, void *ud) {
    (void)ud;
    int ok = same(c->rdx, &IID_Unknown);
    if (ok) atomic_fetch_add(&SELF(Marshal, c)->refs, 1);
    answer(c, ok ? c->rcx : 0);
}
static void marshal_add(CPU64 *c, void *ud) { (void)ud; c->rax = (uint32_t)atomic_fetch_add(&SELF(Marshal, c)->refs, 1) + 1; }
static void marshal_rel(CPU64 *c, void *ud) {
    (void)ud;
    Marshal *k = SELF(Marshal, c);
    int left = atomic_fetch_sub(&k->refs, 1) - 1;
    if (!left) { guest_release(c, atomic_exchange(&k->obj, 0)); free(k); }
    c->rax = (uint32_t)left;
}
static void marshal_set_up(void) {
    vt_marshal[0] = rt_alloc_dynamic_thunk("IStream::QueryInterface", marshal_qi, NULL);
    vt_marshal[1] = rt_alloc_dynamic_thunk("IStream::AddRef", marshal_add, NULL);
    vt_marshal[2] = rt_alloc_dynamic_thunk("IStream::Release", marshal_rel, NULL);
    uint64_t no = rt_alloc_dynamic_thunk("IStream (marshalling only)", com_notimpl, NULL);
    for (int i = 3; i < 14; i++) vt_marshal[i] = no;
}
static void w_marshal(CPU64 *c, void *ud) {          /* (iid, object, stream out) */
    (void)ud;
    uint64_t iid = c->rdx ? c->rcx : 0, obj = c->rdx, out = c->r8;
    if (!out || !iid) { c->rax = E_INVALIDARG_; return; }
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, marshal_set_up);
    W64(out, 0);
    uint64_t *face = calloc(1, sizeof *face);
    uint32_t hr = (uint32_t)rt_invoke_win64(c, R64(R64(obj)), obj, iid, (uint64_t)(uintptr_t)face, 0, 0, 0);
    if (!(hr >> 31) && *face) {
        Marshal *k = calloc(1, sizeof *k);
        k->vt = vt_marshal;
        atomic_init(&k->refs, 1);
        atomic_init(&k->obj, *face);
        W64(out, (uint64_t)(uintptr_t)k);
        hr = 0;
    } else if (!(hr >> 31)) hr = E_NOINTERFACE_;
    free(face);
    c->rax = hr;
}
static void w_unmarshal(CPU64 *c, void *ud) {        /* (stream, iid, out): takes the stream's reference */
    (void)ud;
    uint64_t stream = c->rcx, iid = c->rdx, out = c->r8;
    if (out) W64(out, 0);
    if (!stream || !iid || !out) { c->rax = E_INVALIDARG_; return; }
    uint64_t obj = atomic_exchange(&((Marshal *)(uintptr_t)stream)->obj, 0);
    uint32_t hr = obj ? (uint32_t)rt_invoke_win64(c, R64(R64(obj)), obj, iid, out, 0, 0, 0) : 0x800401FDu;    /* CO_E_OBJNOTCONNECTED */
    guest_release(c, obj);
    guest_release(c, stream);
    c->rax = hr;
}
/* Windows' multimedia scheduler: the game's audio threads ask for "Pro Audio" or similar. */
static void w_av_set(CPU64 *c, void *ud) {           /* (task, index) */
    char task[64] = "";
    if (c->rcx && ud) win32_w16_to_u8((const uint16_t *)(uintptr_t)c->rcx, task, sizeof task);
    else if (c->rcx) snprintf(task, sizeof task, "%s", (const char *)(uintptr_t)c->rcx);
    if (strcasestr(task, "audio")) {
        double period = 1000.0 * io_frames / MIX_RATE;
        realtime(period, period * 0.4, period * 0.8);
        pro_audio = 1;
    }
    else pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    fprintf(stderr, "[audio] thread task \"%s\"\n", task);
    if (c->rdx) W32(c->rdx, 1);
    c->rax = 0x41565254;                             /* any non-null handle */
}
static void w_av_revert(CPU64 *c, void *ud) {
    (void)ud;
    leave_device();
    pro_audio = pc_realtime = 0;
    thread_standard_policy_data_t p = {0};
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_STANDARD_POLICY, (thread_policy_t)&p, THREAD_STANDARD_POLICY_COUNT);
    c->rax = 1;
}

/* PC_AUDIO_CABLE=1, for tests with no cable: the Mac's own microphone again, under the cable's name.
   Only this process sees the device, and it goes with it. */
static void pretend_cable(void) {
    const void *mk[] = {CFSTR(kAudioSubDeviceUIDKey)}, *mv[] = {CFSTR("BuiltInMicrophoneDevice")};
    CFDictionaryRef mic = CFDictionaryCreate(NULL, mk, mv, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFArrayRef subs = CFArrayCreate(NULL, (const void **)&mic, 1, &kCFTypeArrayCallBacks);
    const void *k[] = {CFSTR(kAudioAggregateDeviceNameKey), CFSTR(kAudioAggregateDeviceUIDKey), CFSTR(kAudioAggregateDeviceIsPrivateKey), CFSTR(kAudioAggregateDeviceSubDeviceListKey)};
    const void *v[] = {CFSTR(CABLE), CFSTR("rs-plus-native-test-cable"), kCFBooleanTrue, subs};
    CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    AudioObjectID dev = 0;
    OSStatus rc = AudioHardwareCreateAggregateDevice(d, &dev);
    fprintf(stderr, "[audio] pretend cable: %s (%d)\n", rc ? "failed" : "made", rc);
    CFRelease(d); CFRelease(subs); CFRelease(mic);
}
void pc_register_audio(void) {
    bend_set_up();
    const char *s = getenv("PC_AUDIO_BUFFER");
    if (s && atoi(s) >= 16 && atoi(s) <= 2048) io_frames = (uint32_t)atoi(s);
    if ((s = getenv("PC_AUDIO_LINEUP"))) line_up = atoi(s);
    meter = (s = getenv("PC_AUDIO_METER")) && atoi(s);
    game64 = (s = getenv("PC_AUDIO_BLOCK")) && !strcmp(s, "64");
    atomic_store(&mixrt, game64 && (!(s = getenv("PC_AUDIO_MIXRT")) || atoi(s)));
    trace_stalls = meter && game64 && (s = getenv("PC_AUDIO_STALLS")) && atoi(s);
    s = getenv("PC_AUDIO_MUTE");
    probe = s && !strcmp(s, "probe") && meter && getenv("PC_DRIVE");
    atomic_store(&mute, s && (atoi(s) || !strcmp(s, "probe")));
    if ((s = getenv("PC_AUDIO_CABLE")) && atoi(s)) pretend_cable();
    notify_sem = dispatch_semaphore_create(0);
    set_event = rt_find_shim("SetEvent", NULL);
    next_create = rt_find_shim("CoCreateInstance", &next_create_ud);
    if (!set_event || !next_create) abort();
    rt_register_shim("CoCreateInstance", w_create_instance, NULL);
    rt_register_shim("CoMarshalInterThreadInterfaceInStream", w_marshal, NULL);
    rt_register_shim("CoGetInterfaceAndReleaseStream", w_unmarshal, NULL);
    rt_register_shim("AvSetMmThreadCharacteristicsA", w_av_set, NULL);
    rt_register_shim("AvSetMmThreadCharacteristicsW", w_av_set, (void *)1);
    rt_register_shim("AvRevertMmThreadCharacteristics", w_av_revert, NULL);
}
