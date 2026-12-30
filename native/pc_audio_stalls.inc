/* Included by pc_audio.c. Correlate a long interval between guitar reads
   with time on CPU, time in shims, and what the game sent to WASAPI.
   No API arguments, addresses or audio leave the callbacks. */
static int trace_stalls;
_Thread_local int pc_audio_timing;
_Thread_local uint64_t pc_audio_grant;
extern _Thread_local int pc_realtime;
static atomic_uint blank_blocks, delayed, late_wakes, max_wake, max_gap;
static atomic_int mixrt, mix_status;
static kern_return_t time_constraint(double period_ms, double work_ms, double limit_ms);
void pc_audio_mixrt(int enable) { atomic_store(&mixrt, enable); }

/* The mixer runs separately from PortAudio's real-time I/O threads. Use
   its own 64-frame deadline. Never change a thread already using AVRT. */
static void mixer_policy(unsigned frames) {
    static _Thread_local int changed, requested;
    int want = frames == 64 && atomic_load_explicit(&mixrt, memory_order_relaxed);
    if (want == requested) return;
    requested = want;
    if (want && !pc_realtime) {
        double period = 64000.0 / MIX_RATE;
        if (!time_constraint(period, period * 0.4, period * 0.8)) changed = pc_realtime = 1;
    } else if (!want && changed) {
        thread_standard_policy_data_t p = {0};
        if (!thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_STANDARD_POLICY,
                               (thread_policy_t)&p, THREAD_STANDARD_POLICY_COUNT)) changed = pc_realtime = 0;
    }
    atomic_store(&mix_status, pc_realtime == want ? want : -1);
}

typedef struct {
    uint64_t wall, cpu, longest, total, wake;
    unsigned in, out, blank, calls;
    const char *api;
} MixerInterval;
static _Thread_local MixerInterval interval;

void pc_audio_api(const char *name, uint64_t start) {
    MixerInterval *t = &interval;
    uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), granted = pc_audio_grant;
    pc_audio_grant = 0;
    if (start < t->wall) return;
    uint64_t ns = end - start;
    t->calls++;
    t->total += ns;
    if (ns > t->longest) {
        t->longest = ns;
        t->api = name;
        t->wake = granted >= start && granted <= end ? end - granted : 0;
    }
}

typedef struct {
    unsigned reads, us, cpu, in, out, blank, frames, calls, total, longest, wake, rt;
    char api[48];
} MixerGap;
/* Keep the longest interval until the next report. Never wait for the reporter. */
static MixerGap gap_report;
static atomic_flag gap_lock = ATOMIC_FLAG_INIT;
static void mixer_interval(uint64_t now, unsigned have) {
    pc_audio_timing = 1;
    MixerInterval *t = &interval;
    uint64_t cpu = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    unsigned in = atomic_load(&engine_calls[1]), out = atomic_load(&engine_calls[0]);
    unsigned blank = atomic_load(&blank_blocks);
    unsigned us = (unsigned)((now - t->wall) / 1000), wake = (unsigned)(t->wake / 1000);
    if (t->wall && wake >= 1000) atomic_fetch_add(&late_wakes, 1);
    if (t->wall && wake > atomic_load(&max_wake)) atomic_store(&max_wake, wake);
    if (t->wall && us >= 2000) {
        atomic_fetch_add(&delayed, 1);
        if (us > atomic_load(&max_gap)) atomic_store(&max_gap, us);
        if (!atomic_flag_test_and_set(&gap_lock)) {
            MixerGap *g = &gap_report;
            if (us > g->us) {
                *g = (MixerGap){ .reads = atomic_load(&mixer.reads), .us = us, .cpu = (cpu - t->cpu) / 1000,
                    .in = in - t->in, .out = out - t->out, .blank = blank - t->blank, .frames = have,
                    .calls = t->calls, .total = t->total / 1000, .longest = t->longest / 1000,
                    .wake = wake, .rt = pc_realtime };
                if (t->api) memcpy(g->api, t->api, strnlen(t->api, sizeof g->api - 1));
            }
            atomic_flag_clear(&gap_lock);
        }
    }
    *t = (MixerInterval){ .wall = now, .cpu = cpu, .in = in, .out = out, .blank = blank };
}
static void report_gap(void) {
    if (atomic_flag_test_and_set(&gap_lock)) return;
    MixerGap g = gap_report;
    gap_report.us = 0;
    atomic_flag_clear(&gap_lock);
    if (g.us) fprintf(stderr, "[audio] interval: read %u wall %u cpu %u in %u out %u silent %u frames %u calls %u total %u longest %u wake %u rt %u api %s\n",
            g.reads, g.us, g.cpu, g.in, g.out, g.blank, g.frames, g.calls, g.total, g.longest, g.wake, g.rt,
            *g.api ? g.api : "none");
}
static void stall_counts(void) {
    fprintf(stderr, "[audio] scheduling: rt %d delayed %u late %u silent %u maxgap %u maxwake %u\n",
            atomic_load(&mix_status), atomic_load(&delayed), atomic_load(&late_wakes), atomic_load(&blank_blocks),
            atomic_exchange(&max_gap, 0), atomic_exchange(&max_wake, 0));
}
