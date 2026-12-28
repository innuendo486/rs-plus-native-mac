/* Direct2D on Core Graphics: a target is a bitmap in memory, copied to the window's texture when a drawing ends. */
#include "pc_draw.h"
#import <simd/simd.h>

#if !PC_GAME
int draw_log;

/* ---- Objects ---- */
static uint64_t *tables[K_KINDS];
static const char *names[K_KINDS];

static void not_written(CPU64 *c, void *ud) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static const void *said[512];
    static int n;
    pthread_mutex_lock(&mu);
    int i = 0;
    while (i < n && said[i] != ud) i++;
    if (i == n && n < 512) {
        said[n++] = ud;
        fprintf(stderr, "[draw] not written: %s\n", (const char *)ud);
    }
    pthread_mutex_unlock(&mu);
    c->rax = E_NOTIMPL_;
}
Obj *draw_new(Kind k) {
    Obj *o = calloc(1, sizeof *o);
    o->vt = VA(tables[k]);
    o->kind = k;
    o->refs = 1;
    o->opacity = 1;
    o->m = o->t = CGAffineTransformIdentity;
    o->drawn = CGRectNull;
    o->dpi = 96;
    return o;
}
/* For the test pictures (pc_drive.m): this program draws only when something changes, so there may be no next frame. */
static Obj *shown[4];
Obj *draw_keep(Obj *o) { if (o) __atomic_fetch_add(&o->refs, 1, __ATOMIC_RELAXED); return o; }
void draw_drop(Obj *o) {
    if (!o || __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL)) return;
    draw_drop(o->a);
    draw_drop(o->b);
    for (int i = 0; i < 4; i++) draw_drop(o->inputs[i]);
    CGContextRelease(o->cg);
    CGImageRelease(o->img); CGImageRelease(o->cut); CGImageRelease(o->last.img);
    for (int i = 0; i < 4; i++) { CGImageRelease(o->from[i].img); draw_drop(o->fades[i].brush); }
    CGGradientRelease(o->gradient);
    CGPathRelease(o->path);
    CGPathRelease(o->building);
    if (o->source) CFRelease(o->source);
    for (int i = 0; i < 4; i++) if (shown[i] == o) shown[i] = NULL;
    draw_effect_free(o);
    free(o->px); free(o->stops); free(o->dashes); free(o->bytes);
    draw_layout_free(o); draw_ranges_free(o); draw_xml_free(o);
    free(o->text);
    free(o);
}
FN(add_ref) { ME; c->rax = (uint32_t)__atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED); }
FN(release) { ME; int left = o->refs - 1; draw_drop(o); c->rax = (uint32_t)left; }

/* The first words of the interfaces that our tables really have. */
static const uint32_t factory_ids[] = {0x06152247, 0xbb12d362, 0x94f81a73, 0x0869759f, 0xbd4ec2d2, 0xc4349994, 0xf9976f46, 0},
    device_ids[] = {0x47dd575d, 0xd21768e1, 0xa44472e1, 0x852f2087, 0xd7bdb159, 0xd55ba0a4, 0x2cd90691, 0}, compatible_ids[] = {0x2cd90694, 0x2cd90695, 0x2cd90691, 0},
    svg_ids[] = {0x86b88e4d, 0x2cd90691, 0}, element_ids[] = {0xac7b67a6, 0x2cd90691, 0}, paint_ids[] = {0xd59bab0a, 0xc9cdb0dd, 0x2cd90691, 0},
    target_ids[] = {0xe8f7fe7a, 0xd37f57e4, 0x394ea6a3, 0x235a7496, 0x8c427831, 0x7836d248, 0x2cd90694, 0x2cd90691, 0}, bitmap_ids[] = {0x65019f75, 0xa2296057, 0xa898a84c, 0x2cd90691, 0},
    list_ids[] = {0x65019f75, 0xb4f34a19, 0x2cd90691, 0}, solid_ids[] = {0x2cd906a8, 0x2cd906a9, 0x2cd90691, 0},
    linear_ids[] = {0x2cd906a8, 0x2cd906ab, 0x2cd90691, 0}, radial_ids[] = {0x2cd906a8, 0x2cd906ac, 0x2cd90691, 0},
    bitmap_brush_ids[] = {0x2cd906a8, 0x2cd906aa, 0x41343a53, 0x2cd90691, 0}, image_brush_ids[] = {0x2cd906a8, 0xfe9e984d, 0x2cd90691, 0},
    geometry_ids[] = {0x2cd906a1, 0x2cd906a2, 0x2cd906a3, 0x2cd906a4, 0x2cd906a5, 0x2cd906a6, 0x2cd906bb, 0x62baa2d2, 0x2cd90691, 0},
    sink_ids[] = {0x2cd9069e, 0x2cd9069f, 0}, stroke_ids[] = {0x2cd9069d, 0x10a72a66, 0x2cd90691, 0}, layer_ids[] = {0x2cd9069b, 0x2cd90691, 0},
    effect_ids[] = {0x483473d7, 0x28211a43, 0}, output_ids[] = {0x65019f75, 0x2cd90691, 0}, dwrite_ids[] = {0xb859ee5a, 0x30572f99, 0x0439fc60, 0x9a1b41c3, 0x4b0b5bd3, 0x958db99a, 0},
    format_ids[] = {0x9c906818, 0}, layout_ids[] = {0x9c906818, 0x53737037, 0}, wic_ids[] = {0xec5ec8a9, 0},
    source_ids[] = {0x00000120, 0x3b16811b, 0x00000301, 0x00000121, 0}, decoder_ids[] = {0x9edde9e7, 0},
    stream_ids[] = {0x0000000c, 0x0c733a30, 0x135ff860, 0}, none_ids[] = {0},
    dialog_ids[] = {0xb4db1657, 0x42f85136, 0xd57c7288, 0x84bccd23, 0}, item_ids[] = {0x43826d1e, 0}, items_ids[] = {0xb63ea76d, 0};
static const uint32_t *const ids[K_KINDS] = {
    [K_FACTORY] = factory_ids, [K_DEVICE] = device_ids, [K_TARGET] = target_ids, [K_BITMAP] = bitmap_ids, [K_LIST] = list_ids, [K_SOLID] = solid_ids,
    [K_LINEAR] = linear_ids, [K_RADIAL] = radial_ids, [K_BITMAP_BRUSH] = bitmap_brush_ids, [K_IMAGE_BRUSH] = image_brush_ids,
    [K_GEOMETRY] = geometry_ids, [K_SINK] = sink_ids, [K_STROKE] = stroke_ids, [K_LAYER] = layer_ids, [K_EFFECT] = effect_ids, [K_OUTPUT] = output_ids,
    [K_DWRITE] = dwrite_ids, [K_FORMAT] = format_ids, [K_LAYOUT] = layout_ids, [K_WIC] = wic_ids, [K_SOURCE] = source_ids, [K_CONVERTER] = source_ids,
    [K_DECODER] = decoder_ids, [K_COMPATIBLE] = compatible_ids, [K_SVG] = svg_ids, [K_ELEMENT] = element_ids, [K_PAINT] = paint_ids, [K_STREAM] = stream_ids,
    [K_DIALOG] = dialog_ids, [K_ITEM] = item_ids, [K_ITEMS] = items_ids };

static Obj *output_of(Obj *effect) { Obj *q = draw_new(K_OUTPUT); q->a = draw_keep(effect); return q; }
FN(query) {
    ME;
    uint32_t id = c->rdx ? R32(c->rdx) : 0;
    const uint32_t *l = ids[o->kind] ? ids[o->kind] : none_ids;
    int ok = id == 0;                                               /* IUnknown */
    for (; *l && !ok; l++) ok = *l == id;
    if (o->kind == K_EFFECT && id == 0x65019f75) { W64(c->r8, VA(output_of(o))); OK; return; }
    if (o->kind == K_COMPATIBLE && !ok) {                           /* drawing on it goes through a context of the same bitmap */
        for (l = target_ids; *l && !ok; l++) ok = *l == id;
        if (ok) { Obj *t = draw_new(K_TARGET); t->a = draw_keep(o->a); W64(c->r8, VA(t)); OK; return; }
    }
    if (!ok) fprintf(stderr, "[draw] %s has no interface %08x\n", names[o->kind], id);
    if (c->r8) W64(c->r8, ok ? VA(draw_keep(o)) : 0);
    c->rax = ok ? 0 : E_NOINTERFACE_;
}
void draw_set(Kind k, int slot, const char *name, RTShimFn fn) { tables[k][slot] = rt_alloc_dynamic_thunk(name, fn, NULL); }
void draw_table(Kind k, const char *name, int count) {
    if (count < 128) count = 128;           /* newer versions of an interface have more: report those too */
    tables[k] = calloc((size_t)count, 8);
    names[k] = name;
    for (int i = 3; i < count; i++) {
        char *s = NULL;
        asprintf(&s, "%s #%d", name, i);
        tables[k][i] = rt_alloc_dynamic_thunk(s, not_written, s);
    }
    static uint64_t q, a, r;
    if (!q) { q = rt_alloc_dynamic_thunk("draw::QueryInterface", query, NULL); a = rt_alloc_dynamic_thunk("draw::AddRef", add_ref, NULL); r = rt_alloc_dynamic_thunk("draw::Release", release, NULL); }
    tables[k][0] = q; tables[k][1] = a; tables[k][2] = r;
}
void draw_same(Kind k, int from, int to, Kind other) { for (int i = from; i <= to; i++) tables[k][i] = tables[other][i]; }
FN(nothing) { (void)ud; OK; }
static Obj *the_factory;
FN(get_factory) { (void)ud; W64(c->rdx, VA(draw_keep(the_factory))); OK; }

