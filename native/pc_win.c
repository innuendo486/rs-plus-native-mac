/* Windows functions that upstream answers only halfway, and that the Workshop relies on. */
#include "pc_native.h"
uint16_t win32_key_sign(uint32_t scan);      /* win32_64.c, recomp/runtime.py */
#include <errno.h>
#include <mach/mach.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

/* ---- File attributes. A program that asks about a file needs the reason when it is not there. ---- */
static int look(uint64_t name, int wide, struct stat *st) {
    char u8[1024], px[1024];
    if (!name) { win32_set_last_error(87); return 0; }
    if (wide) win32_w16_to_u8((const uint16_t *)(uintptr_t)name, u8, sizeof u8); else snprintf(u8, sizeof u8, "%s", (const char *)(uintptr_t)name);
    if (!*u8) { win32_set_last_error(3); return 0; }
    win32_path_to_posix(u8, px, sizeof px);
    if (u8[1] == ':' && !u8[2 + strspn(u8 + 2, "\\/")]) snprintf(px, sizeof px, "/");      /* C: is the whole disk */
    if (!stat(px, st)) return 1;
    int e = errno;
    char *slash = strrchr(px, '/');
    struct stat up;
    if (slash && slash > px) *slash = 0; else slash = NULL;
    win32_set_last_error(e == EACCES || e == EPERM ? 5 : slash && stat(px, &up) ? 3 : 2);      /* denied, no such path, no such file */
    return 0;
}
static uint32_t attributes(const struct stat *st) { return S_ISDIR(st->st_mode) ? 0x10 : st->st_mode & 0200 ? 0x80 : 0x01; }
static void put_time(uint64_t at, struct timespec t) {
    uint64_t v = ((uint64_t)t.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)t.tv_nsec / 100;
    W32(at, (uint32_t)v); W32(at + 4, (uint32_t)(v >> 32));
}
static void w_attributes(CPU64 *c, void *ud) {
    struct stat st;
    c->rax = look(c->rcx, ud != NULL, &st) ? attributes(&st) : 0xffffffffu;
}
static void w_attributes_ex(CPU64 *c, void *ud) {
    struct stat st;
    if (!look(c->rcx, ud != NULL, &st)) { c->rax = 0; return; }
    if (c->r8) {
        W32(c->r8, attributes(&st));
        put_time(c->r8 + 4, st.st_birthtimespec); put_time(c->r8 + 12, st.st_atimespec); put_time(c->r8 + 20, st.st_mtimespec);
        W32(c->r8 + 28, S_ISDIR(st.st_mode) ? 0 : (uint32_t)((uint64_t)st.st_size >> 32));
        W32(c->r8 + 32, S_ISDIR(st.st_mode) ? 0 : (uint32_t)st.st_size);
    }
    c->rax = 1;
}

/* ---- The machine: one entry for each core, and the memory that is really free. ---- */
static void w_processors(CPU64 *c, void *ud) {
    (void)ud;
    int n = 0;
    size_t size = sizeof n;
    if (sysctlbyname("hw.physicalcpu", &n, &size, NULL, 0) || n < 1) n = 1;
    if (n > 64) n = 64;
    if (!c->rdx) { win32_set_last_error(87); c->rax = 0; return; }
    uint32_t room = R32(c->rdx), need = (uint32_t)(n + 2) * 32;
    W32(c->rdx, need);
    if (!c->rcx || room < need) { win32_set_last_error(122); c->rax = 0; return; }
    uint64_t all = n == 64 ? ~0ULL : (1ULL << n) - 1;
    memset((void *)(uintptr_t)c->rcx, 0, need);
    for (int i = 0; i < n; i++) { W64(c->rcx + (uint64_t)i * 32, 1ULL << i); W32(c->rcx + (uint64_t)i * 32 + 8, 0); }      /* a core of its own */
    W64(c->rcx + (uint64_t)n * 32, all); W32(c->rcx + (uint64_t)n * 32 + 8, 3);                      /* one chip */
    W64(c->rcx + (uint64_t)n * 32 + 32, all); W32(c->rcx + (uint64_t)n * 32 + 40, 1);                 /* one memory */
    c->rax = 1;
}
static void w_memory(CPU64 *c, void *ud) {                  /* ud: ...Ex, whose caller fills in the size */
    if (!c->rcx) { win32_set_last_error(87); c->rax = 0; return; }
    uint64_t all = 0, rest = 0;
    size_t size = sizeof all;
    vm_statistics64_data_t v;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    sysctlbyname("hw.memsize", &all, &size, NULL, 0);
    if (!host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&v, &count))
        rest = ((uint64_t)v.free_count + v.inactive_count + v.purgeable_count) * vm_kernel_page_size;
    if (rest > all) rest = all;
    W32(c->rcx, ud ? 64 : 56);
    W32(c->rcx + 4, all ? (uint32_t)((all - rest) * 100 / all) : 0);
    W64(c->rcx + 8, all); W64(c->rcx + 16, rest);
    W64(c->rcx + 24, all * 2); W64(c->rcx + 32, all + rest);            /* with the page file */
    W64(c->rcx + 40, 0x7FFFFFFE0000ULL); W64(c->rcx + 48, 0x7FF000000000ULL);
    if (ud) W64(c->rcx + 56, 0);
    c->rax = 1;
}

