/* Direct2D, DirectWrite and WIC for the Workshop, on Core Graphics, Core Text and ImageIO. */
#ifndef PC_DRAW_H
#define PC_DRAW_H
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <Foundation/Foundation.h>
#include "pc_native.h"

enum { E_NOTIMPL_ = 0x80004001u, E_NOINTERFACE_ = 0x80004002u, E_FAIL_ = 0x80004005u, E_INVALIDARG_ = 0x80070057u };

typedef enum { K_NONE, K_FACTORY, K_DEVICE, K_TARGET, K_BITMAP, K_LIST, K_SOLID, K_LINEAR, K_RADIAL, K_BITMAP_BRUSH, K_IMAGE_BRUSH,
               K_STOPS, K_GEOMETRY, K_SINK, K_STROKE, K_LAYER, K_EFFECT, K_OUTPUT, K_STATE,
               K_DWRITE, K_FORMAT, K_LAYOUT, K_TRIM, K_TYPOGRAPHY, K_PARAMS, K_FONT_FILE, K_FONTS, K_FONT_LOADER, K_FONT_BUILDER, K_FACE, K_COMPATIBLE, K_SVG, K_ELEMENT, K_PAINT,
               K_WIC, K_DECODER, K_SOURCE, K_CONVERTER, K_STREAM, K_DIALOG, K_ITEM, K_ITEMS,
               K_CONTEXT, K_GRAPH, K_DRAW_INFO, K_VERTICES, K_KINDS } Kind;

typedef struct { CGImageRef img; CGPoint at; int k; } Pic;      /* img is retained, and k times as fine as the program thinks */

/* The guest sees `vt`; everything after it is ours. */
typedef struct Obj {
    uint64_t vt;
    Kind kind;
    int refs;
    struct Obj *a, *b;                      /* objects that this one holds */
    /* bitmaps, command lists */
    CGContextRef cg;
    uint8_t *px;
    int w, h, fmt, alpha, options, dirty;
    int k;                                  /* pixels in one of the program's, each way; w and h are the program's */
    float dpi;
    uint64_t tex;                           /* the D3D11 texture behind it */
    CGImageRef img;                         /* what is in it now; NULL after a change */
    CGRect drawn;                           /* command list: what was drawn on */
    CGImageRef cut;                         /* ... and that part of img */
    /* brushes, layers */
    float color[4], opacity;
    CGAffineTransform m;
    CGPoint p0, p1;
    float rx, ry;
    int ext_x, ext_y, interp;
    CGRect src;
    CGGradientRef gradient;
    float *stops;
    int count;
    /* geometry */
    CGPathRef path;
    CGMutablePathRef building;
    int fill_mode, open, begin;             /* fill_mode 0: even-odd */
    int shape;                              /* 1 rectangle, 2 rounded, 3 ellipse, 4 group, 5 transformed, 6 path */
    float def[8];
    /* stroke style */
    uint32_t style[8];
    float *dashes;
    /* render target */
    CGAffineTransform t;
    int blend, unit_mode, aa, text_aa, clips;
    uint8_t clip_kind[256];
    uint64_t tags[2];
    struct { struct Obj *brush; CGAffineTransform t; } fades[4];    /* layers that a brush fades */
    int n_fades;
    /* effect */
    int effect;
    struct Fx *fx;                          /* the program's own (pc_effect.m), of the class `own` */
    int own;
    struct Obj *inputs[4];
    float value[32];
    int changed;
    Pic from[4], last;                      /* the inputs' pictures and what came of them */
    /* text */
    uint16_t *text;
    int len;
    void *ranges;
    int n_ranges;
    char family[128];
    float size, max_w, max_h, tab, spacing, baseline;
    int weight, slant, stretch, align, para, wrap, reading, flow, spacing_method;
    uint32_t trim[3];
    void *lines;
    int n_lines;
    float text_w, text_h;
    /* pictures */
    CGImageSourceRef source;
    uint8_t *bytes;
    size_t n_bytes, at;
    uint8_t guid[16];
    void *xml;                              /* an SVG's document or element, retained */
} Obj;

#define A(i)   win64_arg_i(c, i)
#define F(i)   win64_arg_f(c, i)
#define P(i)   ((void *)(uintptr_t)win64_arg_i(c, i))
#define FP(i)  ((const float *)(uintptr_t)win64_arg_i(c, i))
#define O(i)   ((Obj *)(uintptr_t)win64_arg_i(c, i))
#define VA(p)  ((uint64_t)(uintptr_t)(p))
#define ME     Obj *o = (Obj *)(uintptr_t)c->rcx; (void)o; (void)ud
#define FN(name) static void name(CPU64 *c, void *ud)
#define OK     c->rax = 0
static inline void W32F(uint64_t at, float v) { memcpy((void *)(uintptr_t)at, &v, 4); }

