/* Passive timing for the test driver. At 48 kHz keep only half-millisecond
   levels. Input and output have independent writers and a common host clock. */
#ifndef PC_AUDIO_MONITOR_H
#define PC_AUDIO_MONITOR_H
#include <math.h>
#include <stdint.h>
#include <stdatomic.h>

enum { LEVEL_RING = 16384, WINDOW_BINS = 8000, MAX_LAG = 200 };
typedef struct {
    _Atomic uint64_t level[LEVEL_RING]; /* bin number and two 16-bit levels */
} LevelHistory;
typedef struct {
    uint64_t bin;
    float sum, high, last;
    unsigned count;
} LevelAccum;

static inline void level_feed(LevelHistory *h, LevelAccum *a, const float (*s)[2],
                              unsigned frames, uint64_t host_ns) {
    uint64_t first = host_ns / 500000 * 24 + (host_ns % 500000 * 24 + 250000) / 500000;
    for (unsigned i = 0; i < frames; ++i) {
        uint64_t bin = (first + i) / 24;
        if (bin != a->bin) {
            if (a->count >= 22 && a->count <= 26) {
                unsigned lo = (unsigned)fminf(65535, a->sum * (65535 / (float)a->count));
                unsigned hi = (unsigned)fminf(65535, a->high * (65535 / (float)a->count));
                atomic_store_explicit(&h->level[a->bin % LEVEL_RING],
                    (a->bin << 32) | (hi << 16) | lo, memory_order_relaxed);
            }
            a->bin = bin;
            a->count = 0;
            a->sum = a->high = 0;
        }
        float x = s[i][0];
        a->sum += fabsf(x);
        a->high += fabsf(x - a->last);
        a->last = x;
        ++a->count;
    }
}

typedef struct { int bin; float peak, other; unsigned valid; } LevelMatch;

/* Off the audio threads. Compare attacks over four seconds against the
   following 5..100 ms. Reject dropouts, weak or ambiguous matches. This
   estimates the lag of envelope changes, not the first audible sample. */
static inline LevelMatch level_match(const LevelHistory h[2], uint64_t end) {
    float x[2][WINDOW_BINS], score[MAX_LAG+1] = {0};
    LevelMatch m = { .bin = -1 };
    for (int c = 0; c < 2; ++c) {
        float v[6] = {0};
        unsigned valid = 0;
        for (unsigned i = 0; i < WINDOW_BINS; ++i) {
            uint64_t b = end - WINDOW_BINS + i;
            uint64_t z = atomic_load_explicit(&h[c].level[b % LEVEL_RING], memory_order_relaxed);
            if ((uint32_t)(z >> 32) != (uint32_t)b) valid = 0;
            else ++valid;
            v[i%6] = sqrtf(z & 65535) + 2 * sqrtf((z >> 16) & 65535);
            float rise = 0;
            if (valid >= 6) for (int j = 0; j < 3; ++j) rise += v[(i-j)%6] - v[(i-j-3)%6];
            x[c][i] = fmaxf(0, rise);
            if (valid >= 6) ++m.valid;
        }
    }
    if (m.valid < 2 * WINDOW_BINS - 160) return m;
    const int count = WINDOW_BINS - MAX_LAG;
    int best = 0;
    for (int k = 10; k <= MAX_LAG; ++k) {
        double a = 0, b = 0, aa = 0, bb = 0, ab = 0;
        for (int i = 0; i < count; ++i) {
            double u = x[0][i], v = x[1][i+k];
            a += u; b += v; aa += u*u; bb += v*v; ab += u*v;
        }
        double norm = (aa - a*a/count) * (bb - b*b/count);
        if (norm > 0) score[k] = (float)((ab - a*b/count) / sqrt(norm));
        if (score[k] > score[best]) best = k;
    }
    m.peak = score[best];
    for (int k = 10; k <= MAX_LAG; ++k)
        if (k < best - 8 || k > best + 8) m.other = fmaxf(m.other, score[k]);
    if (m.peak >= .08f && m.peak - m.other >= .03f) m.bin = best;
    return m;
}
#endif
