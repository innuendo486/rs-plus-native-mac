/* Included in the Win64 translation unit. Native shim modules carry metadata,
   not Windows code or exports. The executable and static dependencies stay pinned. */
#include <limits.h>
#include <strings.h>
typedef struct Link { struct Link *next, *prev; } Link;
typedef struct { uint16_t len, cap; uint16_t *str; } WideName;
typedef struct {
    Link links[3];
    uintptr_t base, entry;
    uint32_t size;
    WideName full, leaf;
    uint32_t flags;
    uint16_t count, tls;
    uint8_t reserved[256];
} WinEntry;
typedef struct {
    uint32_t size, ready;
    uintptr_t handle;
    Link lists[3];
    uint8_t reserved[24];
} WinLoader;
_Static_assert(offsetof(WinEntry,base)==0x30 && offsetof(WinEntry,full)==0x48 &&
               offsetof(WinEntry,count)==0x6c && sizeof(WinLoader)==0x58, "Win64 ABI");
typedef struct {
    WinEntry entry;
    char path[1024], name[260];
    int pinned, host;
    unsigned refs;
} Module;
static Module modules[160];
static size_t used;
static WinLoader loader;
static _Alignas(16) uint8_t process[4096], params[2048];
static uint16_t environment[2];
static pthread_once_t process_once=PTHREAD_ONCE_INIT;
static pthread_mutex_t modules_lock=PTHREAD_MUTEX_INITIALIZER;
extern uint32_t win32_current_tid(void);
extern uint16_t *pc_command_line(void);
static void format_win_module_path(uint64_t, char *, size_t);

