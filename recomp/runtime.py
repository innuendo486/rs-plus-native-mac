"""Generate the runtime sources of the PC native build from the pinned runtime.

Unlike pc_loader.prepare(), nothing here skips game code or answers for it: no
null guard, no soft returns, no replaced C runtime functions. An unknown call
target or a bad memory access stops the program with a report.
"""
from pathlib import Path
import hashlib
import urllib.request

from config import NATIVE
from dispatch_loop import generate
import shards


# The D3D11 layer and the shader translator come from a newer upstream commit (MIT)
# than the rest of the runtime: it translates resinfo, depth outputs and indexable
# temporaries, and gives render-target views their own format, mip and slice.
NEWER = 'https://raw.githubusercontent.com/Zertrox123/x64-mac-recomp/2df977f0fc06de17ca60663c32b47708cdab1087/runtime/'
NEWER_SHA256 = {
    'dxbc_msl.c': '791c4d80c4b153d54f69933408083540d56314ebd797f3547e37a4cebe40881b',
    'dxbc_msl.h': '7099b5eab7ae7d19b057bb4ca3ae673411667c86719f3ba1af614296aacd86f0',
    'd3d11_metal.m': '8adf678264a15df7b100993e98f2a4bde6fb2a5575f85e4795cd632d3fe20a77',
}


def newer(name, cache):
    """The file's text, downloaded once and checked against its hash every time."""
    p = cache / name
    if not p.exists():
        cache.mkdir(parents=True, exist_ok=True)
        with urllib.request.urlopen(NEWER + name, timeout=60) as r:
            p.write_bytes(r.read())
    data = p.read_bytes()
    if hashlib.sha256(data).hexdigest() != NEWER_SHA256[name]:
        raise ValueError(f'{p} does not match its pinned hash')
    return data.decode()


def once(s, old, new):
    if s.count(old) != 1:
        raise ValueError(f'{s.count(old)} matches for: {old[:90]!r}')
    return s.replace(old, new)


def between(s, first, last, new):
    if s.count(first) != 1:
        raise ValueError(f'{s.count(first)} matches for: {first[:90]!r}')
    a = s.index(first)
    return s[:a] + new + s[s.index(last, a):]


def flags(header):
    """AND/OR/XOR/TEST and the shifts clear AF, as QEMU does. Upstream leaves it stale,
    which breaks the protector's pushfq arithmetic."""
    s = header.read_text()
    if 'clear AF' in s:
        return
    zf = '    c->zf = (r == 0);\n'
    for before, what in (
            ('    r &= mask;\n    c->cf = 0;\n    c->of = 0;\n',
             'logic ops clear AF (was left stale; breaks VMProtect pushfq folds)'),
            ('    if (cnt == 1) c->of = (uint8_t)(((r & sign) != 0) ^ c->cf);\n', 'shifts clear AF'),
            ('    if (cnt == 1) c->of = (uint8_t)((a & sign) != 0);\n', 'shifts clear AF'),
            ('    if (cnt == 1) c->of = 0;\n', 'shifts clear AF')):
        s = once(s, before + zf, f'{before}    c->af = 0; /* x86/QEMU: {what} */\n{zf}')
    header.write_text(s)


def dispatcher(runtime, out):
    generate(runtime, out)
    s = out.read_text()
    s = once(s, '#include "runtime64.h"\n', '#include "runtime64.h"\n#include "pc_native.h"\n')
    # One PEB for the process, with a real loader list (pc_win_loader.c).
    s = between(s, '        uint8_t *peb =', '        size_t tls_arr_len', '')
    s = once(s, '!teb || !peb || !pparams || !tls_arr', '!teb || !tls_arr')
    s = between(s, '        ta->peb =', '        ta->tls_arr =', '')
    s = between(s, '        uint64_t peb_va =', '        uint64_t stk_lo =', '')
    s = between(s, '        W64(teb_va + 0x60', '        c->gs_base = teb_va;',
                '        extern void pc_attach_thread(uintptr_t);\n        pc_attach_thread(teb_va);\n')
    # The span search is linear. Only the game's own code has spans.
    s = once(s, '        if (rt_try_ind_span(c, target)) return;',
             '        if (target < PC_DATA && rt_try_ind_span(c, target)) return;')
    # Remember the misses too: return sites are not in a span, and each one scanned all spans.
    s = once(s, '    if (!best) for (size_t i = 0; i < g_ind_span_count; i++) {',
             '    if (slot->key != target) for (size_t i = 0; i < g_ind_span_count; i++) {')
    s = once(s, '    if (!best) return 0;\n', '    slot->key = target;\n    slot->hit = best;\n    if (!best) return 0;\n')
    # The fallback may finish by returning to the C caller or by a tail transfer, as above.
    s = once(s, '            if (rt_dyn_exec64(c, target)) { target = c->rip; continue; }\n',
             '            if (rt_dyn_exec64(c, target)) {\n                if (!pending_cpu) return;\n'
             '                pending_cpu = NULL;\n                if (c->halted) return;\n'
             '                target = pending_target;\n                continue;\n            }\n')
    s = once(s, '        s->shim(c, s->userdata);\n',
             '        shim_run(c, s);\n')
    # Out of the way of plain calls: thread-local variables cost a function call each on macOS,
    # and the compiler fetches them at the top of the function they end up in.
    s = once(s, 'static void dispatch_one(CPU64 *c, uint64_t target) {\n',
             '__attribute__((noinline)) static void shim_run(CPU64 *c, const DispatchSlot *s) {\n'
             '    pc_ring_add(s->name, R64(c->rsp), c);\n    s->shim(c, s->userdata);\n    pc_ring_result(c->rax);\n}\n'
             'static void dispatch_one(CPU64 *c, uint64_t target) {\n')
    s = once(s, '\nstatic int rt_try_ind_span(', '\n__attribute__((noinline)) static int rt_try_ind_span(')
    # The callee may come back through an address other than the one pushed here.
    s = once(s, '    uint64_t ret = c->rax;\n\n    c->rcx = saved_rcx;', '''    while (!c->halted && c->rip != RT_RETURN_SENTINEL) {
        if (c->rsp >= saved_rsp) { fprintf(stderr, "[invoke] %llx left through %llx\\n", (unsigned long long)target, (unsigned long long)c->rip); abort(); }
        rt_call(c, c->rip);
    }
    uint64_t ret = c->rax;

    c->rcx = saved_rcx;''')
    s = between(s, '__attribute__((weak)) int rt_dyn_exec64(', '#ifndef ELF64_ARCH32', '')
    s = between(s, 'static void rt_crash_handler(int sig, siginfo_t *info, void *uctx) {', 'void rt_init(int argc',
                'static void rt_crash_handler(int sig, siginfo_t *info, void *uctx);\n\n')
    s = once(s, '    sigaction(SIGILL, &sa, NULL);\n',
             '    sigaction(SIGILL, &sa, NULL);\n    sigaction(SIGTRAP, &sa, NULL);\n    sigaction(SIGABRT, &sa, NULL);\n')
    # A tail transfer is noted in the CPU: thread-local variables cost a function call each on macOS.
    s = once(s, 'static _Thread_local CPU64 *pending_cpu;\nstatic _Thread_local uint64_t pending_target;\n',
             '#define pending_cpu (*(CPU64 **)&c->tail_set)\n#define pending_target (c->tail_to)\n'
             'void rt_finish(CPU64 *c) {\n    c->tail_set = 0;\n    if (!c->halted) rt_call(c, c->tail_to);\n}\n')
    s = once(s, 'static _Thread_local uint64_t visits;', 'static uint64_t visits;')
    # Lifted code calls lifted functions by name, except the places in native/pc_tables.h.
    s = once(s, '            int was_empty = (s->kind == SLOT_EMPTY);\n', '            int was_empty = (s->kind == SLOT_EMPTY);\n'
             '            if (s->kind == SLOT_LIFTED && lifted != s->lifted) {\n'
             '                size_t k = 0;\n                while (k < PC_PLACES && pc_lib->places[k] != addr) k++;\n'
             '                if (k == PC_PLACES) { fprintf(stderr, "[dispatch] %llx is replaced but called by name\\n", (unsigned long long)addr); }\n            }\n')
    out.write_text(s + '\n#include "pc_dispatch.inc"\n')


GETPROC = '''    Module *module=lookup_active(c->rcx);
    if (!module) { win32_set_last_error(6); c->rax=0; return; }
    c->rax=0;
    if (!module->host) c->rax=rt_lookup_export_in_module(c->rcx,sym);
    else {
        char q[512];
        void *ctx=NULL;
        snprintf(q,sizeof(q),"%s!%s",module->name,sym);
        RTShimFn fn=rt_find_shim(q,&ctx);
        if (!fn) fn=rt_find_shim(sym,&ctx);
        /* A caller that CALLs or JMPs the result lands on our shim, not on the
           DLL's raw bytes (mapped as data, not executable here). The protector's
           export resolution is by manual PE walk, not through this path. */
        if (fn) c->rax=rt_alloc_dynamic_thunk(sym,fn,ctx);
        if (!c->rax && (c->rax=pc_dll_export(module->name,sym))) fprintf(stderr,"[module] %s!%s is only a name\\n",module->name,sym);
    }
    if (!c->rax) {
        fprintf(stderr,"[module] %s has no %s\\n",module->name,sym);
        win32_set_last_error(127);
    }'''


IMAGE_ALIAS = '''static Module *image_module(uint64_t h) {
    if (!h) return modules;
    if (h - PC_IMAGE < PC_IMAGE_SIZE || h - PC_WINDOWS < PC_IMAGE_SIZE) return modules;
    return NULL;
}
'''


def loader():
    """pc_win_loader.c with the captured DLL bases instead of placeholder modules."""
    s = (NATIVE / 'pc_win_loader.c').read_text()
    s = once(s, 'static Module *by_handle(uint64_t h) {', IMAGE_ALIAS + 'static Module *by_handle(uint64_t h) {')
    s = once(s, '    void *descriptor=NULL;\n', '''    const PcDll *real=pc_dll_named(name);
    void *descriptor=NULL;
''')
    s = once(s, '    m->entry.base=(uintptr_t)descriptor;\n    m->entry.size=4096;\n',
             '    m->entry.base=real?real->base:(uintptr_t)descriptor;\n    m->entry.size=real?real->size:4096;\n')
    s = once(s, '    pin_import("kernelbase.dll");\n',
             '    pin_import("kernelbase.dll");\n    for (size_t i=0;pc_dll_at(i);i++) pin_import(pc_dll_at(i)->name);\n')
    s = once(s, '!create || !is_host_system_dll(name) ||', '!create || !(is_host_system_dll(name) || pc_dll_named(name)) ||')
    s = once(s, '    } else if (!c->rdx) m=modules;\n', '    } else if (image_module(c->rdx)) m=image_module(c->rdx);\n')
    s = between(s, '    if (c->rcx >= 0x7f0000000000ULL', '    if (wide) {\n        win32_w16_to_u8((const uint16_t *)s,buf,sizeof(buf));\n        s=buf;\n    }\n    pthread_mutex_lock', '')
    return s


