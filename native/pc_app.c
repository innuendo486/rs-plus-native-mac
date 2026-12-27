/* Application-level services: the pieces of the pinned runtime this game does
   not use are left out of the link, and Ubisoft Connect reports itself absent. */
#include "pc_native.h"
#include <string.h>

void rt_register_vulkan64(void) {}
void rt_register_cairo_pango_64(void) {}
void rt_register_v8_jsc_64(void) {}
void rt_register_libc64(void) {}
void rt_register_sdl2_64(void) {}
void rt_register_hostfxr_dotnet(void) {}
void rt_register_opengl(void) {}
RTShimFn mono_bridge_find_shim(const char *name, void **ud) { (void)name; (void)ud; return NULL; }

/* A message box means the program has something to say before it gives up.
   Print it and answer with the default button. */
static void w_MessageBox(CPU64 *c, void *ud) {
    char text[2048] = "", title[256] = "";
    if (ud) {
        if (c->rdx) win32_w16_to_u8(RT_PTR(c->rdx), text, sizeof text);
        if (c->r8) win32_w16_to_u8(RT_PTR(c->r8), title, sizeof title);
    } else {
        if (c->rdx) snprintf(text, sizeof text, "%s", (char *)RT_PTR(c->rdx));
        if (c->r8) snprintf(title, sizeof title, "%s", (char *)RT_PTR(c->r8));
    }
    fprintf(stderr, "[message box] %s: %s\n", title, text);
    /* An error dialog is where the game gives up; show the lifted call chain
       that led here, the same way the crash reporter does. */
    fprintf(stderr, "  guest return addresses on the stack:");
    for (int i = 0, k = 0; i < 400 && k < 48; i++) {
        uint64_t v = R64(c->rsp + i * 8);
        if (v - PC_WINDOWS < PC_IMAGE_SIZE) v = v - PC_WINDOWS + PC_IMAGE;
        if (v > PC_IMAGE + 0x1000 && v < PC_IMAGE + 0x2d17000)
            fprintf(stderr, "%s%llx", k++ % 8 ? " " : "\n   ", (unsigned long long)v);
    }
    fprintf(stderr, "\n");
    static const uint8_t first[] = { 1, 1, 3, 6, 6, 4, 2 };   /* OK OK Abort Yes Yes Retry Cancel */
    c->rax = first[(c->r9 & 15) < 7 ? c->r9 & 15 : 0];
}

/* An ordinary interactive, visible window station: WSF_VISIBLE set. */
static void w_GetUserObjectInformationW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t idx = (uint32_t)c->rdx, need = 0;
    const void *src = NULL;
    static const uint32_t flags[3] = { 0, 0, 1 };   /* fInherit, reserved, dwFlags=WSF_VISIBLE */
    static const uint16_t name[] = u"WinSta0";
    static const uint16_t type[] = u"Desktop";
    switch (idx) {
        case 1: src = flags; need = sizeof flags; break;    /* UOI_FLAGS */
        case 2: src = name; need = sizeof name; break;      /* UOI_NAME */
        case 3: src = type; need = sizeof type; break;      /* UOI_TYPE */
        default: win32_set_last_error(87); c->rax = 0; return;
    }
    if (win64_arg_i(c, 4)) W32(win64_arg_i(c, 4), need);
    if ((uint32_t)c->r9 < need || !c->r8) { win32_set_last_error(122); c->rax = 0; return; }
    memcpy(RT_PTR(c->r8), src, need);
    c->rax = 1;
}

void pc_register_app(void) {
    rt_register_shim("GetUserObjectInformationW", w_GetUserObjectInformationW, NULL);
    rt_register_shim("GetUserObjectInformationA", w_GetUserObjectInformationW, NULL);
    rt_register_shim("MessageBoxA", w_MessageBox, NULL);
    rt_register_shim("MessageBoxW", w_MessageBox, (void *)1);
    rt_register_shim("MessageBoxExW", w_MessageBox, (void *)1);
}
