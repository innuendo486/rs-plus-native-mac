/* The mouse pointer the program makes for itself, from a bitmap. */
#import <AppKit/AppKit.h>
#include <SDL.h>
#include "pc_native.h"
#include "pc_ui.h"
int win32_show_cursor(int show);
#if PC_GAME

typedef struct { uint64_t handle; int w, h, bits, down; size_t row; const uint8_t *at; uint8_t *own; } Bitmap;
#define FIRST_BITMAP 0x58000ULL
#define FIRST_CURSOR 0x59000ULL
static Bitmap bitmaps[64];                  /* the newest ones; a pointer is made right after its bitmap */
static int next_bitmap;
static SDL_Cursor *cursors[64];
static int n_cursors;
static uint64_t now = 1;                    /* 1: LoadCursor's, the arrow */
static int count;                           /* ShowCursor's */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static RTShimFn up_section, up_delete;
static void *up_section_ud, *up_delete_ud;

static Bitmap *add(Bitmap b) {
    pthread_mutex_lock(&mu);
    int i = next_bitmap++ % 64;
    free(bitmaps[i].own);
    if (!b.handle) b.handle = FIRST_BITMAP + (uint64_t)i;
    bitmaps[i] = b;
    pthread_mutex_unlock(&mu);
    return &bitmaps[i];
}
static const Bitmap *find(uint64_t handle) {
    for (int i = 1; handle && i <= 64; i++) { const Bitmap *b = &bitmaps[(next_bitmap + 64 - i) % 64]; if (b->handle == handle && b->at) return b; }
    return NULL;
}
static void w_section(CPU64 *c, void *ud) {         /* CreateDIBSection */
    (void)ud;
    uint64_t info = c->rdx, out = c->r9;
    Bitmap b = {0};
    if (info) {
        b.w = (int32_t)R32(info + 4); b.h = (int32_t)R32(info + 8); b.bits = R16(info + 14);
        b.down = b.h > 0; if (b.h < 0) b.h = -b.h;
        b.row = ((size_t)b.w * (size_t)b.bits + 31) / 32 * 4;
    }
    up_section(c, up_section_ud);
    if (!info || !out || !c->rax || b.w > 512 || b.h > 512) return;
    b.handle = c->rax; b.at = (const uint8_t *)(uintptr_t)R64(out);
    add(b);
}
static void w_bitmap(CPU64 *c, void *ud) {          /* CreateBitmap: (w, h, planes, bits a pixel, bits) */
    (void)ud;
    Bitmap b = { .w = (int)c->rcx, .h = (int)c->rdx, .bits = (int)c->r9 };
    uint64_t from = win64_arg_i(c, 4);
    if (b.w < 1 || b.h < 1 || b.w > 4096 || b.h > 4096 || b.bits < 1 || b.bits > 32) { c->rax = 0; return; }
    b.row = ((size_t)b.w * (size_t)b.bits + 15) / 16 * 2;
    b.at = b.own = calloc(b.row, (size_t)b.h);
    if (from) memcpy(b.own, (const void *)(uintptr_t)from, b.row * (size_t)b.h);
    c->rax = add(b)->handle;
}
static void w_delete(CPU64 *c, void *ud) {          /* DeleteObject */
    (void)ud;
    uint64_t h = c->rcx;
    pthread_mutex_lock(&mu);
    Bitmap *b = (Bitmap *)find(h);
    if (b) { free(b->own); *b = (Bitmap){0}; }
    pthread_mutex_unlock(&mu);
    if (h >= FIRST_BITMAP && h < FIRST_BITMAP + 64) c->rax = 1; else up_delete(c, up_delete_ud);
}
static int bit(const Bitmap *b, int x, int y) { return b->at[(size_t)(b->down ? b->h - 1 - y : y) * b->row + (size_t)x / 8] >> (7 - x % 8) & 1; }
static void w_icon(CPU64 *c, void *ud) {            /* CreateIconIndirect: icon or pointer, its point, mask, colour */
    (void)ud;
    c->rax = 0;
    if (!c->rcx) return;
    pthread_mutex_lock(&mu);
    const Bitmap *mask = find(R64(c->rcx + 16)), *colour = find(R64(c->rcx + 24));
    int x0 = (int)R32(c->rcx + 4), y0 = (int)R32(c->rcx + 8), icon = R32(c->rcx) != 0;
    const Bitmap *b = colour ? colour : mask;
    if (b && n_cursors < 64 && (b->bits == 32 || (!colour && b->bits == 1))) {
        int w = b->w, h = colour ? b->h : b->h / 2, seen = 0;               /* without colour, the two masks are above each other */
        uint32_t *px = calloc((size_t)w * (size_t)h, 4);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            uint32_t v;
            if (colour) memcpy(&v, b->at + (size_t)(b->down ? b->h - 1 - y : y) * b->row + (size_t)x * 4, 4);
            else v = bit(b, x, y) ? 0 : bit(b, x, y + h) ? 0xffffffffu : 0xff000000u;
            seen |= v >> 24 != 0;
            px[y * w + x] = v;
        }
        if (!seen) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)  /* no transparency of its own: the mask has it */
            if (!mask || mask->bits != 1 || x >= mask->w || y >= mask->h || !bit(mask, x, y)) px[y * w + x] |= 0xff000000u;
        __block SDL_Cursor *made = NULL;
        pc_ui_sync(^{
            SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(px, w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888);
            made = s ? SDL_CreateColorCursor(s, icon ? w / 2 : x0, icon ? h / 2 : y0) : NULL;
            SDL_FreeSurface(s);
        });
        free(px);
        if (made) { cursors[n_cursors] = made; c->rax = FIRST_CURSOR + (uint64_t)n_cursors++; }
    }
    if (!c->rax) fprintf(stderr, "[gap] a pointer could not be made: %d x %d, %d bits\n", b ? b->w : 0, b ? b->h : 0, b ? b->bits : 0);
    pthread_mutex_unlock(&mu);
    if (!c->rax) c->rax = 1;
}
/* The game can switch back to controller navigation between two mouse
   events. Keep the pointer visible while it moves, then honour the game's
   last request again. Called on the main thread as SDL events are read. */