def win32(runtime, out):
    s = (runtime / 'win32_64.c').read_text()
    # Quitting asks the window to close, as Alt+F4 does. The game does nothing about a bare WM_QUIT, so it could not be quit.
    s = once(s, 'msg_push(win32_primary_hwnd(), 0x0012 /* WM_QUIT */, 0, 0);', 'msg_push(win32_primary_hwnd(), 0x0010 /* WM_CLOSE */, 0, 0);\n            pc_ui_quitting();')
    s = between(s, 'static void w_GetModuleHandleA(', 'static void w_SearchPathW(',
                loader() + '\n')
    s = between(s, '    uint64_t host_hm = win32_host_hmodule();', '\n}', GETPROC)
    for api in 'AW':
        start = s.index(f'static void w_GetModuleFileName{api}(')
        pos = s.index('    format_win_module_path(c->rcx, path, sizeof(path));', start)
        s = s[:pos] + '''    Module *m=image_module(c->rcx);
    if (!m) m=lookup_active(c->rcx);
    if (!m) { win32_set_last_error(6); c->rax=0; return; }
    snprintf(path,sizeof(path),"%s",m->path);
''' + s[s.index('\n', pos):]
    # Upstream had one lock for all handles, and every signal woke every WaitForMultipleObjects.
    s = between(s, 'typedef struct {\n    WinHandleKind  kind;', '/* ---- CRITICAL_SECTION lock-free', (NATIVE / 'pc_wait.inc').read_text() + '\n')
    s = between(s, 'typedef struct { uint64_t fn; uint64_t param; WinHandleObj *ho; } WinThreadStart;', '/* TLS */\n',
                (NATIVE / 'pc_wait2.inc').read_text() + '\n')
    a = s.index('        pthread_mutex_lock(&g_wh_mu);\n        WinHandleObj *ho = wh_get(c->rcx);\n        if (ho && ho->kind == WH_FILE')
    s = s[:a] + s[s.index('    }\n    if (fd < 0) { c->rax = 0; return; }', a):]
    s = '#include <os/lock.h>\n#include <os/os_sync_wait_on_address.h>\n#include <pthread/qos.h>\n#include <stdatomic.h>\n' + s
    # Controller navigation asks to confine the pointer to a point. SDL's
    # relative mode recentres the Mac pointer and loses absolute menu motion.
    s = once(s, 'void win32_clip_cursor(int clipped, int locked) {\n', '''void win32_clip_cursor(int clipped, int locked) {
#if PC_GAME
    if (locked) clipped = locked = 0;
#endif
''')
    # The game's window is the player's to size (pc_frame.m).
    s = s.replace('SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "0")', 'SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "1")')
    s = once(s, '                       | (borderless ? SDL_WINDOW_BORDERLESS : 0);\n        win = ', '                       | SDL_WINDOW_RESIZABLE;\n        win = ')
    s = once(s, '    if (!win || req_w < 64 || req_h < 64 || req_w > 8192 || req_h > 8192) return;\n',
             '    if (!win || req_w < 64 || req_h < 64 || req_w > 8192 || req_h > 8192) return;\n#if PC_GAME\n    pc_frame_fit(win);\n    WinHwndObj *its = win32_find_hwnd_for_sdl(win);\n    int sw = 0, sh = 0;\n    win32_desktop_size(&sw, &sh);\n    pc_frame_covers(its && its->borderless && req_w >= sw && req_h >= sh);\n    return;\n#endif\n')
    s = once(s, '                win32_sync_drawable_size(h);\n            }\n',
             '''#if PC_GAME
                pc_frame_changed();
            } else if (ev.window.event == SDL_WINDOWEVENT_MOVED) {
                pc_frame_changed();
#else
                win32_sync_drawable_size(h);
#endif
            }
''')
    s = once(s, '''                *ox = (int)((int64_t)sx * tw / ww);
                *oy = (int)((int64_t)sy * th / wh);
                return;
''', '''#if PC_GAME
                *ox = sx; *oy = sy;
                pc_frame_point(w, tw, th, 1, ox, oy);
#else
                *ox = (int)((int64_t)sx * tw / ww);
                *oy = (int)((int64_t)sy * th / wh);
#endif
                return;
''')
    out.write_text('#include "pc_native.h"\n#include <wctype.h>\n' + keys(s))


KEYS = """\
    {SDL_SCANCODE_KP_MULTIPLY, 0x6A, 0x37, 0}, {SDL_SCANCODE_KP_MINUS, 0x6D, 0x4A, 0}, {SDL_SCANCODE_KP_PLUS, 0x6B, 0x4E, 0},
    {SDL_SCANCODE_KP_DIVIDE, 0x6F, 0x35, 1}, {SDL_SCANCODE_KP_PERIOD, 0x6E, 0x53, 0}, {SDL_SCANCODE_KP_0, 0x60, 0x52, 0},
    {SDL_SCANCODE_KP_1, 0x61, 0x4F, 0}, {SDL_SCANCODE_KP_2, 0x62, 0x50, 0}, {SDL_SCANCODE_KP_3, 0x63, 0x51, 0},
    {SDL_SCANCODE_KP_4, 0x64, 0x4B, 0}, {SDL_SCANCODE_KP_5, 0x65, 0x4C, 0}, {SDL_SCANCODE_KP_6, 0x66, 0x4D, 0},
    {SDL_SCANCODE_KP_7, 0x67, 0x47, 0}, {SDL_SCANCODE_KP_8, 0x68, 0x48, 0}, {SDL_SCANCODE_KP_9, 0x69, 0x49, 0},
    {SDL_SCANCODE_NUMLOCKCLEAR, 0x90, 0x45, 1}, {SDL_SCANCODE_SCROLLLOCK, 0x91, 0x46, 0}, {SDL_SCANCODE_PAUSE, 0x13, 0x45, 0},
    {SDL_SCANCODE_PRINTSCREEN, 0x2C, 0x37, 1}, {SDL_SCANCODE_NONUSBACKSLASH, 0xE2, 0x56, 0}, {SDL_SCANCODE_APPLICATION, 0x5D, 0x5D, 1},
    {SDL_SCANCODE_F13, 0x7C, 0x64, 0}, {SDL_SCANCODE_F14, 0x7D, 0x65, 0}, {SDL_SCANCODE_F15, 0x7E, 0x66, 0},
};
"""

# On Windows the layout decides what a letter key is called; the digits and the rest go by their place.
LAYOUT = """\
static int layout_vk(SDL_Keycode k, int vk) {
    if (vk < '0' || (vk > '9' && vk < 'A') || (vk > 'Z' && vk < 0xBA)) return vk;      /* not a letter or a sign */
    if (vk <= '9') return vk;
    if (k >= 'a' && k <= 'z') return k - 'a' + 'A';
    switch (k) {
        case ',': return 0xBC; case '-': return 0xBD; case '.': return 0xBE; case '+': return 0xBB;
        case 0xF6: case 0xF8: return 0xC0;                  /* o with dots or a stroke */
        case 0xE4: case 0xE6: return 0xDE;                  /* a with dots, ae */
        case 0xE5: return 0xDD; case 0xFC: return 0xBA;     /* a with a ring, u with dots */
    }
    return vk;
}
static uint32_t key_vk(size_t i) { return (uint32_t)layout_vk(SDL_GetKeyFromScancode(g_keymap[i].sdl), g_keymap[i].vk); }
static uint16_t key_sign(size_t i) {
    SDL_Keycode k = SDL_GetKeyFromScancode(g_keymap[i].sdl);
    return k > ' ' && k < 0x10000 ? (uint16_t)towupper((wint_t)k) : 0;
}
uint16_t win32_key_sign(uint32_t scan) {
    for (size_t i = 0; i < sizeof(g_keymap) / sizeof(g_keymap[0]); i++) if (g_keymap[i].vsc == scan && !g_keymap[i].ext) return key_sign(i);
    return 0;
}
"""


def keys(s):
    """The keyboard and mouse messages upstream left out."""
    s = once(s, '    {SDL_SCANCODE_RCTRL, 0x11, 0x1D, 1}, {SDL_SCANCODE_RALT, 0x12, 0x38, 1},\n};\n',
             '    {SDL_SCANCODE_RCTRL, 0x11, 0x1D, 1}, {SDL_SCANCODE_RALT, 0x12, 0x38, 1},\n' + KEYS)
    s = once(s, 'uint32_t win32_map_virtual_key(', LAYOUT + 'uint32_t win32_map_virtual_key(')
    s = once(s, 'if (g_keymap[i].vk == code) return g_keymap[i].vsc;', 'if (key_vk(i) == code) return g_keymap[i].vsc;')
    s = once(s, 'if (g_keymap[i].vsc == (code & 0xFF)) return g_keymap[i].vk;', 'if (g_keymap[i].vsc == (code & 0xFF)) return key_vk(i);')
    s = once(s, "|| code == ' ') return code;\n", "|| code == ' ') return code;\n        for (size_t i = 0; i < n; i++) if (code >= 0xBA && key_vk(i) == code) return key_sign(i);\n")
    s = once(s, '            *out_vk = g_keymap[i].vk; *out_vsc', '            *out_vk = layout_vk(ks.sym, g_keymap[i].vk); *out_vsc')
    s = once(s, '                uint32_t wm = dn ? 0x0100 : 0x0101;\n', """\
                /* with Alt but not Ctrl it is WM_SYSKEYDOWN; Alt itself ends as one only if nothing was pressed with it */
                static int alt_used;
                int alt = (ev.key.keysym.mod & KMOD_ALT) && !(ev.key.keysym.mod & KMOD_CTRL);
                if (dn && vk != 0x12) alt_used = 1;
                if (dn && vk == 0x12 && !ev.key.repeat) alt_used = 0;
                int sys = vk == 0x12 ? (dn ? !(ev.key.keysym.mod & KMOD_CTRL) : !alt_used) : alt || vk == 0x79;
                uint32_t wm = (dn ? 0x0100 : 0x0101) + (sys ? 4 : 0);
""")
    s = once(s, '                            | (dn ? 0ULL : (3ULL << 30));\n',
             '                            | (alt ? (1ULL << 29) : 0ULL)\n                            | (dn ? (ev.key.repeat ? 1ULL << 30 : 0ULL) : (3ULL << 30));\n')
    s = once(s, '                msg_push(h, wm, (uint64_t)vk, lp);\n', """\
                msg_push(h, wm, (uint64_t)vk, lp);
                /* SDL's text has no control characters; TranslateMessage makes these */
                int ctrl = (ev.key.keysym.mod & KMOD_CTRL) != 0, ch = 0;
                if (dn && !alt) {
                    if (vk == 0x08) ch = ctrl ? 0x7F : 0x08;
                    else if (vk == 0x09 && !ctrl) ch = 0x09;
                    else if (vk == 0x0D) ch = ctrl ? 0x0A : 0x0D;
                    else if (vk == 0x1B) ch = 0x1B;
                    else if (ctrl && vk >= 'A' && vk <= 'Z') ch = vk - 'A' + 1;
                }
                if (ch) msg_push(h, 0x0102 /* WM_CHAR */, (uint64_t)ch, lp);
""")
    s = once(s, '            msg_push(h, 0x0102 /* WM_CHAR */, (uint8_t)ev.text.text[0], 1ULL);\n', """\
            uint16_t text[SDL_TEXTINPUTEVENT_TEXT_SIZE + 1] = {0};
            win32_u8_to_w16(ev.text.text, text, SDL_TEXTINPUTEVENT_TEXT_SIZE);
            for (int i = 0; text[i]; i++) msg_push(h, 0x0102 /* WM_CHAR */, text[i], 1ULL);
""")
    s = once(s, '                msg_push(h, wm, mouse_mk_flags(), lp);\n            }\n        } else if (ev.type == SDL_MOUSEWHEEL)', """\
                msg_push(h, wm, mouse_mk_flags(), lp);
            } else if (ev.button.button == SDL_BUTTON_X1 || ev.button.button == SDL_BUTTON_X2)
                msg_push(h, dn ? 0x020B : 0x020C /* WM_XBUTTON */, mouse_mk_flags() | (ev.button.button == SDL_BUTTON_X1 ? 1ULL : 2ULL) << 16, lp);
        } else if (ev.type == SDL_MOUSEWHEEL)""")
    return once(s, '            if (hdelta)\n                msg_push(h, 0x024F', """\
            if (hdelta) msg_push(h, 0x020E /* WM_MOUSEHWHEEL */, ((uint64_t)(uint16_t)hdelta << 16) | mouse_mk_flags(), ((uint64_t)(uint16_t)g_mouse_y << 16) | (uint16_t)g_mouse_x);
            if (hdelta)
                msg_push(h, 0x024F""")


def crt(runtime, out):
    s = (runtime / 'win32_crt_extra.c').read_text()
    s = once(s, '        if (w) SDL_WarpMouseInWindow(w, cx, cy);\n', '''        int gw = 0, gh = 0;
        win32_get_hwnd_size(win32_primary_hwnd(), &gw, &gh);
#if PC_GAME
        void pc_frame_point(SDL_Window *, int, int, int, int *, int *);
        if (w) pc_frame_point(w, gw, gh, 0, &cx, &cy);
#endif
        if (w) SDL_WarpMouseInWindow(w, cx, cy);
''')
    for api in 'AW':
        s = between(s, f'static void w_GetModuleHandleEx{api}(', '\n}',
                    f'''static void w_GetModuleHandleEx{api}(CPU64 *c, void *ud) {{
    extern void pc_handle_ex(CPU64 *,int);
    (void)ud;
    pc_handle_ex(c,{int(api == 'W')});''')
    out.write_text(s + '\nuint16_t *pc_command_line(void) { build_cmdlines(); return g_cmdline_w; }\n')


