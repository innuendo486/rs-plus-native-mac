/* Exercise the engine and stream hooks with a fake dispatcher and ordinary memory. */
#include "pc_native.h"
#include "pc_audio_queue.h"
#include "pc_audio_ping.h"
#include "pc_audio_monitor.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static PcLibrary library;
const PcLibrary *pc_lib = &library;
enum { SLOT_LIFTED = 1 };
typedef struct { int kind; } DispatchSlot;
static RTLiftedFn hooks[PC_PLACES];
static int installed, calls;
static unsigned sizes[2];
static uint64_t to_guest(uint64_t a) { return a; }
static const DispatchSlot *disp_lookup(uint64_t a) {
    static const DispatchSlot lifted = { SLOT_LIFTED };
    return a ? &lifted : NULL;
}
static void place(int i, int kind, RTLiftedFn fn, RTShimFn shim, const char *name) {
    assert(kind == SLOT_LIFTED && !shim && !name);
    hooks[i] = fn;
    ++installed;
}
static void original(CPU64 *c) { ++calls; }
RTLiftedFn pc_lifted(uint64_t addr) { return original; }
void pc_audio_callback(unsigned frames, int capture) { sizes[capture] = frames; }
static unsigned want, have;
void pc_audio_queue(unsigned requested, unsigned available) { want = requested; have = available; }
#include "pc_audio_engine.inc"

