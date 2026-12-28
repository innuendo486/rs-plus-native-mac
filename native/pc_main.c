/* Process entry. The image is as the packer left it, before the C runtime ran, so the
   normal startup code runs from the top. The protector's own loader is not run: the
   image is already unpacked, and pc_dispatch.inc connects every import. */
#include "pc_native.h"
#include "pc_abi.h"                      /* made by build.py */
#include <CoreFoundation/CoreFoundation.h>
#include <pthread/qos.h>
#include <dlfcn.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int pc_thread_create(pthread_t *t, void *(*fn)(void *), void *arg) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 32 << 20);
    /* A game in front: its threads come before the Mac's background work. */
    pthread_attr_set_qos_class_np(&a, QOS_CLASS_USER_INTERACTIVE, 0);
    int rc = pthread_create(t, &a, fn, arg);
    pthread_attr_destroy(&a);
    return rc;
}
static void tls_callbacks(CPU64 *c, uint64_t reason) {
    for (size_t i = 0; i < g_rt_init_array_count; i++)
        if (g_rt_init_array[i] && (g_rt_init_array[i] < PC_VMP_LO || g_rt_init_array[i] >= PC_VMP_HI))
            rt_invoke_win64(c, g_rt_init_array[i], PC_IMAGE, reason, 0, 0, 0, 0);
}
void pc_thread_attach(CPU64 *c) { tls_callbacks(c, 2); }

/* ---- The program's library (pc_tables.h) ---- */
const PcLibrary *pc_lib;
RTModuleSpec pc_module;
RTLiftedFn pc_lifted(uint64_t addr) {
    size_t lo = 0, hi = pc_lib->n_funcs;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (pc_lib->funcs[mid].addr < addr) lo = mid + 1; else hi = mid; }
    if (lo < pc_lib->n_funcs && pc_lib->funcs[lo].addr == addr) return pc_lib->funcs[lo].fn;
    fprintf(stderr, "[boot] the library has no function %llx\n", (unsigned long long)addr);
    abort();
}
/* $PC_LIBRARY, or program.dylib in the folder that holds the app. */
static int load_library(void) {
    static char path[PATH_MAX], image[PATH_MAX];
    const char *given = getenv("PC_LIBRARY");
    if (given) snprintf(path, sizeof path, "%s", given);
    else {
        char exe[PATH_MAX]; uint32_t n = sizeof exe;
        if (_NSGetExecutablePath(exe, &n)) return 0;
        for (int i = 0; i < 4; i++) { char *cut = strrchr(exe, '/'); if (!cut) return 0; *cut = 0; }
        snprintf(path, sizeof path, "%s/program.dylib", exe);
    }
    void *l = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!l) { fprintf(stderr, "[boot] cannot load the converted program: %s\n", dlerror()); return 0; }
    const PcLibrary *p = dlsym(l, "pc_library");
    if (!p || strcmp(p->abi, PC_ABI)) { fprintf(stderr, "[boot] %s was made for another version of this app; build it again\n", path); return 0; }
    pc_lib = p;
    pc_module = *p->module;
    snprintf(image, sizeof image, "%.*s/%s", (int)(strrchr(path, '/') - path), path, p->module->image_path);
    pc_module.image_path = image;
    return 1;
}

static int game_main(int argc, char **argv, char **envp) {
    rt_init(argc, argv, envp);
    pc_boot();
    static CPU64 cpu;
    rt_init_thread_cpu(&cpu, 16 << 20);
    uint64_t peb = R64(cpu.gs_base + 0x60);
    W32(peb + 0x118, 10); W32(peb + 0x11c, 0); W16(peb + 0x120, 19045); W32(peb + 0x124, 2);
    W32(peb + 0xb8, (uint32_t)sysconf(_SC_NPROCESSORS_ONLN));
    /* An empty ACTIVATION_CONTEXT_STACK: no active frame, an empty frame list. */
    static uint64_t act[5];
    act[1] = act[2] = (uint64_t)(uintptr_t)&act[1];
    W64(cpu.gs_base + 0x2c8, (uint64_t)(uintptr_t)act);
    pc_rebase_image();
    tls_callbacks(&cpu, 1);
    fprintf(stderr, "[boot] C runtime startup\n");
    uint64_t rc = rt_invoke_win64(&cpu, PC_START, 0, 0, 0, 0, 0, 0);
    int code = cpu.halted ? cpu.exit_code : (int)rc;
    fprintf(stderr, "[boot] the program's main returned %d%s\n", code, cpu.halted ? " (exit)" : "");
    pc_log_ring(&cpu);
    return code;
}

/* The game's WinMain gets its own thread; this one belongs to AppKit (pc_ui.h). */
static struct { int argc; char **argv, **envp; } g_args;
static void *game_thread(void *arg) {
    (void)arg;
    pthread_setname_np("WinMain");
    exit(game_main(g_args.argc, g_args.argv, g_args.envp));
}
int main(int argc, char **argv, char **envp) {
    setvbuf(stderr, NULL, _IOLBF, 1 << 16);
    signal(SIGPIPE, SIG_IGN);
    extern int pc_opened_alone(void);
    if (pc_opened_alone()) return 0;        /* pc_start.m */
    if (!load_library()) return 1;
    g_args.argc = argc; g_args.argv = argv; g_args.envp = envp;
    extern void pc_drive_start(void);
    pc_drive_start();
    pthread_t t;
    if (pc_thread_create(&t, game_thread, NULL)) { fprintf(stderr, "[boot] cannot start the game thread\n"); return 1; }
    /* A run loop with no sources returns at once; the timer keeps it waiting for work. */
    CFRunLoopTimerRef keep = CFRunLoopTimerCreateWithHandler(NULL, 1e10, 1e10, 0, 0, ^(CFRunLoopTimerRef x) { (void)x; });
    CFRunLoopAddTimer(CFRunLoopGetMain(), keep, kCFRunLoopCommonModes);
#if !PC_GAME
    pc_window_main();                       /* pc_window.m */
#endif
    for (;;) CFRunLoopRun();
}