FRAME_PROBE = """
/* PC_FRAMES=1: frame and draw counts every three seconds. PC_FRAMES=2 also waits for
   the GPU each frame (which can hide timing bugs) to log the brightness of each presented back buffer when it changes, and
   save the first 40 changed frames and every 150th frame at quarter size as
   frame-NNNNN.ppm in the run folder, including later static menus. */
int pc_shot_wanted(uint32_t w, uint32_t h);          /* pc_drive.m */
void pc_shot_save(uint8_t *px, uint32_t w, uint32_t h, int bgra);
static void pc_frame_probe(DXGISwapChainObj *sc, uint32_t frame) {
    static int on = -1, saved;
    static uint64_t last, beat;
    if (on < 0) on = getenv("PC_FRAMES") ? atoi(getenv("PC_FRAMES")) : 0;
    D3D11Texture2DObj *bb = sc->backbuffer;
    if (!bb->mtl_tex) return;
    int shot = pc_shot_wanted(bb->width, bb->height);
    if (!on && !shot) return;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (on && now - beat > 3000000000ULL) {
        beat = now;
        fprintf(stderr, "[frame] beat: frame %u, draws %u, clears %u, sc %p bb %p %ux%u\\n", frame, g_dbg_draws, g_dbg_clears, (void *)sc, (void *)bb, bb->width, bb->height);
    }
    if (on < 2 && !shot) return;
    if (sc->dev && sc->dev->imm_ctx) ctx_flush_gpu(sc->dev->imm_ctx, 1);
    uint32_t w = bb->width, h = bb->height;
    uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4);
    if (!px) return;
    [bb->mtl_tex getBytes:px bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
    if (shot) pc_shot_save(px, w, h, bb->mtl_fmt == MTLPixelFormatBGRA8Unorm || bb->mtl_fmt == MTLPixelFormatBGRA8Unorm_sRGB);
    if (on < 2) { free(px); return; }
    uint64_t sum = 0, hash = 1469598103934665603ULL, n = 0, lit = 0;
    for (uint32_t y = 0; y < h; y += 4) for (uint32_t x = 0; x < w; x += 4, n++) {
        const uint8_t *p = px + ((size_t)y * w + x) * 4;
        uint32_t v = p[0] + p[1] + p[2];
        sum += v; lit += v > 24; hash = (hash ^ (v | p[0] << 16)) * 1099511628211ULL;
    }
    if (hash != last || frame % 150 == 0) {
        last = hash;
        fprintf(stderr, "[frame] %u mean %.2f lit %.1f%% draws %u\\n", frame, sum / 3.0 / n, 100.0 * lit / n, g_dbg_draws);
        if (saved < 40 || frame % 150 == 0) {
            char name[32];
            snprintf(name, sizeof name, "frame-%05u.ppm", frame);
            FILE *f = fopen(name, "wb");
            int bgra = bb->mtl_fmt == MTLPixelFormatBGRA8Unorm || bb->mtl_fmt == MTLPixelFormatBGRA8Unorm_sRGB;
            if (f) {
                saved++;
                fprintf(f, "P6\\n%u %u\\n255\\n", (w + 3) / 4, (h + 3) / 4);
                for (uint32_t y = 0; y < h; y += 4) for (uint32_t x = 0; x < w; x += 4) {
                    const uint8_t *p = px + ((size_t)y * w + x) * 4;
                    uint8_t rgb[3] = { p[bgra ? 2 : 0], p[1], p[bgra ? 0 : 2] };
                    fwrite(rgb, 1, 3, f);
                }
                fclose(f);
            }
        }
    }
    free(px);
}

"""


def interpolation(s):
    """Upstream blends every pixel shader input, whatever the shader asks for. The game passes
    each object's index into the material buffer in one, so all objects got entry 0's colours."""
    s = once(s, '        for (size_t q = 2; q < ntoks; ) { /* dcl_output of a depth register */\n',
             '        static const char *const MODE[8] = {"", ", flat", "", ", centroid_perspective", ", center_no_perspective",\n'
             '                                            ", centroid_no_perspective", ", sample_perspective", ", sample_no_perspective"};\n'
             '        uint8_t in_mode[32] = {0};\n'
             '        for (size_t q = 2; q < ntoks; ) { /* dcl_input_ps, dcl_output of a depth register */\n')
    s = once(s, '            if (qop >= 101 && qop <= 103 && qlen >= 2) {\n',
             '            if (qop == 98 && qlen >= 3) in_mode[toks[q + 2] & 31U] = (toks[q] >> 11) & 7U;\n'
             '            if (qop >= 101 && qop <= 103 && qlen >= 2) {\n')
    return once(s, 'sb_appendf(&sb, "    float4 v%u [[user(%s)]];\\n", r, sattr);\n                }\n            }\n            sb_appendf(&sb, "};\\n\\n");\n        }\n        if (ps_rt_count',
                'sb_appendf(&sb, "    float4 v%u [[user(%s)%s]];\\n", r, sattr, MODE[in_mode[r]]);\n                }\n            }\n            sb_appendf(&sb, "};\\n\\n");\n        }\n        if (ps_rt_count')


FRAME_CONSTANTS = r"""/* Every draw's constant buffers, and the small buffers its vertex shader reads. */
static void pc_cap_constants(D3D11ContextObj *ctx) {
    char path[1200];
    for (int i = 0; i < 60; i++) {
        D3D11BufferObj *b = i < 14 ? ctx->vs_cbs[i] : i < 28 ? ctx->ps_cbs[i - 14] : (ctx->vs_srvs[i - 28] ? ctx->vs_srvs[i - 28]->buf : NULL);
        if (!b || !b->mtl_buf || b->byte_width > 65536) continue;
        snprintf(path, sizeof(path), "%s/op%04d_%s%d.bin", g_cap_dir, g_cap_op, i < 14 ? "vc" : i < 28 ? "pc" : "vb", i < 14 ? i : i < 28 ? i - 14 : i - 28);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite([b->mtl_buf contents], 1, b->byte_width, f); fclose(f); }
    }
}
"""


THREE_FLOATS = r"""/* Metal has no three-component buffer format. The game keeps particle positions in one, so
   widen those to four components. The copy is made again when the contents have changed: draws
   already given to the GPU keep the old one. */
static id<MTLTexture> srv_get_texbuf(D3D11DeviceObj *dev, D3D11SRVObj *srv) {
    if (!dev || !srv || !srv->buf || !srv->buf->mtl_buf || !srv->buf_dxgi_fmt) return nil;
    uint32_t fmt = srv->buf_dxgi_fmt;
    if (fmt < 5 || fmt > 8) {
        id<MTLTexture> t = srv_get_texbuf_direct(dev, srv);
        static uint8_t told[256];
        if (!t && fmt < 256 && !told[fmt]) {
            told[fmt] = 1;
            fprintf(stderr, "[d3d11_metal] a buffer of format %u (first element %u) could not be bound\n", fmt, srv->buf_first_elem);
        }
        return t;
    }
    uint32_t slot = srv->buf->ring_idx & 3U;
    size_t off = (size_t)srv->buf_first_elem * 12, len = srv->buf->byte_width;
    if (off + 12 > len) return nil;
    size_t n = (len - off) / 12;
    if (srv->buf_num_elems && srv->buf_num_elems < n) n = srv->buf_num_elems;
    const uint32_t *in = (const uint32_t *)((const uint8_t *)[srv->buf->mtl_buf contents] + off);
    id<MTLTexture> old = srv->tbuf_cache[slot];
    if (old && old.width == n) {
        const uint32_t *was = (const uint32_t *)[old.buffer contents];
        size_t i = 0;
        while (i < n && was[i * 4] == in[i * 3] && was[i * 4 + 1] == in[i * 3 + 1] && was[i * 4 + 2] == in[i * 3 + 2]) i++;
        if (i == n) return old;
    }
    id<MTLBuffer> wide = [dev->mtl_dev newBufferWithLength:(n * 16 + 255) & ~(size_t)255 options:MTLResourceStorageModeShared];
    if (!wide) return nil;
    uint32_t *to = (uint32_t *)[wide contents];
    for (size_t i = 0; i < n; i++) {
        memcpy(to + i * 4, in + i * 3, 12);
        to[i * 4 + 3] = fmt < 7 ? 0x3F800000U : 1U;
    }
    MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
    td.textureType = MTLTextureTypeTextureBuffer;
    td.pixelFormat = fmt < 7 ? MTLPixelFormatRGBA32Float : fmt == 7 ? MTLPixelFormatRGBA32Uint : MTLPixelFormatRGBA32Sint;
    td.width = n;
    td.resourceOptions = wide.resourceOptions;
    td.usage = MTLTextureUsageShaderRead;
    srv->tbuf_cache[slot] = [wide newTextureWithDescriptor:td offset:0 bytesPerRow:(n * 16 + 255) & ~(size_t)255];
    srv->tbuf_src[slot] = nil;
    return srv->tbuf_cache[slot];
}

"""


# Upstream waited for the GPU on every fourth discard of a buffer, in the middle of a frame.
RENAME = r"""/* A discarded buffer gets storage the GPU has finished with, or new storage. Never waits. */
static void buf_rename(D3D11ContextObj *ctx, D3D11BufferObj *b) {
    if (!b->ring[0]) b->ring[0] = b->mtl_buf;
    uint32_t i = b->ring_idx, n = (i + 1U) & 3U;
    b->ring_cb[i] = ctx->pending_cb ? ctx->pending_cb : ctx->last_cb;
    if (!b->ring[n] || (b->ring_cb[n] && b->ring_cb[n].status < MTLCommandBufferStatusCompleted)) {
        uint32_t a = (b->bind_flags & 0x88U) ? 255U : 63U;
        id<MTLBuffer> fresh = [ctx->dev->mtl_dev newBufferWithLength:(b->byte_width + a) & ~a options:MTLResourceStorageModeShared];
        if (!fresh) { ctx_flush_gpu(ctx, 1); return; }
        b->ring[n] = fresh;
    }
    b->ring_cb[n] = nil;
    b->put_cb = b->got_cb = nil;
    b->ring_idx = n;
    b->mtl_buf = b->ring[n];
}
static int cb_busy(id<MTLCommandBuffer> cb) { return cb && cb.status < MTLCommandBufferStatusCompleted; }
static void buf_update(D3D11ContextObj *ctx, D3D11BufferObj *b, int part) {
    if ((b->bind_flags & 0x80U) || cb_busy(b->put_cb)) { ctx_flush_gpu(ctx, 1); return; }   /* the GPU may have written it */
    id<MTLBuffer> was = b->mtl_buf;
    buf_rename(ctx, b);
    if (part && b->mtl_buf != was) memcpy([b->mtl_buf contents], [was contents], b->byte_width);
}
/* From one buffer to another. Upstream waited for the GPU to finish everything first, which the game's one copy a frame
   made half of the frame. What only the program has written is copied at once, into new storage; the rest by the GPU, in
   its turn. */
static void buf_copy(D3D11ContextObj *ctx, D3D11BufferObj *db, uint32_t to, D3D11BufferObj *sb, uint32_t from, uint32_t n) {
    int whole = to == 0 && n == db->byte_width, small = db->bind_flags == 4U && db->byte_width <= 4096;     /* small: given to each draw by value */
    int by_gpu = (sb->bind_flags & 0x80U) || cb_busy(sb->put_cb);
    if (!by_gpu && sb != db && (small || (!(db->bind_flags & 0x80U) && !cb_busy(db->put_cb) && (whole || db->byte_width <= 65536 || db->cpu_reads)))) {
        if (!small) buf_update(ctx, db, !whole);
    } else if (sb != db && !small && !db->cpu_reads && !((to | from) & 3U) && (!(n & 3U) || to + n == db->byte_width)) {
        @autoreleasepool {
            ctx_end_pass(ctx);
            id<MTLCommandBuffer> cb = ctx_ensure_cb(ctx);
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            [blit copyFromBuffer:sb->mtl_buf sourceOffset:from toBuffer:db->mtl_buf destinationOffset:to size:(n + 3U) & ~3U];
            [blit endEncoding];
            db->put_cb = sb->got_cb = cb;
        }
        return;
    } else ctx_flush_gpu(ctx, 1);
    memmove((uint8_t *)[db->mtl_buf contents] + to, (const uint8_t *)[sb->mtl_buf contents] + from, n);
}

"""