/* ---- Bitmaps ---- */
enum { RGBA8 = 28, A8 = 65, BGRA8 = 87 };
/* What the program draws itself (k > 1) is kept as fine as the screen shows it; it still counts one pixel to a point. */
static Obj *bitmap_at(int w, int h, int fmt, int alpha, int k) {
    Obj *o = draw_new(K_BITMAP);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    o->w = w; o->h = h; o->fmt = fmt; o->alpha = alpha; o->k = k;
    w *= k; h *= k;
    int size = fmt == A8 ? 1 : 4;
    o->px = calloc((size_t)w * (size_t)h, (size_t)size);
    static CGColorSpaceRef rgb;
    if (!rgb) rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    o->cg = size == 1 ? CGBitmapContextCreate(o->px, (size_t)w, (size_t)h, 8, (size_t)w, NULL, (CGBitmapInfo)kCGImageAlphaOnly)
        : CGBitmapContextCreate(o->px, (size_t)w, (size_t)h, 8, (size_t)w * 4, rgb,
                                (CGBitmapInfo)(alpha == 3 ? kCGImageAlphaNoneSkipFirst : kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little);
    CGContextTranslateCTM(o->cg, 0, h);
    CGContextScaleCTM(o->cg, k, -k);
    CGContextSetAllowsFontSmoothing(o->cg, false);
    CGContextSetTextMatrix(o->cg, CGAffineTransformMakeScale(1, -1));
    return o;
}
Obj *draw_bitmap(int w, int h, int fmt, int alpha) { return bitmap_at(w, h, fmt, alpha, 1); }
void draw_changed(Obj *o) { CGImageRelease(o->img); CGImageRelease(o->cut); o->img = o->cut = NULL; o->dirty = 1; }
CGImageRef draw_image(Obj *o) {
    if (!o->img) o->img = CGBitmapContextCreateImage(o->cg);
    return o->img;
}
/* Rows of the program's pixels into ours. */
static void draw_picture(CGContextRef g, CGImageRef img, CGRect to);
static void put_pixels(Obj *o, int x, int y, int w, int h, const uint8_t *from, uint32_t stride) {
    if (!from) return;
    if (o->k > 1) {                         /* into a finer one: drawn */
        Obj *p = draw_bitmap(w, h, o->fmt, o->alpha);
        put_pixels(p, 0, 0, w, h, from, stride);
        CGContextSaveGState(o->cg);
        CGContextSetBlendMode(o->cg, kCGBlendModeCopy);
        draw_picture(o->cg, draw_image(p), CGRectMake(x, y, w, h));
        CGContextRestoreGState(o->cg);
        draw_drop(p);
        draw_changed(o);
        return;
    }
    if (x + w > o->w) w = o->w - x;
    if (y + h > o->h) h = o->h - y;
    for (int r = 0; r < h; r++, from += stride) {
        if (o->fmt == A8) { memcpy(o->px + (size_t)(y + r) * (size_t)o->w + x, from, (size_t)w); continue; }
        uint32_t *to = (uint32_t *)(void *)(o->px + ((size_t)(y + r) * (size_t)o->w + (size_t)x) * 4);
        memcpy(to, from, (size_t)w * 4);
        if (o->fmt == RGBA8) for (int i = 0; i < w; i++) to[i] = (to[i] & 0xff00ff00u) | (to[i] >> 16 & 0xff) | (to[i] & 0xff) << 16;
    }
    draw_changed(o);
}
uint8_t *pc_draw_shown(int i, int *w, int *h) {
    if (i >= 4 || !shown[i]) return NULL;
    *w = shown[i]->w * shown[i]->k; *h = shown[i]->h * shown[i]->k;
    return shown[i]->px;
}
/* What was drawn for a swap chain's texture. */
uint8_t *pc_draw_finished(uint64_t tex, int *w, int *h) {
    for (int i = 0; i < 4; i++) if (shown[i] && shown[i]->tex == tex) return pc_draw_shown(i, w, h);
    return NULL;
}
static void upload(Obj *o) {
    if (o->tex && o->dirty) {
        CGContextFlush(o->cg);
        int i = 0;
        while (i < 4 && shown[i] && shown[i] != o) i++;
        if (i < 4) shown[i] = o;
    }
    o->dirty = 0;
}
/* A pixel format in a properties structure: 0 means the usual one. */
static void format_of(const uint32_t *p, int *fmt, int *alpha) { *fmt = p && p[0] ? (int)p[0] : BGRA8; *alpha = p && p[1] ? (int)p[1] : 1; }

FN(t_CreateBitmap) {
    ME;
    uint32_t w = (uint32_t)c->rdx, h = (uint32_t)(c->rdx >> 32);
    const uint32_t *p = P(4);
    int fmt, alpha;
    format_of(p, &fmt, &alpha);
    int options = p && ud ? (int)p[4] : 0;
    /* an empty one is to be drawn or copied into, if not read (4) */
    Obj *b = bitmap_at((int)w, (int)h, fmt, alpha, c->r8 || fmt == A8 || options & 4 ? 1 : pc_window_scale());
    b->options = options;
    put_pixels(b, 0, 0, b->w, b->h, P(2), (uint32_t)c->r9);
    W64(A(5), VA(b));
    OK;
}
FN(t_CreateBitmapFromWic) {
    ME;
    Obj *s = O(1);
    if (!s || (s->kind != K_SOURCE && s->kind != K_CONVERTER)) { W64(A(3), 0); c->rax = E_INVALIDARG_; return; }
    int fmt, alpha;
    format_of(P(2), &fmt, &alpha);
    Obj *b = draw_bitmap(s->w, s->h, BGRA8, alpha);
    draw_pixels(s, CGRectMake(0, 0, s->w, s->h), b->px, b->w * 4);
    draw_changed(b);
    W64(A(3), VA(b));
    OK;
}
FN(t_CreateBitmapFromSurface) {
    ME;
    int w = 0, h = 0, fmt = 0;
    pc_texture_info(c->rdx, &w, &h, &fmt);
    if (!w) { W64(c->r9, 0); c->rax = E_INVALIDARG_; return; }
    const uint32_t *p = P(2);
    Obj *b = bitmap_at(w, h, fmt, p ? (int)p[1] : 1, pc_window_scale());
    b->tex = c->rdx;
    b->options = p ? (int)p[4] : 0;
    W64(c->r9, VA(b));
    OK;
}
FN(b_GetSize) { ME; W32F(c->rdx, (float)o->w * 96 / o->dpi); W32F(c->rdx + 4, (float)o->h * 96 / o->dpi); c->rax = c->rdx; }
FN(b_GetPixelSize) { ME; W32(c->rdx, (uint32_t)o->w); W32(c->rdx + 4, (uint32_t)o->h); c->rax = c->rdx; }
FN(b_GetPixelFormat) { ME; W32(c->rdx, (uint32_t)o->fmt); W32(c->rdx + 4, (uint32_t)o->alpha); c->rax = c->rdx; }
FN(b_GetDpi) { ME; W32F(c->rdx, o->dpi); W32F(c->r8, o->dpi); }
FN(b_CopyFromMemory) {
    ME;
    const uint32_t *r = P(1);
    if (r) put_pixels(o, (int)r[0], (int)r[1], (int)(r[2] - r[0]), (int)(r[3] - r[1]), P(2), (uint32_t)c->r9);
    else put_pixels(o, 0, 0, o->w, o->h, P(2), (uint32_t)c->r9);
    OK;
}
static void copy_bitmap(Obj *to, const uint32_t *at, Obj *from, const uint32_t *r) {
    if (!from || from->fmt == A8 || to->fmt == A8) return;
    uint32_t x = r ? r[0] : 0, y = r ? r[1] : 0, w = r ? r[2] - x : (uint32_t)from->w, h = r ? r[3] - y : (uint32_t)from->h;
    CGContextFlush(from->cg);
    int dx = at ? (int)at[0] : 0, dy = at ? (int)at[1] : 0, k = from->k;
    if (k > 1 && to->k == k) {
        if (dx + (int)w > to->w) w = (uint32_t)(to->w - dx);
        if (dy + (int)h > to->h) h = (uint32_t)(to->h - dy);
        if ((int)w <= 0 || (int)h <= 0) return;
        for (size_t i = 0, sk = (size_t)k; i < (size_t)h * sk; i++)
            memcpy(to->px + (((size_t)dy * sk + i) * (size_t)to->w * sk + (size_t)dx * sk) * 4, from->px + ((y * sk + i) * (size_t)from->w * sk + x * sk) * 4, (size_t)w * sk * 4);
        draw_changed(to);
        return;
    }
    if (k > 1) {
        CGImageRef part = CGImageCreateWithImageInRect(draw_image(from), CGRectMake(x * (uint32_t)k, y * (uint32_t)k, w * (uint32_t)k, h * (uint32_t)k));
        CGContextSaveGState(to->cg);
        CGContextSetBlendMode(to->cg, kCGBlendModeCopy);
        if (part) draw_picture(to->cg, part, CGRectMake(dx, dy, w, h));
        CGContextRestoreGState(to->cg);
        CGImageRelease(part);
        draw_changed(to);
        return;
    }
    int swap = to->fmt; to->fmt = BGRA8;                            /* both are ours already */
    put_pixels(to, at ? (int)at[0] : 0, at ? (int)at[1] : 0, (int)w, (int)h, from->px + ((size_t)y * (size_t)from->w + x) * 4, (uint32_t)from->w * 4);
    to->fmt = swap;
}
FN(b_CopyFromBitmap) { ME; copy_bitmap(o, P(1), O(2), P(3)); OK; }
FN(b_CopyFromTarget) { ME; copy_bitmap(o, P(1), O(2) ? O(2)->a : NULL, P(3)); OK; }
FN(b_GetOptions) { ME; c->rax = (uint32_t)o->options; }
FN(b_Map) { ME; CGContextFlush(o->cg); W32(c->r8, (uint32_t)o->w * 4); W64(c->r8 + 8, VA(o->px)); OK; }

/* ---- Effects: each gives a picture and where its corner lies ---- */
static CGRect extent(Pic p) { return CGRectMake(p.at.x, p.at.y, (double)CGImageGetWidth(p.img) / p.k, (double)CGImageGetHeight(p.img) / p.k); }
/* A part of a picture, in the program's pixels from its corner; NULL if outside. */
static CGImageRef cut_out(CGImageRef i, CGRect r, int k) { return CGRectIsEmpty(r) ? NULL : CGImageCreateWithImageInRect(i, CGRectMake(r.origin.x * k, r.origin.y * k, r.size.width * k, r.size.height * k)); }
enum { FX_BLUR = 1, FX_SHADOW, FX_MATRIX, FX_TINT, FX_SCALE, FX_COMPOSITE, FX_OWN, FX_OTHER };
static Pic picture(Obj *image);

static uint8_t *raw(Pic p, int pad, int *w, int *h) {
    int iw = (int)CGImageGetWidth(p.img), ih = (int)CGImageGetHeight(p.img);
    *w = iw + 2 * pad; *h = ih + 2 * pad;
    uint8_t *px = calloc((size_t)*w * (size_t)*h, 4);
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef g = CGBitmapContextCreate(px, (size_t)*w, (size_t)*h, 8, (size_t)*w * 4, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGContextDrawImage(g, CGRectMake(pad, pad, iw, ih), p.img);
    CGContextRelease(g);
    CGColorSpaceRelease(rgb);
    return px;
}
static void let_go(void *info, const void *data, size_t n) { (void)info; (void)n; free((void *)(uintptr_t)data); }
static CGImageRef wrap(uint8_t *px, int w, int h) {
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef d = CGDataProviderCreateWithData(NULL, px, (size_t)w * (size_t)h * 4, let_go);
    CGImageRef i = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, d, NULL, true, kCGRenderingIntentDefault);
    CGDataProviderRelease(d);
    CGColorSpaceRelease(rgb);
    return i;
}
/* A Gaussian, cut off at three deviations as Direct2D does: along the rows into a turned picture, twice. */
static uint8_t *blur(uint8_t *px, int w, int h, float sigma) {
    int reach = (int)ceilf(sigma * 3);
    if (reach < 1) return px;
    float *weight = malloc((size_t)(2 * reach + 1) * sizeof *weight), sum = 0;
    for (int i = -reach; i <= reach; i++) sum += weight[i + reach] = expf(-(float)(i * i) / (2 * sigma * sigma));
    for (int i = 0; i <= 2 * reach; i++) weight[i] /= sum;
    size_t n = (size_t)w * (size_t)h;
    simd_float4 *a = malloc(n * sizeof *a), *b = malloc(n * sizeof *b);
    for (size_t i = 0; i < n; i++) a[i] = simd_make_float4(px[i * 4], px[i * 4 + 1], px[i * 4 + 2], px[i * 4 + 3]);
    for (int turn = 0; turn < 2; turn++) {
        int across = turn ? h : w, rows = turn ? w : h;
        const simd_float4 *from = turn ? b : a;
        simd_float4 *to = turn ? a : b;
        dispatch_apply((size_t)rows, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^(size_t y) {
            const simd_float4 *row = from + y * (size_t)across;
            for (int x = 0; x < across; x++) {
                simd_float4 v = 0;
                for (int i = MAX(-reach, -x), last = MIN(reach, across - 1 - x); i <= last; i++) v += row[x + i] * weight[i + reach];
                to[(size_t)x * (size_t)rows + y] = v;
            }
        });
    }
    for (size_t i = 0; i < n; i++) for (int k = 0; k < 4; k++) px[i * 4 + (size_t)k] = (uint8_t)(a[i][k] + 0.5f);
    free(a); free(b); free(weight);
    return px;
}
static CGInterpolationQuality quality(int i) { return i == 0 ? kCGInterpolationNone : i == 1 ? kCGInterpolationLow : kCGInterpolationHigh; }
static inline uint8_t byte_of(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : (uint8_t)(v * 255 + 0.5f); }
/* The first picture and the others on it. Each covers the whole, also where it has nothing: "in" and "out" clear there. */
static Pic composite(Obj *e) {
    static const CGBlendMode modes[] = {kCGBlendModeNormal, kCGBlendModeDestinationOver, kCGBlendModeSourceIn, kCGBlendModeDestinationIn, kCGBlendModeSourceOut,
        kCGBlendModeDestinationOut, kCGBlendModeSourceAtop, kCGBlendModeDestinationAtop, kCGBlendModeXOR, kCGBlendModePlusLighter, kCGBlendModeCopy, kCGBlendModeNormal};
    uint32_t mode;
    memcpy(&mode, e->value, 4);
    Pic in[4], p = {0};
    CGRect all = CGRectNull;
    int k = 1;
    for (int i = 0; i < 4; i++) {
        in[i] = picture(e->inputs[i]);
        if (in[i].img) { all = CGRectUnion(all, extent(in[i])); if (in[i].k > k) k = in[i].k; }
    }
    all = CGRectIsNull(all) ? CGRectZero : CGRectIntegral(all);
    if (all.size.width >= 1 && all.size.height >= 1 && all.size.width <= 16384 && all.size.height <= 8192) {
        Obj *b = bitmap_at((int)all.size.width, (int)all.size.height, BGRA8, 1, k);
        for (int i = 0; i < 4; i++) if (e->inputs[i]) {
            CGContextSaveGState(b->cg);
            if (i) CGContextSetBlendMode(b->cg, modes[mode < 12 ? mode : 0]);
            CGContextBeginTransparencyLayer(b->cg, NULL);
            CGContextSetBlendMode(b->cg, kCGBlendModeNormal);
            if (in[i].img) draw_picture(b->cg, in[i].img, CGRectOffset(extent(in[i]), -all.origin.x, -all.origin.y));
            CGContextEndTransparencyLayer(b->cg);
            CGContextRestoreGState(b->cg);
        }
        p.img = CGImageRetain(draw_image(b));
        p.at = all.origin;
        p.k = k;
        draw_drop(b);
    }
    for (int i = 0; i < 4; i++) CGImageRelease(in[i].img);
    return p;
}
static Pic scale(Obj *e) {
    Pic in = picture(e->inputs[0]), p = {0};
    float x = e->value[0], y = e->value[1], cx = e->value[2], cy = e->value[3];
    CGRect r = extent(in);
    double w = ceil(r.size.width * x), h = ceil(r.size.height * y);
    if (in.img && x == 1 && y == 1) return in;
    if (in.img && w >= 1 && h >= 1 && w <= 16384 && h <= 8192) {
        Obj *b = bitmap_at((int)w, (int)h, BGRA8, 1, in.k);
        CGContextSetInterpolationQuality(b->cg, quality((int)e->value[4]));
        draw_picture(b->cg, in.img, CGRectMake(0, 0, r.size.width * x, r.size.height * y));
        p.img = CGImageRetain(draw_image(b));
        p.at = CGPointMake(cx + (r.origin.x - cx) * x, cy + (r.origin.y - cy) * y);
        p.k = in.k;
        draw_drop(b);
    }
    CGImageRelease(in.img);
    return p;
}
static Pic effect(Obj *e) {
    Pic p = {0};
    if (e->effect == FX_OWN) return draw_effect_run(e);
    if (e->effect == FX_COMPOSITE) return composite(e);
    if (e->effect == FX_SCALE) return scale(e);
    if (!e->inputs[0]) return p;
    p = picture(e->inputs[0]);
    if (!p.img || e->effect == FX_OTHER) return p;
    float sigma = e->effect == FX_BLUR || e->effect == FX_SHADOW ? e->value[0] * (float)p.k : 0;
    int pad = (int)ceilf(sigma * 3), w, h;
    uint8_t *px = raw(p, pad, &w, &h);
    size_t n = (size_t)w * (size_t)h;
    if (e->effect == FX_SHADOW) {
        const float *k = e->value + 1;                              /* RGBA */
        for (size_t i = 0; i < n; i++) { uint8_t *q = px + i * 4; float al = q[3] / 255.0f * k[3]; q[0] = byte_of(k[2] * al); q[1] = byte_of(k[1] * al); q[2] = byte_of(k[0] * al); q[3] = byte_of(al); }
    } else if (e->effect == FX_TINT) {
        const float *k = e->value;
        for (size_t i = 0; i < n; i++) { uint8_t *q = px + i * 4; float al = k[3]; q[0] = byte_of(q[0] / 255.0f * k[2] * al); q[1] = byte_of(q[1] / 255.0f * k[1] * al); q[2] = byte_of(q[2] / 255.0f * k[0] * al); q[3] = byte_of(q[3] / 255.0f * al); }
    } else if (e->effect == FX_MATRIX) {
        const float *m = e->value;                                  /* 5 rows (R G B A 1) of 4 columns, on straight colours */
        for (size_t i = 0; i < n; i++) {
            uint8_t *q = px + i * 4;
            float al = q[3] / 255.0f, s[4] = {al > 0 ? q[2] / 255.0f / al : 0, al > 0 ? q[1] / 255.0f / al : 0, al > 0 ? q[0] / 255.0f / al : 0, al}, d[4];
            for (int j = 0; j < 4; j++) { d[j] = s[0] * m[j] + s[1] * m[4 + j] + s[2] * m[8 + j] + s[3] * m[12 + j] + m[16 + j]; d[j] = d[j] < 0 ? 0 : d[j] > 1 ? 1 : d[j]; }
            q[0] = byte_of(d[2] * d[3]); q[1] = byte_of(d[1] * d[3]); q[2] = byte_of(d[0] * d[3]); q[3] = byte_of(d[3]);
        }
    }
    if (pad) px = blur(px, w, h, sigma);
    CGImageRelease(p.img);
    p.img = wrap(px, w, h);
    p.at.x -= (double)pad / p.k; p.at.y -= (double)pad / p.k;
    return p;
}
/* An effect's picture is kept until a value or one of its inputs changes. */
static Pic result(Obj *e) {
    Pic in[4];
    int same = !e->changed && e->last.img;
    for (int i = 0; i < 4; i++) {
        in[i] = picture(e->inputs[i]);
        same &= in[i].img == e->from[i].img && CGPointEqualToPoint(in[i].at, e->from[i].at);
    }
    if (!same) {
        CGImageRelease(e->last.img);
        e->last = effect(e);
        e->changed = 0;
    }
    for (int i = 0; i < 4; i++) { CGImageRelease(e->from[i].img); e->from[i] = in[i]; }
    CGImageRetain(e->last.img);
    return e->last;
}
static Pic picture(Obj *o) {
    Pic p = {0};
    p.k = 1;
    if (!o) return p;
    if (o->k) p.k = o->k;
    if (o->kind == K_OUTPUT) return result(o->a);
    if (o->kind == K_BITMAP && o->fmt != A8) p.img = CGImageRetain(draw_image(o));
    if (o->kind == K_LIST && !CGRectIsNull(o->drawn)) {             /* only what was drawn on */
        CGRect all = CGRectMake(0, 0, o->w, o->h), r = CGRectIntersection(CGRectIntegral(CGRectOffset(o->drawn, o->p0.x, o->p0.y)), all);
        if (!CGRectIsEmpty(r)) { if (!o->cut) o->cut = cut_out(draw_image(o), r, p.k); p.img = CGImageRetain(o->cut); p.at = CGPointMake(r.origin.x - o->p0.x, r.origin.y - o->p0.y); }
    }
    return p;
}
Pic draw_pic(Obj *image) { return picture(image); }
uint8_t *draw_raw(Pic p, int *w, int *h) { return raw(p, 0, w, h); }
CGImageRef draw_wrap(uint8_t *px, int w, int h) { return wrap(px, w, h); }
/* (class, description, bindings, count, maker): the program's own, see pc_effect.m */
FN(f_RegisterEffect) {
    ME;
    const unichar *t = P(2);
    size_t n = 0;
    while (t[n]) n++;
    c->rax = draw_effect_register(c->rdx, [NSString stringWithCharacters:t length:n], c->r9, (uint32_t)A(4), A(5)) ? 0 : E_FAIL_;
}
FN(t_CreateEffect) {
    ME;
    static const struct { uint32_t id; int kind; } known[] = {{0x1feb6d69, FX_BLUR}, {0xc67ea361, FX_SHADOW}, {0x921f03d6, FX_MATRIX}, {0x36312b17, FX_TINT},
        {0x48fc9f51, FX_COMPOSITE}, {0x9daf9369, FX_SCALE}};
    Obj *e = draw_new(K_EFFECT);
    e->effect = FX_OTHER;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) if (known[i].id == R32(c->rdx)) e->effect = known[i].kind;
    int own = draw_effect_known(c->rdx);
    uint64_t out = c->r8;
    if (own) { e->effect = FX_OWN; draw_effect_make(e, own); }
    if (e->effect == FX_OTHER) fprintf(stderr, "[draw] effect %08x is passed through\n", R32(c->rdx));
    if (e->effect == FX_BLUR || e->effect == FX_SHADOW) e->value[0] = 3;
    if (e->effect == FX_SHADOW) e->value[4] = 1;
    if (e->effect == FX_MATRIX) e->value[0] = e->value[5] = e->value[10] = e->value[15] = 1;
    if (e->effect == FX_TINT) for (int i = 0; i < 4; i++) e->value[i] = 1;
    if (e->effect == FX_SCALE) e->value[0] = e->value[1] = e->value[4] = 1;
    W64(out, VA(e));
    OK;
}
FN(e_SetValue) {
    ME;
    uint32_t i = (uint32_t)c->rdx, n = (uint32_t)A(4);
    const void *v = P(3);
    size_t at = 99;
    if (o->effect == FX_BLUR) at = i == 0 ? 0 : 99;
    if (o->effect == FX_SHADOW) at = i == 0 ? 0 : i == 1 ? 1 : 99;
    if (o->effect == FX_OWN) { c->rax = draw_effect_set(o, i, VA(v), n) ? 0 : E_INVALIDARG_; return; }
    if (o->effect == FX_MATRIX || o->effect == FX_TINT || o->effect == FX_COMPOSITE) at = i == 0 ? 0 : 99;
    if (o->effect == FX_SCALE) at = i < 2 ? i * 2 : 99;                /* the scale and its centre */
    if (o->effect == FX_SCALE && i == 2 && n == 4) o->value[4] = (float)*(const uint32_t *)v;
    if (o->effect == FX_BLUR && i == 2 && n == 4 && *(const uint32_t *)v) { static int said; if (!said++) fprintf(stderr, "[draw] a blur with hard edges is drawn with soft ones\n"); }
    o->changed = 1;
    if (at < 32 && v && at * 4 + n <= sizeof o->value) memcpy(o->value + at, v, n);
    OK;
}
FN(e_SetInput) {
    ME;
    uint32_t i = (uint32_t)c->rdx;
    if (i < 4) { Obj *old = o->inputs[i]; o->inputs[i] = draw_keep(O(2)); draw_drop(old); }
}
FN(e_GetInput) { ME; uint32_t i = (uint32_t)c->rdx; W64(c->r8, i < 4 ? VA(draw_keep(o->inputs[i])) : 0); }
FN(e_GetInputCount) { (void)ud; c->rax = 1; }
FN(e_GetOutput) { ME; W64(c->rdx, VA(output_of(o))); }

