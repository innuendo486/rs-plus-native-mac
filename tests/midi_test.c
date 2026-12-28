/* pc_midi.c against a virtual keyboard that this test makes: no instrument needed. */
#include "pc_native.h"
#include <CoreMIDI/CoreMIDI.h>
#include <assert.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct { const char *name; RTShimFn fn; void *ud; } shims[16];
static int nshims;
void rt_register_shim(const char *n, RTShimFn fn, void *ud) { shims[nshims].name = n; shims[nshims].fn = fn; shims[nshims++].ud = ud; }
void rt_init_thread_cpu(CPU64 *c, size_t s) { (void)c; (void)s; }
void rt_destroy_thread_cpu(CPU64 *c) { (void)c; }
void pc_thread_attach(CPU64 *c) { (void)c; }
static _Atomic int came, left;
void pc_device_change(int c) { if (c) came++; else left++; }
int pc_thread_create(pthread_t *t, void *(*fn)(void *), void *a) { return pthread_create(t, NULL, fn, a); }

static struct { uint32_t what; uint64_t handle, instance, data, ms; } got[64];
static _Atomic int n;
static int close_inside;
static uint32_t call(const char *name, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t f);
uint64_t rt_invoke_win64(CPU64 *c, uint64_t f, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t g, uint64_t h) {
    (void)c; (void)h;
    assert(f == 0x1234);
    got[n].handle = a; got[n].what = (uint32_t)b; got[n].instance = d; got[n].data = e; got[n].ms = g;
    n++;
    if (close_inside && b == 0x3C3) { close_inside = 0; assert(call("midiInClose", a, 0, 0, 0, 0) == 0); }
    return 0;
}
static uint32_t call(const char *name, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t f) {
    CPU64 c = {0};
    uint64_t st[8] = {0, 0, 0, 0, 0, f, 0, 0};
    c.rcx = a; c.rdx = b; c.r8 = d; c.r9 = e; c.rsp = (uint64_t)(uintptr_t)st;
    for (int i = 0; i < nshims; i++) if (!strcmp(shims[i].name, name)) { shims[i].fn(&c, shims[i].ud); return (uint32_t)c.rax; }
    abort();
}
#define P(x) ((uint64_t)(uintptr_t)(x))
#define IS(x, want) do { uint64_t r_ = (x); if (r_ != (uint64_t)(want)) { printf("FAILED line %d: %s is %llx\n", __LINE__, #x, (unsigned long long)r_); exit(1); } } while (0)
static MIDIEndpointRef key;
static const char *self;
static MIDIClientRef me;
static void send(const uint8_t *b, size_t size) {
    MIDIEventList l;
    uint32_t w = 0x20000000u | (uint32_t)b[0] << 16 | (uint32_t)b[1] << 8 | (size > 2 ? b[2] : 0);
    MIDIEventPacket *p = MIDIEventListInit(&l, kMIDIProtocol_1_0);
    MIDIEventListAdd(&l, sizeof l, p, 0, 1, &w);
    IS(MIDIReceivedEventList(key, &l), 0);
}
static void wait_for(int want) { for (int i = 0; i < 200 && n < want; i++) usleep(10000); usleep(50000); IS(n, want); }