# What made a frame late. One line for each frame over PC_SLOW ms (off by default).
SLOW_FRAME = r"""static double g_slow_ms = -1;
static uint64_t g_t_wait, g_t_drawable, g_t_compile, g_t_pipeline, g_gpu_ns;
static uint32_t g_n_wait, g_n_compile, g_n_pipeline, g_n_cb, g_n_early;
extern void pc_priority_self(int);
static uint64_t slow_now(void) { return g_slow_ms > 0 ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0; }
static void slow_watch(id<MTLCommandBuffer> cb) {
    if (g_slow_ms <= 0) return;
    g_n_cb++;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> b) {
        static double end;          /* the GPU starts on a frame before it is done with the last; they complete in order */
        double from = b.GPUStartTime > end ? b.GPUStartTime : end;
        if (b.GPUEndTime > from) __atomic_fetch_add(&g_gpu_ns, (uint64_t)((b.GPUEndTime - from) * 1e9), __ATOMIC_RELAXED);
        end = b.GPUEndTime;
    }];
}
static uint64_t g_test_gpu, g_test_n, g_test_at;
void pc_gfx_fps(const char *what) {
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (g_test_n && *what != '-') fprintf(stderr, "[fps] %s: %.1f fps, gpu busy %.2f ms a frame\n", what, g_test_n * 1e9 / (now - g_test_at), g_test_gpu / 1e6 / g_test_n);
    g_test_gpu = g_test_n = 0; g_test_at = now;
}
static void slow_frame(uint32_t interval) {
    static uint64_t last, n, late, start, gpu_all;
    if (g_slow_ms < 0) g_slow_ms = getenv("PC_SLOW") ? atof(getenv("PC_SLOW")) : 0;
    if (g_slow_ms <= 0) return;
    uint64_t now = slow_now();
    double ms = last ? (now - last) / 1e6 : 0;
    last = now;
    if (!start) start = now;
    n++;
    uint64_t gpu = __atomic_exchange_n(&g_gpu_ns, 0, __ATOMIC_RELAXED);
    gpu_all += gpu;
    g_test_gpu += gpu; g_test_n++;
    if (ms > g_slow_ms) {
        late++;
        fprintf(stderr, "[slow] frame %llu: %.1f ms, gpu %.1f in %u, gpu wait %.1f x%u, drawable %.1f, compile %.1f x%u, pipeline %.1f x%u, interval %u\n",
                (unsigned long long)n, ms, gpu / 1e6, g_n_cb, g_t_wait / 1e6, g_n_wait, g_t_drawable / 1e6, g_t_compile / 1e6, g_n_compile, g_t_pipeline / 1e6, g_n_pipeline, interval);
    }
    if (now - start > 10000000000ULL) {
        fprintf(stderr, "[slow] %.1f fps, gpu %.2f ms a frame, %llu of %llu frames over %.0f ms, %u shaders made early\n", n * 1e9 / (now - start), gpu_all / 1e6 / n, (unsigned long long)late, (unsigned long long)n, g_slow_ms, __atomic_load_n(&g_n_early, __ATOMIC_RELAXED));
        start = now; n = late = gpu_all = 0;
    }
    g_t_wait = g_t_drawable = g_t_compile = g_t_pipeline = 0;
    g_n_wait = g_n_compile = g_n_pipeline = g_n_cb = 0;
}
"""


# A shader new to this Mac takes up to 0.1 s to compile, so start when the game creates it, not when it
# first draws with it. Shader objects are never freed.
EARLY_SHADERS = r"""static pthread_mutex_t g_shader_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_shader_done = PTHREAD_COND_INITIALIZER;
static void shader_compile(D3D11DeviceObj *dev, D3D11ShaderObj *sh);
static int shader_ready(D3D11DeviceObj *dev, D3D11ShaderObj *sh, int wait) {   /* compiled: 0 no, 1 in work, 2 yes */
    int mine = 0;
    pthread_mutex_lock(&g_shader_lock);
    if (sh->compiled == 0) {
        sh->compiled = mine = 1;
        pthread_mutex_unlock(&g_shader_lock);
        shader_compile(dev, sh);
        pthread_mutex_lock(&g_shader_lock);
        __atomic_store_n(&sh->compiled, 2, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&g_shader_done);
    }
    while (wait && sh->compiled != 2) pthread_cond_wait(&g_shader_done, &g_shader_lock);
    pthread_mutex_unlock(&g_shader_lock);
    return mine;
}
static void ensure_shader_compiled(D3D11DeviceObj *dev, D3D11ShaderObj *sh) {
    if (!dev || !sh || __atomic_load_n(&sh->compiled, __ATOMIC_ACQUIRE) == 2) return;
    uint64_t t = slow_now();
    shader_ready(dev, sh, 1);
    if (t) { g_t_compile += slow_now() - t; g_n_compile++; }
}
static void shader_compile_early(D3D11DeviceObj *dev, D3D11ShaderObj *sh) {
    static NSOperationQueue *queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        queue = [[NSOperationQueue alloc] init];
        queue.maxConcurrentOperationCount = 2;
        queue.qualityOfService = NSQualityOfServiceUserInitiated;
    });
    [queue addOperationWithBlock:^{
        if (shader_ready(dev, sh, 0)) __atomic_fetch_add(&g_n_early, 1, __ATOMIC_RELAXED);
    }];
}
"""


TEXTURES = """
/* For pc_draw.m, which draws in memory. */
void pc_texture_info(uint64_t va, int *w, int *h, int *fmt) {
    D3D11Texture2DObj *t = (D3D11Texture2DObj *)(uintptr_t)va;
    if (!t || !t->mtl_tex) return;
    *w = (int)t->width; *h = (int)t->height; *fmt = (int)t->dxgi_fmt;
}
"""


# Says once what is still not done as on Windows, so that a log tells whether the game asks for it.
GAP = r"""int pc_modes(int (*to)[3], int max);
void pc_frame_full(int on);
void pc_frame_pace(unsigned interval);
id<MTLRenderPipelineState> pc_pipes_make(id<MTLDevice> device, MTLRenderPipelineDescriptor *d, const void *vertex, int layered, const void *pixel, NSError **error);
void pc_pipes_shader(id<MTLDevice> device, const void *dxbc, id<MTLFunction> f, id<MTLFunction> layered);
void pc_pipes_samples(id<MTLDevice> device, int n);
void pc_pipes_count(int *early, int *used, int *late);
#define GAP(...) do { static int told; if (!__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED)) fprintf(stderr, "[gap] " __VA_ARGS__); } while (0)
"""


# A clear waits for the next pass and becomes its first step; a pass of its own would write the whole target to memory and the
# next one read it back. Whatever does not fit exactly is still cleared by itself, before any other command.
LATE = """/* What the game averaged each target with several samples into, the last time. The pass gets it as a place to put the
 * average, and does so at its end if the game then asks for it. */
static Average g_avg_enc[8];        /* of the running pass, by target */
static unsigned g_avg_n, g_avg_may, g_avg_do;
static int avg_read(D3D11ContextObj *ctx, id<MTLTexture> to) {      /* the draw reads the last average */
    for (int i = 0; to && i < 32; i++) {
        if (ctx->ps_srvs[i] && ctx->ps_srvs[i]->tex && ctx->ps_srvs[i]->tex->mtl_tex == to) return 1;
        if (ctx->vs_srvs[i] && ctx->vs_srvs[i]->tex && ctx->vs_srvs[i]->tex->mtl_tex == to) return 1;
    }
    return 0;
}
static void avg_offer(D3D11ContextObj *ctx, MTLRenderPassDescriptor *rpd, int i, id<MTLTexture> t) {
    for (int j = 0; j < 4; j++) if (g_avg[j].from == t && !avg_read(ctx, g_avg[j].to)) {
        MTLRenderPassColorAttachmentDescriptor *a = rpd.colorAttachments[i];
        a.resolveTexture = g_avg[j].to; a.resolveSlice = g_avg[j].slice; a.resolveLevel = g_avg[j].level;
        a.storeAction = MTLStoreActionUnknown;
        g_avg_enc[i] = g_avg[j];
        g_avg_may |= 1U << i;
        return;
    }
}
static int avg_ask(int running, Average r) {        /* 1: the running pass does it */
    for (int i = 0; running && i < 8; i++)
        if (g_avg_may >> i & 1 && g_avg_enc[i].from == r.from && g_avg_enc[i].to == r.to && g_avg_enc[i].slice == r.slice && g_avg_enc[i].level == r.level) {
            g_avg_do |= 1U << i;
            return 1;
        }
    int j = 0;
    while (j < 4 && g_avg[j].from != r.from) j++;
    g_avg[j < 4 ? j : (int)(g_avg_n++ & 3)] = r;
    return 0;
}
static void avg_end(id<MTLRenderCommandEncoder> enc) {
    for (int i = 0; i < 8; i++) if (g_avg_may >> i & 1) {
        [enc setColorStoreAction:g_avg_do >> i & 1 ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionStore atIndex:(NSUInteger)i];
        g_avg_enc[i] = (Average){0};
    }
    g_avg_may = g_avg_do = 0;
}
typedef struct { id<MTLTexture> t; NSUInteger plane, layers; int what; MTLClearColor color; double depth; uint32_t stencil; } LateClear;
static LateClear g_late[10];
static int g_late_n;
static void late_flush(D3D11ContextObj *ctx) {
    int n = g_late_n;
    if (!n) return;
    g_late_n = 0;
    if (!ctx->pending_cb) ctx->pending_cb = [ctx->dev->mtl_queue commandBuffer];
    for (int i = 0; i < n; i++) @autoreleasepool {
        LateClear *l = &g_late[i];
        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        rpd.renderTargetArrayLength = l->layers;
        MTLRenderPassAttachmentDescriptor *a = rpd.colorAttachments[0];
        if (l->what == 0) rpd.colorAttachments[0].clearColor = l->color;
        else if (l->what == 1) { rpd.depthAttachment.clearDepth = l->depth; a = rpd.depthAttachment; }
        else { rpd.stencilAttachment.clearStencil = l->stencil; a = rpd.stencilAttachment; }
        a.texture = l->t; a.depthPlane = l->plane;
        a.loadAction = MTLLoadActionClear; a.storeAction = MTLStoreActionStore;
        [[ctx->pending_cb renderCommandEncoderWithDescriptor:rpd] endEncoding];
        l->t = nil;
    }
}
static int late_find(id<MTLTexture> t, NSUInteger plane, NSUInteger layers, int what) {
    for (int i = 0; i < g_late_n; i++) if (g_late[i].t == t && g_late[i].plane == plane && g_late[i].layers == layers && g_late[i].what == what) return i;
    return -1;
}
static void late_add(D3D11ContextObj *ctx, LateClear l) {
    int i = late_find(l.t, l.plane, l.layers, l.what);
    if (i < 0) { if (g_late_n == 10) late_flush(ctx); i = g_late_n++; }
    g_late[i] = l;
}
static int late_take(id<MTLTexture> t, NSUInteger plane, NSUInteger layers, int what, LateClear *out) {
    int i = late_find(t, plane, layers, what);
    if (i < 0) return 0;
    *out = g_late[i];
    g_late_n--;
    for (; i < g_late_n; i++) g_late[i] = g_late[i + 1];
    g_late[g_late_n].t = nil;
    return 1;
}
"""