/* ---- Brushes ---- */
static void brush_props(Obj *b, const float *p) { if (p) { b->opacity = p[0]; b->m = matrix_of(p + 1); } }
FN(t_CreateSolid) { ME; Obj *b = draw_new(K_SOLID); memcpy(b->color, P(1), 16); brush_props(b, FP(2)); W64(c->r9, VA(b)); OK; }
FN(t_CreateStops) {
    ME;
    /* (stops, n, gamma, extend, out), or the newer (stops, n, before, after, precision, extend, interpolation, out) */
    Obj *s = draw_new(K_STOPS);
    const float *v = FP(1);
    s->count = (int)(uint32_t)c->r8;
    s->ext_x = (int)(uint32_t)A(ud ? 6 : 4);
    s->stops = malloc((size_t)s->count * 20);
    memcpy(s->stops, v, (size_t)s->count * 20);
    CGFloat *at = calloc((size_t)s->count, sizeof *at), *col = calloc((size_t)s->count * 4, sizeof *col);
    for (int i = 0; i < s->count; i++) { at[i] = v[i * 5]; for (int k = 0; k < 4; k++) col[i * 4 + k] = v[i * 5 + 1 + k]; }
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    s->gradient = CGGradientCreateWithColorComponents(rgb, col, at, (size_t)s->count);
    CGColorSpaceRelease(rgb);
    free(at); free(col);
    W64(A(ud ? 8 : 5), VA(s));
    OK;
}
FN(t_CreateLinear) {
    ME;
    const float *p = FP(1);
    Obj *b = draw_new(K_LINEAR);
    b->p0 = CGPointMake(p[0], p[1]); b->p1 = CGPointMake(p[2], p[3]);
    brush_props(b, FP(2));
    b->a = draw_keep(O(3));
    W64(A(4), VA(b));
    OK;
}
FN(t_CreateRadial) {
    ME;
    const float *p = FP(1);
    Obj *b = draw_new(K_RADIAL);
    b->p0 = CGPointMake(p[0], p[1]); b->p1 = CGPointMake(p[2], p[3]); b->rx = p[4]; b->ry = p[5];
    brush_props(b, FP(2));
    b->a = draw_keep(O(3));
    W64(A(4), VA(b));
    OK;
}
FN(t_CreateBitmapBrush) {
    ME;
    const uint32_t *p = P(2);
    Obj *b = draw_new(K_BITMAP_BRUSH);
    b->a = draw_keep(O(1));
    if (p) { b->ext_x = (int)p[0]; b->ext_y = (int)p[1]; b->interp = (int)p[2]; } else b->interp = 1;
    brush_props(b, FP(3));
    W64(A(4), VA(b));
    OK;
}
FN(t_CreateImageBrush) {
    ME;
    const uint32_t *p = P(2);
    Obj *b = draw_new(K_IMAGE_BRUSH);
    b->a = draw_keep(O(1));
    if (p) { b->src = rect_of(FP(2)); b->ext_x = (int)p[4]; b->ext_y = (int)p[5]; b->interp = (int)p[6]; }
    brush_props(b, FP(3));
    W64(A(4), VA(b));
    OK;
}
FN(br_SetOpacity) { ME; o->opacity = F(1); }
FN(br_GetOpacity) { ME; memset(&c->xmm[0], 0, 16); c->xmm[0].f[0] = o->opacity; }
FN(br_SetTransform) { ME; o->m = matrix_of(FP(1)); }
FN(br_GetTransform) { ME; put_matrix(P(1), o->m); }
FN(br_SetColor) { ME; memcpy(o->color, P(1), 16); }
FN(br_GetColor) { ME; memcpy(P(1), o->color, 16); c->rax = c->rdx; }
FN(br_SetP0) { ME; o->p0 = point_of(c->rdx); }
FN(br_SetP1) { ME; o->p1 = point_of(c->rdx); }
static void ret_point(CPU64 *c, CGPoint p) { W32F(c->rdx, (float)p.x); W32F(c->rdx + 4, (float)p.y); c->rax = c->rdx; }
FN(br_GetP0) { ME; ret_point(c, o->p0); }
FN(br_GetP1) { ME; ret_point(c, o->p1); }
FN(br_SetRx) { ME; o->rx = F(1); }
FN(br_SetRy) { ME; o->ry = F(1); }
FN(br_GetRx) { ME; memset(&c->xmm[0], 0, 16); c->xmm[0].f[0] = o->rx; }
FN(br_GetRy) { ME; memset(&c->xmm[0], 0, 16); c->xmm[0].f[0] = o->ry; }
FN(br_GetA) { ME; W64(c->rdx, VA(draw_keep(o->a))); }
FN(br_SetA) { ME; Obj *old = o->a; o->a = draw_keep(O(1)); draw_drop(old); }
FN(br_SetExtX) { ME; o->ext_x = (int)c->rdx; }
FN(br_SetExtY) { ME; o->ext_y = (int)c->rdx; }
FN(br_SetInterp) { ME; o->interp = (int)c->rdx; }
FN(br_SetSource) { ME; o->src = rect_of(FP(1)); }
FN(st_Count) { ME; c->rax = (uint32_t)o->count; }
FN(st_Get) { ME; uint32_t n = (uint32_t)c->r8; memcpy(P(1), o->stops, (n < (uint32_t)o->count ? n : (uint32_t)o->count) * 20ul); }
FN(st_Extend) { ME; c->rax = (uint32_t)o->ext_x; }