static void check_queue(void) {
    AudioQueue q = {0};
    uint64_t now = 1000000000;
    for (int i = 0; i < 50; i++) {
        queue_read(&q, 64, 64, now);
        assert(!queue_action(&q, now, 0, 0));
    }
    for (int i = 0; i < 10; i++) queue_read(&q, 64, 128, now);
    assert(!queue_action(&q, now + 5000000, 0, 0));  /* stale */
    assert(!queue_action(&q, now, now - 10000000, 0));  /* recent sound */
    queue_read(&q, 64, UINT32_MAX, now);        /* wrap */
    assert(!queue_action(&q, now, 0, 0));
    for (int i = 0; i < 30; i++) queue_read(&q, 128, 512, now);
    assert(!queue_action(&q, now, 0, 0));
    queue_read(&q, 64, 0, now);
    assert(atomic_load(&q.short_reads) == 1);
    /* A 16-block backlog with matching clocks. One new block and one
       consumption per cycle unless an input event has been withheld. */
    unsigned extra = 16;
    for (int i = 0; i < 200; i++) {
        now += 1333333;
        queue_read(&q, 64, 64 * (1 + extra), now);
        if (queue_action(&q, now, 0, 0)) { assert(extra); extra--; }
    }
    assert(!extra && atomic_load(&q.trims) == 16);
    for (int i = 0; i < 10; ++i) queue_read(&q, 64, 128, now);
    assert(!queue_action(&q, now + 5000000, now, 1));
    assert(queue_action(&q, now, now, 1) == QUEUE_RECOVER);
    assert(!queue_action(&q, now, now, 1));
}
static void check_recovery(void) {
    float ring[128][2], out[2];
    for (unsigned i = 0; i < 128; ++i) ring[i][0] = i, ring[i][1] = -ring[i][0];
    for (unsigned i = 0; i <= RECOVERY_LENGTH; ++i) {
        float target = 64 + i + i / (float)RECOVERY_SCALE;
        ring[i & 127][0] = 128 + i;
        ring[i & 127][1] = -ring[i & 127][0];
        recover_frame(ring, 127, 128 + i, RECOVERY_LENGTH - i, out);
        assert(fabsf(out[0] - target) < .005f && fabsf(out[1] + target) < .005f);
    }
}
static void check_levels(void) {
    static LevelHistory h[2];
    LevelAccum accum[2] = {0};
    assert(level_match(h, 30000).bin < 0);
    uint32_t seq = 1;
    for (unsigned i = 0; i < 8300; ++i) {
        float s[24][2] = {0};
        seq = seq * 1664525u + 1013904223u;
        if (seq % 53 < 3) s[1][0] = 0.3f;
        uint64_t ns = (24000ull + i) * 500000;
        level_feed(h, accum, s, 24, ns);
        level_feed(h+1, accum+1, s, 24, ns + 24000000);
    }
    assert(level_match(h, 32200).bin == 48);
    assert(level_match(h, 45000).bin < 0);
}
static void check_onsets(void) {
    AudioClick click = {0};
    assert(click_onset(&click) == -1);
    click.peak[20] = .15f;                     /* unrelated transient */
    click.peak[48] = click.peak[50] = .3f;
    assert(click_onset(&click) == 48);
    click.peak[2] = .2f;
    assert(click_onset(&click) == -1);         /* too noisy to tell */
}
int main(void) {
    check_levels();
    check_queue();
    check_recovery();
    check_onsets();
    unsetenv("PC_AUDIO_METER");
    for (int i = PC_AUDIO_INIT; i <= PC_AUDIO_OUT; ++i) library.places[i] = i;
    unsetenv("PC_AUDIO_BLOCK");
    audio_engine_hooks();
    assert(!installed);
    setenv("PC_AUDIO_BLOCK", "64x", 1);
    audio_engine_hooks();
    assert(!installed);
    setenv("PC_AUDIO_BLOCK", "64", 1);
    library.places[PC_AUDIO_IN] = 0;
    audio_engine_hooks();
    assert(!installed);
    library.places[PC_AUDIO_IN] = PC_AUDIO_IN;
    audio_engine_hooks();
    assert(installed == 4);
    uint32_t queue[64] = { [0x20/4] = 256, [0x24/4] = 768, [0xdc/4] = 4 };
    CPU64 reader = { .rcx = (uintptr_t)queue, .r8 = 64 };
    hooks[PC_AUDIO_READ](&reader);
    assert(want == 64 && have == 128 && queue[0x20/4] == 256);
    queue[0x24/4] = 0;
    hooks[PC_AUDIO_READ](&reader);
    assert(have == UINT32_MAX);

    uint32_t settings[8] = { [6] = 128, [7] = 42 };
    uint64_t stack[9] = { [5] = 128, [7] = PC_AUDIO_IN };
    CPU64 cpu = { .rcx = (uintptr_t)settings, .rsp = (uintptr_t)stack };
    hooks[PC_AUDIO_INIT](&cpu);
    assert(settings[6] == 64 && settings[7] == 42);
    cpu.rdx = 128;
    hooks[PC_AUDIO_DEVICE](&cpu);
    assert(cpu.rdx == 64);
    cpu.rdx = UINT32_MAX;
    hooks[PC_AUDIO_DEVICE](&cpu);
    assert(cpu.rdx == UINT32_MAX);
    hooks[PC_AUDIO_OPEN](&cpu);
    assert(stack[5] == 64 && stack[7] == PC_AUDIO_IN);
    stack[5] = 256;
    hooks[PC_AUDIO_OPEN](&cpu);
    assert(stack[5] == 256);
    stack[5] = 128;
    stack[7] = PC_AUDIO_OUT;
    hooks[PC_AUDIO_OPEN](&cpu);
    assert(stack[5] == 128);
    settings[6] = 512;
    hooks[PC_AUDIO_INIT](&cpu);
    stack[7] = PC_AUDIO_IN;
    hooks[PC_AUDIO_OPEN](&cpu);
    assert(settings[6] == 512 && stack[5] == 128);

    setenv("PC_AUDIO_BLOCK", "128", 1);
    setenv("PC_AUDIO_METER", "1", 1);
    audio_engine_hooks();
    settings[6] = 128;
    hooks[PC_AUDIO_INIT](&cpu);
    hooks[PC_AUDIO_OPEN](&cpu);
    assert(settings[6] == 128 && stack[5] == 128);
    cpu.rdx = 128;
    hooks[PC_AUDIO_DEVICE](&cpu);
    assert(cpu.rdx == 128);
    cpu.r8 = 64;
    hooks[PC_AUDIO_IN](&cpu);
    cpu.r8 = 128;
    hooks[PC_AUDIO_OUT](&cpu);
    assert(sizes[1] == 64 && sizes[0] == 128 && calls == 15);
    return 0;
}
