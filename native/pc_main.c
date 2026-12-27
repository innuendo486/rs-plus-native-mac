/* Process entry. The capture predates the C runtime (default security cookie,
   intact initializer tables), so the normal startup code runs from the top. */
#include "pc_native.h"
#include <CoreFoundation/CoreFoundation.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#define TLS_PROTECTOR 0x700666f4d0ULL   /* the protector's own TLS callback */
#define PE_ENTRY      0x70066db670ULL   /* its entry stub */
#define CRT_STARTUP   0x7002b7c7d8ULL   /* __scrt_common_main_seh */
#define TO_WINDOWS(a) ((a) - PC_IMAGE + PC_WINDOWS)

int pc_thread_create(pthread_t *t, void *(*fn)(void *), void *arg) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 32 << 20);
    int rc = pthread_create(t, &a, fn, arg);
    pthread_attr_destroy(&a);
    return rc;
}
static void tls_callbacks(CPU64 *c, uint64_t reason) {
    for (size_t i = 0; i < g_rt_init_array_count; i++)
        if (g_rt_init_array[i] && g_rt_init_array[i] != TLS_PROTECTOR)
            rt_invoke_win64(c, g_rt_init_array[i], PC_IMAGE, reason, 0, 0, 0, 0);
}
void pc_thread_attach(CPU64 *c) { tls_callbacks(c, 2); }

static int game_main(int argc, char **argv, char **envp) {
    rt_init(argc, argv, envp);
    pc_boot();
    static CPU64 cpu;
    rt_init_thread_cpu(&cpu, 16 << 20);
    /* DLLs running in the Unicorn fallback execute the real captured ntdll/kernelbase
       code, which reads many process-global PEB fields directly (ProcessHeap, the
       activation-context/SxS data, Ldr, ApiSetMap, ...). Our hand-built PEB left those
       NULL, so real ntdll faults dereferencing them. Use the real, coherent captured PEB
       instead, keeping only our image base and process parameters (so the lifted code and
       the command line stay as this loader set them up). */
    uint64_t syn_peb = R64(cpu.gs_base + 0x60);
    uint64_t img_base = R64(syn_peb + 0x10);
    uint64_t pparams  = R64(syn_peb + 0x20);
    uint64_t peb = PC_CAPTURED_PEB;
    W64(cpu.gs_base + 0x60, peb);
    W64(peb + 0x10, img_base);
    W64(peb + 0x20, pparams);
    W32(peb + 0x118, 10); W32(peb + 0x11c, 0); W16(peb + 0x120, 19045); W32(peb + 0x124, 2);
    W32(peb + 0xb8, (uint32_t)sysconf(_SC_NPROCESSORS_ONLN));
    /* The activation-context (SxS) APIs read TEB->ActivationContextStackPointer
       (gs:[0x2c8]); our synthesized TEB leaves it NULL, so RtlActivateActivationContext
       writes a frame through null. Point it at the captured thread's coherent act-ctx
       stack (it lives inside the mapped captured TEB region). */
    W64(cpu.gs_base + 0x2c8, R64(PC_CAPTURED_TEB + 0x2c8));
    /* The captured image is already unpacked (sections decrypted, OEP known) and
       this loader resolves every import itself, so the protector's own runtime
       loader is not needed to reach the game's code. PC_SKIP_PROTECTOR jumps
       straight past it; without it the protector TLS callback still runs. */
    if (!getenv("PC_SKIP_PROTECTOR")) {
        /* The protector sees the original bytes at their original address. */
        rt_invoke_win64(&cpu, TO_WINDOWS(TLS_PROTECTOR), PC_WINDOWS, 1, 0, 0, 0, 0);
        fprintf(stderr, "[boot] protector TLS callback done, halted=%d code=%x\n", cpu.halted, cpu.exit_code);
        if (cpu.halted) { pc_log_ring(&cpu); return 1; }
    } else {
        fprintf(stderr, "[boot] protector loader skipped (PC_SKIP_PROTECTOR)\n");
    }
    pc_rebase_image();
    tls_callbacks(&cpu, 1);
    fprintf(stderr, "[boot] C runtime startup\n");
    vmwatch_start(&cpu);
    uint64_t rc = rt_invoke_win64(&cpu, CRT_STARTUP, 0, 0, 0, 0, 0, 0);
    int code = cpu.halted ? cpu.exit_code : (int)rc;
    fprintf(stderr, "[boot] the game's main returned %d%s\n", code, cpu.halted ? " (exit)" : "");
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
    g_args.argc = argc; g_args.argv = argv; g_args.envp = envp;
    pthread_t t;
    if (pc_thread_create(&t, game_thread, NULL)) { fprintf(stderr, "[boot] cannot start the game thread\n"); return 1; }
    /* A run loop with no sources returns at once; the timer keeps it waiting for work. */
    CFRunLoopTimerRef keep = CFRunLoopTimerCreateWithHandler(NULL, 1e10, 1e10, 0, 0, ^(CFRunLoopTimerRef x) { (void)x; });
    CFRunLoopAddTimer(CFRunLoopGetMain(), keep, kCFRunLoopCommonModes);
    for (;;) CFRunLoopRun();
}
