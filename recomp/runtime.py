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
             '        if (target < PC_IMAGE + 0x2d17000ULL && rt_try_ind_span(c, target)) return;')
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
             '        pc_ring_add(s->name, R64(c->rsp), c);\n        s->shim(c, s->userdata);\n        pc_ring_result(c->rax);\n')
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
        if (!c->rax) c->rax=pc_dll_export(module->name,sym);
    }
    if (!c->rax) {
        fprintf(stderr,"[module] %s has no %s\\n",module->name,sym);
        win32_set_last_error(127);
    }'''


IMAGE_ALIAS = '''static Module *image_module(uint64_t h) {
    if (!h) return modules;
    if (h - 0x7000000000ULL < 0x9868000ULL || h - 0x7ff752280000ULL < 0x9868000ULL) return modules;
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
    # Lifted frames are larger than the originals, and C++ thread_local objects
    # are constructed by the image's TLS callback, which the loader runs.
    s = once(s, 'pthread_create(&ho->tid, NULL, win_thread_tramp, st)', 'pc_thread_create(&ho->tid, win_thread_tramp, st)')
    s = once(s, '    uint64_t r = rt_invoke_win64(&cpu, st.fn, st.param, 0, 0, 0, 0, 0);\n    rt_destroy_thread_cpu(&cpu);',
             '''    pc_thread_attach(&cpu);
    uint64_t r = rt_invoke_win64(&cpu, st.fn, st.param, 0, 0, 0, 0, 0);
    if (cpu.halted) r = (uint32_t)cpu.exit_code;
    rt_destroy_thread_cpu(&cpu);''')
    s = '#include "pc_native.h"\n' + s
    out.write_text(s)


def crt(runtime, out):
    s = (runtime / 'win32_crt_extra.c').read_text()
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
static void pc_frame_probe(DXGISwapChainObj *sc, uint32_t frame) {
    static int on = -1, saved;
    static uint64_t last, beat;
    if (on < 0) on = getenv("PC_FRAMES") ? atoi(getenv("PC_FRAMES")) : 0;
    D3D11Texture2DObj *bb = sc->backbuffer;
    if (!on || !bb->mtl_tex) return;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now - beat > 3000000000ULL) {
        beat = now;
        fprintf(stderr, "[frame] beat: frame %u, draws %u, clears %u, sc %p bb %p %ux%u\\n", frame, g_dbg_draws, g_dbg_clears, (void *)sc, (void *)bb, bb->width, bb->height);
    }
    if (on < 2) return;
    if (sc->dev && sc->dev->imm_ctx) ctx_flush_gpu(sc->dev->imm_ctx, 1);
    uint32_t w = bb->width, h = bb->height;
    uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4);
    if (!px) return;
    [bb->mtl_tex getBytes:px bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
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


def d3d11(runtime, out):
    """AppKit only takes these on the main thread (pc_ui.h)."""
    cache = out.parent.parent / 'newer' / NEWER.split('/')[-3][:10]
    for name in ('dxbc_msl.c', 'dxbc_msl.h'):
        (out.parent / name).write_text(newer(name, cache))
    s = newer('d3d11_metal.m', cache)
    s = once(s, '[NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];', 'pc_ui_activate();')
    s = once(s, '[NSApp activateIgnoringOtherApps:YES];', '')
    s = once(s, 'static void sc_Present(CPU64 *c, void *ud) {\n', FRAME_PROBE + 'static void sc_Present(CPU64 *c, void *ud) {\n')
    s = once(s, '            rec_capture_frame(sc->backbuffer);\n',
             '            rec_capture_frame(sc->backbuffer);\n            pc_frame_probe(sc, g_present_frames);\n')
    out.write_text(s)


def prepare(runtime, out):
    out.mkdir(parents=True, exist_ok=True)
    flags(runtime / 'cpu64.h')
    dispatcher(runtime, out / 'runtime64.c')
    win32(runtime, out / 'win32_64.c')
    crt(runtime, out / 'win32_crt_extra.c')
    d3d11(runtime, out / 'd3d11_metal.m')
