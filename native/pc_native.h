/* Shared by the PC native runtime pieces. */
#ifndef PC_NATIVE_H
#define PC_NATIVE_H
#include "runtime64.h"
#include "win32_common.h"
#include "win64_abi.h"
#include <pthread.h>
#include <stdio.h>

#define PC_IMAGE      0x7000000000ULL     /* where the lifted code expects the image */
#define PC_WINDOWS    0x7ff79ade0000ULL   /* where Windows had loaded it (oep minidump ASLR base) */
#define PC_CAPTURED_PEB 0x8033604000ULL    /* the real captured PEB (coherent: ProcessHeap, SxS, Ldr, ApiSetMap) */
#define PC_CAPTURED_TEB 0x8033605000ULL    /* the real captured TEB (coherent act-ctx stack, TLS) */
#define PC_IMAGE_SIZE 0x9868000ULL
#define PC_VMP_LO     (PC_IMAGE + 0x5417000ULL)
#define PC_VMP_HI     (PC_IMAGE + 0x9814000ULL)

typedef struct { uint64_t addr; const char *dll, *name; } PcImport;
typedef struct { uint64_t base; uint32_t size; const char *name; } PcDll;
enum { PC_CALL, PC_PCALL, PC_PJMP, PC_JMP };
typedef struct { uint64_t addr; uint16_t import; uint8_t form; int8_t reg; uint8_t delta; } PcStub;

int  rt_dyn_exec64(CPU64 *c, uint64_t target);
const PcDll *pc_dll_named(const char *name);
const PcDll *pc_dll_at(size_t index);
uint64_t pc_dll_export(const char *dll, const char *name);
void pc_rebase_image(void);
void pc_boot(void);                       /* after rt_init: image alias, imports */
int  pc_thread_create(pthread_t *t, void *(*fn)(void *), void *arg);
void pc_thread_attach(CPU64 *c);
void pc_register_core(void);              /* kernel32/ntdll pieces, after upstream's */
void pc_register_net(void);              /* sockets, certificates, sign-in ticket */
void pc_curl_setopt(CPU64 *c);
void pc_http_header(CPU64 *c);
void pc_http_body(CPU64 *c);
void pc_wrap_curl_getinfo(uint64_t target);
int  pc_session_intercepted(uint64_t easy);
void pc_auth_header(CPU64 *c);
int  pc_signing_in(void);
void pc_register_audio(void);             /* WASAPI on CoreAudio */
void pc_register_app(void);               /* window, UPC, misc */
void pc_log_ring(CPU64 *c);               /* recent API calls of this thread */
void pc_ring_add(const char *name, uint64_t caller, const CPU64 *c);
void pc_ring_result(uint64_t rax);
extern int pc_trace;
void vmwatch_start(CPU64 *c);   /* PC_VMPROF: report where WinMain is */
#endif
