/* The Windows Imaging Component on ImageIO: pictures in, no writing. */
#include "pc_draw.h"

#if !PC_GAME
/* 6fddc324-4e03-4bfe-b185-3d77768dc9xx: 0f is straight BGRA, 10 premultiplied. */
static const uint8_t BGRA[16] = {0x24, 0xc3, 0xdd, 0x6f, 0x03, 0x4e, 0xfe, 0x4b, 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f};
static const uint32_t RGBA_ID = 0xf5c7ad2d, PRGBA_ID = 0x3cc4a650;

static Obj *picture_of(CGImageRef img, Kind k) {
    Obj *s = draw_new(k);
    s->w = (int)CGImageGetWidth(img); s->h = (int)CGImageGetHeight(img);
    s->px = calloc((size_t)s->w * (size_t)s->h, 4);
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef g = CGBitmapContextCreate(s->px, (size_t)s->w, (size_t)s->h, 8, (size_t)s->w * 4, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGContextDrawImage(g, CGRectMake(0, 0, s->w, s->h), img);
    CGContextRelease(g);
    CGColorSpaceRelease(rgb);
    memcpy(s->guid, BGRA, 16);
    return s;
}
static uint64_t stream_table;                /* tells our own streams from the program's */
static Obj *root(Obj *s) { while (s && s->kind == K_CONVERTER && s->a) s = s->a; return s; }
int draw_pixels(Obj *s, CGRect r, uint8_t *out, int stride) {
    s = root(s);
    if (!s || !s->px) return 0;
    int x = (int)r.origin.x, y = (int)r.origin.y, w = (int)r.size.width, h = (int)r.size.height;
    if (x + w > s->w) w = s->w - x;
    for (int i = 0; i < h && y + i < s->h; i++) memcpy(out + (size_t)i * (size_t)stride, s->px + ((size_t)(y + i) * (size_t)s->w + (size_t)x) * 4, (size_t)w * 4);
    return 1;
}
static Obj *decoder(CFDataRef d) {
    CGImageSourceRef src = d ? CGImageSourceCreateWithData(d, NULL) : NULL;
    if (d) CFRelease(d);
    if (!src || !CGImageSourceGetCount(src)) { if (src) CFRelease(src); return NULL; }
    Obj *o = draw_new(K_DECODER);
    o->source = src;
    return o;
}
static void give(CPU64 *c, uint64_t out, Obj *o) { W64(out, VA(o)); c->rax = o ? 0 : 0x88982F07u; }       /* unknown picture format */
FN(w_FromFile) {
    ME;
    char u8[1024], px[1024];
    win32_w16_to_u8(P(1), u8, sizeof u8);
    win32_path_to_posix(u8, px, sizeof px);
    NSData *d = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:px] ?: @""];
    if (!d) { W64(A(5), 0); c->rax = 0x80070002u; return; }
    give(c, A(5), decoder((CFDataRef)CFBridgingRetain(d)));
}
CFDataRef draw_stream(CPU64 *c, uint64_t stream) {
    CFMutableDataRef d = CFDataCreateMutable(NULL, 0);
    Obj *s = (Obj *)(uintptr_t)stream;
    if (R64(stream) == stream_table) { CFDataAppendBytes(d, s->bytes, (CFIndex)s->n_bytes); return d; }
    uint64_t read = R64(R64(stream) + 24);                          /* the program's own: read it */
    uint8_t *buf = malloc(65536 + 8);
    uint32_t *got = (uint32_t *)(void *)(buf + 65536);
    for (*got = 1; *got;) {
        *got = 0;
        rt_invoke_win64(c, read, stream, VA(buf), 65536, VA(got), 0, 0);
        if (*got > 65536) break;
        CFDataAppendBytes(d, buf, *got);
    }
    free(buf);
    return d;
}
FN(w_FromStream) { ME; uint64_t out = A(4); CFDataRef d = c->rdx ? draw_stream(c, c->rdx) : NULL; give(c, out, decoder(d)); }

