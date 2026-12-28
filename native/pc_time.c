/* The clock as Windows tells it: the player's time zone, and dates and times as text. */
#include "pc_native.h"
#include <time.h>

typedef struct { uint16_t year, month, weekday, day, hour, minute, second, ms; } SysTime;
#define UNIX_EPOCH 11644473600LL        /* seconds from 1601 */

static struct tm from_sys(const SysTime *s) {
    return (struct tm){ .tm_year = s->year - 1900, .tm_mon = s->month - 1, .tm_mday = s->day, .tm_hour = s->hour, .tm_min = s->minute, .tm_sec = s->second, .tm_isdst = -1 };
}
static void to_sys(uint64_t at, const struct tm *t, uint16_t ms) {
    SysTime s = { (uint16_t)(t->tm_year + 1900), (uint16_t)(t->tm_mon + 1), (uint16_t)t->tm_wday, (uint16_t)t->tm_mday,
                  (uint16_t)t->tm_hour, (uint16_t)t->tm_min, (uint16_t)t->tm_sec, ms };
    memcpy((void *)(uintptr_t)at, &s, sizeof s);
}

/* ---- Time zone ---- */
typedef struct { int standard, daylight; char name[2][32]; SysTime starts[2]; } Zone;     /* offsets in minutes; [0] standard time */
static struct tm local(time_t t) { struct tm r; localtime_r(&t, &r); return r; }
static Zone zone_of(int year) {
    Zone z = {0};
    struct tm first = { .tm_year = year - 1900, .tm_mday = 1, .tm_isdst = -1 };
    time_t t = mktime(&first);
    struct tm was = local(t);
    z.standard = z.daylight = (int)(was.tm_gmtoff / 60);
    snprintf(z.name[0], 32, "%s", was.tm_zone); snprintf(z.name[1], 32, "%s", was.tm_zone);
    for (int day = 0; day < 366; day++, t += 86400) {
        struct tm next = local(t + 86400);
        if (next.tm_isdst != was.tm_isdst) {
            time_t a = t, b = t + 86400;
            while (b - a > 1) { time_t m = a + (b - a) / 2; if (local(m).tm_isdst == was.tm_isdst) a = m; else b = m; }
            struct tm end = local(a);                       /* the last second before: Windows wants the time then shown */
            time_t shown = b + end.tm_gmtoff;
            struct tm wall;
            gmtime_r(&shown, &wall);
            int k = next.tm_isdst > 0, last = 0;
            time_t week = shown + 7 * 86400;
            struct tm after;
            gmtime_r(&week, &after);
            last = after.tm_mon != wall.tm_mon;
            z.starts[k] = (SysTime){ 0, (uint16_t)(wall.tm_mon + 1), (uint16_t)wall.tm_wday, (uint16_t)(last ? 5 : (wall.tm_mday - 1) / 7 + 1),
                                     (uint16_t)wall.tm_hour, (uint16_t)wall.tm_min, (uint16_t)wall.tm_sec, 0 };
            *(k ? &z.daylight : &z.standard) = (int)(next.tm_gmtoff / 60);
            *(k ? &z.standard : &z.daylight) = (int)(was.tm_gmtoff / 60);
            snprintf(z.name[k], 32, "%s", next.tm_zone); snprintf(z.name[!k], 32, "%s", was.tm_zone);
        }
        was = next;
    }
    return z;
}
static void w_zone(CPU64 *c, void *ud) {                    /* ud: the dynamic one */
    time_t now = time(NULL);
    struct tm t = local(now);
    Zone z = zone_of(t.tm_year + 1900);
    uint64_t a = c->rcx;
    if (!a) { win32_set_last_error(87); c->rax = 0xffffffffu; return; }
    memset((void *)(uintptr_t)a, 0, ud ? 432 : 172);
    W32(a, (uint32_t)-z.standard);
    win32_u8_to_w16(z.name[0], (uint16_t *)(uintptr_t)(a + 4), 32);
    win32_u8_to_w16(z.name[1], (uint16_t *)(uintptr_t)(a + 88), 32);
    memcpy((void *)(uintptr_t)(a + 68), &z.starts[0], 16);
    memcpy((void *)(uintptr_t)(a + 152), &z.starts[1], 16);
    W32(a + 168, (uint32_t)(z.standard - z.daylight));
    if (ud) win32_u8_to_w16(z.name[0], (uint16_t *)(uintptr_t)(a + 172), 128);
    c->rax = !z.starts[0].month ? 0 : t.tm_isdst > 0 ? 2 : 1;
}
static void w_to_local(CPU64 *c, void *ud) {                /* (zone, from, to); ud: the other way */
    if (!c->rdx || !c->r8) { win32_set_last_error(87); c->rax = 0; return; }
    SysTime s;
    memcpy(&s, (const void *)(uintptr_t)c->rdx, sizeof s);
    struct tm t = from_sys(&s), r;
    time_t at = ud ? mktime(&t) : timegm(&t);
    if (c->rcx && (int32_t)R32(c->rcx) != -zone_of(s.year).standard) {      /* a zone other than the player's: without summer time */
        t = from_sys(&s);
        at = timegm(&t) + (ud ? 1 : -1) * 60 * (int64_t)(int32_t)R32(c->rcx);
        gmtime_r(&at, &r);
    } else if (ud) gmtime_r(&at, &r);
    else localtime_r(&at, &r);
    to_sys(c->r8, &r, s.ms);
    c->rax = 1;
}
static void w_filetime_local(CPU64 *c, void *ud) {          /* by today's offset, as Windows does */
    if (!c->rcx || !c->rdx) { win32_set_last_error(87); c->rax = 0; return; }
    int64_t off = local(time(NULL)).tm_gmtoff * 10000000LL;
    uint64_t v = R32(c->rcx) | (uint64_t)R32(c->rcx + 4) << 32;
    v = (uint64_t)((int64_t)v + (ud ? -off : off));
    W32(c->rdx, (uint32_t)v); W32(c->rdx + 4, (uint32_t)(v >> 32));
    c->rax = 1;
}
/* Between the two forms Windows keeps a moment in, 1601 to 30827. The common runtime answers 1970 for the one
   and stops there for the other, so a time left until something always came out as none. */
