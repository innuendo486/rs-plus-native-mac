/* Individual click envelopes for diagnosing a misleading batch average.
   At 48 kHz one bin is half a millisecond. Keep peaks only. */
#ifndef PC_AUDIO_PING_H
#define PC_AUDIO_PING_H
#include <math.h>
enum { CLICK_FRAMES = 24, CLICK_BINS = 240, CLICK_LIMIT = 64 };
typedef struct { float peak[CLICK_BINS]; unsigned queued; } AudioClick;

static inline int click_onset(const AudioClick *click) {
    float noise = 0, peak = 0;
    for (int i = 0; i < CLICK_BINS; i++) {
        float level = click->peak[i];
        if (i < 10) noise = fmaxf(noise, level);
        peak = fmaxf(peak, level);
    }
    if (peak <= 3 * noise) return -1;
    float threshold = fmaxf(2 * noise, peak / 4);
    for (int i = 10; i + 2 < CLICK_BINS; i++)
        if (click->peak[i] > threshold && (click->peak[i+1] > threshold || click->peak[i+2] > threshold))
            return i;
    return -1;
}
#endif