Obj *draw_new(Kind k);
Obj *draw_keep(Obj *o);
void draw_drop(Obj *o);
/* Makes the table for one kind: `count` slots, all answering "not written" until they are set. */
void draw_table(Kind k, const char *name, int count);
void draw_set(Kind k, int slot, const char *name, RTShimFn fn);
void draw_with(Kind k, int slot, const char *name, RTShimFn fn, uintptr_t ud);
void draw_same(Kind k, int from, int to, Kind other);       /* copies slots of another kind's table */
extern int draw_log;
Pic draw_pic(Obj *image);
uint8_t *draw_raw(Pic p, int *w, int *h);                   /* its pixels: BGRA, premultiplied; to be freed */
CGImageRef draw_wrap(uint8_t *px, int w, int h);            /* takes them */
int draw_effect_register(uint64_t id, NSString *xml, uint64_t bindings, uint32_t n, uint64_t maker);
int draw_effect_known(uint64_t id);
void draw_effect_make(Obj *e, int own);
void draw_effect_free(Obj *e);
int draw_effect_set(Obj *e, uint32_t i, uint64_t value, uint32_t size);
Pic draw_effect_run(Obj *e);
static inline CGPoint point_of(uint64_t v) { float f[2]; memcpy(f, &v, 8); return CGPointMake(f[0], f[1]); }
static inline CGRect rect_of(const float *r) { return CGRectMake(r[0], r[1], r[2] - r[0], r[3] - r[1]); }
static inline void put_rect(float *r, CGRect q) {
    if (CGRectIsNull(q)) { r[0] = r[1] = r[2] = r[3] = 0; return; }
    r[0] = (float)CGRectGetMinX(q); r[1] = (float)CGRectGetMinY(q); r[2] = (float)CGRectGetMaxX(q); r[3] = (float)CGRectGetMaxY(q);
}
static inline CGAffineTransform matrix_of(const float *m) { return m ? CGAffineTransformMake(m[0], m[1], m[2], m[3], m[4], m[5]) : CGAffineTransformIdentity; }
static inline void put_matrix(float *r, CGAffineTransform m) { r[0] = (float)m.a; r[1] = (float)m.b; r[2] = (float)m.c; r[3] = (float)m.d; r[4] = (float)m.tx; r[5] = (float)m.ty; }

/* pc_draw.m */
void draw_begin(Obj *rt);                   /* transform, blending; then paint; then draw_end */
void draw_end(Obj *rt);
void draw_fill(Obj *rt, CGPathRef p, int even_odd, Obj *brush);
CGImageRef draw_image(Obj *bitmap);         /* not retained */
Obj *draw_bitmap(int w, int h, int fmt, int alpha);
int pc_window_scale(void);                  /* pc_window.m: the screen's pixels in a point */
void draw_changed(Obj *bitmap);
/* pc_draw_svg.m */
void draw_svg_register(void);
CGImageRef draw_svg(Obj *doc, double scale);        /* the picture at that scale; retained */
void draw_xml_free(Obj *o);
Obj *draw_svg_new(CFDataRef d, float w, float h);
/* pc_draw_text.m */
void draw_text_register(void);
void draw_layout_free(Obj *layout);         /* its lines */
void draw_ranges_free(Obj *layout);
void draw_layout(Obj *rt, CGPoint at, Obj *layout, Obj *brush, int options);
CGPathRef draw_glyphs(Obj *face, float size, const uint16_t *glyphs, const float *advances, const float *offsets, uint32_t n);   /* retained; y down */
Obj *draw_layout_new(const uint16_t *s, int n, Obj *format, float w, float h);
/* pc_draw_image.m */
void draw_image_register(void);
CFDataRef draw_stream(CPU64 *c, uint64_t stream);    /* all of an IStream, ours or the program's; retained */
int draw_pixels(Obj *source, CGRect r, uint8_t *out, int stride);        /* any WIC picture: premultiplied BGRA */
/* pc_dialog.m */
void draw_dialog_register(void);
/* in the generated d3d11_metal.m */
void pc_texture_info(uint64_t tex, int *w, int *h, int *fmt);
#endif