#define DAY 864000000000ULL             /* in 100 ns */
static int64_t day_of(int y, int m, int d) {                /* days from 1 January 1601; months from March, so the leap day is last */
    y -= m < 3; m += m < 3 ? 9 : -3;
    return y * 365LL + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + d - 1 - 584694;
}
static void w_sys_filetime(CPU64 *c, void *ud) {
    (void)ud;
    SysTime s = {0};
    if (c->rcx) memcpy(&s, (const void *)(uintptr_t)c->rcx, sizeof s);
    int y = s.year, m = s.month;
    if (!c->rdx || y < 1601 || y > 30827 || m < 1 || m > 12 || s.day < 1 || s.hour > 23 || s.minute > 59 || s.second > 59 || s.ms > 999
        || s.day > day_of(m == 12 ? y + 1 : y, m == 12 ? 1 : m + 1, 1) - day_of(y, m, 1)) { win32_set_last_error(87); c->rax = 0; return; }
    uint64_t v = (uint64_t)day_of(y, m, s.day) * DAY + (((s.hour * 60ULL + s.minute) * 60 + s.second) * 1000 + s.ms) * 10000;
    W32(c->rdx, (uint32_t)v); W32(c->rdx + 4, (uint32_t)(v >> 32));
    c->rax = 1;
}
static void w_filetime_sys(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t v = c->rcx ? R32(c->rcx) | (uint64_t)R32(c->rcx + 4) << 32 : ~0ULL;
    if (!c->rdx || v >> 63) { win32_set_last_error(87); c->rax = 0; return; }
    int64_t day = (int64_t)(v / DAY);
    uint32_t ms = (uint32_t)(v % DAY / 10000);
    int y = 1601 + (int)(day / 366), m = 1;
    while (day_of(y + 1, 1, 1) <= day) y++;
    while (m < 12 && day_of(y, m + 1, 1) <= day) m++;
    SysTime s = { (uint16_t)y, (uint16_t)m, (uint16_t)((day + 1) % 7), (uint16_t)(day - day_of(y, m, 1) + 1),     /* 1 January 1601: a Monday */
                  (uint16_t)(ms / 3600000), (uint16_t)(ms / 60000 % 60), (uint16_t)(ms / 1000 % 60), (uint16_t)(ms % 1000) };
    memcpy((void *)(uintptr_t)c->rdx, &s, sizeof s);
    c->rax = 1;
}
static void w_filetime_dos(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rcx) { c->rax = 0; return; }
    uint64_t v = R32(c->rcx) | (uint64_t)R32(c->rcx + 4) << 32;
    time_t at = (time_t)((v + 9999999) / 10000000) - UNIX_EPOCH;
    struct tm t;
    gmtime_r(&at, &t);
    if (t.tm_year < 80 || t.tm_year > 207) { win32_set_last_error(87); c->rax = 0; return; }
    if (c->rdx) W16(c->rdx, (uint16_t)((t.tm_year - 80) << 9 | (t.tm_mon + 1) << 5 | t.tm_mday));
    if (c->r8) W16(c->r8, (uint16_t)(t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec / 2));
    c->rax = 1;
}

