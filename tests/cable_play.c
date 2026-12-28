/* Plucks a string into a Loopback device named like the Rocksmith cable, for tests with no instrument.
   It is a program of its own, so the sound takes the way a cable's does: through macOS into the game.
   usage: cable_play NOTE[:MS] ...      NOTE is a MIDI number (28: a bass's low E, 40: a guitar's), 0 a rest; MS is 1000 if not given */
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define NAME "Rocksmith USB Guitar Adapter"
#define RATE 48000
static float *sound;
static size_t length, at;

static CFStringRef text(AudioObjectID d, AudioObjectPropertySelector sel) {
    AudioObjectPropertyAddress a = {sel, kAudioObjectPropertyScopeGlobal, 0};
    CFStringRef s = NULL;
    UInt32 n = sizeof s;
    return AudioObjectGetPropertyData(d, &a, 0, NULL, &n, &s) ? NULL : s;
}
static CFStringRef cable(void) {
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectID d[64];
    UInt32 n = sizeof d;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &n, d)) return NULL;
    for (UInt32 i = 0; i < n / sizeof d[0]; i++) {
        AudioObjectPropertyAddress out = {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, 0};
        UInt32 streams = 0;
        CFStringRef name = text(d[i], kAudioObjectPropertyName);
        AudioObjectGetPropertyDataSize(d[i], &out, 0, NULL, &streams);
        if (name && streams && CFEqual(name, CFSTR(NAME))) return text(d[i], kAudioDevicePropertyDeviceUID);
    }
    return NULL;
}
static void fill(void *u, AudioQueueRef q, AudioQueueBufferRef b) {
    (void)u;
    float *o = b->mAudioData;
    UInt32 n = b->mAudioDataBytesCapacity / 4;
    for (UInt32 i = 0; i < n; i++) o[i] = at < length ? sound[at++] : 0;
    b->mAudioDataByteSize = n * 4;
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}
int main(int argc, char **argv) {
    CFStringRef uid = cable();
    if (argc < 2) { fprintf(stderr, "usage: cable_play NOTE[:MS] ...\n"); return 2; }
    if (!uid) { fprintf(stderr, "cable_play: no device called \"" NAME "\" to play into. Add one in Loopback, with Pass-Thru\n"); return 1; }
    for (int i = 1; i < argc; i++) {
        double note = 0, ms = 1000;
        if (sscanf(argv[i], "%lf:%lf", &note, &ms) < 1 || note < 0 || note > 100 || ms < 1 || ms > 600000) { fprintf(stderr, "cable_play: what is %s?\n", argv[i]); return 2; }
        size_t n = (size_t)(ms * RATE / 1000);
        double w = 2 * M_PI * 440 * pow(2, (note - 69) / 12);
        if (!(sound = realloc(sound, (length + n) * 4))) abort();
        for (size_t k = 0; k < n; k++) {
            double t = (double)k / RATE, v = 0, shape = fmin(1, t / 0.002) * fmin(1, (double)(n - k) / (0.02 * RATE));
            for (int h = 1; note > 0 && h <= 12 && w * h < M_PI * 10000; h++) v += 0.2 / h * exp(-t * (0.3 + 0.5 * h)) * sin(w * h * t);
            sound[length + k] = (float)(v * shape);
        }
        length += n;
    }
    AudioStreamBasicDescription f = {RATE, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked, 4, 1, 4, 1, 32, 0};
    AudioQueueRef q;
    if (AudioQueueNewOutput(&f, fill, NULL, NULL, NULL, 0, &q) || AudioQueueSetProperty(q, kAudioQueueProperty_CurrentDevice, &uid, sizeof uid)) return 1;
    for (int i = 0; i < 4; i++) {
        AudioQueueBufferRef b;
        if (AudioQueueAllocateBuffer(q, RATE / 50 * 4, &b)) return 1;
        fill(NULL, q, b);
    }
    if (AudioQueueStart(q, NULL)) return 1;
    usleep((useconds_t)(length * 1000000.0 / RATE) + 150000);
    AudioQueueStop(q, true);
    return 0;
}
