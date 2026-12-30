/* The border between the app and a program's own library.

   The app is our code and holds nothing of the game. program.dylib is made on the player's Mac from their own game
   files: the converted code, and the tables below. It shows one symbol, pc_library, and needs a few of the runtime's
   functions (runtime64.h) and of the system's. It is compiled without Apple's SDK, so this file includes nothing. */
#ifndef PC_TABLES_H
#define PC_TABLES_H

#define PC_IMAGE   0x7000000000ULL       /* where the converted code expects the image (BASE in programs.py) */
#define PC_WINDOWS 0x7ff79ade0000ULL     /* where the image's data says Windows loaded it (LOAD) */

typedef struct { uint64_t addr; const char *dll, *name; } PcImport;
typedef struct { uint64_t base; uint32_t size; const char *name; } PcDll;
enum { PC_CALL, PC_PCALL, PC_PJMP, PC_JMP };
typedef struct { uint64_t addr; uint16_t import; uint8_t form; int8_t reg; uint8_t delta; } PcStub;

/* Places in the game that this app replaces or reads. recomp/versions/ says where each version of the game has them; 0 is
   nowhere. Nothing in the library calls the functions among them by name. */
enum {
    PC_ARCHIVE_CHECKSUM, PC_REPORTER_CONNECTION, PC_CERTIFICATE_PIN, PC_TAMPER_CHECK,   /* skip_protected() says what they are */
    PC_DECRYPT, PC_FREE_TEXT,            /* the protector's string decryptor, and what frees its result */
    PC_KEY_TEXT, PC_IV_TEXT,             /* the two strings it is asked for */
    PC_GET_MODULE, PC_GET_FUNCTION,      /* the protector's own GetModuleHandleA and GetProcAddress */
    PC_SEND_MESSAGE_A, PC_SEND_MESSAGE_W,        /* two import slots that it left as plain pointers */
    PC_CURL_SETOPT, PC_CURL_GETINFO, PC_HTTP_HEADER, PC_HTTP_BODY,
    PC_LOGIN_WAIT, PC_ERROR_DIALOG,      /* only traced, with PC_STARTUP_TRACE */
    PC_AUDIO_INIT, PC_AUDIO_DEVICE, PC_AUDIO_OPEN, PC_AUDIO_READ, PC_AUDIO_IN, PC_AUDIO_OUT,
    PC_PLACES
};

typedef struct {
    const char *abi;                     /* the runtime's headers that it was compiled with (pc_abi.h) */
    const char *exe;
    uint64_t size, data, vmp_lo, vmp_hi, start;     /* in the image: its size; the end of .text; the protector; the C runtime's start */
    uint64_t places[PC_PLACES];
    const RTModuleSpec *module;          /* the image itself; its path is a name in the library's folder */
    const RTFuncEntry *funcs;    size_t n_funcs;    /* in the order of their addresses */
    const RTExportSpec *exports; size_t n_exports;
    const uint64_t *inits;       size_t n_inits;
    const PcImport *imports;     size_t n_imports;
    const PcImport *by_addr;                        /* the same ones, in the order of their addresses */
    const PcStub *stubs;         size_t n_stubs;
    const PcDll *dlls;           size_t n_dlls;
} PcLibrary;

#ifdef PC_APP
extern const PcLibrary *pc_lib;          /* pc_main.c loads it before anything else runs */
extern RTModuleSpec pc_module;
RTLiftedFn pc_lifted(uint64_t addr);     /* a converted function by its address */

#define PC_IMAGE_SIZE (pc_lib->size)
#define PC_DATA       (pc_lib->data)
#define PC_VMP_LO     (pc_lib->vmp_lo)
#define PC_VMP_HI     (pc_lib->vmp_hi)
#define PC_START      (pc_lib->start)

/* The names upstream's runtime uses for what its own build generates. */
#define g_rt_modules           (&pc_module)
#define g_rt_module_count      ((size_t)1)
#define g_rt_funcs             (pc_lib->funcs)
#define g_rt_func_count        (pc_lib->n_funcs)
#define g_rt_exports           (pc_lib->exports)
#define g_rt_export_count      (pc_lib->n_exports)
#define g_rt_init_array        (pc_lib->inits)
#define g_rt_init_array_count  (pc_lib->n_inits)
/* pc_dispatch.inc connects the imports; these stay empty. */
#define g_rt_imports           ((const RTImportSpec *)0)
#define g_rt_import_count      ((size_t)0)
#define g_rt_data_imports      ((const RTImportSpec *)0)
#define g_rt_data_import_count ((size_t)0)
#define g_rt_copy_relocs       ((const RTCopyReloc *)0)
#define g_rt_copy_reloc_count  ((size_t)0)
#define g_rt_irelatives        ((const RTIrelative *)0)
#define g_rt_irelative_count   ((size_t)0)
#define g_rt_dll_inits         ((const RTDllInit *)0)
#define g_rt_dll_init_count    ((size_t)0)
#define g_rt_entry_addr        PC_START
#define g_rt_main_addr         0ULL
#define g_rt_total_tls_size    0ULL
#define g_rt_data_import_base  0x7080000000ULL
#define g_rt_is_win64          1
#endif
#endif