static void *test(void *arg) {
    (void)arg;
    for (int i = 0, old = 1; i < 100 && old; i++) {         /* the keyboard of a run just before: its going would shift the numbers */
        old = 0;
        for (ItemCount k = 0; k < MIDIGetNumberOfSources(); k++) {
            CFStringRef name = NULL;
            MIDIObjectGetStringProperty(MIDIGetSource(k), kMIDIPropertyName, &name);
            if (name) { old |= CFStringHasPrefix(name, CFSTR("Pretend")); CFRelease(name); }
        }
        if (old) usleep(20000);
    }
    IS(MIDISourceCreateWithProtocol(me, CFSTR("Pretend keyboard with a very long name"), kMIDIProtocol_1_0, &key), 0);
    uint32_t count = 0, at;
    for (int i = 0; i < 100 && !(count = call("midiInGetNumDevs", 0, 0, 0, 0, 0)); i++) usleep(20000);
    struct { uint16_t maker, product; uint32_t version; char name[32]; uint32_t support, maker_id[4], product_id[4], name_id[4], end; } caps = { .end = 0x5a5a5a5a };
    for (at = 0; at < count; at++) {
        IS(call("midiInGetDevCapsA", at, P(&caps), 92, 0, 0), 0);
        if (!strncmp(caps.name, "Pretend", 7)) break;
    }
    if (at == count) { printf("FAILED: the keyboard is not in the list of %u\n", count); exit(1); }
    IS(strcmp(caps.name, "Pretend keyboard with a very lo"), 0);
    SInt32 number = 0;
    MIDIObjectGetIntegerProperty(key, kMIDIPropertyUniqueID, &number);
    IS(caps.product_id[0], (uint32_t)number); IS(caps.end, 0x5a5a5a5a);
    IS(call("midiInGetDevCapsA", count, P(&caps), 92, 0, 0), 2);

    uint64_t h = 0;
    uint32_t id = 99;
    IS(call("midiInOpen", P(&h), count, 0x1234, 7, 0x30000), 2);
    IS(call("midiInOpen", P(&h), at, 0x1234, 7, 0x30000), 0);
    IS(n, 1); IS(got[0].what, 0x3C1); IS(got[0].instance, 7); IS(got[0].handle, h);
    IS(call("midiInGetID", h, P(&id), 0, 0, 0), 0); IS(id, at);
    send((uint8_t[]){0x90, 60, 100}, 3);            /* not started: dropped */
    usleep(100000);
    IS(n, 1);
    IS(call("midiInStart", h, 0, 0, 0, 0), 0);
    usleep(100000);
    send((uint8_t[]){0x90, 60, 100}, 3);
    send((uint8_t[]){0x81, 64, 5}, 3);
    send((uint8_t[]){0xC2, 9}, 2);
    wait_for(4);
    IS(got[1].what, 0x3C3); IS(got[1].data, 0x643C90); IS(got[2].data, 0x054081); IS(got[3].data, 0x0009C2);
    if (got[1].ms < 90 || got[1].ms > 1000 || got[2].ms < got[1].ms) { printf("FAILED: time %llu ms\n", (unsigned long long)got[1].ms); exit(1); }
    IS(call("midiInStop", h, 0, 0, 0, 0), 0);
    send((uint8_t[]){0x90, 61, 100}, 3);
    usleep(100000);
    IS(n, 4);
    IS(call("midiInClose", h, 0, 0, 0, 0), 0);
    IS(n, 5); IS(got[4].what, 0x3C2);
    IS(call("midiInClose", h, 0, 0, 0, 0), 5);
    IS(call("midiInStart", h, 0, 0, 0, 0), 5);

    IS(call("midiInOpen", P(&h), at, 0x1234, 8, 0x30000), 0);      /* again, and closed from its own callback */
    IS(call("midiInStart", h, 0, 0, 0, 0), 0);
    close_inside = 1;
    send((uint8_t[]){0x90, 62, 1}, 3);
    wait_for(8);
    IS(got[6].data, 0x013E90); IS(got[7].what, 0x3C2);
    /* Plugged in and out: by another process, since macOS does not report our own. */
    MIDIEndpointDispose(key);
    pid_t other;
    extern char **environ;
    int cames = came, lefts = left;
    IS(posix_spawn(&other, self, NULL, NULL, (char *[]){(char *)self, "keyboard", NULL}, environ), 0);
    for (int i = 0; i < 250 && left == lefts; i++) usleep(20000);
    IS(came, cames + 1); IS(left > lefts, 1);
    printf("all passed\n");
    exit(0);
}
int main(int argc, char **argv) {
    self = argv[0];
    if (argc > 1) {
        MIDIClientRef c;
        IS(MIDIClientCreate(CFSTR("other"), NULL, NULL, &c), 0);
        IS(MIDISourceCreateWithProtocol(c, CFSTR("Plugged in"), kMIDIProtocol_1_0, &key), 0);
        sleep(1);
        return 0;
    }
    pthread_t t;
    IS(MIDIClientCreate(CFSTR("test"), NULL, NULL, &me), 0);       /* on this thread: the notices go to the first one that connects */
    pc_register_midi();
    pthread_create(&t, NULL, test, NULL);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 15, false);
    printf("FAILED: no end after 15 s\n");
    return 1;
}