/* ---- Text. The languages are the ones Windows' en-US has until the rest of the player's language is there. ---- */
enum { DATE = 1, WIDE = 2 };
static int put(char *out, int n, int max, const char *s) { int k = (int)strlen(s); if (n + k < max) memcpy(out + n, s, (size_t)k + 1); return n + k; }
static int format(char *out, int max, const char *f, const struct tm *t, int date) {
    static const char *const day[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static const char *const month[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    int n = 0;
    char b[32];
    out[0] = 0;
    while (*f) {
        if (*f == '\'') {
            f++;
            while (*f && (*f != '\'' || f[1] == '\'')) { if (*f == '\'') f++; b[0] = *f++; b[1] = 0; n = put(out, n, max, b); }
            if (*f) f++;
            continue;
        }
        int k = 1, h = t->tm_hour;
        while (f[k] == *f) k++;
        b[0] = *f; b[1] = 0;
        const char *two = k > 1 ? "%02d" : "%d";
        if (date) switch (*f) {
            case 'd': if (k > 2) snprintf(b, sizeof b, k > 3 ? "%s" : "%.3s", day[t->tm_wday]); else snprintf(b, sizeof b, two, t->tm_mday); break;
            case 'M': if (k > 2) snprintf(b, sizeof b, k > 3 ? "%s" : "%.3s", month[t->tm_mon]); else snprintf(b, sizeof b, two, t->tm_mon + 1); break;
            case 'y': if (k > 2) snprintf(b, sizeof b, "%04d", t->tm_year + 1900); else snprintf(b, sizeof b, two, t->tm_year % 100); break;
            default: k = 1;
        } else switch (*f) {
            case 'h': snprintf(b, sizeof b, two, h % 12 ? h % 12 : 12); break;
            case 'H': snprintf(b, sizeof b, two, h); break;
            case 'm': snprintf(b, sizeof b, two, t->tm_min); break;
            case 's': snprintf(b, sizeof b, two, t->tm_sec); break;
            case 't': snprintf(b, sizeof b, k > 1 ? "%s" : "%.1s", h < 12 ? "AM" : "PM"); break;
            default: k = 1;
        }
        n = put(out, n, max, b);
        f += k;
    }
    return n;
}
static void w_format(CPU64 *c, void *ud) {                  /* (language, flags, time, format, out, room) */
    int how = (int)(uintptr_t)ud, date = how & DATE;
    uint32_t flags = (uint32_t)c->rdx;
    uint64_t out = win64_arg_i(c, 4);
    int room = (int)win64_arg_i(c, 5);
    char f[256], text[512];
    if (c->r9 && (how & WIDE)) win32_w16_to_u8((const uint16_t *)(uintptr_t)c->r9, f, sizeof f);
    else if (c->r9) snprintf(f, sizeof f, "%s", (const char *)(uintptr_t)c->r9);
    else if (date) snprintf(f, sizeof f, "%s", flags & 2 ? "dddd, MMMM d, yyyy" : flags & 8 ? "MMMM yyyy" : "M/d/yyyy");
    else snprintf(f, sizeof f, "%s%s%s", flags & 8 ? "H" : "h", flags & 1 ? "" : flags & 2 ? ":mm" : ":mm:ss", flags & 4 ? "" : " tt");
    struct tm t = local(time(NULL));
    if (c->r8) {
        SysTime s;
        memcpy(&s, (const void *)(uintptr_t)c->r8, sizeof s);
        if (date) { t = from_sys(&s); t.tm_hour = 12; t.tm_isdst = 0; time_t at = timegm(&t); gmtime_r(&at, &t); }
        else { t.tm_hour = s.hour; t.tm_min = s.minute; t.tm_sec = s.second; }
    }
    int n = format(text, sizeof text, f, &t, date) + 1;
    if (n > (int)sizeof text) { win32_set_last_error(87); c->rax = 0; return; }
    if (room && n > room) { win32_set_last_error(122); c->rax = 0; return; }
    if (room && out) { if (how & WIDE) win32_u8_to_w16(text, (uint16_t *)(uintptr_t)out, (size_t)room); else memcpy((void *)(uintptr_t)out, text, (size_t)n); }
    c->rax = (uint64_t)n;
}

void pc_register_time(void) {
    rt_register_shim("GetTimeZoneInformation", w_zone, NULL);
    rt_register_shim("GetDynamicTimeZoneInformation", w_zone, (void *)1);
    rt_register_shim("SystemTimeToTzSpecificLocalTime", w_to_local, NULL);
    rt_register_shim("TzSpecificLocalTimeToSystemTime", w_to_local, (void *)1);
    rt_register_shim("SystemTimeToFileTime", w_sys_filetime, NULL);
    rt_register_shim("FileTimeToSystemTime", w_filetime_sys, NULL);
    rt_register_shim("FileTimeToLocalFileTime", w_filetime_local, NULL);
    rt_register_shim("LocalFileTimeToFileTime", w_filetime_local, (void *)1);
    rt_register_shim("FileTimeToDosDateTime", w_filetime_dos, NULL);
    static const struct { const char *name; int how; } f[] = {
        {"GetDateFormatA", DATE}, {"GetDateFormatW", DATE | WIDE}, {"GetDateFormatEx", DATE | WIDE},
        {"GetTimeFormatA", 0}, {"GetTimeFormatW", WIDE}, {"GetTimeFormatEx", WIDE},
    };
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) rt_register_shim(f[i].name, w_format, (void *)(uintptr_t)f[i].how);
}