static int moving, requested = 1;
static void show(void) {
    requested = count >= 0 && now;
    win32_show_cursor(moving || requested);
}
void pc_cursor_motion(int moved) {
    static Uint64 until;
    if (!moved && !moving) return;
    Uint64 tick = SDL_GetTicks64();
    if (moved) until = tick + 750;
    if (moving != (tick < until)) {
        moving = tick < until;
        if (moving || SDL_GetMouseFocus()) win32_show_cursor(moving || requested);
    }
}
static void w_set(CPU64 *c, void *ud) {             /* SetCursor */
    (void)ud;
    uint64_t was = now;
    if (c->rcx != was) {
        now = c->rcx;
        uint64_t i = now - FIRST_CURSOR;
        SDL_Cursor *s = i < (uint64_t)n_cursors ? cursors[i] : NULL;
        pc_ui_sync(^{ if (now) SDL_SetCursor(s ? s : SDL_GetDefaultCursor()); show(); });
    }
    c->rax = was;
}
static void w_show(CPU64 *c, void *ud) {            /* ShowCursor */
    (void)ud;
    int was = count >= 0;
    count += (int)c->rcx ? 1 : -1;
    int n = count;
    if (was != (n >= 0)) pc_ui_sync(^{ show(); });
    c->rax = (uint64_t)(int64_t)n;
}

void pc_register_cursor(void) {
    up_section = rt_find_shim("CreateDIBSection", &up_section_ud);
    up_delete = rt_find_shim("DeleteObject", &up_delete_ud);
    if (!up_section || !up_delete) abort();
    rt_register_shim("CreateDIBSection", w_section, NULL);
    rt_register_shim("DeleteObject", w_delete, NULL);
    rt_register_shim("CreateBitmap", w_bitmap, NULL);
    rt_register_shim("CreateIconIndirect", w_icon, NULL);
    rt_register_shim("SetCursor", w_set, NULL);
    rt_register_shim("ShowCursor", w_show, NULL);
}
#endif
