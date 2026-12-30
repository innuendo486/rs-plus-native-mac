/* Included by pc_dispatch.inc. Keep the game block independent of the HAL period.
   The engine supplies the output size to PortAudio. Guitar capture opens separately. */
#include <stdatomic.h>
static RTLiftedFn audio_init_orig, audio_device_orig, audio_open_orig, audio_in_orig, audio_out_orig;
static RTLiftedFn audio_read_orig;
static int audio_try_64;
static atomic_int audio_using_64;

static void audio_init(CPU64 *c) {
    /* AkInitSettings.uNumSamplesPerFrame. Leave defaults and other sizes alone. */
    uint64_t settings = c->rcx;
    unsigned frames = settings ? R32(settings + 0x18) : 0;
    int change = audio_try_64 && frames == 128;
    if (change) W32(settings + 0x18, 64);
    atomic_store(&audio_using_64, change);
    fprintf(stderr, "[audio] engine block %u frames\n", change ? 64 : frames);
    audio_init_orig(c);
}

/* Restoring the profile or selecting another device can set the engine block
   again. Change it before the mixer and PortAudio read it. Leave sentinels alone. */
static void audio_device(CPU64 *c) {
    if (atomic_load(&audio_using_64) && (uint32_t)c->rdx == 128) {
        c->rdx = 64;
        fprintf(stderr, "[audio] keeping 64 frames on device change\n");
    }
    audio_device_orig(c);
}

static void audio_open(CPU64 *c) {
    /* Pa_OpenStream: framesPerBuffer and streamCallback are arguments 5 and 7. */
    uint64_t callback = to_guest(win64_arg_i(c, 6));
    int input = callback == pc_lib->places[PC_AUDIO_IN];
    if (input || callback == pc_lib->places[PC_AUDIO_OUT]) {
        unsigned frames = (uint32_t)win64_arg_i(c, 4);
        if (input && frames == 128 && atomic_load(&audio_using_64)) {
            frames = 64;
            W32(c->rsp + 0x28, frames);
        }
        fprintf(stderr, "[audio] engine %s request %u frames\n", input ? "input" : "output", frames);
    }
    audio_open_orig(c);
}

/* Sample the input ring at the mixer, before it takes its block. The cursors
   are byte offsets. Ignore wrapped pairs and unknown formats. Never move them. */
static void audio_read(CPU64 *c) {
    uint64_t q = c->rcx;
    unsigned n = (uint32_t)c->r8;
    if (q && (n == 64 || n == 128)) {
        uint32_t step = R32(q + 0xdc);
        uint32_t rd = __atomic_load_n((uint32_t *)RT_PTR(q + 0x20), __ATOMIC_RELAXED);
        uint32_t wr = __atomic_load_n((uint32_t *)RT_PTR(q + 0x24), __ATOMIC_RELAXED);
        unsigned have = step == 4 && wr >= rd && !((wr - rd) % 4) ? (wr - rd) / 4 : UINT32_MAX;
        pc_audio_queue(n, have);
    }
    audio_read_orig(c);
}

/* Verify the actual callback size, even if a shared stream uses a larger
   hardware buffer. Do no logging or allocation on the audio thread. */
static void audio_in_meter(CPU64 *c) {
    pc_audio_callback((unsigned)c->r8, 1);
    audio_in_orig(c);
}
static void audio_out_meter(CPU64 *c) {
    pc_audio_callback((unsigned)c->r8, 0);
    audio_out_orig(c);
}

static void audio_engine_hooks(void) {
    const char *block = getenv("PC_AUDIO_BLOCK"), *level = getenv("PC_AUDIO_METER");
    int measure = level && atoi(level);
    audio_try_64 = block && !strcmp(block, "64");
    if (!audio_try_64 && !measure) return;
    for (int i = PC_AUDIO_INIT; i <= PC_AUDIO_OUT; ++i) {
        const DispatchSlot *s = disp_lookup(pc_lib->places[i]);
        if (!s || s->kind != SLOT_LIFTED) {
            fprintf(stderr, "[audio] engine controls unavailable, keeping game defaults\n");
            return;
        }
    }
    audio_init_orig = pc_lifted(pc_lib->places[PC_AUDIO_INIT]);
    audio_device_orig = pc_lifted(pc_lib->places[PC_AUDIO_DEVICE]);
    audio_open_orig = pc_lifted(pc_lib->places[PC_AUDIO_OPEN]);
    audio_read_orig = pc_lifted(pc_lib->places[PC_AUDIO_READ]);
    place(PC_AUDIO_INIT, SLOT_LIFTED, audio_init, NULL, NULL);
    place(PC_AUDIO_DEVICE, SLOT_LIFTED, audio_device, NULL, NULL);
    place(PC_AUDIO_OPEN, SLOT_LIFTED, audio_open, NULL, NULL);
    place(PC_AUDIO_READ, SLOT_LIFTED, audio_read, NULL, NULL);
    if (measure) {
        audio_in_orig = pc_lifted(pc_lib->places[PC_AUDIO_IN]);
        audio_out_orig = pc_lifted(pc_lib->places[PC_AUDIO_OUT]);
        place(PC_AUDIO_IN, SLOT_LIFTED, audio_in_meter, NULL, NULL);
        place(PC_AUDIO_OUT, SLOT_LIFTED, audio_out_meter, NULL, NULL);
    }
}