/* ---- What is printed on a key, in the words Windows has for a US keyboard; letters and signs by the player's layout. ---- */
static void w_key_name(CPU64 *c, void *ud) {
    static const char *const plain[0x59] = {
        [0x01] = "Esc", [0x0E] = "Backspace", [0x0F] = "Tab", [0x1C] = "Enter", [0x1D] = "Ctrl", [0x2A] = "Shift", [0x36] = "Right Shift",
        [0x37] = "Num *", [0x38] = "Alt", [0x39] = "Space", [0x3A] = "Caps Lock", [0x3B] = "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10",
        [0x45] = "Pause", [0x46] = "Scroll Lock", [0x47] = "Num 7", "Num 8", "Num 9", "Num -", "Num 4", "Num 5", "Num 6", "Num +", "Num 1", "Num 2",
        "Num 3", "Num 0", "Num Del", [0x57] = "F11", [0x58] = "F12" };
    static const char *const more[0x5E] = {
        [0x1C] = "Num Enter", [0x1D] = "Right Ctrl", [0x35] = "Num /", [0x37] = "Prnt Scrn", [0x38] = "Right Alt", [0x45] = "Num Lock", [0x47] = "Home",
        [0x48] = "Up", [0x49] = "Page Up", [0x4B] = "Left", [0x4D] = "Right", [0x4F] = "End", [0x50] = "Down", [0x51] = "Page Down", [0x52] = "Insert",
        [0x53] = "Delete", [0x5B] = "Left Windows", [0x5C] = "Right Windows", [0x5D] = "Application" };
    uint32_t key = (uint32_t)c->rcx >> 16 & 0xff;
    int ext = (uint32_t)c->rcx >> 24 & 1, room = (int)c->r8;
    const char *s = ext ? (key < 0x5E ? more[key] : NULL) : key < 0x59 ? plain[key] : NULL;
    uint16_t text[32] = {0};
    if (s) win32_u8_to_w16(s, text, 32);
    else if (!ext) text[0] = win32_key_sign(key);
    int n = 0;
    while (text[n]) n++;
    if (!c->rdx || room < 1) { c->rax = 0; return; }
    if (n >= room) n = room - 1;
    for (int i = 0; i < n; i++) { if (ud) W16(c->rdx + (uint64_t)i * 2, text[i]); else W8(c->rdx + (uint64_t)i, (uint8_t)text[i]); }
    if (ud) W16(c->rdx + (uint64_t)n * 2, 0); else W8(c->rdx + (uint64_t)n, 0);
    c->rax = (uint64_t)n;
}