static WideName wide_name(const char *text) {
    size_t cap=strlen(text)+1;
    if (cap>32767) abort();
    uint16_t *p=calloc(cap,sizeof(*p));
    if (!p) abort();
    size_t n=win32_u8_to_w16(text,p,cap);
    return (WideName){2*n,2*(n+1),p};
}
static int active(const Module *m) { return m->pinned || m->refs; }
static void link_module(Module *m) {
    for (int i=0;i<3;i++) {
        if (i==2 && m==modules) continue;
        Link *head=&loader.lists[i], *p=&m->entry.links[i];
        p->prev=head->prev;
        p->next=head;
        head->prev->next=p;
        head->prev=p;
    }
}
static void unlink_module(Module *m) {
    for (int i=0;i<3;i++) {
        Link *p=&m->entry.links[i];
        p->prev->next=p->next;
        p->next->prev=p->prev;
        p->prev=p->next=NULL;
    }
}
static int canonical(const char *s,char name[260]) {
    const char *leaf=s;
    for (;*s;s++) if (*s=='/' || *s=='\\') leaf=s+1;
    if (!*leaf || strlen(leaf)>254) return 0;
    snprintf(name,260,"%s%s",leaf,strchr(leaf,'.')?"":".dll");
    for (char *p=name;*p;p++) if (*p>='A' && *p<='Z') *p+='a'-'A';
    return 1;
}
static Module *by_handle(uint64_t h) {
    for (size_t i=0;i<used;i++)
        if (modules[i].entry.base==h && active(&modules[i])) return &modules[i];
    return NULL;
}
static Module *find_module(const char *s,int create) {
    char name[260];
    if (!canonical(s,name)) return NULL;
    for (size_t i=0;i<used;i++)
        if (!strcasecmp(name,modules[i].name)) return &modules[i];
    if (!create || !is_host_system_dll(name) || used>=sizeof(modules)/sizeof(*modules)) return NULL;
    Module *m=&modules[used++];
    m->host=1;
    strcpy(m->name,name);
    snprintf(m->path,sizeof(m->path),"C:\\Windows\\System32\\%s",name);
    void *descriptor=NULL;
    if (posix_memalign(&descriptor,4096,4096)) abort();
    memcpy(descriptor,(void *)(uintptr_t)win32_host_hmodule(),4096);
    m->entry.base=(uintptr_t)descriptor;
    m->entry.size=4096;
    m->entry.full=wide_name(m->path);
    m->entry.leaf=wide_name(name);
    return m;
}
static void pin_import(const char *s) {
    Module *m=s?find_module(s,1):NULL;
    if (!m || active(m)) return;
    m->pinned=1;
    m->entry.count=UINT16_MAX;
    link_module(m);
}
static void init_process(void) {
    loader.size=sizeof(loader);
    loader.ready=1;
    for (int i=0;i<3;i++) loader.lists[i].next=loader.lists[i].prev=&loader.lists[i];
    if (!g_rt_module_count || g_rt_module_count>sizeof(modules)/sizeof(*modules)) abort();
    for (size_t i=0;i<g_rt_module_count;i++) {
        Module *m=&modules[used++];
        m->entry.base=g_rt_modules[i].map_addr;
        m->entry.size=g_rt_modules[i].mem_size;
        snprintf(m->name,sizeof(m->name),"%s",g_rt_modules[i].name);
        format_win_module_path(m->entry.base,m->path,sizeof(m->path));
        m->entry.full=wide_name(m->path);
        m->entry.leaf=wide_name(m->name);
        m->entry.count=UINT16_MAX;
        m->pinned=1;
        link_module(m);
    }
    pin_import("ntdll.dll");
    pin_import("kernel32.dll");
    pin_import("kernelbase.dll");
    for (size_t i=0;i<g_rt_import_count;i++) pin_import(g_rt_imports[i].dll);
    for (size_t i=0;i<g_rt_data_import_count;i++) pin_import(g_rt_data_imports[i].dll);
    W64((uintptr_t)process+0x10,modules[0].entry.base);
    W64((uintptr_t)process+0x18,(uintptr_t)&loader);
    W64((uintptr_t)process+0x20,(uintptr_t)params);
    W64((uintptr_t)process+0x30,WIN32_HANDLE_HEAP_DEFAULT);
    W32((uintptr_t)params,sizeof(params));
    W32((uintptr_t)params+4,sizeof(params));
    W32((uintptr_t)params+8,1);
    char cwd[1024];
    strcpy(cwd,modules[0].path);
    char *slash=strrchr(cwd,'\\');
    if (slash) slash[1]=0;
    WideName dir=wide_name(cwd);
    memcpy(params+0x38,&dir,sizeof(dir));
    memcpy(params+0x60,&modules[0].entry.full,sizeof(WideName));
    if (g_rt_argc>0 && g_rt_argv) g_rt_argv[0]=modules[0].path;
    uint16_t *cmd=pc_command_line();
    size_t n=0;
    while (cmd[n]) n++;
    WideName line={2*n,2*(n+1),cmd};
    memcpy(params+0x70,&line,sizeof(line));
    W64((uintptr_t)params+0x80,(uintptr_t)environment);
}
void pc_attach_thread(uintptr_t teb) {
    pthread_once(&process_once,init_process);
    W64(teb+0x40,(uint32_t)getpid());
    W64(teb+0x48,win32_current_tid());
    W64(teb+0x60,(uintptr_t)process);
}
static void module_request(CPU64 *c,int wide,int load) {
    pthread_once(&process_once,init_process);
    char buf[1024];
    const char *s=(const char *)(uintptr_t)c->rcx;
    if (!s) {
        c->rax=load?0:modules[0].entry.base;
        if (load) win32_set_last_error(87);
        return;
    }
    if (c->rcx >= 0x7f0000000000ULL && c->rcx < 0x800000000000ULL) {
        fprintf(stderr,"[module] unmapped ptr 0x%llx -> not found\n",(unsigned long long)c->rcx);
        c->rax=0; win32_set_last_error(126); return;
    }
    if (wide) {
        win32_w16_to_u8((const uint16_t *)s,buf,sizeof(buf));
        s=buf;
    }
    pthread_mutex_lock(&modules_lock);
    Module *m=find_module(s,load);
    if (m && load && !m->pinned) {
        if (!m->refs) link_module(m);
        if (m->refs<UINT_MAX) ++m->refs;
        m->entry.count=m->refs<65535?m->refs:65534;
    }
    c->rax=m && active(m)?m->entry.base:0;
    if (c->rax && getenv("ELF64_TRACE"))
        fprintf(stderr,"[module] %s refs=%u pinned=%d\n",m->name,m->refs,m->pinned);
    pthread_mutex_unlock(&modules_lock);
    if (!c->rax) win32_set_last_error(126);
}
static void w_GetModuleHandleA(CPU64 *c,void *ud) { (void)ud; module_request(c,0,0); }
static void w_GetModuleHandleW(CPU64 *c,void *ud) { (void)ud; module_request(c,1,0); }
static void w_LoadLibraryA(CPU64 *c,void *ud) { (void)ud; module_request(c,0,1); }
static void w_LoadLibraryW(CPU64 *c,void *ud) { (void)ud; module_request(c,1,1); }
static void w_FreeLibrary(CPU64 *c,void *ud) {
    (void)ud;
    pthread_mutex_lock(&modules_lock);
    Module *m=by_handle(c->rcx);
    if (m && !m->pinned) {
        if (!--m->refs) unlink_module(m);
        m->entry.count=m->refs<65535?m->refs:65534;
    }
    c->rax=m!=NULL;
    pthread_mutex_unlock(&modules_lock);
    if (!c->rax) win32_set_last_error(6);
}
void pc_handle_ex(CPU64 *c,int wide) {
    unsigned flags=(uint32_t)c->rcx;
    c->rax=0;
    if (!c->r8 || (flags & ~7u) || (flags&3)==3) { win32_set_last_error(87); return; }
    pthread_once(&process_once,init_process);
    Module *m=NULL;
    pthread_mutex_lock(&modules_lock);
    if (flags&4) {
        for (size_t i=0;i<used;i++)
            if (active(&modules[i]) && c->rdx-modules[i].entry.base<modules[i].entry.size)
                { m=&modules[i]; break; }
    } else if (!c->rdx) m=modules;
    else {
        char buf[1024];
        const char *s=(const char *)(uintptr_t)c->rdx;
        if (wide) {
            win32_w16_to_u8((const uint16_t *)s,buf,sizeof(buf));
            s=buf;
        }
        m=find_module(s,0);
    }
    if (m && active(m)) {
        if (flags&1) m->pinned=1;
        if (!(flags&2) && !m->pinned && m->refs<UINT_MAX) ++m->refs;
        m->entry.count=m->pinned?65535:(m->refs<65535?m->refs:65534);
        W64(c->r8,m->entry.base);
        c->rax=1;
    } else {
        W64(c->r8,0);
        win32_set_last_error(126);
    }
    pthread_mutex_unlock(&modules_lock);
}
static Module *lookup_active(uint64_t h) {
    pthread_mutex_lock(&modules_lock);
    Module *m=by_handle(h);
    pthread_mutex_unlock(&modules_lock);
    return m; /* fixed slots and immutable names survive release */
}