FN(w_Converter) { ME; Obj *k = draw_new(K_CONVERTER); memcpy(k->guid, BGRA, 16); W64(c->rdx, VA(k)); OK; }
FN(w_FromMemory) {
    ME;
    /* (width, height, format, stride, size, pixels, out) */
    int w = (int)c->rdx, h = (int)c->r8, stride = (int)(uint32_t)A(4);
    const uint8_t *id = P(3), *from = P(6);
    uint32_t first = R32(c->r9);
    int swap = first == RGBA_ID || first == PRGBA_ID, straight = first == RGBA_ID || (first == R32(VA(BGRA)) && id[15] == 0x0f), opaque = first == R32(VA(BGRA)) && id[15] == 0x0e;
    if (!swap && !straight && !opaque && !(first == R32(VA(BGRA)) && id[15] == 0x10)) fprintf(stderr, "[draw] a picture of format %08x ..%02x is taken for BGRA\n", first, id[15]);
    Obj *s = draw_new(K_SOURCE);
    s->w = w; s->h = h;
    s->px = calloc((size_t)w * (size_t)h, 4);
    memcpy(s->guid, BGRA, 16);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint8_t *q = from + (size_t)y * (size_t)stride + x * 4;
        uint8_t *p = s->px + ((size_t)y * (size_t)w + (size_t)x) * 4, al = opaque ? 255 : q[3];
        for (int k = 0; k < 3; k++) { int v = q[swap ? 2 - k : k]; p[k] = (uint8_t)(straight ? (v * al + 127) / 255 : v); }
        p[3] = al;
    }
    W64(A(7), VA(s));
    OK;
}
FN(w_Stream) { ME; W64(c->rdx, VA(draw_new(K_STREAM))); OK; }
FN(d_Count) { ME; W32(c->rdx, (uint32_t)CGImageSourceGetCount(o->source)); OK; }
FN(d_Frame) {
    ME;
    CGImageRef i = CGImageSourceCreateImageAtIndex(o->source, (uint32_t)c->rdx, NULL);
    if (!i) { W64(c->r8, 0); c->rax = E_FAIL_; return; }
    W64(c->r8, VA(picture_of(i, K_SOURCE)));
    CGImageRelease(i);
    OK;
}
FN(s_Size) { ME; Obj *r = root(o); W32(c->rdx, (uint32_t)r->w); W32(c->r8, (uint32_t)r->h); OK; }
FN(s_Format) { ME; memcpy(P(1), o->guid, 16); OK; }
FN(s_Dpi) { ME; double d = 96; memcpy(P(1), &d, 8); memcpy(P(2), &d, 8); OK; }
FN(s_Pixels) {
    ME;
    Obj *r = root(o);
    const int32_t *q = P(1);
    int x = q ? q[0] : 0, y = q ? q[1] : 0, w = q ? q[2] : r->w, h = q ? q[3] : r->h, stride = (int)(uint32_t)c->r8;
    uint8_t *out = P(4);
    uint32_t id = R32(VA(o->guid));
    int straight = id == RGBA_ID || (id == R32(VA(BGRA)) && o->guid[15] == 0x0f), swap = id == RGBA_ID || id == PRGBA_ID;
    if (stride < w * 4 || (uint64_t)stride * (unsigned)h > (uint64_t)(uint32_t)c->r9 + (unsigned)(stride - w * 4)) { c->rax = E_INVALIDARG_; return; }
    draw_pixels(r, CGRectMake(x, y, w, h), out, stride);
    if (straight || swap) for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        uint8_t *p = out + (size_t)j * (size_t)stride + i * 4;
        if (straight && p[3] && p[3] < 255) for (int k = 0; k < 3; k++) { int v = (p[k] * 255 + p[3] / 2) / p[3]; p[k] = (uint8_t)(v > 255 ? 255 : v); }
        if (swap) { uint8_t t = p[0]; p[0] = p[2]; p[2] = t; }
    }
    OK;
}
FN(k_Initialize) { ME; o->a = draw_keep(O(1)); memcpy(o->guid, P(2), 16); if (root(o)) { o->w = root(o)->w; o->h = root(o)->h; } OK; }
FN(k_Can) { ME; if (c->r9) W32(c->r9, 1); OK; }
FN(m_Memory) { ME; free(o->bytes); o->n_bytes = (uint32_t)c->r8; o->bytes = malloc(o->n_bytes + 1); memcpy(o->bytes, P(1), o->n_bytes); o->at = 0; OK; }
FN(m_Read) {
    ME;
    size_t n = (uint32_t)c->r8;
    if (n > o->n_bytes - o->at) n = o->n_bytes - o->at;
    memcpy(P(1), o->bytes + o->at, n);
    o->at += n;
    if (c->r9) W32(c->r9, (uint32_t)n);
    OK;
}
FN(m_Seek) {
    ME;
    int64_t to = (int64_t)c->rdx + ((uint32_t)c->r8 == 1 ? (int64_t)o->at : (uint32_t)c->r8 == 2 ? (int64_t)o->n_bytes : 0);
    if (to < 0 || (size_t)to > o->n_bytes) { c->rax = E_INVALIDARG_; return; }
    o->at = (size_t)to;
    if (c->r9) W64(c->r9, o->at);
    OK;
}
static Obj *the_wic;
static RTShimFn next_create;
static void *next_ud;
static void w_create(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t id = R32(c->rcx);
    if (id == 0xcacaf262 || id == 0x317d06e8) { W64(A(4), VA(draw_keep(the_wic))); OK; return; }           /* CLSID_WICImagingFactory, ..2 */
    static uint32_t said[16];
    static int n;
    int i = 0;
    while (i < n && said[i] != id) i++;
    if (i == n && n < 16) { said[n++] = id; fprintf(stderr, "[draw] CoCreateInstance(%08x)\n", id); }
    next_create(c, next_ud);
}
void draw_image_register(void) {
    Kind k = K_WIC;
    draw_table(k, "IWICImagingFactory", 28);
    draw_set(k, 3, "IWICImagingFactory::CreateDecoderFromFilename", w_FromFile); draw_set(k, 4, "IWICImagingFactory::CreateDecoderFromStream", w_FromStream);
    draw_set(k, 10, "IWICImagingFactory::CreateFormatConverter", w_Converter); draw_set(k, 14, "IWICImagingFactory::CreateStream", w_Stream);
    draw_set(k, 20, "IWICImagingFactory::CreateBitmapFromMemory", w_FromMemory);
    k = K_DECODER;
    draw_table(k, "IWICBitmapDecoder", 14);
    draw_set(k, 12, "IWICBitmapDecoder::GetFrameCount", d_Count); draw_set(k, 13, "IWICBitmapDecoder::GetFrame", d_Frame);
    k = K_SOURCE;
    draw_table(k, "IWICBitmapFrameDecode", 11);
    draw_set(k, 3, "IWICBitmapSource::GetSize", s_Size); draw_set(k, 4, "IWICBitmapSource::GetPixelFormat", s_Format); draw_set(k, 5, "IWICBitmapSource::GetResolution", s_Dpi);
    draw_set(k, 7, "IWICBitmapSource::CopyPixels", s_Pixels);
    k = K_CONVERTER;
    draw_table(k, "IWICFormatConverter", 10);
    draw_same(k, 3, 7, K_SOURCE);
    draw_set(k, 8, "IWICFormatConverter::Initialize", k_Initialize); draw_set(k, 9, "IWICFormatConverter::CanConvert", k_Can);
    k = K_STREAM;
    draw_table(k, "IWICStream", 18);
    draw_set(k, 3, "IStream::Read", m_Read); draw_set(k, 5, "IStream::Seek", m_Seek); draw_set(k, 16, "IWICStream::InitializeFromMemory", m_Memory);
    Obj *one = draw_new(K_STREAM);
    stream_table = one->vt;
    draw_drop(one);
    the_wic = draw_new(K_WIC);
    next_create = rt_find_shim("CoCreateInstance", &next_ud);
    rt_register_shim("CoCreateInstance", w_create, NULL);
}
#endif
