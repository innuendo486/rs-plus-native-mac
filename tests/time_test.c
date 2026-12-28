/* pc_time.c against the Mac's own calendar: moments there and back, and what Windows refuses. */
#include "pc_native.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static struct { const char *name; RTShimFn fn; void *ud; } shims[32];
static int nshims;
static uint32_t error;
void rt_register_shim(const char *n, RTShimFn fn, void *ud) { assert(nshims < 32); shims[nshims].name = n; shims[nshims].fn = fn; shims[nshims++].ud = ud; }
void win32_set_last_error(uint32_t e) { error = e; }
size_t win32_u8_to_w16(const char *s, uint16_t *d, size_t n) { (void)s; (void)d; (void)n; abort(); }      /* for the texts: not tested here */
size_t win32_w16_to_u8(const uint16_t *s, char *d, size_t n) { (void)s; (void)d; (void)n; abort(); }

static uint64_t call(const char *name, const void *a, void *b) {
    for (int i = 0; i < nshims; i++) if (!strcmp(shims[i].name, name)) {
        static CPU64 c;
        c.rcx = (uint64_t)(uintptr_t)a; c.rdx = (uint64_t)(uintptr_t)b; c.rax = 99;
        shims[i].fn(&c, shims[i].ud);
        return c.rax;
    }
    assert(!"registered");
    return 0;
}
int main(void) {
    pc_register_time();
    uint16_t s[8], back[8];
    uint64_t ft;
    int n = 0;
    for (int64_t t = -11644473600LL; t < 32503680000LL; t += 86400 * 3 + 12347, n++) {      /* 1601 to 3000 */
        time_t at = (time_t)t;
        struct tm m;
        gmtime_r(&at, &m);
        uint64_t want = (uint64_t)(t + 11644473600LL) * 10000000 + 1230000;
        assert(call("FileTimeToSystemTime", &want, s) == 1);
        assert(s[0] == m.tm_year + 1900 && s[1] == m.tm_mon + 1 && s[2] == m.tm_wday && s[3] == m.tm_mday);
        assert(s[4] == m.tm_hour && s[5] == m.tm_min && s[6] == m.tm_sec && s[7] == 123);
        assert(call("SystemTimeToFileTime", s, &ft) == 1 && ft == want);
    }
    uint64_t last = 0x7fffffffffffffffULL, over = last + 1;
    assert(call("FileTimeToSystemTime", &last, s) == 1 && s[0] == 30828);
    error = 0; assert(call("FileTimeToSystemTime", &over, s) == 0 && error == 87);
    static const uint16_t bad[][8] = { {2027, 2, 0, 29}, {2100, 2, 0, 29}, {2026, 13, 0, 1}, {2026, 0, 0, 1}, {2026, 4, 0, 31}, {2026, 4, 0, 0},
                                       {1600, 12, 0, 31}, {2026, 1, 0, 1, 24}, {2026, 1, 0, 1, 0, 60}, {2026, 1, 0, 1, 0, 0, 60}, {2026, 1, 0, 1, 0, 0, 0, 1000} };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) { error = 0; assert(call("SystemTimeToFileTime", bad[i], &ft) == 0 && error == 87); }
    static const uint16_t leap[8] = {2028, 2, 6, 29, 23, 59, 59, 999};      /* the weekday given is not looked at */
    assert(call("SystemTimeToFileTime", leap, &ft) == 1 && call("FileTimeToSystemTime", &ft, back) == 1);
    assert(back[1] == 2 && back[2] == 2 && back[3] == 29 && back[7] == 999);
    printf("time: ok, %d moments\n", n);
    return 0;
}