/* ---- Painting ---- */
static CGContextRef paper(Obj *rt) { return rt->a ? rt->a->cg : NULL; }
void draw_begin(Obj *rt) {
    CGContextRef g = paper(rt);
    CGContextSaveGState(g);
    CGContextConcatCTM(g, rt->t);
    CGContextSetShouldAntialias(g, rt->aa == 0);
    static const CGBlendMode modes[] = {kCGBlendModeNormal, kCGBlendModeCopy, kCGBlendModeDarken, kCGBlendModePlusLighter, kCGBlendModeLighten};
    if (rt->blend > 0 && rt->blend < 5) CGContextSetBlendMode(g, modes[rt->blend]);
    draw_changed(rt->a);
}
void draw_end(Obj *rt) { CGContextRestoreGState(paper(rt)); }
/* A command list has no size of its own: it keeps what was drawn on. */
static void touched(Obj *rt, CGRect r) {
    if (rt->a->kind == K_LIST) rt->a->drawn = CGRectUnion(rt->a->drawn, CGRectApplyAffineTransform(r, rt->t));
}
static void draw_picture(CGContextRef g, CGImageRef img, CGRect to) {
    CGContextSaveGState(g);
    CGContextTranslateCTM(g, to.origin.x, to.origin.y + to.size.height);
    CGContextScaleCTM(g, 1, -1);
    CGContextDrawImage(g, CGRectMake(0, 0, to.size.width, to.size.height), img);
    CGContextRestoreGState(g);
}
/* The brush over everything the clip lets through. */
static void flood(CGContextRef g, Obj *b) {
    CGContextSetAlpha(g, b->opacity);
    CGContextConcatCTM(g, b->m);
    CGGradientDrawingOptions both = kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation;
    if (b->kind == K_LINEAR && b->a) {
        CGContextDrawLinearGradient(g, b->a->gradient, b->p0, b->p1, both);
    } else if (b->kind == K_RADIAL && b->a) {
        if (b->rx <= 0 || b->ry <= 0) return;
        CGContextTranslateCTM(g, b->p0.x, b->p0.y);
        CGContextScaleCTM(g, 1, b->ry / b->rx);
        CGContextDrawRadialGradient(g, b->a->gradient, CGPointMake(b->p1.x, b->p1.y * b->rx / b->ry), 0, CGPointZero, b->rx, both);
    } else if (b->kind == K_BITMAP_BRUSH || b->kind == K_IMAGE_BRUSH) {
        Pic p = picture(b->a);
        if (!p.img) return;
        CGRect r = extent(p);
        if (b->kind == K_IMAGE_BRUSH && b->src.size.width > 0) {
            CGImageRef part = cut_out(p.img, CGRectOffset(b->src, -p.at.x, -p.at.y), p.k);
            if (part) { CGImageRelease(p.img); p.img = part; r = CGRectMake(0, 0, b->src.size.width, b->src.size.height); }
        }
        CGContextSetInterpolationQuality(g, quality(b->interp));
        if (b->ext_x || b->ext_y) {
            CGContextTranslateCTM(g, r.origin.x, r.origin.y + r.size.height);
            CGContextScaleCTM(g, 1, -1);
            CGContextDrawTiledImage(g, CGRectMake(0, 0, r.size.width, r.size.height), p.img);
        } else draw_picture(g, p.img, r);
        CGImageRelease(p.img);
    }
}
static void set_solid(CGContextRef g, Obj *b) {
    CGContextSetRGBFillColor(g, b->color[0], b->color[1], b->color[2], b->color[3] * b->opacity);
    CGContextSetRGBStrokeColor(g, b->color[0], b->color[1], b->color[2], b->color[3] * b->opacity);
}
void draw_fill(Obj *rt, CGPathRef p, int even_odd, Obj *b) {
    CGContextRef g = paper(rt);
    if (!g || !p || !b) return;
    draw_begin(rt);
    touched(rt, CGPathGetBoundingBox(p));
    CGContextAddPath(g, p);
    if (b->kind == K_SOLID) {
        set_solid(g, b);
        if (even_odd) CGContextEOFillPath(g); else CGContextFillPath(g);
    } else if (!CGContextIsPathEmpty(g)) {
        if (even_odd) CGContextEOClip(g); else CGContextClip(g);
        flood(g, b);
    }
    draw_end(rt);
}
static int cap_of(uint32_t v) { return v == 2 ? kCGLineCapRound : v == 1 ? kCGLineCapSquare : kCGLineCapButt; }
static int join_of(uint32_t v) { return v == 2 ? kCGLineJoinRound : v == 1 ? kCGLineJoinBevel : kCGLineJoinMiter; }
/* start cap, end cap, dash cap, join, miter limit, dash style, dash offset */
static int dashes(Obj *s, float width, CGFloat *out) {
    static const float set[5][6] = {{0}, {2, 2}, {0, 2}, {2, 2, 0, 2}, {2, 2, 0, 2, 0, 2}};
    static const int counts[5] = {0, 2, 2, 4, 6};
    uint32_t d = s ? s->style[5] : 0;
    int n = d == 5 ? s->count : d < 5 ? counts[d] : 0;
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) out[i] = (d == 5 ? s->dashes[i] : set[d][i]) * width;
    return n;
}
static void stroke(Obj *rt, CGPathRef p, Obj *b, float width, Obj *s) {
    CGContextRef g = paper(rt);
    if (!g || !p || !b) return;
    draw_begin(rt);
    touched(rt, CGRectInset(CGPathGetBoundingBox(p), -width, -width));
    CGFloat d[32];
    int n = dashes(s, width, d);
    float miter = 10, off = 0;
    if (s) { memcpy(&miter, &s->style[4], 4); memcpy(&off, &s->style[6], 4); }
    CGContextSetLineWidth(g, width);
    CGContextSetLineCap(g, s ? cap_of(n ? s->style[2] : s->style[0]) : kCGLineCapButt);
    CGContextSetLineJoin(g, s ? join_of(s->style[3]) : kCGLineJoinMiter);
    CGContextSetMiterLimit(g, miter < 1 ? 1 : miter);
    if (n) CGContextSetLineDash(g, off * width, d, (size_t)n);
    CGContextAddPath(g, p);
    if (b->kind == K_SOLID) { set_solid(g, b); CGContextStrokePath(g); }
    else { CGContextReplacePathWithStrokedPath(g); if (!CGContextIsPathEmpty(g)) { CGContextClip(g); flood(g, b); } }
    draw_end(rt);
}
static CGPathRef rounded(const float *r) {
    CGRect q = CGRectStandardize(rect_of(r));
    CGFloat x = fmin(r[4], q.size.width / 2), y = fmin(r[5], q.size.height / 2);
    return x > 0 && y > 0 ? CGPathCreateWithRoundedRect(q, x, y, NULL) : CGPathCreateWithRect(q, NULL);
}
static CGPathRef ellipse(const float *e) { return CGPathCreateWithEllipseInRect(CGRectMake(e[0] - e[2], e[1] - e[3], 2 * e[2], 2 * e[3]), NULL); }