def passes(s):
    """Less for the GPU to read and write: clears and averages of samples inside the passes, and targets that it can keep compressed."""
    s = once(s, 'static id<MTLCommandBuffer> ctx_ensure_cb(D3D11ContextObj *ctx) {\n', 'static id<MTLCommandBuffer> ctx_ensure_cb(D3D11ContextObj *ctx) {\n')
    s = once(s, 'static void ctx_end_pass(D3D11ContextObj *ctx) {\n', LATE + 'static void ctx_end_pass(D3D11ContextObj *ctx) {\n')
    s = once(s, '    [ctx->active_enc endEncoding];\n', '    avg_end(ctx->active_enc);\n    [ctx->active_enc endEncoding];\n')
    s = once(s, '        uint32_t h = dh < sh ? dh : sh;\n        @autoreleasepool {\n            ctx_end_pass(ctx);\n', '''\
        uint32_t h = dh < sh ? dh : sh;
        @autoreleasepool {
            MTLPixelFormat as = dxgi_compat_view_fmt(st->mtl_fmt, (uint32_t)win64_arg_i(c, 5));
            if (st->mtl_tex.sampleCount > 1 && dt->mtl_tex.sampleCount == 1 && dt->mtl_fmt == st->mtl_fmt && !mtl_is_depth_fmt(st->mtl_fmt) &&
                (as == MTLPixelFormatInvalid || as == st->mtl_fmt) && !ssl && avg_ask(ctx->active_enc != nil, (Average){st->mtl_tex, dt->mtl_tex, dsl, dmip})) {
                if (dmip < 32) dt->populated_mips |= (1U << dmip);
                d3d11_unlock();
                return;
            }
            ctx_end_pass(ctx);
''')
    s = once(s, '        if (same_pass) {\n', '        if (g_avg_do) same_pass = 0;\n        for (int i = 0; same_pass && i < 8; i++) if (g_avg_may >> i & 1 && avg_read(ctx, g_avg_enc[i].to)) same_pass = 0;\n        if (same_pass) {\n')
    s = once(s, '        ctx->pending_cb = [ctx->dev->mtl_queue commandBuffer];\n    }\n    return ctx->pending_cb;\n',
             '        ctx->pending_cb = [ctx->dev->mtl_queue commandBuffer];\n    }\n    late_flush(ctx);\n    return ctx->pending_cb;\n')
    s = once(s, '    if (!ctx) return;\n    ctx_end_pass(ctx);\n    if (ctx->pending_cb) {\n', '    if (!ctx) return;\n    ctx_end_pass(ctx);\n    late_flush(ctx);\n    if (ctx->pending_cb) {\n')
    s = once(s, '    if (ctx->pending_cb || ctx->last_cb) ctx_flush_gpu(ctx, 1);\n', '    ctx_flush_gpu(ctx, 1);\n')
    s = once(s, '                    if (sc->dev && sc->dev->imm_ctx) ctx_end_pass(sc->dev->imm_ctx);\n',
             '                    if (sc->dev && sc->dev->imm_ctx) { ctx_end_pass(sc->dev->imm_ctx); late_flush(sc->dev->imm_ctx); }\n')
    first = '        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];\n        rpd.colorAttachments[0].texture = rtv_mtl_tex(rtv);\n'
    s = between(s, first, '    }\n    d3d11_unlock();\n', """\
        late_add(ctx, (LateClear){.t = rtv_mtl_tex(rtv), .plane = rtv->one_plane ? rtv->first_slice : 0, .layers = rtv_layers(rtv),
                                  .color = MTLClearColorMake(rgba[0], rgba[1], rgba[2], rgba[3])});
""")
    first = '        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];\n        if (flags & 1) {\n'
    s = between(s, first, '    }\n    d3d11_unlock();\n', """\
        LateClear l = {.t = dt_tex, .layers = tex_layers(dt_tex), .what = 1, .depth = depth, .stencil = stencil};
        if (flags & 1) late_add(ctx, l);
        l.what = 2;
        if ((flags & 2) && dsv->tex->mtl_fmt == MTLPixelFormatDepth32Float_Stencil8) late_add(ctx, l);
""")
    s = once(s, """                rpd.colorAttachments[i].loadAction = MTLLoadActionLoad;
                rpd.colorAttachments[i].storeAction = MTLStoreActionStore;
            }
            rpd.renderTargetArrayLength = layers;
""", """                rpd.colorAttachments[i].loadAction = MTLLoadActionLoad;
                rpd.colorAttachments[i].storeAction = MTLStoreActionStore;
            }
            rpd.renderTargetArrayLength = layers;
            if (g_late_n) {         /* a pass covers what all its targets have in common */
                NSUInteger w = 0, h = 0;
                int fits = 1;
                for (int i = 0; i <= nrt; i++) {
                    id<MTLTexture> t = i < nrt ? (rts[i] ? rtv_mtl_tex(ctx->rtvs[i]) : nil) : dt ? dsv_mtl_tex(ctx->dsv) : nil;
                    if (!t) continue;
                    if (w && (t.width != w || t.height != h)) fits = 0;
                    w = t.width; h = t.height;
                }
                for (int i = 0; i < 32; i++) {
                    D3D11Texture2DObj *st = (ctx->ps_srvs[i] && ctx->ps_srvs[i]->tex) ? ctx->ps_srvs[i]->tex : NULL;
                    if (!st) continue;
                    for (int j = 0; j < nrt; j++) if (st == rts[j]) fits = 0;
                    if (st == dt) fits = 0;
                }
                if (!fits) late_flush(ctx);
            }
            for (int i = 0; i < nrt; i++)
                if (rts[i] && rts[i]->mtl_tex.sampleCount > 1 && rpd.colorAttachments[i].texture.pixelFormat == rts[i]->mtl_fmt && !ctx->rtvs[i]->first_slice) avg_offer(ctx, rpd, i, rts[i]->mtl_tex);
            LateClear late;
            for (int i = 0; i < nrt; i++)
                if (rts[i] && late_take(rtv_mtl_tex(ctx->rtvs[i]), ctx->rtvs[i]->one_plane ? ctx->rtvs[i]->first_slice : 0, layers, 0, &late)) {
                    rpd.colorAttachments[i].loadAction = MTLLoadActionClear;
                    rpd.colorAttachments[i].clearColor = late.color;
                }
""")
    s = once(s, """                rpd.depthAttachment.loadAction = MTLLoadActionLoad;
""", """                rpd.depthAttachment.loadAction = MTLLoadActionLoad;
                if (late_take(dt_tex, 0, layers, 1, &late)) {
                    rpd.depthAttachment.loadAction = MTLLoadActionClear;
                    rpd.depthAttachment.clearDepth = late.depth;
                }
""")
    s = once(s, """                    rpd.stencilAttachment.loadAction = MTLLoadActionLoad;
""", """                    rpd.stencilAttachment.loadAction = MTLLoadActionLoad;
                    if (late_take(dt_tex, 0, layers, 2, &late)) {
                        rpd.stencilAttachment.loadAction = MTLLoadActionClear;
                        rpd.stencilAttachment.clearStencil = late.stencil;
                    }
""")
    s = once(s, '                layer.displaySyncEnabled = ((uint32_t)c->rdx != 0) ? YES : NO;\n', '                layer.displaySyncEnabled = c->rdx && !pc_gfx_free;\n')
    s = once(s, '                pc_frame_pace((uint32_t)c->rdx);\n', '                if (!pc_gfx_free) pc_frame_pace((uint32_t)c->rdx);\n')
    s = once(s, '    if (samples > 1) pc_pipes_samples(dev->mtl_dev, (int)samples);\n', '''\
    if (samples > 1) {
        pc_pipes_samples(dev->mtl_dev, (int)samples);
        d3d11_lock();
        for (int i = 0; i < 4; i++) g_avg[i] = (Average){0};        /* or targets of the last size would stay in memory */
        d3d11_unlock();
    }
''')
    # targets that only the GPU touches
    s = once(s, 'static _Thread_local uint32_t g_samples = 1;', 'typedef struct { id<MTLTexture> from, to; NSUInteger slice, level; } Average;\nstatic Average g_avg[4];\nint pc_gfx_free;            /* for tests: as many frames as the GPU can draw */\nstatic _Thread_local uint32_t g_bind;                 /* what the game may do with the texture being made; 0: not known */\nstatic _Thread_local uint32_t g_samples = 1;')
    s = once(s, '    g_samples = samples ? samples : 1;\n', '    g_samples = samples ? samples : 1;\n    g_bind = bind;\n')
    s = once(s, '    g_samples = 1;\n', '    g_samples = 1;\n    g_bind = 0;\n')
    s = once(s, '    id<MTLTexture> tex = [dev->mtl_dev newTextureWithDescriptor:td];\n    if (!tex) return NULL;\n    uint32_t populated_mips = 0;\n', """\
    if ((g_bind & 0x20U) && !(g_bind & 0x80U) && usage == 0) {
        td.usage &= ~(MTLTextureUsage)MTLTextureUsageShaderWrite;
        if (dxgi_fmt == 28 || dxgi_fmt == 29 || dxgi_fmt == 87 || dxgi_fmt == 91) td.usage &= ~(MTLTextureUsage)MTLTextureUsagePixelFormatView;
        if (!init_arr_va) td.storageMode = MTLStorageModePrivate;
    }
    id<MTLTexture> tex = [dev->mtl_dev newTextureWithDescriptor:td];
    if (!tex) return NULL;
    uint32_t populated_mips = 0;
""")
    s = once(s, 'static void ctx_UpdateSubresource(', """static void tex_put(D3D11ContextObj *ctx, id<MTLTexture> t, MTLRegion r, NSUInteger mip, NSUInteger slice, const void *from, NSUInteger pitch, NSUInteger rows) {
    if (t.storageMode != MTLStorageModePrivate) { [t replaceRegion:r mipmapLevel:mip slice:slice withBytes:from bytesPerRow:pitch bytesPerImage:0]; return; }
    id<MTLBuffer> b = [ctx->dev->mtl_dev newBufferWithBytes:from length:pitch * rows options:MTLResourceStorageModeShared];
    id<MTLBlitCommandEncoder> bl = [ctx_ensure_cb(ctx) blitCommandEncoder];
    [bl copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:pitch * rows sourceSize:r.size toTexture:t
      destinationSlice:slice destinationLevel:mip destinationOrigin:r.origin];
    [bl endEncoding];
}
static void ctx_UpdateSubresource(""")
    s = once(s, """                    [t->mtl_tex replaceRegion:MTLRegionMake2D(x, y, rw, rh) mipmapLevel:mip slice:sl
                                    withBytes:(const void *)(uintptr_t)src_va bytesPerRow:pitch bytesPerImage:0];
""", """                    if (ctx || t->mtl_tex.storageMode != MTLStorageModePrivate)
                        tex_put(ctx, t->mtl_tex, MTLRegionMake2D(x, y, rw, rh), mip, sl, (const void *)(uintptr_t)src_va, pitch, dxgi_num_rows(t->dxgi_fmt, rh));
""")
    return s


