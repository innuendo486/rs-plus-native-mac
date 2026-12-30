/* One input producer and one mixer reader. Require repeated evidence before
   withholding a block, then wait for fresh readings from the mixer. */
#ifndef PC_AUDIO_QUEUE_H
#define PC_AUDIO_QUEUE_H
#include <stdatomic.h>
#include <stdint.h>
typedef struct {
    atomic_uint frames, reads, short_reads, surplus, trims, recoveries;
    _Atomic uint64_t sampled;
} AudioQueue;

static inline void queue_read(AudioQueue *q, unsigned want, unsigned have, uint64_t now) {
    atomic_store(&q->frames, have);
    atomic_fetch_add(&q->reads, 1);
    if (have < want) atomic_fetch_add(&q->short_reads, 1);
    if (want == 64 && have != UINT32_MAX && have >= 2 * want) atomic_fetch_add(&q->surplus, 1);
    else atomic_store(&q->surplus, 0);
    atomic_store(&q->sampled, now);
}

enum { QUEUE_KEEP, QUEUE_TRIM, QUEUE_RECOVER };
static inline int queue_action(AudioQueue *q, uint64_t now, uint64_t loud, int active) {
    if (now < loud || atomic_load(&q->surplus) < 10) return QUEUE_KEEP;
    int quiet = now - loud >= 500000000;
    if (!quiet && !active) return QUEUE_KEEP;
    uint64_t sampled = atomic_load(&q->sampled);
    if (now < sampled || now - sampled > 4000000) return QUEUE_KEEP;
    if (atomic_exchange(&q->surplus, 0) < 10) return QUEUE_KEEP;
    atomic_fetch_add(quiet ? &q->trims : &q->recoveries, 1);
    return quiet ? QUEUE_TRIM : QUEUE_RECOVER;
}

/* The event cadence stays fixed. After withholding one block, start at
   the first sample of that block, still in the capture ring. Reduce this
   delay by 1/512 frame per output sample until back at the live input.
   Cubic interpolation needs one sample beyond the right endpoint. Use
   linear interpolation for the last fraction, with no lookahead. */
enum { RECOVERY_SCALE = 512, RECOVERY_LENGTH = 64 * RECOVERY_SCALE };
static inline void recover_frame(const float (*ring)[2], unsigned mask, uint64_t pos,
                                 unsigned lag, float out[2]) {
    unsigned i = (unsigned)pos - lag / RECOVERY_SCALE;
    float t = (lag % RECOVERY_SCALE) * (1.0f / RECOVERY_SCALE);
    for (int c = 0; c < 2; ++c) {
        float a = ring[i & mask][c], b = ring[(i - 1) & mask][c];
        if (lag < RECOVERY_SCALE) out[c] = a + t * (b - a);
        else {
            float prev = ring[(i + 1) & mask][c], next = ring[(i - 2) & mask][c];
            out[c] = a + 0.5f * t * (b - prev + t * (2*prev - 5*a + 4*b - next +
                                                     t * (3*(a-b) + next - prev)));
        }
    }
}
#endif