FN(t_DrawLine) {
    ME;
    CGPoint p = point_of(c->rdx), q = point_of(c->r8);
    CGMutablePathRef l = CGPathCreateMutable();
    CGPathMoveToPoint(l, NULL, p.x, p.y); CGPathAddLineToPoint(l, NULL, q.x, q.y);
    stroke(o, l, O(3), F(4), O(5));
    CGPathRelease(l);
}
FN(t_DrawRectangle)   { ME; CGPathRef p = CGPathCreateWithRect(rect_of(FP(1)), NULL); stroke(o, p, O(2), F(3), O(4)); CGPathRelease(p); }
FN(t_FillRectangle)   { ME; CGPathRef p = CGPathCreateWithRect(rect_of(FP(1)), NULL); draw_fill(o, p, 0, O(2)); CGPathRelease(p); }
FN(t_DrawRounded)     { ME; CGPathRef p = rounded(FP(1)); stroke(o, p, O(2), F(3), O(4)); CGPathRelease(p); }
FN(t_FillRounded)     { ME; CGPathRef p = rounded(FP(1)); draw_fill(o, p, 0, O(2)); CGPathRelease(p); }
FN(t_DrawEllipse)     { ME; CGPathRef p = ellipse(FP(1)); stroke(o, p, O(2), F(3), O(4)); CGPathRelease(p); }
FN(t_FillEllipse)     { ME; CGPathRef p = ellipse(FP(1)); draw_fill(o, p, 0, O(2)); CGPathRelease(p); }
FN(t_DrawGeometry)    { ME; if (O(1)) stroke(o, O(1)->path, O(2), F(3), O(4)); }
FN(t_FillGeometry)    { ME; if (O(1)) draw_fill(o, O(1)->path, O(1)->fill_mode == 0, O(2)); }

static void bitmap_draw(Obj *rt, Obj *b, const float *dst, float opacity, int interp, const float *src) {
    CGContextRef g = paper(rt);
    if (!g || !b || b->kind != K_BITMAP || b->fmt == A8) return;
    CGImageRef img = CGImageRetain(draw_image(b));
    if (src) {
        CGRect s = rect_of(src);
        if (!CGRectContainsRect(s, CGRectMake(0, 0, b->w, b->h))) { CGImageRef part = cut_out(img, s, b->k); CGImageRelease(img); img = part; }
        if (!img) return;
    }
    CGRect to = dst ? rect_of(dst) : CGRectMake(0, 0, (double)CGImageGetWidth(img) / b->k, (double)CGImageGetHeight(img) / b->k);
    draw_begin(rt);
    touched(rt, to);
    CGContextSetAlpha(g, opacity);
    CGContextSetInterpolationQuality(g, quality(interp));
    draw_picture(g, img, to);
    draw_end(rt);
    CGImageRelease(img);
}
FN(t_DrawBitmap) { ME; bitmap_draw(o, O(1), FP(2), F(3), (int)A(4), FP(5)); }
FN(t_DrawImage) {
    ME;
    CGContextRef g = paper(o);
    Obj *image = O(1);
    if (!g || !image) return;
    const float *off = FP(2), *part = FP(3);
    int interp = (int)A(4), mode = (int)A(5);
    static const CGBlendMode modes[] = {kCGBlendModeNormal, kCGBlendModeDestinationOver, kCGBlendModeSourceIn, kCGBlendModeDestinationIn, kCGBlendModeSourceOut,
        kCGBlendModeDestinationOut, kCGBlendModeSourceAtop, kCGBlendModeDestinationAtop, kCGBlendModeXOR, kCGBlendModePlusLighter, kCGBlendModeCopy, kCGBlendModeCopy, kCGBlendModeNormal};
    Pic p = picture(image);
    if (!p.img) return;
    CGPoint at = p.at;
    if (part) {
        CGRect want = rect_of(part), have = extent(p), r = CGRectIntersection(want, have);
        CGImageRef cut = cut_out(p.img, CGRectOffset(r, -p.at.x, -p.at.y), p.k);
        CGImageRelease(p.img);
        if (!cut) return;
        p.img = cut;
        at = CGPointMake(r.origin.x - want.origin.x, r.origin.y - want.origin.y);
    }
    CGRect to = CGRectMake(at.x + (off ? off[0] : 0), at.y + (off ? off[1] : 0), extent(p).size.width, extent(p).size.height);
    draw_begin(o);
    touched(o, to);
    CGContextSetBlendMode(g, modes[mode >= 0 && mode < 13 ? mode : 0]);
    CGContextSetInterpolationQuality(g, quality(interp));
    draw_picture(g, p.img, to);
    draw_end(o);
    CGImageRelease(p.img);
}
FN(t_FillOpacityMask) {
    ME;
    /* (bitmap, brush, [content,] to, from) */
    CGContextRef g = paper(o);
    Obj *m = O(1), *b = O(2);
    const float *dst = FP(ud ? 3 : 4), *src = FP(ud ? 4 : 5);
    if (!g || !m || !b) return;
    CGImageRef img = CGImageRetain(draw_image(m));
    if (src) { CGImageRef part = cut_out(img, rect_of(src), m->k); CGImageRelease(img); img = part; }
    if (!img) return;
    CGRect to = dst ? rect_of(dst) : CGRectMake(0, 0, (double)CGImageGetWidth(img) / m->k, (double)CGImageGetHeight(img) / m->k);
    draw_begin(o);
    touched(o, to);
    CGContextBeginTransparencyLayerWithRect(g, to, NULL);
    draw_picture(g, img, to);
    CGContextSetBlendMode(g, kCGBlendModeSourceIn);
    CGContextClipToRect(g, to);
    if (b->kind == K_SOLID) { set_solid(g, b); CGContextFillRect(g, to); }
    else { CGContextBeginTransparencyLayer(g, NULL); CGContextSetBlendMode(g, kCGBlendModeNormal); flood(g, b); CGContextEndTransparencyLayer(g); }
    CGContextEndTransparencyLayer(g);
    draw_end(o);
    CGImageRelease(img);
}
FN(t_Clear) {
    ME;
    CGContextRef g = paper(o);
    const float *k = FP(1);
    if (!g) return;
    CGContextSaveGState(g);
    CGContextSetBlendMode(g, kCGBlendModeCopy);
    CGContextSetRGBFillColor(g, k ? k[0] : 0, k ? k[1] : 0, k ? k[2] : 0, k ? k[3] : 0);
    CGContextFillRect(g, CGRectInfinite);
    CGContextRestoreGState(g);
    if (o->a->kind == K_LIST && k && k[3] > 0) o->a->drawn = CGRectMake(-o->a->p0.x, -o->a->p0.y, o->a->w, o->a->h);
    draw_changed(o->a);
}

/* ---- Clips and layers ---- */
static void push(Obj *rt, int kind) {
    if (rt->clips < 256) rt->clip_kind[rt->clips] = (uint8_t)kind;
    rt->clips++;
}
static void pop(Obj *rt) {
    if (rt->clips <= 0 || !paper(rt)) return;
    CGContextRef g = paper(rt);
    int kind = --rt->clips < 256 ? rt->clip_kind[rt->clips] : 0;
    if (kind == 2) {                        /* what was drawn stays as far as the brush covers it */
        Obj *b = rt->fades[--rt->n_fades].brush;
        CGContextSaveGState(g);
        CGContextSetBlendMode(g, kCGBlendModeDestinationIn);
        CGContextBeginTransparencyLayer(g, NULL);
        CGContextSetBlendMode(g, kCGBlendModeNormal);
        CGContextConcatCTM(g, rt->fades[rt->n_fades].t);
        flood(g, b);
        CGContextEndTransparencyLayer(g);
        CGContextRestoreGState(g);
        draw_drop(b);
        rt->fades[rt->n_fades].brush = NULL;
    }
    if (kind) CGContextEndTransparencyLayer(g);
    CGContextRestoreGState(paper(rt));
}
static void clip_path(CGContextRef g, CGAffineTransform t, CGPathRef p, int eo) {
    CGPathRef q = CGPathCreateCopyByTransformingPath(p, &t);
    if (CGPathIsEmpty(q)) CGContextClipToRect(g, CGRectZero);
    else { CGContextAddPath(g, q); if (eo) CGContextEOClip(g); else CGContextClip(g); }
    CGPathRelease(q);
}
FN(t_PushClip) {
    ME;
    CGContextRef g = paper(o);
    if (!g) return;
    CGContextSaveGState(g);
    CGContextClipToRect(g, CGRectApplyAffineTransform(rect_of(FP(1)), o->t));
    push(o, 0);
}
FN(t_PopClip) { ME; pop(o); }
FN(t_PushLayer) {
    ME;
    CGContextRef g = paper(o);
    const uint8_t *p = P(1);
    if (!g) return;
    CGContextSaveGState(g);
    CGRect r = rect_of((const float *)(const void *)p);
    if (r.size.width < 1e6 && r.size.height < 1e6) CGContextClipToRect(g, CGRectApplyAffineTransform(r, o->t));
    Obj *mask = *(Obj *const *)(const void *)(p + 16), *brush = *(Obj *const *)(const void *)(p + 56);
    if (mask) clip_path(g, CGAffineTransformConcat(matrix_of((const float *)(const void *)(p + 28)), o->t), mask->path, mask->fill_mode == 0);
    float opacity;
    memcpy(&opacity, p + 52, 4);
    int fades = 0;
    if (brush && brush->kind == K_SOLID) opacity *= brush->color[3] * brush->opacity;
    else if (brush && o->n_fades < 4) { o->fades[o->n_fades].t = o->t; o->fades[o->n_fades++].brush = draw_keep(brush); fades = 1; }
    else if (brush) fprintf(stderr, "[draw] too many fading layers in each other\n");
    if (opacity < 1 || fades) { CGContextSetAlpha(g, opacity); CGContextBeginTransparencyLayer(g, NULL); push(o, 1 + fades); }
    else push(o, 0);
}
FN(t_CreateLayer) { ME; W64(c->r8, VA(draw_new(K_LAYER))); OK; }