def shaders(s):
    """Where Metal's inputs differ from Direct3D's: a pixel's position has 1/w, and the numbers of vertices and
    instances count from the start given with the draw."""
    s = once(s, '            } else {\n                sb_appendf(&sb, "    float4 v%u = in.v%u;\\n", r, r);\n            }\n        }\n        sb_appendf(&sb, "    float4 o0 = float4(0.0);\\n");\n',
             '            } else if (out->inputs[i].sys_val == 1 || strcasecmp(out->inputs[i].semantic, "SV_POSITION") == 0) {\n'
             '                sb_appendf(&sb, "    float4 v%u = float4(in.v%u.xyz, 1.0 / in.v%u.w);\\n", r, r, r);\n'
             '            } else {\n                sb_appendf(&sb, "    float4 v%u = in.v%u;\\n", r, r);\n            }\n        }\n        sb_appendf(&sb, "    float4 o0 = float4(0.0);\\n");\n')
    s = s.replace('uint _vid [[vertex_id]]"', 'uint _vid [[vertex_id]], uint _bv [[base_vertex]]"')
    s = once(s, 'uint _iid [[instance_id]]"', 'uint _iid [[instance_id]], uint _bi [[base_instance]]"')
    s = once(s, '            sb_appendf(&sb, ") {\\n    VSOut _o = _vs_impl(");\n',
             '            sb_appendf(&sb, ") {\\n    _iid -= _bi;\\n%s    VSOut _o = _vs_impl(", has_vid ? "    _vid -= _bv;\\n" : "");\n')
    s = once(s, 'as_type<float4>(uint4(_vid, 0u, 0u, 0u));\\n", r);', 'as_type<float4>(uint4(%s, 0u, 0u, 0u));\\n", r, has_iid ? "_vid" : "_vid - _bv");')
    # Textures with several samples a pixel. A texture with one may be bound to the same slot, and Metal has another type
    # for each, so a shader takes both: the one that is not there is null.
    s = once(s, '((dim == 10) ? 6 : 2))));\n', '((dim == 10) ? 6 : 2))));\n                if (dim == 4) ms_mask |= 1U << tx.idx[0];\n                if (dim == 9) fprintf(stderr, "[gap] shader: array of textures with several samples\\n");\n')
    s = once(s, '    uint8_t  tex_dim[32] = {0}, uav_dim[8] = {0};', '    uint32_t ms_mask = 0;\n    uint8_t  tex_dim[32] = {0}, uav_dim[8] = {0};')
    n = s.count('t%u [[texture(%u)]]", td, et, k, k);\n') + s.count('t%u [[texture(%u)]]", first_arg ? "" : ", ", td, et, k, k);\n')
    if n != 4:
        raise ValueError(f'{n} lists of textures')
    more = '                if (ms_mask & (1U << k)) sb_appendf(&sb, ", texture2d_ms<%s> m%u [[texture(%u)]]", et, k, 64 + k);\n'
    for end in 'td, et, k, k);\n', 'first_arg ? "" : ", ", td, et, k, k);\n':
        s = s.replace('t%u [[texture(%u)]]", ' + end, 't%u [[texture(%u)]]", ' + end + more)
    s = once(s, '", %s<%s> t%u", td, et, k);\n', '", %s<%s> t%u", td, et, k);\n                    if (ms_mask & (1U << k)) sb_appendf(&sb, ", texture2d_ms<%s> m%u", et, k);\n')
    s = once(s, 'if (tex_mask & (1U << k)) sb_appendf(&sb, ", t%u", k);\n',
             'if (tex_mask & (1U << k)) { sb_appendf(&sb, ", t%u", k); if (ms_mask & (1U << k)) sb_appendf(&sb, ", m%u", k); }\n')
    s = once(s, '                    if (opc == 46) {\n', """\
                    if (opc == 46 && (ms_mask & (1U << stex.idx[0]))) {
                        uint32_t r = stex.idx[0];
                        fmt_src(&s1, 0x1, a1, sizeof(a1));
                        sb_appendf(&sb, "    %s = (is_null_texture(m%u) ? %st%u.read(uint2(as_type<int2>(%s)), 0)) : %sm%u.read(uint2(as_type<int2>(%s)), as_type<uint>(%s)))).%s;\\n",
                                   ds, r, wp, r, a0, wp, r, a0, a1, proj);
                    } else if (opc == 46) {
""")
    s = once(s, '            if (rmod == 1U) sb_appendf(&sb, "    %s = (as_type<float4>(uint4(1u, 0u, 0u, 0u))).%s;', """\
            uint32_t at = sres.idx[0] & 31U;
            if (sres.reg_type == 7 && (ms_mask & (1U << at)))
                sb_appendf(&sb, rmod == 1U ? "    %s = (as_type<float4>(uint4(is_null_texture(m%u) ? 1u : m%u.get_num_samples(), 0u, 0u, 0u))).%s;\\n"
                                           : "    %s = (float4(is_null_texture(m%u) ? 1.0 : float(m%u.get_num_samples()), 0.0, 0.0, 0.0)).%s;\\n", ds, at, at, proj);
            else if (sres.reg_type != 7) { fprintf(stderr, "[gap] shader: asks how many samples it draws with\\n"); sb_appendf(&sb, "    %s = (as_type<float4>(uint4(1u, 0u, 0u, 0u))).%s;\\n", ds, proj); }
            else if (rmod == 1U) sb_appendf(&sb, "    %s = (as_type<float4>(uint4(1u, 0u, 0u, 0u))).%s;""")
    s = once(s, '            int nc = mask_lane_count(m);\n            sb_appendf(&sb, nc == 1 ? "    %s = 0.0;', '            fprintf(stderr, "[gap] shader: asks where its samples are\\n");\n            int nc = mask_lane_count(m);\n            sb_appendf(&sb, nc == 1 ? "    %s = 0.0;')
    s = once(s, '                    else snprintf(expr, sizeof(expr), "uint4(t%u.get_width(uint(as_type<int>(%s))), t%u.get_height(uint(as_type<int>(%s))), 1u, t%u.get_num_mip_levels())"',
             '                    else if (ms_mask & (1U << ridx)) snprintf(expr, sizeof(expr), "(is_null_texture(m%u) ? uint4(t%u.get_width(), t%u.get_height(), 1u, 1u) : uint4(m%u.get_width(), m%u.get_height(), 1u, 1u))", ridx, ridx, ridx, ridx, ridx);\n'
             '                    else snprintf(expr, sizeof(expr), "uint4(t%u.get_width(uint(as_type<int>(%s))), t%u.get_height(uint(as_type<int>(%s))), 1u, t%u.get_num_mip_levels())"')
    return once(s, """            if (getenv("ELF64_D3D11_TRACE")) {
                static uint8_t seen_op[256];
                if (opc < 256 && !seen_op[opc]) {
                    seen_op[opc] = 1;
                    fprintf(stderr, "[dxbc] skipped""", """            {
                static uint8_t seen_op[256];
                if (opc < 256 && !seen_op[opc]) {
                    seen_op[opc] = 1;
                    fprintf(stderr, "[gap] shader: skipped""")


