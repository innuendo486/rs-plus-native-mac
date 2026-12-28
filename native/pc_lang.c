/* The player's language and region under Windows' names and numbers, such as fi-FI and 0x40b. */
#include "pc_native.h"
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>

typedef struct { char name[32]; uint32_t number; } Lang;
static Lang region, language;                   /* of dates and numbers; of the menus */

/* Windows has no number of its own for a pair such as English in Finland: it says 0x1000 and gives the name. */
static void set(Lang *l, CFStringRef id, int menus) {
    CFLocaleRef at = CFLocaleCreate(NULL, id);
    CFStringRef lang = CFLocaleGetValue(at, kCFLocaleLanguageCode), land = CFLocaleGetValue(at, kCFLocaleCountryCode);
    char a[8] = "en", b[8] = "";
    if (lang) CFStringGetCString(lang, a, sizeof a, kCFStringEncodingUTF8);
    if (land) CFStringGetCString(land, b, sizeof b, kCFStringEncodingUTF8);
    char pair[20];
    snprintf(pair, sizeof pair, *b ? "%s_%s" : "%s", a, b);
    CFStringRef s = CFStringCreateWithCString(NULL, pair, kCFStringEncodingUTF8);
    uint32_t n = CFLocaleGetWindowsLocaleCodeFromLocaleIdentifier(s);
    CFRelease(s); CFRelease(at);
    if (n && n < 0x400 && (menus || !*b)) {      /* only the language is known: its main country, as Windows' menus have it */
        n |= 0x400;
        CFStringRef main = CFLocaleCreateLocaleIdentifierFromWindowsLocaleCode(NULL, n);
        if (main) { CFStringGetCString(main, pair, sizeof pair, kCFStringEncodingUTF8); CFRelease(main); }
    } else if (n < 0x400) n = 0x1000;
    char *u = strchr(pair, '_');
    if (u) *u = '-';
    snprintf(l->name, sizeof l->name, "%s", pair);
    l->number = n;
}
static void find(void) {
    CFLocaleRef now = CFLocaleCopyCurrent();
    set(&region, CFLocaleGetIdentifier(now), 0);
    CFRelease(now);
    CFArrayRef all = CFLocaleCopyPreferredLanguages();
    set(&language, all && CFArrayGetCount(all) ? CFArrayGetValueAtIndex(all, 0) : CFSTR("en_US"), 1);
    if (all) CFRelease(all);
}
static const Lang *which(int menus) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, find);
    return menus ? &language : &region;
}

static void w_number(CPU64 *c, void *ud) { c->rax = which(ud != NULL)->number; }
static void w_name(CPU64 *c, void *ud) {
    const char *s = which(ud != NULL)->name;
    size_t n = strlen(s) + 1;
    if (!c->rcx || (int)c->rdx < (int)n) { win32_set_last_error(c->rcx ? 122 : 87); c->rax = 0; return; }
    win32_u8_to_w16(s, (uint16_t *)(uintptr_t)c->rcx, n);
    c->rax = n;
}
static void w_languages(CPU64 *c, void *ud) {      /* (4 numbers or 8 names, how many, list, its length) */
    (void)ud;
    const Lang *l = which(1);
    char text[32];
    if ((uint32_t)c->rcx & 4) snprintf(text, sizeof text, "%04X", l->number); else snprintf(text, sizeof text, "%s", l->name);
    uint32_t n = (uint32_t)strlen(text) + 2, room = c->r9 ? R32(c->r9) : 0;
    if (c->rdx) W32(c->rdx, 1);
    if (c->r9) W32(c->r9, n);
    if (c->r8 && room < n) { win32_set_last_error(122); c->rax = 0; return; }
    if (c->r8) { win32_u8_to_w16(text, (uint16_t *)(uintptr_t)c->r8, n); W16(c->r8 + (n - 1) * 2, 0); }
    c->rax = 1;
}
enum { WIDE = 1, NAMED = 2 };
static void w_info(CPU64 *c, void *ud) {            /* (language, what, out, room) */
    int how = (int)(uintptr_t)ud;
    uint32_t what = (uint32_t)c->rdx & 0xffff;
    int room = (int)c->r9;
    const char *s = which(0)->name;
    char other[32] = "", part[32];
    if ((how & NAMED) && c->rcx) win32_w16_to_u8((const uint16_t *)(uintptr_t)c->rcx, other, sizeof other);
    else if (!(how & NAMED) && (uint32_t)c->rcx && (uint32_t)c->rcx != 0x400 && (uint32_t)c->rcx != 0x800 && (uint32_t)c->rcx != which(0)->number) {
        CFStringRef id = CFLocaleCreateLocaleIdentifierFromWindowsLocaleCode(NULL, (uint32_t)c->rcx);
        if (id) { CFStringGetCString(id, other, sizeof other, kCFStringEncodingUTF8); CFRelease(id); }
        char *u = strchr(other, '_');
        if (u) *u = '-';
    }
    if (*other) s = other;
    const char *dash = strrchr(s, '-');
    if (what == 0x59) snprintf(part, sizeof part, "%.*s", (int)strcspn(s, "-"), s);             /* ISO 639 */
    else if (what == 0x5A && dash) snprintf(part, sizeof part, "%s", dash + 1);                 /* ISO 3166 */
    else if (what == 0x5C) snprintf(part, sizeof part, "%s", s);
    else {
        static uint32_t told;
        if (told != what) { told = what; fprintf(stderr, "[gap] a language's detail %x\n", what); }
        win32_set_last_error(1004);
        c->rax = 0;
        return;
    }
    int n = (int)strlen(part) + 1;
    if (room && room < n) { win32_set_last_error(122); c->rax = 0; return; }
    if (room && c->r8) { if (how & WIDE) win32_u8_to_w16(part, (uint16_t *)(uintptr_t)c->r8, (size_t)room); else memcpy((void *)(uintptr_t)c->r8, part, (size_t)n); }
    c->rax = (uint64_t)n;
}

void pc_register_lang(void) {
    static const char *const number[] = {"GetUserDefaultLCID", "GetUserDefaultLangID", "GetThreadLocale", "GetSystemDefaultLCID", "GetSystemDefaultLangID"};
    for (int i = 0; i < 5; i++) rt_register_shim(number[i], w_number, NULL);
    rt_register_shim("GetUserDefaultUILanguage", w_number, (void *)1);
    rt_register_shim("GetSystemDefaultUILanguage", w_number, (void *)1);
    rt_register_shim("GetUserDefaultLocaleName", w_name, NULL);
    rt_register_shim("GetSystemDefaultLocaleName", w_name, NULL);
    rt_register_shim("GetUserPreferredUILanguages", w_languages, NULL);
    rt_register_shim("GetLocaleInfoA", w_info, NULL);
    rt_register_shim("GetLocaleInfoW", w_info, (void *)WIDE);
    rt_register_shim("GetLocaleInfoEx", w_info, (void *)(WIDE | NAMED));
}