/* ---- Render target ---- */
FN(t_SetTransform) { ME; o->t = matrix_of(FP(1)); }
FN(t_GetTransform) { ME; put_matrix(P(1), o->t); }
FN(t_SetAA) { ME; o->aa = (int)c->rdx; }
FN(t_GetAA) { ME; c->rax = (uint32_t)o->aa; }
FN(t_SetTextAA) { ME; o->text_aa = (int)c->rdx; }
FN(t_GetTextAA) { ME; c->rax = (uint32_t)o->text_aa; }
FN(t_SetTags) { ME; o->tags[0] = c->rdx; o->tags[1] = c->r8; }
FN(t_GetTags) { ME; if (c->rdx) W64(c->rdx, o->tags[0]); if (c->r8) W64(c->r8, o->tags[1]); }
FN(t_SetBlend) { ME; o->blend = (int)c->rdx; }
FN(t_GetBlend) { ME; c->rax = (uint32_t)o->blend; }
FN(t_SetUnit) { ME; o->unit_mode = (int)c->rdx; }
FN(t_GetUnit) { ME; c->rax = (uint32_t)o->unit_mode; }
FN(t_BeginDraw) { ME; o->t = o->t; }
FN(t_EndDraw) {
    ME;
    while (o->clips) pop(o);
    if (o->a) upload(o->a);
    if (c->rdx) W64(c->rdx, 0);
    if (c->r8) W64(c->r8, 0);
    OK;
}
FN(t_Flush) { ME; if (o->a) upload(o->a); if (c->rdx) W64(c->rdx, 0); if (c->r8) W64(c->r8, 0); OK; }
FN(t_SetDpi) { ME; o->dpi = F(1) > 0 ? F(1) : 96; }
FN(t_GetDpi) { ME; W32F(c->rdx, o->dpi); W32F(c->r8, o->dpi); }
FN(t_GetSize) { ME; W32F(c->rdx, o->a ? (float)o->a->w : 0); W32F(c->rdx + 4, o->a ? (float)o->a->h : 0); c->rax = c->rdx; }
FN(t_GetPixelSize) { ME; W32(c->rdx, o->a ? (uint32_t)o->a->w : 0); W32(c->rdx + 4, o->a ? (uint32_t)o->a->h : 0); c->rax = c->rdx; }
FN(t_GetPixelFormat) { ME; W32(c->rdx, o->a ? (uint32_t)o->a->fmt : 0); W32(c->rdx + 4, o->a ? (uint32_t)o->a->alpha : 0); c->rax = c->rdx; }
FN(t_MaxSize) { (void)ud; c->rax = 16384; }
FN(t_Yes) { (void)ud; c->rax = 1; }
FN(t_SetTarget) {
    ME;
    Obj *to = O(1), *old = o->a;
    if (to == old) return;
    while (o->clips) pop(o);
    if (old) upload(old);
    if (to && to->kind == K_LIST && !to->cg) {                      /* as large as the window, and some room on every side */
        enum { ROOM = 256 };
        int w = (o->w ? o->w : 2048) + 2 * ROOM, h = (o->h ? o->h : 2048) + 2 * ROOM;
        Obj *p = bitmap_at(w, h, BGRA8, 1, pc_window_scale());
        to->k = p->k;
        to->cg = p->cg; to->px = p->px; to->w = w; to->h = h; to->fmt = BGRA8; to->alpha = 1;
        p->cg = NULL; p->px = NULL;
        draw_drop(p);
        to->p0 = CGPointMake(ROOM, ROOM);
        CGContextTranslateCTM(to->cg, ROOM, ROOM);
    }
    if (to && to->tex) { o->w = to->w; o->h = to->h; }
    o->a = draw_keep(to);
    draw_drop(old);
}
FN(t_GetTarget) { ME; W64(c->rdx, VA(draw_keep(o->a))); }
FN(t_CreateList) { ME; W64(c->rdx, VA(draw_new(K_LIST))); OK; }
FN(t_CreateCompatible) {
    ME;
    const float *s = FP(1);
    const uint32_t *px = P(2);
    Obj *t = draw_new(K_COMPATIBLE);
    int w = px ? (int)px[0] : s ? (int)ceilf(s[0]) : o->a ? o->a->w : 1, h = px ? (int)px[1] : s ? (int)ceilf(s[1]) : o->a ? o->a->h : 1;
    t->a = bitmap_at(w, h, BGRA8, 1, pc_window_scale());
    W64(A(5), VA(t));
    OK;
}
FN(t_GetBitmap) { ME; W64(c->rdx, VA(draw_keep(o->a))); OK; }
FN(t_Bounds) {
    ME;
    Pic p = picture(O(1));
    CGRect r = p.img ? extent(p) : CGRectZero;
    CGImageRelease(p.img);
    put_rect(P(2), ud ? CGRectApplyAffineTransform(r, o->t) : r);
    OK;
}
FN(t_GetDevice) { ME; W64(c->rdx, VA(draw_keep(o->b))); }
FN(t_SaveState) { ME; Obj *s = O(1); if (s) { s->t = o->t; s->aa = o->aa; s->text_aa = o->text_aa; s->blend = o->blend; s->unit_mode = o->unit_mode; } }
FN(t_RestoreState) { ME; Obj *s = O(1); if (s) { o->t = s->t; o->aa = s->aa; o->text_aa = s->text_aa; o->blend = s->blend; o->unit_mode = s->unit_mode; } }
FN(t_DrawText) {
    ME;
    /* (text, length, format, rectangle, brush, options, measuring) */
    const float *r = FP(4);
    Obj *l = draw_layout_new(P(1), (int)(uint32_t)c->r8, O(3), r[2] - r[0], r[3] - r[1]);
    draw_layout(o, CGPointMake(r[0], r[1]), l, O(5), (int)A(6));
    draw_drop(l);
}
FN(t_DrawText4) {
    ME;                                                             /* (text, length, format, rectangle, brush, svg style, palette, options, measuring) */
    const float *r = FP(4);
    Obj *l = draw_layout_new(P(1), (int)(uint32_t)c->r8, O(3), r[2] - r[0], r[3] - r[1]);
    draw_layout(o, CGPointMake(r[0], r[1]), l, O(5), (int)A(8));
    draw_drop(l);
}
FN(t_DrawLayout4) { ME; draw_layout(o, point_of(c->rdx), O(2), O(3), (int)A(6)); }
FN(t_DrawGlyphs) {
    ME;                                                             /* (origin, run, brush, mode) */
    uint64_t run = c->r8;
    Obj *face = (Obj *)(uintptr_t)R64(run);
    float size;
    if (!face || face->kind != K_FACE) return;
    memcpy(&size, (void *)(uintptr_t)(run + 8), 4);
    CGPathRef p = draw_glyphs(face, size, (void *)(uintptr_t)R64(run + 16), (void *)(uintptr_t)R64(run + 24), (void *)(uintptr_t)R64(run + 32), R32(run + 12));
    CGPoint at = point_of(c->rdx);
    CGAffineTransform m = CGAffineTransformMakeTranslation(at.x, at.y);
    CGPathRef q = CGPathCreateCopyByTransformingPath(p, &m);
    draw_fill(o, q, 0, O(3));
    CGPathRelease(p); CGPathRelease(q);
}
FN(t_DrawLayout) { ME; draw_layout(o, point_of(c->rdx), O(2), O(3), (int)A(4)); }

/* ---- SVG ---- */
FN(t_CreateSvg) {
    ME;                                                             /* (stream, size of the view, out) */
    uint64_t out = c->r9;
    CGPoint view = point_of(c->r8);
    CFDataRef d = c->rdx ? draw_stream(c, c->rdx) : NULL;
    W64(out, VA(draw_svg_new(d, (float)view.x, (float)view.y)));
    if (d) CFRelease(d);
    OK;
}
FN(t_DrawSvg) {
    ME;
    CGContextRef g = paper(o);
    Obj *s = O(1);
    if (!g || !s) return;
    double scale = sqrt(fabs(o->t.a * o->t.d - o->t.b * o->t.c));
    CGImageRef i = draw_svg(s, (scale > 0 ? scale : 1) * (o->a->k ? o->a->k : 1));
    if (!i) return;
    CGRect to = CGRectMake(0, 0, s->max_w, s->max_h);
    draw_begin(o);
    touched(o, to);
    CGContextSetInterpolationQuality(g, kCGInterpolationHigh);
    draw_picture(g, i, to);
    draw_end(o);
    CGImageRelease(i);
}

/* ---- Geometry ---- */
static Obj *geometry(int shape, CGPathRef p) { Obj *g = draw_new(K_GEOMETRY); g->shape = shape; g->path = p; g->fill_mode = 1; return g; }
FN(f_Rectangle) { ME; Obj *g = geometry(1, CGPathCreateWithRect(rect_of(FP(1)), NULL)); memcpy(g->def, P(1), 16); W64(c->r8, VA(g)); OK; }
FN(f_Rounded)   { ME; Obj *g = geometry(2, rounded(FP(1))); memcpy(g->def, P(1), 24); W64(c->r8, VA(g)); OK; }
FN(f_Ellipse)   { ME; Obj *g = geometry(3, ellipse(FP(1))); memcpy(g->def, P(1), 16); W64(c->r8, VA(g)); OK; }
FN(f_Group) {
    ME;
    CGMutablePathRef p = CGPathCreateMutable();
    Obj *const *list = P(2);
    for (uint32_t i = 0; i < (uint32_t)c->r9; i++) if (list[i] && list[i]->path) CGPathAddPath(p, NULL, list[i]->path);
    Obj *g = geometry(4, p);
    g->fill_mode = (int)c->rdx;
    W64(A(4), VA(g));
    OK;
}
FN(f_Transformed) {
    ME;
    CGAffineTransform t = matrix_of(FP(2));
    Obj *g = geometry(5, CGPathCreateCopyByTransformingPath(O(1)->path, &t));
    g->fill_mode = O(1)->fill_mode;
    g->a = draw_keep(O(1));
    g->t = t;
    W64(c->r9, VA(g));
    OK;
}
FN(f_Path) { ME; W64(c->rdx, VA(geometry(6, CGPathCreateMutable()))); OK; }
FN(f_Stroke) {
    ME;
    Obj *s = draw_new(K_STROKE);
    memcpy(s->style, P(1), 28);
    s->count = (int)(uint32_t)c->r9;
    if (s->count && c->r8) { s->dashes = malloc((size_t)s->count * 4); memcpy(s->dashes, P(2), (size_t)s->count * 4); } else s->count = 0;
    W64(A(4), VA(s));
    OK;
}
FN(f_State) { ME; W64(A(3), VA(draw_new(K_STATE))); OK; }
FN(f_Device) { ME; Obj *d = draw_new(K_DEVICE); W64(c->r8, VA(d)); OK; }
FN(d_Context) { ME; Obj *t = draw_new(K_TARGET); t->b = draw_keep(o); W64(c->r8, VA(t)); OK; }
FN(f_Dpi) { ME; W32F(c->rdx, 96); W32F(c->r8, 96); }