/* ---- PC_GAPS=1: say when the program first calls something that is not answered as Windows would. ---- */
typedef struct { const char *name; RTShimFn fn; void *ud; int told; } Watched;
static void w_watched(CPU64 *c, void *ud) {
    Watched *w = ud;
    if (!__atomic_exchange_n(&w->told, 1, __ATOMIC_RELAXED))
        fprintf(stderr, "[gap] %s(%llx, %llx, %llx, %llx)\n", w->name, (unsigned long long)c->rcx, (unsigned long long)c->rdx, (unsigned long long)c->r8, (unsigned long long)c->r9);
    w->fn(c, w->ud);
}
void pc_watch_register(void) {
    static Watched w[] = {
        {"GetUserDefaultLocaleName"}, {"GetUserDefaultLCID"}, {"GetUserDefaultLangID"}, {"GetUserDefaultUILanguage"}, {"GetSystemDefaultLCID"},
        {"GetSystemDefaultLangID"}, {"GetSystemDefaultUILanguage"}, {"GetSystemDefaultLocaleName"}, {"GetThreadLocale"}, {"GetLocaleInfoA"}, {"GetLocaleInfoW"}, {"GetLocaleInfoEx"},
        {"GetUserPreferredUILanguages"}, {"GetUserGeoID"}, {"GetGeoInfoA"}, {"GetGeoInfoW"}, {"ResolveLocaleName"}, {"LCIDToLocaleName"},
        {"CompareStringW"}, {"CompareStringEx"}, {"CompareStringA"}, {"LCMapStringW"}, {"LCMapStringEx"}, {"GetStringTypeW"}, {"GetNumberFormatEx"},
        {"SetCursor"}, {"LoadCursorA"}, {"LoadCursorW"}, {"CreateIconIndirect"}, {"LoadCursorFromFileA"}, {"LoadCursorFromFileW"}, {"ClipCursor"},
        {"GetKeyNameTextA"}, {"GetKeyNameTextW"}, {"ToUnicode"}, {"ToUnicodeEx"}, {"ToAscii"}, {"VkKeyScanA"}, {"VkKeyScanW"}, {"GetKeyboardLayout"},
        {"MapVirtualKeyA"}, {"MapVirtualKeyW"}, {"MapVirtualKeyExA"}, {"MapVirtualKeyExW"},
        {"ImmGetContext"}, {"ImmAssociateContext"}, {"ImmGetCompositionStringW"}, {"ImmSetOpenStatus"}, {"ImmSetCandidateWindow"},
        {"EnumDisplaySettingsA"}, {"EnumDisplaySettingsW"}, {"EnumDisplaySettingsExW"}, {"EnumDisplayMonitors"}, {"EnumDisplayDevicesA"}, {"EnumDisplayDevicesW"},
        {"ChangeDisplaySettingsExA"}, {"ChangeDisplaySettingsExW"}, {"GetDeviceCaps"}, {"GetDpiForWindow"}, {"GetDpiForMonitor"},
        {"IsIconic"}, {"SetWindowPlacement"}, {"FlashWindow"}, {"FlashWindowEx"}, {"GetSystemPowerStatus"}, {"SetThreadExecutionState"},
        {"SystemParametersInfoA"}, {"SystemParametersInfoW"}, {"FormatMessageA"}, {"FormatMessageW"}, {"GetDiskFreeSpaceA"}, {"GetDriveTypeW"},
        {"GetLogicalProcessorInformation"}, {"GetLogicalProcessorInformationEx"}, {"GlobalMemoryStatus"}, {"GlobalMemoryStatusEx"},
        {"GetTimeZoneInformation"}, {"GetDynamicTimeZoneInformation"}, {"SystemTimeToTzSpecificLocalTime"}, {"FileTimeToLocalFileTime"},
        {"GetDateFormatA"}, {"GetDateFormatW"}, {"GetDateFormatEx"}, {"GetTimeFormatA"}, {"GetTimeFormatW"}, {"GetTimeFormatEx"},
        {"DirectInput8Create"}, {"SetupDiGetClassDevsA"}, {"SetupDiGetClassDevsW"}, {"HidD_GetHidGuid"}, {"XInputSetState"}, {"GetRawInputDeviceList"},
        {"PlaySoundA"}, {"PlaySoundW"}, {"waveOutOpen"}, {"SHGetFolderPathA"}, {"SHGetKnownFolderPath"}, {"RegCreateKeyExA"}, {"RegCreateKeyExW"},
        {"RegSetValueExA"}, {"RegSetValueExW"}, {"PeekNamedPipe"}, {"DeviceIoControl"}, {"SendInput"}, {"SetWindowsHookExA"}, {"SetWindowsHookExW"},
    };
    if (!getenv("PC_GAPS")) return;
    for (size_t i = 0; i < sizeof w / sizeof *w; i++)
        if ((w[i].fn = rt_find_shim(w[i].name, &w[i].ud))) rt_register_shim(w[i].name, w_watched, &w[i]);
}

void pc_register_win(void) {
    pc_register_time();
    pc_register_lang();
#if PC_GAME
    pc_register_cursor();
#endif
    rt_register_shim("GetKeyNameTextA", w_key_name, NULL);
    rt_register_shim("GetKeyNameTextW", w_key_name, (void *)1);
    rt_register_shim("GetLogicalProcessorInformation", w_processors, NULL);
    rt_register_shim("GlobalMemoryStatus", w_memory, NULL);
    rt_register_shim("GlobalMemoryStatusEx", w_memory, (void *)1);
    rt_register_shim("GetFileAttributesA", w_attributes, NULL);
    rt_register_shim("GetFileAttributesW", w_attributes, (void *)1);
    rt_register_shim("GetFileAttributesExA", w_attributes_ex, NULL);
    rt_register_shim("GetFileAttributesExW", w_attributes_ex, (void *)1);
}