def as_windows(s):
    """Where upstream's Direct3D did something simpler than Windows does."""
    s = once(s, 'static void dev_CreateGenericShader(', GAP + 'static void dev_CreateGenericShader(')
    # the sampler as the game made it. Upstream took one without mipmaps unless the CPU had filled in all of them.
    for x, y in ('p', 'Fragment'), ('v', 'Vertex'):
        s = between(s, f'            uint32_t {x}need = (', f'            if ({x}smp) [enc set{y}SamplerState', f"""\
            id<MTLSamplerState> {x}smp = ctx->{x}s_samplers[i] && ctx->{x}s_samplers[i]->mtl_sampler
                ? ctx->{x}s_samplers[i]->mtl_sampler : ctx->dev->default_sampler;
""")
        # an empty slot reads zero. Upstream left the texture of an earlier draw there.
        s = once(s, f'                if ({x}tb) [enc set{y}Texture:{x}tb atIndex:(NSUInteger)i];\n            }}\n',
                 f'                [enc set{y}Texture:{x}tb atIndex:(NSUInteger)i];\n            }} else [enc set{y}Texture:nil atIndex:(NSUInteger)i];\n')
    s = once(s, '        case 1: default: return MTLSamplerAddressModeRepeat;\n',
             '        case 5: return MTLSamplerAddressModeMirrorClampToEdge;\n        case 1: default: return MTLSamplerAddressModeRepeat;\n')
    s = once(s, '            sd.lodMinClamp = min_lod;\n', """\
            float bias = 0;
            memcpy(&bias, (const void *)(uintptr_t)(desc_va + 16), 4);
            if (@available(macOS 26.0, *)) {
                sd.lodBias = bias;
                if (filt >= 0x100) sd.reductionMode = filt >= 0x180 ? MTLSamplerReductionModeMaximum : MTLSamplerReductionModeMinimum;
            } else if (bias != 0 || filt >= 0x100) GAP("sampler: mip bias %g, filter 0x%x need macOS 26\\n", bias, filt);
            sd.lodMinClamp = min_lod;
""")
    s = once(s, '                sd.borderColor = (ba < 0.5f)', """\
                if (!(br == bg && bg == bb && (ba == 0 ? br == 0 : ba == 1 && (br == 0 || br == 1)))) GAP("sampler: border colour %g %g %g %g\\n", br, bg, bb, ba);
                sd.borderColor = (ba < 0.5f)""")
    # a draw without a pixel shader writes depth only
    s = once(s, '    if (nrt == 0 && !dt) return;\n    if (nrt > 0 && !ctx->ps) return;\n', '    if (!ctx->ps) nrt = 0;\n    if (nrt == 0 && !dt) return;\n')
    s = once(s, '                if (getenv("ELF64_TRACE") || getenv("ELF64_D3D11_TRACE")) {\n                    fprintf(stderr, "d3d11_metal: pipeline state error:',
             '                {\n                    fprintf(stderr, "[gap] a draw is left out, pipeline:')
    s = once(s, '            sc->metal_layer.contentsGravity = kCAGravityResizeAspect;', """\
            CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);      /* what games draw for */
            sc->metal_layer.colorspace = srgb;
            CGColorSpaceRelease(srgb);
            sc->metal_layer.contentsGravity = kCAGravityResizeAspect;""")
    # the screen's own modes (pc_frame.m)
    s = between(s, '    static const struct { uint32_t w, h; } base_modes[] = {', '    if (!p_num) { c->rax = E_INVALIDARG_H; return; }\n    if (!p_desc)', """\
#if PC_GAME
    int modes[64][3];
    uint32_t count = (uint32_t)pc_modes(modes, 64);
#else
    int modes[1][3] = { { dw, dh, 60 } };
    uint32_t count = 1;
#endif
""")
    s = once(s, """        W32(d + 0, modes[i].w); W32(d + 4, modes[i].h);
        W32(d + 8, 60); W32(d + 12, 1);
""", """        W32(d + 0, (uint32_t)modes[i][0]); W32(d + 4, (uint32_t)modes[i][1]);
        W32(d + 8, (uint32_t)modes[i][2]); W32(d + 12, 1);
""")
    # several samples a pixel (anti-aliasing)
    s = once(s, 'static D3D11Texture2DObj *create_tex2d_ex(', 'static _Thread_local uint32_t g_samples = 1;        /* of the texture being made */\nstatic D3D11Texture2DObj *create_tex2d_ex(')
    s = once(s, '    td.mipmapLevelCount = mip_levels;\n    td.storageMode = is_depth ?', """\
    if (g_samples > 1) {
        td.textureType = array_size > 1 ? MTLTextureType2DMultisampleArray : MTLTextureType2DMultisample;
        td.sampleCount = g_samples;
        mip_levels = 1;
        init_arr_va = 0;
    }
    td.mipmapLevelCount = mip_levels;
    td.storageMode = is_depth || g_samples > 1 ?""")
    s = once(s, '    id<MTLTexture> tex = [dev->mtl_dev newTextureWithDescriptor:td];\n    if (!tex) return NULL;\n    uint32_t populated_mips = 0;\n',
             '    if (g_samples > 1) td.usage &= ~(MTLTextureUsage)MTLTextureUsageShaderWrite;\n    id<MTLTexture> tex = [dev->mtl_dev newTextureWithDescriptor:td];\n    if (!tex) return NULL;\n    uint32_t populated_mips = 0;\n')
    s = once(s, '    D3D11Texture2DObj *obj = create_tex2d_ex(dev, w, h, fmt, usage, mips, arr, (misc & 4) != 0, init_va);\n', """\
    if (samples > 1 && ![dev->mtl_dev supportsTextureSampleCount:samples]) { c->rax = E_INVALIDARG_H; return; }
    g_samples = samples ? samples : 1;
    D3D11Texture2DObj *obj = create_tex2d_ex(dev, w, h, fmt, usage, mips, arr, (misc & 4) != 0, init_va);
    g_samples = 1;
""")
    s = once(s, '    if (c->r9) W32(c->r9, (samples == 1) ? 1U : 0U);\n',
             '    D3D11DeviceObj *dev = (D3D11DeviceObj *)(uintptr_t)c->rcx;\n    if (c->r9) W32(c->r9, samples == 1 || (samples && samples <= 32 && [dev->mtl_dev supportsTextureSampleCount:samples]) ? 1U : 0U);\n')
    s = once(s, '    id<MTLRenderPipelineState> pso;\n} PsoCacheEntry;\n', '    NSUInteger samples;\n    id<MTLRenderPipelineState> pso;\n} PsoCacheEntry;\n')
    s = once(s, '        id<MTLRenderPipelineState> pso = nil;\n        for (int i = 0; i < ctx->dev->pso_count; i++) {\n', """\
        id<MTLRenderPipelineState> pso = nil;
        NSUInteger samples = 1;
        for (int i = 0; i < nrt; i++) if (rts[i]) samples = rts[i]->mtl_tex.sampleCount;
        if (dt && !nrt) samples = dt->mtl_tex.sampleCount;
        for (int i = 0; i < ctx->dev->pso_count; i++) {
""")
    s = once(s, 'e->layer_mode == layer_mode && e->vb_present == vb_present &&\n', 'e->layer_mode == layer_mode && e->vb_present == vb_present && e->samples == samples &&\n')
    s = once(s, '                e->layer_mode = layer_mode;\n', '                e->layer_mode = layer_mode;\n                e->samples = samples;\n')
    s = once(s, '            if (layer_mode) ppd.inputPrimitiveTopology = ', """\
            ppd.rasterSampleCount = samples;
            ppd.alphaToCoverageEnabled = samples > 1 && ctx->blend_state && ctx->blend_state->alpha_to_coverage;
            if (layer_mode) ppd.inputPrimitiveTopology = """)
    s = once(s, '} D3D11BlendStateObj;', '    int alpha_to_coverage;\n} D3D11BlendStateObj;')
    s = once(s, '        bs->independent_blend = R32(desc_va + 4) != 0;\n        int n = bs->independent_blend ? 8 : 1;\n        for (int i = 0; i < n; i++) {\n            uint64_t r = desc_va + 8ULL + (uint64_t)i * 32ULL;\n',
             '        bs->alpha_to_coverage = R32(desc_va) != 0;\n        bs->independent_blend = R32(desc_va + 4) != 0;\n        int n = bs->independent_blend ? 8 : 1;\n        for (int i = 0; i < n; i++) {\n            uint64_t r = desc_va + 8ULL + (uint64_t)i * 32ULL;\n')
    for x, y in ('p', 'Fragment'), ('v', 'Vertex'):      # the slot a shader looks in depends on the kind of texture
        s = once(s, f'                [enc set{y}Texture:srv_tex_view(ctx->{x}s_srvs[i], ',
                 f'                int several = {x}tex->mtl_tex.sampleCount > 1;\n                [enc set{y}Texture:several ? {x}tex->mtl_tex : nil atIndex:(NSUInteger)(64 + i)];\n'
                 f'                if (several) [enc set{y}Texture:nil atIndex:(NSUInteger)i];\n                else [enc set{y}Texture:srv_tex_view(ctx->{x}s_srvs[i], ')
    s = once(s, '                [cenc setTexture:srv_tex_view(ctx->cs_srvs[i], ',
             '                int several = ctex->mtl_tex.sampleCount > 1;\n                [cenc setTexture:several ? ctex->mtl_tex : nil atIndex:(NSUInteger)(64 + i)];\n'
             '                if (several) [cenc setTexture:nil atIndex:(NSUInteger)i];\n                else [cenc setTexture:srv_tex_view(ctx->cs_srvs[i], ')
    s = once(s, """            id<MTLCommandBuffer> cb = ctx_ensure_cb(ctx);
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            [blit copyFromTexture:st->mtl_tex sourceSlice:ssl sourceLevel:smip
""", """            id<MTLCommandBuffer> cb = ctx_ensure_cb(ctx);
            if (st->mtl_tex.sampleCount > 1 && dt->mtl_tex.sampleCount == 1 && !mtl_is_depth_fmt(st->mtl_fmt)) {
                /* the average of the samples, in the format the game names */
                MTLPixelFormat as = dxgi_compat_view_fmt(st->mtl_fmt, (uint32_t)win64_arg_i(c, 5));
                if (as == MTLPixelFormatInvalid) as = st->mtl_fmt;
                MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                rpd.colorAttachments[0].texture = as == st->mtl_fmt ? st->mtl_tex : [st->mtl_tex newTextureViewWithPixelFormat:as];
                rpd.colorAttachments[0].slice = ssl;
                rpd.colorAttachments[0].resolveTexture = as == dt->mtl_fmt ? dt->mtl_tex : [dt->mtl_tex newTextureViewWithPixelFormat:as];
                rpd.colorAttachments[0].resolveSlice = dsl;
                rpd.colorAttachments[0].resolveLevel = dmip;
                rpd.colorAttachments[0].loadAction = MTLLoadActionLoad;
                rpd.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
                [[cb renderCommandEncoderWithDescriptor:rpd] endEncoding];
                if (dmip < 32) dt->populated_mips |= (1U << dmip);
                d3d11_unlock();
                return;
            }
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            [blit copyFromTexture:st->mtl_tex sourceSlice:ssl sourceLevel:smip
""")
    s = once(s, '} D3D11RasterizerStateObj;', '    int wire;\n} D3D11RasterizerStateObj;')
    s = once(s, '    rs->cull_mode      = desc_va', '    rs->wire = desc_va && R32(desc_va) == 2;\n    rs->cull_mode      = desc_va')
    s = once(s, '            [enc setCullMode:cm];\n', '            [enc setCullMode:cm];\n            [enc setTriangleFillMode:ctx->rs_state->wire ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];\n')
    # what the graphics card has and what is used of it (IDXGIAdapter3)
    s = once(s, 'static uint64_t g_vt_adapter[16];', 'static uint64_t g_vt_adapter[24];')
    s = once(s, 'for (size_t i = 0; i < 16; i++)  g_vt_adapter[i] = t_ok;', 'for (size_t i = 0; i < 24; i++)  g_vt_adapter[i] = t_ok;')
    s = once(s, '    W64(dst + 272, 4ULL * 1024 * 1024 * 1024); /* DedicatedVideoMemory: 4 GiB */\n', '    W64(dst + 272, ad->mtl_dev.recommendedMaxWorkingSetSize); /* DedicatedVideoMemory */\n')
    s = once(s, 'static void output_GetDesc(CPU64 *c, void *ud) {', """\
static void adapter_GetDesc2(CPU64 *c, void *ud) { (void)ud; adapter_GetDesc_n(c, 320); }
static void adapter_QueryVideoMemoryInfo(CPU64 *c, void *ud) {      /* (node, 0 the card's own or 1 shared, out) */
    (void)ud;
    DXGIAdapterObj *ad = (DXGIAdapterObj *)(uintptr_t)c->rcx;
    if (!ad || !c->r9) { c->rax = E_INVALIDARG_H; return; }
    int own = (uint32_t)c->r8 == 0;
    W64(c->r9 + 0, own ? ad->mtl_dev.recommendedMaxWorkingSetSize : 0);
    W64(c->r9 + 8, own ? ad->mtl_dev.currentAllocatedSize : 0);
    W64(c->r9 + 16, own ? ad->mtl_dev.recommendedMaxWorkingSetSize / 2 : 0);
    W64(c->r9 + 24, 0);
    c->rax = S_OK_HR;
}
static void output_GetDesc(CPU64 *c, void *ud) {""")
    s = once(s, '    g_vt_adapter[10]  = ', """\
    g_vt_adapter[11]  = rt_alloc_dynamic_thunk("IDXGIAdapter2::GetDesc2", adapter_GetDesc2, NULL);
    g_vt_adapter[14]  = rt_alloc_dynamic_thunk("IDXGIAdapter3::QueryVideoMemoryInfo", adapter_QueryVideoMemoryInfo, NULL);
    g_vt_adapter[10]  = """)
    # PC_SLOW: the places that waited for the graphics card
    i = s.index('static void ctx_flush_gpu(D3D11ContextObj *ctx, int wait) {')
    i = s.index('\n}\n', i) + 3
    s = s[:i] + '#define ctx_flush_gpu(c, w) (g_wait_line = __LINE__, ctx_flush_gpu(c, w))\n' + s[i:]
    s = once(s, 'g_t_wait += slow_now() - t; g_n_wait++; }', 'g_t_wait += slow_now() - t; g_n_wait++; if (g_wait_line < 8192) { g_wait_at[g_wait_line][0]++; g_wait_at[g_wait_line][1] += (uint32_t)((slow_now() - t) / 1000); } }')
    s = once(s, '        start = now; n = late = gpu_all = 0;\n', """\
        for (int i = 0; i < 8192; i++) if (g_wait_at[i][0]) {
            fprintf(stderr, "[slow]   waited for the GPU %u times, %.0f ms, at line %d\\n", g_wait_at[i][0], g_wait_at[i][1] / 1e3, i);
            g_wait_at[i][0] = g_wait_at[i][1] = 0;
        }
        start = now; n = late = gpu_all = 0;
""")
    s = once(s, 'static uint64_t g_t_wait, ', 'static uint32_t g_wait_at[8192][2];\nstatic uint64_t g_t_wait, ')
    j = s.index('static void ctx_flush_gpu(')
    s = s[:j] + 'static int g_wait_line;\n' + s[j:]
    # SDL waits for macOS's animation in the queue that it needs, and hangs; the window is pc_frame.m's
    s = between(s, '                if (fs && sc->hwnd) win32_clear_borderless_fs(sc->hwnd);\n', '                if (sc->metal_layer) sc->metal_layer.drawableSize = CGSizeMake(sc->width, sc->height);\n            };\n            if ([NSThread isMainThread]) apply();',
                '#if PC_GAME\n                pc_frame_full(fs);\n#endif\n')
    # pipelines made before they are needed (pc_pipes.m)
    s = once(s, 'pso = [ctx->dev->mtl_dev newRenderPipelineStateWithDescriptor:ppd error:&err];',
             'pso = pc_pipes_make(ctx->dev->mtl_dev, ppd, ctx->vs->bc_copy, is_layered, ctx->ps ? ctx->ps->bc_copy : NULL, &err);')
    s = once(s, '            if (!expect_pixel && lib) sh->mtl_fn_layered = [lib newFunctionWithName:@"vs_main_layered"];\n',
             '            if (!expect_pixel && lib) sh->mtl_fn_layered = [lib newFunctionWithName:@"vs_main_layered"];\n            if (err == nil || lib) pc_pipes_shader(dev->mtl_dev, sh->bc_copy, sh->mtl_fn, sh->mtl_fn_layered);\n')
    s = once(s, '    g_samples = samples ? samples : 1;\n', '    g_samples = samples ? samples : 1;\n    if (samples > 1) pc_pipes_samples(dev->mtl_dev, (int)samples);\n')
    s = once(s, 'static uint32_t g_wait_at[8192][2];\n', """\
static uint32_t g_wait_at[8192][2];
""")
    s = once(s, '        for (int i = 0; i < 8192; i++) if (g_wait_at[i][0]) {\n', """\
        int early, used, made;
        pc_pipes_count(&early, &used, &made);
        fprintf(stderr, "[slow]   pipelines so far: %d made early, %d of them used, %d made when first drawn with\\n", early, used, made);
        for (int i = 0; i < 8192; i++) if (g_wait_at[i][0]) {
""")
    # not done yet
    s = once(s, '    if (num > 0 && vp_va) {\n        memcpy(&ctx->vp_x,', '    if (num > 1) GAP("%u viewports\\n", num);\n    if (num > 0 && vp_va) {\n        memcpy(&ctx->vp_x,')
    for name in 'CreateGenericShader', 'CreateGenericShaderSO':
        s = once(s, f'static void dev_{name}(CPU64 *c, void *ud) {{\n    (void)ud;\n', f'static void dev_{name}(CPU64 *c, void *ud) {{\n    GAP("%s\\n", ud ? (const char *)ud : "shader");\n')
    for name in 'Geometry', 'Hull', 'Domain':
        s = once(s, f'::Create{name}Shader", dev_CreateGenericShader, NULL)', f'::Create{name}Shader", dev_CreateGenericShader, "{name.lower()} shader")')
    s = once(s, 'static void ctx_GetData(CPU64 *c, void *ud) {\n    (void)ud;\n', """\
static void dev_CreateGenericState(CPU64 *c, void *ud);
static void dev_CreateQuery(CPU64 *c, void *ud) {
    static uint32_t told;
    uint32_t kind = c->rdx ? R32(c->rdx) & 31U : 31U;
    if (!(__atomic_fetch_or(&told, 1U << kind, __ATOMIC_RELAXED) >> kind & 1)) fprintf(stderr, "[gap] query of kind %u\\n", kind);
    dev_CreateGenericState(c, ud);
}
static void ctx_GetData(CPU64 *c, void *ud) {
    (void)ud;
    GAP("GetData, %u bytes\\n", (uint32_t)c->r9);
""")
    return once(s, '::CreateQuery", dev_CreateGenericState, NULL)', '::CreateQuery", dev_CreateQuery, NULL)')