static CGPathRef moved(CGPathRef p, const float *m) { CGAffineTransform t = matrix_of(m); return CGPathCreateCopyByTransformingPath(p, &t); }
static CGPathRef widened(Obj *g, float width, Obj *s) {
    CGFloat d[32], miter = 10;
    int n = dashes(s, width, d);
    CGPathRef p = CGPathRetain(g->path);
    if (n) { CGPathRef q = CGPathCreateCopyByDashingPath(p, NULL, 0, d, (size_t)n); CGPathRelease(p); p = q; }
    CGPathRef w = CGPathCreateCopyByStrokingPath(p, NULL, width, s ? cap_of(s->style[n ? 2 : 0]) : kCGLineCapButt, s ? join_of(s->style[3]) : kCGLineJoinMiter, miter);
    CGPathRelease(p);
    return w;
}
FN(g_Bounds) { ME; CGPathRef p = moved(o->path, FP(1)); put_rect(P(2), CGPathGetPathBoundingBox(p)); CGPathRelease(p); OK; }
FN(g_WideBounds) { ME; CGPathRef w = widened(o, F(1), O(2)), p = moved(w, FP(3)); put_rect(P(5), CGPathGetPathBoundingBox(p)); CGPathRelease(w); CGPathRelease(p); OK; }
FN(g_StrokeContains) { ME; CGPathRef w = widened(o, F(2), O(3)), p = moved(w, FP(4)); W32(A(6), CGPathContainsPoint(p, NULL, point_of(c->rdx), false)); CGPathRelease(w); CGPathRelease(p); OK; }
FN(g_FillContains) { ME; CGPathRef p = moved(o->path, FP(2)); W32(A(4), CGPathContainsPoint(p, NULL, point_of(c->rdx), o->fill_mode == 0)); CGPathRelease(p); OK; }
static void into(Obj *sink, CGPathRef p) { if (sink && sink->kind == K_SINK && sink->building) CGPathAddPath(sink->building, NULL, p); else fprintf(stderr, "[draw] a sink of the program's own gets nothing\n"); }
FN(g_Combine) {
    ME;
    CGPathRef b = moved(O(1)->path, FP(3)), r = NULL;
    bool eo = o->fill_mode == 0;
    switch ((uint32_t)c->r8) {
        case 0: r = CGPathCreateCopyByUnioningPath(o->path, b, eo); break;
        case 1: r = CGPathCreateCopyByIntersectingPath(o->path, b, eo); break;
        case 2: r = CGPathCreateCopyBySymmetricDifferenceOfPath(o->path, b, eo); break;
        default: r = CGPathCreateCopyBySubtractingPath(o->path, b, eo);
    }
    into(O(5), r);
    CGPathRelease(b); CGPathRelease(r);
    OK;
}
FN(g_Outline) { ME; CGPathRef p = moved(o->path, FP(1)), r = CGPathCreateCopyByNormalizing(p, o->fill_mode == 0); into(O(3), r); CGPathRelease(p); CGPathRelease(r); OK; }
FN(g_Widen) { ME; CGPathRef w = widened(o, F(1), O(2)), p = moved(w, FP(3)); into(O(5), p); CGPathRelease(w); CGPathRelease(p); OK; }
FN(g_Simplify) { ME; CGPathRef p = moved(o->path, FP(2)); into(O(4), p); CGPathRelease(p); OK; }
FN(g_Def) { ME; static const int n[] = {0, 16, 24, 16}; if (o->shape >= 1 && o->shape <= 3) memcpy(P(1), o->def, (size_t)n[o->shape]); else if (o->shape == 5) W64(c->rdx, VA(draw_keep(o->a))); }
/* Slot 17 is Open for a path, and the shape's own description for the others. */
FN(g_Open) {
    ME;
    if (o->shape != 6) { if (o->shape == 4) c->rax = (uint32_t)o->fill_mode; else g_Def(c, ud); return; }
    Obj *s = draw_new(K_SINK);
    s->a = draw_keep(o);
    s->building = CGPathCreateMutable();
    s->fill_mode = 0;                                               /* D2D's own default: alternate */
    W64(c->rdx, VA(s));
    OK;
}
FN(s_FillMode) { ME; o->fill_mode = (int)c->rdx; }
FN(s_Begin) { ME; CGPoint p = point_of(c->rdx); CGPathMoveToPoint(o->building, NULL, p.x, p.y); o->begin = (int)c->r8; }
FN(s_Lines) { ME; const float *p = FP(1); for (uint32_t i = 0; i < (uint32_t)c->r8; i++, p += 2) CGPathAddLineToPoint(o->building, NULL, p[0], p[1]); }
static void bezier(Obj *o, const float *p) { CGPathAddCurveToPoint(o->building, NULL, p[0], p[1], p[2], p[3], p[4], p[5]); }
FN(s_Beziers) { ME; for (uint32_t i = 0; i < (uint32_t)c->r8; i++) bezier(o, FP(1) + 6 * i); }
FN(s_End) { ME; if ((uint32_t)c->rdx == 1) CGPathCloseSubpath(o->building); }
FN(s_Close) {
    ME;
    if (o->a && o->building) { CGPathRelease(o->a->path); o->a->path = CGPathCreateCopy(o->building); o->a->fill_mode = o->fill_mode; }
    OK;
}
FN(s_Line) { ME; CGPoint p = point_of(c->rdx); CGPathAddLineToPoint(o->building, NULL, p.x, p.y); }
FN(s_Bezier) { ME; bezier(o, FP(1)); }
FN(s_Quad) { ME; const float *p = FP(1); CGPathAddQuadCurveToPoint(o->building, NULL, p[0], p[1], p[2], p[3]); }
FN(s_Quads) { ME; const float *p = FP(1); for (uint32_t i = 0; i < (uint32_t)c->r8; i++, p += 4) CGPathAddQuadCurveToPoint(o->building, NULL, p[0], p[1], p[2], p[3]); }
/* An arc given by its ends, as in SVG: end, radii, turn of the ellipse in degrees, direction (1 clockwise), large or small. */
FN(s_Arc) {
    ME;
    const float *v = FP(1);
    uint32_t dir, large;
    memcpy(&dir, v + 5, 4); memcpy(&large, v + 6, 4);
    CGPoint s = CGPathGetCurrentPoint(o->building), e = CGPointMake(v[0], v[1]);
    double rx = fabs(v[2]), ry = fabs(v[3]), f = v[4] * M_PI / 180;
    if (rx < 1e-6 || ry < 1e-6 || (s.x == e.x && s.y == e.y)) { CGPathAddLineToPoint(o->building, NULL, e.x, e.y); return; }
    double dx = (s.x - e.x) / 2, dy = (s.y - e.y) / 2, x1 = cos(f) * dx + sin(f) * dy, y1 = -sin(f) * dx + cos(f) * dy;
    double k = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
    if (k > 1) { rx *= sqrt(k); ry *= sqrt(k); }
    double num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    double q = sqrt(num > 0 ? num / den : 0) * ((large != 0) == (dir != 0) ? -1 : 1), cx1 = q * rx * y1 / ry, cy1 = -q * ry * x1 / rx;
    double cx = cos(f) * cx1 - sin(f) * cy1 + (s.x + e.x) / 2, cy = sin(f) * cx1 + cos(f) * cy1 + (s.y + e.y) / 2;
    double a0 = atan2((y1 - cy1) / ry, (x1 - cx1) / rx), a1 = atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx), d = a1 - a0;
    if (dir && d < 0) d += 2 * M_PI;
    if (!dir && d > 0) d -= 2 * M_PI;
    CGAffineTransform t = CGAffineTransformScale(CGAffineTransformRotate(CGAffineTransformMakeTranslation(cx, cy), f), rx, ry);
    CGPathAddRelativeArc(o->building, &t, 0, 0, 1, a0, d);
}
FN(ss_Get) { ME; c->rax = o->style[(uintptr_t)ud]; }
FN(ss_GetF) { ME; memset(&c->xmm[0], 0, 16); memcpy(&c->xmm[0].f[0], &o->style[(uintptr_t)ud], 4); }

/* ---- The tables ---- */
void draw_with(Kind k, int slot, const char *name, RTShimFn fn, uintptr_t ud) { tables[k][slot] = rt_alloc_dynamic_thunk(name, fn, (void *)ud); }
static void register_all(void) {
    static int done;
    if (done++) return;
#define S(slot, name, fn) draw_set(k, slot, name, fn)
    Kind k = K_FACTORY;
    draw_table(k, "ID2D1Factory1", 40);
    S(3, "ID2D1Factory::ReloadSystemMetrics", nothing); S(4, "ID2D1Factory::GetDesktopDpi", f_Dpi); S(5, "ID2D1Factory::CreateRectangleGeometry", f_Rectangle);
    S(6, "ID2D1Factory::CreateRoundedRectangleGeometry", f_Rounded); S(7, "ID2D1Factory::CreateEllipseGeometry", f_Ellipse); S(8, "ID2D1Factory::CreateGeometryGroup", f_Group);
    S(9, "ID2D1Factory::CreateTransformedGeometry", f_Transformed); S(10, "ID2D1Factory::CreatePathGeometry", f_Path); S(11, "ID2D1Factory::CreateStrokeStyle", f_Stroke);
    S(12, "ID2D1Factory::CreateDrawingStateBlock", f_State); S(17, "ID2D1Factory1::CreateDevice", f_Device); S(18, "ID2D1Factory1::CreateStrokeStyle", f_Stroke);
    S(19, "ID2D1Factory1::CreatePathGeometry", f_Path); S(20, "ID2D1Factory1::CreateDrawingStateBlock", f_State);
    S(23, "ID2D1Factory1::RegisterEffectFromString", f_RegisterEffect);
    k = K_DEVICE;
    draw_table(k, "ID2D1Device", 12);
    S(3, "ID2D1Resource::GetFactory", get_factory); S(4, "ID2D1Device::CreateDeviceContext", d_Context); S(6, "ID2D1Device::SetMaximumTextureMemory", nothing); S(8, "ID2D1Device::ClearResources", nothing);
    k = K_TARGET;
    draw_table(k, "ID2D1DeviceContext", 92);
    S(3, "ID2D1Resource::GetFactory", get_factory); S(4, "ID2D1RenderTarget::CreateBitmap", t_CreateBitmap); S(5, "ID2D1RenderTarget::CreateBitmapFromWicBitmap", t_CreateBitmapFromWic);
    S(7, "ID2D1RenderTarget::CreateBitmapBrush", t_CreateBitmapBrush); S(8, "ID2D1RenderTarget::CreateSolidColorBrush", t_CreateSolid); S(9, "ID2D1RenderTarget::CreateGradientStopCollection", t_CreateStops);
    S(10, "ID2D1RenderTarget::CreateLinearGradientBrush", t_CreateLinear); S(11, "ID2D1RenderTarget::CreateRadialGradientBrush", t_CreateRadial);
    S(12, "ID2D1RenderTarget::CreateCompatibleRenderTarget", t_CreateCompatible); S(13, "ID2D1RenderTarget::CreateLayer", t_CreateLayer);
    S(15, "ID2D1RenderTarget::DrawLine", t_DrawLine); S(16, "ID2D1RenderTarget::DrawRectangle", t_DrawRectangle); S(17, "ID2D1RenderTarget::FillRectangle", t_FillRectangle);
    S(18, "ID2D1RenderTarget::DrawRoundedRectangle", t_DrawRounded); S(19, "ID2D1RenderTarget::FillRoundedRectangle", t_FillRounded); S(20, "ID2D1RenderTarget::DrawEllipse", t_DrawEllipse);
    S(21, "ID2D1RenderTarget::FillEllipse", t_FillEllipse); S(22, "ID2D1RenderTarget::DrawGeometry", t_DrawGeometry); S(23, "ID2D1RenderTarget::FillGeometry", t_FillGeometry);
    S(25, "ID2D1RenderTarget::FillOpacityMask", t_FillOpacityMask); S(26, "ID2D1RenderTarget::DrawBitmap", t_DrawBitmap); S(27, "ID2D1RenderTarget::DrawText", t_DrawText);
    S(28, "ID2D1RenderTarget::DrawTextLayout", t_DrawLayout); S(29, "ID2D1RenderTarget::DrawGlyphRun", t_DrawGlyphs); S(30, "ID2D1RenderTarget::SetTransform", t_SetTransform); S(31, "ID2D1RenderTarget::GetTransform", t_GetTransform);
    S(32, "ID2D1RenderTarget::SetAntialiasMode", t_SetAA); S(33, "ID2D1RenderTarget::GetAntialiasMode", t_GetAA); S(34, "ID2D1RenderTarget::SetTextAntialiasMode", t_SetTextAA);
    S(35, "ID2D1RenderTarget::GetTextAntialiasMode", t_GetTextAA); S(36, "ID2D1RenderTarget::SetTextRenderingParams", nothing); S(38, "ID2D1RenderTarget::SetTags", t_SetTags);
    S(39, "ID2D1RenderTarget::GetTags", t_GetTags); S(40, "ID2D1RenderTarget::PushLayer", t_PushLayer); S(41, "ID2D1RenderTarget::PopLayer", t_PopClip); S(42, "ID2D1RenderTarget::Flush", t_Flush);
    S(43, "ID2D1RenderTarget::SaveDrawingState", t_SaveState); S(44, "ID2D1RenderTarget::RestoreDrawingState", t_RestoreState); S(45, "ID2D1RenderTarget::PushAxisAlignedClip", t_PushClip);
    S(46, "ID2D1RenderTarget::PopAxisAlignedClip", t_PopClip); S(47, "ID2D1RenderTarget::Clear", t_Clear); S(48, "ID2D1RenderTarget::BeginDraw", t_BeginDraw); S(49, "ID2D1RenderTarget::EndDraw", t_EndDraw);
    S(50, "ID2D1RenderTarget::GetPixelFormat", t_GetPixelFormat); S(51, "ID2D1RenderTarget::SetDpi", t_SetDpi); S(52, "ID2D1RenderTarget::GetDpi", t_GetDpi); S(53, "ID2D1RenderTarget::GetSize", t_GetSize);
    S(54, "ID2D1RenderTarget::GetPixelSize", t_GetPixelSize); S(55, "ID2D1RenderTarget::GetMaximumBitmapSize", t_MaxSize); S(56, "ID2D1RenderTarget::IsSupported", t_Yes);
    draw_with(k, 57, "ID2D1DeviceContext::CreateBitmap", t_CreateBitmap, 1); S(58, "ID2D1DeviceContext::CreateBitmapFromWicBitmap", t_CreateBitmapFromWic);
    S(62, "ID2D1DeviceContext::CreateBitmapFromDxgiSurface", t_CreateBitmapFromSurface); S(63, "ID2D1DeviceContext::CreateEffect", t_CreateEffect);
    draw_with(k, 64, "ID2D1DeviceContext::CreateGradientStopCollection", t_CreateStops, 1); S(65, "ID2D1DeviceContext::CreateImageBrush", t_CreateImageBrush);
    S(66, "ID2D1DeviceContext::CreateBitmapBrush", t_CreateBitmapBrush); S(67, "ID2D1DeviceContext::CreateCommandList", t_CreateList); S(68, "ID2D1DeviceContext::IsDxgiFormatSupported", t_Yes);
    S(69, "ID2D1DeviceContext::IsBufferPrecisionSupported", t_Yes); S(70, "ID2D1DeviceContext::GetImageLocalBounds", t_Bounds); draw_with(k, 71, "ID2D1DeviceContext::GetImageWorldBounds", t_Bounds, 1);
    S(73, "ID2D1DeviceContext::GetDevice", t_GetDevice); S(74, "ID2D1DeviceContext::SetTarget", t_SetTarget); S(75, "ID2D1DeviceContext::GetTarget", t_GetTarget);
    S(76, "ID2D1DeviceContext::SetRenderingControls", nothing); S(78, "ID2D1DeviceContext::SetPrimitiveBlend", t_SetBlend); S(79, "ID2D1DeviceContext::GetPrimitiveBlend", t_GetBlend);
    S(80, "ID2D1DeviceContext::SetUnitMode", t_SetUnit); S(81, "ID2D1DeviceContext::GetUnitMode", t_GetUnit); S(83, "ID2D1DeviceContext::DrawImage", t_DrawImage);
    S(85, "ID2D1DeviceContext::DrawBitmap", t_DrawBitmap); S(86, "ID2D1DeviceContext::PushLayer", t_PushLayer); S(87, "ID2D1DeviceContext::InvalidateEffectInputRectangle", nothing);
    draw_with(k, 91, "ID2D1DeviceContext::FillOpacityMask", t_FillOpacityMask, 1);
    k = K_BITMAP;
    draw_table(k, "ID2D1Bitmap1", 16);
    S(3, "ID2D1Resource::GetFactory", get_factory); S(4, "ID2D1Bitmap::GetSize", b_GetSize); S(5, "ID2D1Bitmap::GetPixelSize", b_GetPixelSize); S(6, "ID2D1Bitmap::GetPixelFormat", b_GetPixelFormat);
    S(7, "ID2D1Bitmap::GetDpi", b_GetDpi); S(8, "ID2D1Bitmap::CopyFromBitmap", b_CopyFromBitmap); S(9, "ID2D1Bitmap::CopyFromRenderTarget", b_CopyFromTarget); S(10, "ID2D1Bitmap::CopyFromMemory", b_CopyFromMemory);
    S(12, "ID2D1Bitmap1::GetOptions", b_GetOptions); S(14, "ID2D1Bitmap1::Map", b_Map); S(15, "ID2D1Bitmap1::Unmap", nothing);
    k = K_LIST;
    draw_table(k, "ID2D1CommandList", 6);
    S(3, "ID2D1Resource::GetFactory", get_factory); S(5, "ID2D1CommandList::Close", nothing);
    k = K_OUTPUT;
    draw_table(k, "ID2D1Image", 8);
    S(3, "ID2D1Resource::GetFactory", get_factory);
    k = K_EFFECT;
    draw_table(k, "ID2D1Effect", 19);
    S(9, "ID2D1Properties::SetValue", e_SetValue); S(14, "ID2D1Effect::SetInput", e_SetInput); S(15, "ID2D1Effect::SetInputCount", nothing); S(16, "ID2D1Effect::GetInput", e_GetInput);
    S(17, "ID2D1Effect::GetInputCount", e_GetInputCount); S(18, "ID2D1Effect::GetOutput", e_GetOutput);
    static const Kind brushes[] = {K_SOLID, K_LINEAR, K_RADIAL, K_BITMAP_BRUSH, K_IMAGE_BRUSH};
    static const char *const bn[] = {"ID2D1SolidColorBrush", "ID2D1LinearGradientBrush", "ID2D1RadialGradientBrush", "ID2D1BitmapBrush1", "ID2D1ImageBrush"};
    for (int i = 0; i < 5; i++) {
        k = brushes[i];
        draw_table(k, bn[i], 20);
        S(3, "ID2D1Resource::GetFactory", get_factory); S(4, "ID2D1Brush::SetOpacity", br_SetOpacity); S(5, "ID2D1Brush::SetTransform", br_SetTransform);
        S(6, "ID2D1Brush::GetOpacity", br_GetOpacity); S(7, "ID2D1Brush::GetTransform", br_GetTransform);
    }
    k = K_SOLID; S(8, "ID2D1SolidColorBrush::SetColor", br_SetColor); S(9, "ID2D1SolidColorBrush::GetColor", br_GetColor);
    k = K_LINEAR; S(8, "ID2D1LinearGradientBrush::SetStartPoint", br_SetP0); S(9, "ID2D1LinearGradientBrush::SetEndPoint", br_SetP1); S(10, "ID2D1LinearGradientBrush::GetStartPoint", br_GetP0);
    S(11, "ID2D1LinearGradientBrush::GetEndPoint", br_GetP1); S(12, "ID2D1LinearGradientBrush::GetGradientStopCollection", br_GetA);
    k = K_RADIAL; S(8, "ID2D1RadialGradientBrush::SetCenter", br_SetP0); S(9, "ID2D1RadialGradientBrush::SetGradientOriginOffset", br_SetP1); S(10, "ID2D1RadialGradientBrush::SetRadiusX", br_SetRx);
    S(11, "ID2D1RadialGradientBrush::SetRadiusY", br_SetRy); S(12, "ID2D1RadialGradientBrush::GetCenter", br_GetP0); S(13, "ID2D1RadialGradientBrush::GetGradientOriginOffset", br_GetP1);
    S(14, "ID2D1RadialGradientBrush::GetRadiusX", br_GetRx); S(15, "ID2D1RadialGradientBrush::GetRadiusY", br_GetRy); S(16, "ID2D1RadialGradientBrush::GetGradientStopCollection", br_GetA);
    k = K_BITMAP_BRUSH; S(8, "ID2D1BitmapBrush::SetExtendModeX", br_SetExtX); S(9, "ID2D1BitmapBrush::SetExtendModeY", br_SetExtY); S(10, "ID2D1BitmapBrush::SetInterpolationMode", br_SetInterp);
    S(11, "ID2D1BitmapBrush::SetBitmap", br_SetA); S(15, "ID2D1BitmapBrush::GetBitmap", br_GetA); S(16, "ID2D1BitmapBrush1::SetInterpolationMode1", br_SetInterp);
    k = K_IMAGE_BRUSH; S(8, "ID2D1ImageBrush::SetImage", br_SetA); S(9, "ID2D1ImageBrush::SetExtendModeX", br_SetExtX); S(10, "ID2D1ImageBrush::SetExtendModeY", br_SetExtY);
    S(11, "ID2D1ImageBrush::SetInterpolationMode", br_SetInterp); S(12, "ID2D1ImageBrush::SetSourceRectangle", br_SetSource); S(13, "ID2D1ImageBrush::GetImage", br_GetA);
    k = K_STOPS;
    draw_table(k, "ID2D1GradientStopCollection1", 14);
    S(3, "ID2D1Resource::GetFactory", get_factory); S(4, "ID2D1GradientStopCollection::GetGradientStopCount", st_Count); S(5, "ID2D1GradientStopCollection::GetGradientStops", st_Get);
    S(6, "ID2D1GradientStopCollection::GetColorInterpolationGamma", nothing); S(7, "ID2D1GradientStopCollection::GetExtendMode", st_Extend);
    k = K_GEOMETRY;
    draw_table(k, "ID2D1Geometry", 22);
    S(3, "ID2D1Resource::GetFactory", get_factory); S(4, "ID2D1Geometry::GetBounds", g_Bounds); S(5, "ID2D1Geometry::GetWidenedBounds", g_WideBounds); S(6, "ID2D1Geometry::StrokeContainsPoint", g_StrokeContains);
    S(7, "ID2D1Geometry::FillContainsPoint", g_FillContains); S(9, "ID2D1Geometry::Simplify", g_Simplify); S(11, "ID2D1Geometry::CombineWithGeometry", g_Combine); S(12, "ID2D1Geometry::Outline", g_Outline);
    S(16, "ID2D1Geometry::Widen", g_Widen); S(17, "ID2D1PathGeometry::Open", g_Open);
    k = K_SINK;
    draw_table(k, "ID2D1GeometrySink", 15);
    S(3, "ID2D1GeometrySink::SetFillMode", s_FillMode); S(4, "ID2D1GeometrySink::SetSegmentFlags", nothing); S(5, "ID2D1GeometrySink::BeginFigure", s_Begin); S(6, "ID2D1GeometrySink::AddLines", s_Lines);
    S(7, "ID2D1GeometrySink::AddBeziers", s_Beziers); S(8, "ID2D1GeometrySink::EndFigure", s_End); S(9, "ID2D1GeometrySink::Close", s_Close); S(10, "ID2D1GeometrySink::AddLine", s_Line);
    S(11, "ID2D1GeometrySink::AddBezier", s_Bezier); S(12, "ID2D1GeometrySink::AddQuadraticBezier", s_Quad); S(13, "ID2D1GeometrySink::AddQuadraticBeziers", s_Quads); S(14, "ID2D1GeometrySink::AddArc", s_Arc);
    k = K_STROKE;
    draw_table(k, "ID2D1StrokeStyle1", 14);
    S(3, "ID2D1Resource::GetFactory", get_factory);
    static const int slots[7][2] = {{4, 0}, {5, 1}, {6, 2}, {7, 4}, {8, 3}, {9, 6}, {10, 5}};
    for (int i = 0; i < 7; i++) draw_with(k, slots[i][0], "ID2D1StrokeStyle::Get", i == 3 || i == 5 ? ss_GetF : ss_Get, (uintptr_t)slots[i][1]);
    k = K_LAYER; draw_table(k, "ID2D1Layer", 5); S(3, "ID2D1Resource::GetFactory", get_factory);
    k = K_STATE; draw_table(k, "ID2D1DrawingStateBlock1", 10); S(3, "ID2D1Resource::GetFactory", get_factory);
    for (int i = 27; i <= 31; i++) draw_set(K_FACTORY, i, "ID2D1Factory2::CreateDevice", f_Device);
    static const int more[] = {11, 12, 15, 16, 19};
    for (int i = 0; i < 5; i++) draw_set(K_DEVICE, more[i], "ID2D1Device::CreateDeviceContext", d_Context);
    k = K_TARGET;
    S(109, "ID2D1DeviceContext4::DrawText", t_DrawText4); S(110, "ID2D1DeviceContext4::DrawTextLayout", t_DrawLayout4); S(115, "ID2D1DeviceContext5::CreateSvgDocument", t_CreateSvg); S(116, "ID2D1DeviceContext5::DrawSvgDocument", t_DrawSvg);
    k = K_COMPATIBLE;
    draw_table(k, "ID2D1BitmapRenderTarget", 58);
    draw_same(k, 3, 56, K_TARGET); S(57, "ID2D1BitmapRenderTarget::GetBitmap", t_GetBitmap);
    draw_svg_register();
    draw_text_register();
    draw_image_register();
    draw_dialog_register();
    the_factory = draw_new(K_FACTORY);
}
static void w_D2D1CreateFactory(CPU64 *c, void *ud) {
    (void)ud;                                                       /* (type, interface, options, out) */
    W64(c->r9, VA(draw_keep(the_factory)));
    OK;
}
static void w_D2D1MakeRotateMatrix(CPU64 *c, void *ud) {
    (void)ud;                                                       /* (float angle, point centre, matrix *) */
    CGPoint p = point_of(c->rdx);
    double a = c->xmm[0].f[0] * M_PI / 180;
    CGAffineTransform t = CGAffineTransformTranslate(CGAffineTransformRotate(CGAffineTransformMakeTranslation(p.x, p.y), a), -p.x, -p.y);
    put_matrix(P(2), t);
}
void pc_register_draw(void) {
    register_all();
    rt_register_shim("D2D1CreateFactory", w_D2D1CreateFactory, NULL);
    rt_register_shim("D2D1MakeRotateMatrix", w_D2D1MakeRotateMatrix, NULL);
}
#else
void pc_register_draw(void) {}
#endif