def d3d11(runtime, out):
    """AppKit only takes these on the main thread (pc_ui.h)."""
    cache = out.parent.parent / 'newer' / NEWER.split('/')[-3][:10]
    (out.parent / 'dxbc_msl.h').write_text(newer('dxbc_msl.h', cache))
    (out.parent / 'dxbc_msl.c').write_text(shaders(interpolation(newer('dxbc_msl.c', cache))))
    s = newer('d3d11_metal.m', cache)
    s = once(s, '[NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];', 'pc_ui_activate();')
    s = once(s, '[NSApp activateIgnoringOtherApps:YES];', '')
    s = once(s, '            sc->metal_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;\n', '''            sc->metal_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            sc->metal_layer.contentsGravity = kCAGravityResizeAspect;       /* pc_frame.m */
            sc->metal_layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
''')
    s = once(s, 'int need_cpu = (', 'extern int pc_frame_pending(void);\n            int need_cpu = (pc_frame_pending() || ')
    s = once(s, '        cap_inputs(ctx);\n', '        cap_views("v", ctx->vs_srvs, 32);\n        cap_inputs(ctx);\n        pc_cap_constants(ctx);\n')
    s = once(s, 'static void cap_op(', FRAME_CONSTANTS + 'static void cap_op(')
    s = once(s, 'if (compute || t != g_cap_last || mip != g_cap_last_mip) cap_save_target(ctx);', 'cap_save_target(ctx); /* after every draw */')
    s = once(s, 'static id<MTLTexture> srv_get_texbuf(', 'static id<MTLTexture> srv_get_texbuf_direct(')
    s = once(s, 'static id<MTLTexture> dsv_mtl_tex(', THREE_FLOATS + 'static id<MTLTexture> dsv_mtl_tex(')
    # the Workshop's windows are pc_window.m's, not SDL's
    s = '''#if !PC_GAME
#define win32_get_hwnd_size pc_window_size
#define win32_set_hwnd_size pc_window_set_size
void pc_window_present(uint64_t hwnd, uint64_t tex, int wait);
#endif
''' + s
    s = once(s, 'static void sc_attach_window(DXGISwapChainObj *sc) {\n    if (!sc || !sc->dev) return;\n', '''static void sc_attach_window(DXGISwapChainObj *sc) {
    if (!sc || !sc->dev) return;
#if !PC_GAME
    return;
#endif
''')
    # the Workshop presents with IDXGISwapChain1::Present1, slot 22, which was past the end of the table
    s = once(s, 'static uint64_t g_vt_swapchain[20];', 'static uint64_t g_vt_swapchain[40];')
    s = once(s, 'for (size_t i = 0; i < 20; i++)  g_vt_swapchain[i] = t_ok;', 'for (size_t i = 0; i < 40; i++)  g_vt_swapchain[i] = t_ok;')
    s = once(s, '    g_vt_swapchain[9] = ', '    g_vt_swapchain[22] = g_vt_swapchain[8];\n    g_vt_swapchain[9] = ')
    s = once(s, 'static void sc_Present(CPU64 *c, void *ud) {\n', FRAME_PROBE + '''static void sc_Present(CPU64 *c, void *ud) {
#if !PC_GAME
    DXGISwapChainObj *own = (DXGISwapChainObj *)(uintptr_t)c->rcx;
    pc_window_present(own->hwnd, (uint64_t)(uintptr_t)own->backbuffer, (int)c->rdx);
    c->rax = 0;
    return;
#endif
''')
    s = once(s, '            rec_capture_frame(sc->backbuffer);\n',
             '            rec_capture_frame(sc->backbuffer);\n            pc_frame_probe(sc, g_present_frames);\n')
    s = once(s, '    id<MTLBuffer>    ring[4];\n', '    id<MTLBuffer>    ring[4];\n    id<MTLCommandBuffer> ring_cb[4];   /* the last work that may read each */\n'
             '    id<MTLCommandBuffer> put_cb, got_cb;   /* the GPU\'s last copies to and from it */\n    int              cpu_reads;        /* we convert its contents ourselves (srv_get_texbuf) */\n')
    s = once(s, 'for (int i = 0; i < 4; i++) MTL_DROP(buf->ring[i]);', 'for (int i = 0; i < 4; i++) { MTL_DROP(buf->ring[i]); MTL_DROP(buf->ring_cb[i]); }\n            MTL_DROP(buf->put_cb); MTL_DROP(buf->got_cb);')
    s = once(s, 'static void ctx_Map(CPU64 *c, void *ud) {\n', 'static void ctx_Map(CPU64 *c, void *ud) {\n')
    i = s.index('static void ctx_CopyStructureCount(')
    s = s[:i] + RENAME + s[i:]
    s = once(s, 'toBuffer:dst->mtl_buf destinationOffset:dst_off size:4];\n            [bl endEncoding];\n', 'toBuffer:dst->mtl_buf destinationOffset:dst_off size:4];\n            [bl endEncoding];\n            dst->put_cb = cmd;\n')
    s = once(s, '        ctx_flush_gpu(ctx, 1);\n        D3D11BufferObj *db = (D3D11BufferObj *)dst;\n        D3D11BufferObj *sb = (D3D11BufferObj *)src;\n        uint32_t n =',
             '        D3D11BufferObj *db = (D3D11BufferObj *)dst;\n        D3D11BufferObj *sb = (D3D11BufferObj *)src;\n        uint32_t n =')
    s = once(s, '        memcpy([db->mtl_buf contents], [sb->mtl_buf contents], n);\n', '        buf_copy(ctx, db, 0, sb, 0, n);\n')
    s = once(s, '        ctx_flush_gpu(ctx, 1);\n        D3D11BufferObj *db = (D3D11BufferObj *)dst;\n        D3D11BufferObj *sb = (D3D11BufferObj *)src;\n        uint32_t sx',
             '        D3D11BufferObj *db = (D3D11BufferObj *)dst;\n        D3D11BufferObj *sb = (D3D11BufferObj *)src;\n        uint32_t sx')
    s = once(s, '            memcpy((uint8_t *)[db->mtl_buf contents] + dst_x, (const uint8_t *)[sb->mtl_buf contents] + sx, n);\n', '            buf_copy(ctx, db, dst_x, sb, sx, n);\n')
    s = between(s, '            /* Rotate 4-slot ring on WRITE_DISCARD', '        } else if (ctx && (map_type == 1 || map_type == 3)) {', '            buf_rename(ctx, b);\n')
    s = once(s, '        } else if (ctx && (map_type == 1 || map_type == 3)) {\n            ctx_flush_gpu(ctx, 1);\n        }\n',
             '        } else if (ctx && (map_type == 1 || map_type == 3 || cb_busy(b->put_cb))) {\n            ctx_flush_gpu(ctx, 1);\n'
             '        } else if (ctx && map_type == 2 && cb_busy(b->got_cb)) buf_update(ctx, b, 1);\n')
    s = once(s, '(b->bind_flags & ~4U) != 0)) ctx_flush_gpu(ctx, 1);\n        uint32_t off = box_va', '(b->bind_flags & ~4U) != 0 || cb_busy(b->got_cb))) buf_update(ctx, b, box_va != 0);\n        uint32_t off = box_va')
    s = once(s, '            srv->buf_dxgi_fmt   = srv->desc.format;\n', '            srv->buf_dxgi_fmt   = srv->desc.format;\n            if (srv->buf && srv->desc.format >= 5 && srv->desc.format <= 8) srv->buf->cpu_reads = 1;\n')
    s = once(s, 'static void ensure_shader_compiled(D3D11DeviceObj *dev, D3D11ShaderObj *sh) {\n'
                '    if (!dev || !sh || sh->compiled) return;\n    sh->compiled = 1;\n',
             SLOW_FRAME + EARLY_SHADERS + 'static void shader_compile(D3D11DeviceObj *dev, D3D11ShaderObj *sh) {\n')
    s = once(s, '    W64(out_va, (uint64_t)(uintptr_t)sh);\n', '    shader_compile_early(dev, sh);\n    W64(out_va, (uint64_t)(uintptr_t)sh);\n')
    s = once(s, '            pso = [ctx->dev->mtl_dev newRenderPipelineStateWithDescriptor:ppd error:&err];\n',
             '            uint64_t t_compile = slow_now();\n            pso = [ctx->dev->mtl_dev newRenderPipelineStateWithDescriptor:ppd error:&err];\n'
             '            if (t_compile) { g_t_pipeline += slow_now() - t_compile; g_n_pipeline++; }\n')
    s = once(s, '    if (!ctx->pending_cb) ctx->pending_cb = [ctx->dev->mtl_queue commandBuffer];\n',
             '    if (!ctx->pending_cb) {\n        static pthread_t drawing;               /* the frame waits for this thread */\n'
             '        if (drawing != pthread_self()) { drawing = pthread_self(); pc_priority_self(1); }\n'
             '        ctx->pending_cb = [ctx->dev->mtl_queue commandBuffer];\n    }\n')
    s = once(s, '        [cb commit];\n        ctx->last_cb = cb;\n', '        slow_watch(cb);\n        [cb commit];\n        ctx->last_cb = cb;\n')
    s = once(s, '        [ctx->last_cb waitUntilCompleted];\n        ctx->last_cb = nil;\n',
             '        uint64_t t = slow_now();\n        [ctx->last_cb waitUntilCompleted];\n        if (t) { g_t_wait += slow_now() - t; g_n_wait++; }\n        ctx->last_cb = nil;\n')
    s = once(s, '                id<CAMetalDrawable> drawable = [layer nextDrawable];\n',
             '#if PC_GAME\n                pc_frame_pace((uint32_t)c->rdx);\n#endif\n'
             '                slow_frame((uint32_t)c->rdx);\n                uint64_t t_drawable = slow_now();\n'
             '                id<CAMetalDrawable> drawable = [layer nextDrawable];\n                if (t_drawable) g_t_drawable += slow_now() - t_drawable;\n')
    s = once(s, '                    [cb presentDrawable:drawable];\n', '                    slow_watch(cb);\n                    [cb presentDrawable:drawable];\n')
    out.write_text(passes(as_windows(s)) + TEXTURES)


def seh(runtime, out):
    """Run C++ catch blocks. Windows asks for that with an unwind of its own kind: the block runs above the stack of the
    thrower, where the thrown object still is, and returns where the function goes on. Upstream went on after the call that
    threw. An error that leaves the block has to be searched for from the catching function, not through the thrower."""
    s = (runtime / 'win32_seh.c').read_text()
    s = once(s, 'static void seh_unwind_ex(CPU64 *c, uint64_t target_frame, uint64_t target_ip,\n', """\
#define SEH_STATUS_UNWIND_CONSOLIDATE 0x80000029U
#define SEH_MAX_CATCH 32
static _Thread_local struct { uint64_t rsp; uint8_t ctx[SEH_CONTEXT_SIZE]; } g_seh_catch[SEH_MAX_CATCH];
static _Thread_local int g_seh_catches = 0;

static uint64_t seh_run_catch(CPU64 *c, uint64_t exc_rec, uint64_t ctx_va) {
    uint64_t rsp = c->rsp, at = (rsp - 64ULL) & ~15ULL;      /* as rt_invoke_win64 will have it */
    while (g_seh_catches && g_seh_catch[g_seh_catches - 1].rsp <= at) g_seh_catches--;      /* left by an error */
    int mine = g_seh_catches;
    if (mine == SEH_MAX_CATCH) { fprintf(stderr, "[seh] too many catch blocks in each other\\n"); abort(); }
    g_seh_catch[mine].rsp = at;
    memcpy(g_seh_catch[mine].ctx, (const void *)(uintptr_t)ctx_va, SEH_CONTEXT_SIZE);
    g_seh_catches++;
    seh_apply_context(c, ctx_va);
    c->rsp = rsp;
    uint64_t go_on = rt_invoke_win64(c, R64(exc_rec + 32), exc_rec, 0, 0, 0, 0, 0);
    memcpy((void *)(uintptr_t)ctx_va, g_seh_catch[mine].ctx, SEH_CONTEXT_SIZE);
    g_seh_catches = mine;
    return go_on;
}
/* The walk has come out of a catch block: it goes on from the function that caught. */
static int seh_leave_catch(uint64_t ctx_va) {
    if (R64(ctx_va + 0xF8) != 0xDEADBEEFCAFEBABEULL) return 0;      /* RT_RETURN_SENTINEL */
    for (int i = g_seh_catches - 1; i >= 0; i--) if (g_seh_catch[i].rsp == R64(ctx_va + 0x98)) {
        memcpy((void *)(uintptr_t)ctx_va, g_seh_catch[i].ctx, SEH_CONTEXT_SIZE);
        return 1;
    }
    return 0;
}

static void seh_unwind_ex(CPU64 *c, uint64_t target_frame, uint64_t target_ip,
""")
    s = once(s, '        uint64_t cur_rip = R64(ctx_va + 0xF8);\n', '        if (seh_leave_catch(ctx_va)) continue;\n        uint64_t cur_rip = R64(ctx_va + 0xF8);\n')
    s = once(s, '        uint64_t cur_rip = R64((uint64_t)(uintptr_t)walk_ctx + 0xF8);\n',
             '        if (seh_leave_catch((uint64_t)(uintptr_t)walk_ctx)) continue;\n        uint64_t cur_rip = R64((uint64_t)(uintptr_t)walk_ctx + 0xF8);\n')
    s = once(s, """            if (popped_raise && g_seh_raise_depth > 0) g_seh_raise_depth--;
            seh_apply_context(c, ctx_va);
""", """            if (popped_raise && g_seh_raise_depth > 0) g_seh_raise_depth--;
            if (R32(exc_rec) == SEH_STATUS_UNWIND_CONSOLIDATE && R32(exc_rec + 24) && R64(exc_rec + 32))
                target_ip = seh_run_catch(c, exc_rec, ctx_va);
            seh_apply_context(c, ctx_va);
""")
    (out / 'win32_seh.c').write_text(s)


def prepare(runtime, out):
    out.mkdir(parents=True, exist_ok=True)
    flags(runtime / 'cpu64.h')
    dispatcher(runtime, out / 'runtime64.c')
    win32(runtime, out / 'win32_64.c')
    crt(runtime, out / 'win32_crt_extra.c')
    # A controller is already available through XInput. Do not list it
    # again as a DirectInput joystick with its own unfiltered stick axes.
    pads = (runtime / 'win32_godot.c').read_text()
    (out / 'win32_godot.c').write_text(once(pads, '    if (!want_pad) {', '    if (PC_GAME || !want_pad) {'))
    seh(runtime, out)
    d3d11(runtime, out / 'd3d11_metal.m')
