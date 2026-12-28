/* Direct2D effects that the program brings itself: its own code gives the vertices, constants and shaders, and Metal draws
   them with the translator that the game's shaders go through. So they look as they do on Windows, whatever they do. */
#include "pc_draw.h"
#import <Metal/Metal.h>
#include "dxbc_msl.h"

#if !PC_GAME
extern _Thread_local CPU64 *g_tls_cpu;
enum { MOST = 16 };
typedef struct { char name[64]; uint64_t set; } Property;
typedef struct { uint8_t id[16]; uint64_t maker; Property prop[MOST]; int n; } Own;
static Own classes[MOST];
static int n_classes;

/* What one effect has told us. */
typedef struct Fx {
    uint64_t self, transform;               /* the program's objects: ID2D1EffectImpl, ID2D1DrawTransform */
    Obj *context, *graph, *info;            /* ours, for it */
    void *vertex, *pixel;                   /* retained Shader */
    void *constants[2];                     /* vertex, pixel: retained NSData */
    Obj *vertices;
    uint32_t first, count, options, filter;
    uint32_t blend[6];
    float factor[4];
    int inputs, changed;
    void *state, *depth, *sampler;          /* made from the above, retained */
} Fx;

@interface Shader : NSObject { @public DxbcTranslated info; id<MTLFunction> fn; int at[4 + 2]; } @end      /* at: where Direct2D's own constants go */
@implementation Shader @end

static id<MTLDevice> gpu;
static id<MTLCommandQueue> queue;
static NSMutableDictionary<NSData *, Shader *> *shaders;
static NSMutableDictionary<NSData *, NSValue *> *vertex_buffers;
static NSData *key(uint64_t id) { return id ? [NSData dataWithBytes:(void *)(uintptr_t)id length:16] : nil; }
static uint64_t call(uint64_t object, int slot, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    return (uint32_t)rt_invoke_win64(g_tls_cpu, R64(R64(object) + 8ul * (unsigned)slot), object, a1, a2, a3, a4, a5);
}
static void replace(void **at, id with) { if (*at) CFRelease(*at); *at = with ? (void *)CFBridgingRetain(with) : NULL; }

/* ---- Registering ---- */
int draw_effect_register(uint64_t id, NSString *xml, uint64_t bindings, uint32_t n, uint64_t maker) {
    NSError *e = nil;
    NSXMLDocument *doc = [[NSXMLDocument alloc] initWithXMLString:xml options:0 error:&e];
    if (!doc || n_classes == MOST) { fprintf(stderr, "[draw] an effect of the program's own could not be registered\n"); return 0; }
    Own *k = &classes[n_classes];
    memset(k, 0, sizeof *k);
    for (NSXMLElement *p in [doc.rootElement elementsForName:@"Property"]) {
        NSString *name = [p attributeForName:@"name"].stringValue;
        if ([@[@"DisplayName", @"Author", @"Category", @"Description"] containsObject:name] || k->n == MOST) continue;
        Property *q = &k->prop[k->n++];                             /* numbered in the order of the description */
        strlcpy(q->name, name.UTF8String, sizeof q->name);
        for (uint32_t i = 0; i < n; i++) {
            char bound[64];
            win32_w16_to_u8((void *)(uintptr_t)R64(bindings + 24ul * i), bound, sizeof bound);
            if (!strcmp(bound, q->name)) q->set = R64(bindings + 24ul * i + 8);
        }
    }
    memcpy(k->id, (void *)(uintptr_t)id, 16);
    k->maker = maker;
    return ++n_classes;
}
int draw_effect_known(uint64_t id) { for (int i = 0; i < n_classes; i++) if (!memcmp(classes[i].id, (void *)(uintptr_t)id, 16)) return i + 1; return 0; }

/* ---- What the program calls ---- */
#define FX Fx *f = o->fx
/* Where the constants lie that Direct2D itself gives a vertex shader: its first constant buffer. */
static void find_transforms(Shader *s, NSData *code) {
    static const char *const names[] = {"sceneToOutputX", "sceneToOutputY", "sceneToInput0X", "sceneToInput0Y"};
    for (int i = 0; i < 4; i++) s->at[i] = i * 16;
    const uint8_t *d = code.bytes;
    uint32_t size = (uint32_t)code.length, chunks = 0;
    if (size < 32) return;
    memcpy(&chunks, d + 28, 4);
    for (uint32_t i = 0; i < chunks && 36 + 4 * i <= size; i++) {
        uint32_t at, n, head[5], b[6], v[6];
        memcpy(&at, d + 32 + 4 * i, 4);
        if (at + 28 > size || memcmp(d + at, "RDEF", 4)) continue;
        memcpy(&n, d + at + 4, 4);
        const uint8_t *r = d + at + 8;
        if (n < 28 || at + 8 + n > size) return;
        memcpy(head, r, 20);                                        /* buffers, where, bindings, where, version */
        uint32_t step = (head[4] >> 8 & 255) >= 5 ? 40 : 24;
        for (uint32_t j = 0; j < head[0] && head[1] + 24 * (j + 1) <= n; j++) {
            memcpy(b, r + head[1] + 24 * j, 24);
            for (uint32_t k = 0; k < b[1] && b[2] + step * (k + 1) <= n; k++) {
                memcpy(v, r + b[2] + step * k, 24);
                if (v[0] >= n) continue;
                for (int m = 0; m < 4; m++) if (!strncasecmp((const char *)r + v[0], names[m], strnlen((const char *)r + v[0], n - v[0]) + 1)) s->at[m] = (int)v[1];
            }
        }
    }
}
FN(load_shader) {
    (void)ud;                                                       /* (id, code, size) */
    NSData *k = key(c->rdx), *code = [NSData dataWithBytes:P(2) length:(uint32_t)c->r9];
    OK;
    if (shaders[k]) return;
    Shader *s = [Shader new];
    NSError *e = nil;
    if (!dxbc_to_msl(code.bytes, code.length, &s->info) && s->info.msl_source) {
        MTLCompileOptions *how = [MTLCompileOptions new];
        how.preserveInvariance = YES;
        s->fn = [[gpu newLibraryWithSource:@(s->info.msl_source) options:how error:&e] newFunctionWithName:s->info.is_pixel ? @"fs_main" : @"vs_main"];
    }
    if (!s->fn) { fprintf(stderr, "[draw] a shader of the program's own was not translated\n"); c->rax = E_FAIL_; return; }
    if (!s->info.is_pixel) find_transforms(s, code);
    shaders[k] = s;
}
FN(is_loaded) { (void)ud; c->rax = shaders[key(c->rdx)] != nil; }
FN(create_vertices) {
    (void)ud;                                                       /* (properties, id, custom properties, out) */
    uint64_t p = c->rdx, id = c->r8, own = c->r9, out = A(4);
    Obj *v = draw_new(K_VERTICES);
    v->n_bytes = R32(p + 16);
    v->bytes = calloc(1, v->n_bytes + 16);
    if (R64(p + 8)) memcpy(v->bytes, (void *)(uintptr_t)R64(p + 8), v->n_bytes);
    if (own) {
        uint32_t n = R32(own + 24), at = 0;
        v->count = (int)R32(own + 28);                              /* bytes in a vertex */
        MTLVertexDescriptor *all = [MTLVertexDescriptor vertexDescriptor];
        Shader *of = nil;                                           /* the signature: that of the shader it is given with */
        DxbcTranslated sig = {0};
        if (!dxbc_to_msl((void *)(uintptr_t)R64(own), R32(own + 8), &sig)) of = [Shader new];
        for (uint32_t i = 0; i < n && of; i++) {
            uint64_t q = R64(own + 16) + 24ul * i;
            static const struct { uint32_t dxgi; MTLVertexFormat f; uint32_t size; } formats[] = {
                {2, MTLVertexFormatFloat4, 16}, {6, MTLVertexFormatFloat3, 12}, {16, MTLVertexFormatFloat2, 8}, {41, MTLVertexFormatFloat, 4}, {28, MTLVertexFormatUChar4Normalized, 4}, {42, MTLVertexFormatUInt, 4}};
            uint32_t fmt = R32(q + 12), j = 0;
            while (j < 6 && formats[j].dxgi != fmt) j++;
            if (j == 6) { fprintf(stderr, "[draw] a vertex of format %u is not done\n", fmt); break; }
            if (R32(q + 20) != 0xffffffffu) at = R32(q + 20);
            for (int k = 0; k < sig.num_inputs; k++)
                if (!strcasecmp(sig.inputs[k].semantic, (const char *)(uintptr_t)R64(q)) && sig.inputs[k].semantic_index == R32(q + 8)) {
                    all.attributes[sig.inputs[k].reg & 31].format = formats[j].f;
                    all.attributes[sig.inputs[k].reg & 31].offset = at;
                    all.attributes[sig.inputs[k].reg & 31].bufferIndex = 30;
                }
            at += formats[j].size;
        }
        all.layouts[30].stride = (NSUInteger)v->count;
        v->xml = (void *)CFBridgingRetain(all);
        free(sig.msl_source);
    }
    if (id) vertex_buffers[key(id)] = [NSValue valueWithPointer:draw_keep(v)];
    W64(out, VA(v));
    OK;
}
FN(find_vertices) { (void)ud; Obj *v = vertex_buffers[key(c->rdx)].pointerValue; W64(c->r8, VA(draw_keep(v))); c->rax = v ? 0 : 0x80070490u; }
FN(map_vertices) { ME; W64(c->rdx, VA(o->bytes)); c->rax = (uint32_t)c->r8 <= o->n_bytes ? 0 : E_INVALIDARG_; }
FN(done) { (void)ud; OK; }
FN(context_dpi) { (void)ud; W32F(c->rdx, 96); W32F(c->r8, 96); }

FN(graph_inputs) { ME; c->rax = (uint32_t)o->fx->inputs; }
FN(graph_single) {
    ME; FX;                                                         /* (node): it must be able to draw */
    static const uint8_t draw_transform[16] = {0xb6, 0xdc, 0xbf, 0x36, 0x39, 0x97, 0x5d, 0x43, 0xa3, 0x0d, 0xa6, 0x53, 0xbe, 0xff, 0x6a, 0x6f};
    uint64_t *got = calloc(1, 8), node = c->rdx;
    call(node, 0, VA(draw_transform), VA(got), 0, 0, 0);
    if (*got) { if (f->transform) call(f->transform, 2, 0, 0, 0, 0, 0); f->transform = *got; call(f->transform, 7, VA(f->info), 0, 0, 0, 0); }
    else fprintf(stderr, "[draw] an effect's transform does not draw\n");
    free(got);
    OK;
}

FN(info_input) { ME; if (!(uint32_t)c->rdx) o->fx->filter = (uint32_t)c->r8; OK; }       /* the structure of 8 bytes comes in a register */
FN(info_pixel_constants) { ME; replace(&o->fx->constants[1], [NSData dataWithBytes:P(1) length:(uint32_t)c->r8]); o->fx->changed = 1; OK; }
FN(info_vertex_constants) { ME; replace(&o->fx->constants[0], [NSData dataWithBytes:P(1) length:(uint32_t)c->r8]); o->fx->changed = 1; OK; }
FN(info_pixel) { ME; FX; replace(&f->pixel, shaders[key(c->rdx)]); replace(&f->state, nil); OK; }
FN(info_vertices) {
    ME; FX;                                                         /* (buffer, options, blend, range, shader) */
    Obj *old = f->vertices;
    f->vertices = draw_keep(O(1));
    draw_drop(old);
    f->options = (uint32_t)c->r8;
    static const uint32_t over[6] = {2, 6, 1, 2, 6, 1};             /* premultiplied, one over the other */
    memcpy(f->blend, c->r9 ? P(3) : over, 24);
    if (c->r9) memcpy(f->factor, (void *)(uintptr_t)(c->r9 + 24), 16);
    uint64_t range = A(4), shader = A(5);
    f->first = range ? R32(range) : 0;
    f->count = range ? R32(range + 4) : 0;
    replace(&f->vertex, shaders[key(shader)]);
    replace(&f->state, nil);
    f->changed = 1;
    OK;
}

/* ---- An effect's life ---- */
static void tables(void) {
    gpu = MTLCreateSystemDefaultDevice();
    queue = [gpu newCommandQueue];
    shaders = [NSMutableDictionary new];
    vertex_buffers = [NSMutableDictionary new];
    draw_table(K_CONTEXT, "ID2D1EffectContext", 24);
    draw_set(K_CONTEXT, 3, "ID2D1EffectContext::GetDpi", context_dpi);
    draw_set(K_CONTEXT, 11, "ID2D1EffectContext::LoadPixelShader", load_shader);
    draw_set(K_CONTEXT, 12, "ID2D1EffectContext::LoadVertexShader", load_shader);
    draw_set(K_CONTEXT, 14, "ID2D1EffectContext::IsShaderLoaded", is_loaded);
    draw_set(K_CONTEXT, 17, "ID2D1EffectContext::CreateVertexBuffer", create_vertices);
    draw_set(K_CONTEXT, 18, "ID2D1EffectContext::FindVertexBuffer", find_vertices);
    draw_table(K_GRAPH, "ID2D1TransformGraph", 12);
    draw_set(K_GRAPH, 3, "ID2D1TransformGraph::GetInputCount", graph_inputs);
    draw_set(K_GRAPH, 4, "ID2D1TransformGraph::SetSingleTransformNode", graph_single);
    draw_table(K_DRAW_INFO, "ID2D1DrawInfo", 12);
    draw_set(K_DRAW_INFO, 3, "ID2D1RenderInfo::SetInputDescription", info_input);
    draw_set(K_DRAW_INFO, 4, "ID2D1RenderInfo::SetOutputBuffer", done);
    draw_set(K_DRAW_INFO, 5, "ID2D1RenderInfo::SetCached", done);
    draw_set(K_DRAW_INFO, 6, "ID2D1RenderInfo::SetInstructionCountHint", done);
    draw_set(K_DRAW_INFO, 7, "ID2D1DrawInfo::SetPixelShaderConstantBuffer", info_pixel_constants);
    draw_set(K_DRAW_INFO, 9, "ID2D1DrawInfo::SetVertexShaderConstantBuffer", info_vertex_constants);
    draw_set(K_DRAW_INFO, 10, "ID2D1DrawInfo::SetPixelShader", info_pixel);
    draw_set(K_DRAW_INFO, 11, "ID2D1DrawInfo::SetVertexProcessing", info_vertices);
    draw_table(K_VERTICES, "ID2D1VertexBuffer", 5);
    draw_set(K_VERTICES, 3, "ID2D1VertexBuffer::Map", map_vertices);
    draw_set(K_VERTICES, 4, "ID2D1VertexBuffer::Unmap", done);
}
static Obj *mine(Kind k, Fx *f) { Obj *o = draw_new(k); o->fx = f; return o; }
void draw_effect_make(Obj *e, int class) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{ tables(); });
    CPU64 before = *g_tls_cpu;
    Fx *f = e->fx = calloc(1, sizeof *f);
    e->own = class;
    f->inputs = 1;
    f->filter = 0x15;
    f->changed = 2;
    f->context = mine(K_CONTEXT, f); f->graph = mine(K_GRAPH, f); f->info = mine(K_DRAW_INFO, f);
    uint64_t *got = calloc(1, 8);
    rt_invoke_win64(g_tls_cpu, classes[class - 1].maker, VA(got), 0, 0, 0, 0, 0);
    f->self = *got;
    free(got);
    if (!f->self || (int32_t)call(f->self, 3, VA(f->context), VA(f->graph), 0, 0, 0) < 0) fprintf(stderr, "[draw] an effect of the program's own did not start\n");
    *g_tls_cpu = before;
}
void draw_effect_free(Obj *e) {
    Fx *f = e->fx;
    if (e->kind != K_EFFECT || !f) return;
    if (g_tls_cpu) {
        CPU64 before = *g_tls_cpu;
        if (f->transform) call(f->transform, 2, 0, 0, 0, 0, 0);
        if (f->self) call(f->self, 2, 0, 0, 0, 0, 0);
        *g_tls_cpu = before;
    }
    draw_drop(f->context); draw_drop(f->graph); draw_drop(f->info); draw_drop(f->vertices);
    for (void **p = &f->vertex; p < &f->constants[2]; p++) replace(p, nil);
    replace(&f->state, nil); replace(&f->depth, nil); replace(&f->sampler, nil);
    free(f);
}
int draw_effect_set(Obj *e, uint32_t i, uint64_t value, uint32_t size) {
    Own *k = &classes[e->own - 1];
    if (i >= (uint32_t)k->n || !k->prop[i].set || !e->fx->self) return 0;
    CPU64 before = *g_tls_cpu;
    rt_invoke_win64(g_tls_cpu, k->prop[i].set, e->fx->self, value, size, 0, 0, 0);
    *g_tls_cpu = before;
    e->changed = 1;
    return 1;
}

/* ---- Drawing ---- */
static MTLBlendFactor factor(uint32_t b) {
    static const MTLBlendFactor all[] = {0, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorSourceColor, MTLBlendFactorOneMinusSourceColor, MTLBlendFactorSourceAlpha,
        MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorDestinationAlpha, MTLBlendFactorOneMinusDestinationAlpha, MTLBlendFactorDestinationColor, MTLBlendFactorOneMinusDestinationColor,
        MTLBlendFactorSourceAlphaSaturated, 0, 0, MTLBlendFactorBlendColor, MTLBlendFactorOneMinusBlendColor};
    return b < 16 ? all[b] : MTLBlendFactorOne;
}
static int prepare(Fx *f) {
    if (f->state) return 1;
    Shader *v = (__bridge Shader *)f->vertex, *p = (__bridge Shader *)f->pixel;
    if (!v || !p || !f->vertices || !f->vertices->xml) return 0;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = v->fn;
    d.fragmentFunction = p->fn;
    d.vertexDescriptor = (__bridge MTLVertexDescriptor *)f->vertices->xml;
    MTLRenderPipelineColorAttachmentDescriptor *to = d.colorAttachments[0];
    to.pixelFormat = MTLPixelFormatBGRA8Unorm;
    to.blendingEnabled = !(f->options & 4);                         /* its triangles do not overlap */
    to.sourceRGBBlendFactor = factor(f->blend[0]); to.destinationRGBBlendFactor = factor(f->blend[1]); to.rgbBlendOperation = (MTLBlendOperation)(f->blend[2] - 1);
    to.sourceAlphaBlendFactor = factor(f->blend[3]); to.destinationAlphaBlendFactor = factor(f->blend[4]); to.alphaBlendOperation = (MTLBlendOperation)(f->blend[5] - 1);
    if (f->options & 2) d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    NSError *e = nil;
    id<MTLRenderPipelineState> s = [gpu newRenderPipelineStateWithDescriptor:d error:&e];
    if (!s) { fprintf(stderr, "[draw] an effect of the program's own cannot be drawn: %s\n", e.localizedDescription.UTF8String); return 0; }
    replace(&f->state, s);
    MTLDepthStencilDescriptor *z = [MTLDepthStencilDescriptor new];
    z.depthCompareFunction = f->options & 2 ? MTLCompareFunctionLess : MTLCompareFunctionAlways;
    z.depthWriteEnabled = (f->options & 2) != 0;
    replace(&f->depth, [gpu newDepthStencilStateWithDescriptor:z]);
    MTLSamplerDescriptor *m = [MTLSamplerDescriptor new];
    m.minFilter = f->filter & 0x10 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    m.magFilter = f->filter & 0x04 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    m.sAddressMode = m.tAddressMode = MTLSamplerAddressModeClampToEdge;     /* the Workshop's loading bars look beyond the input */
    replace(&f->sampler, [gpu newSamplerStateWithDescriptor:m]);
    return 1;
}
static id<MTLTexture> texture(int w, int h, MTLPixelFormat fmt, MTLTextureUsage use) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:(NSUInteger)w height:(NSUInteger)h mipmapped:NO];
    d.usage = use;
    d.storageMode = fmt == MTLPixelFormatDepth32Float ? MTLStorageModePrivate : MTLStorageModeShared;
    return [gpu newTextureWithDescriptor:d];
}
static id<MTLBuffer> buffer(NSData *d) {
    id<MTLBuffer> b = [gpu newBufferWithLength:MAX(d.length, 256u) + 256 options:MTLResourceStorageModeShared];
    if (d.length) memcpy(b.contents, d.bytes, d.length);
    return b;
}
static Pic render(Obj *e, const Pic *in, CGRect out, CGRect from) {
    Fx *f = e->fx;
    Pic p = {0};
    int k = pc_window_scale(), w = (int)out.size.width, h = (int)out.size.height, iw = 0, ih = 0;
    if (w < 1 || h < 1 || w * k > 16384 || h * k > 16384 || !prepare(f)) return p;
    Shader *v = (__bridge Shader *)f->vertex, *s = (__bridge Shader *)f->pixel;
    id<MTLTexture> to = texture(w * k, h * k, MTLPixelFormatBGRA8Unorm, MTLTextureUsageRenderTarget), source = nil;
    if (in->img) {
        uint8_t *px = draw_raw(*in, &iw, &ih);
        source = texture(iw, ih, MTLPixelFormatBGRA8Unorm, MTLTextureUsageShaderRead);
        [source replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)iw, (NSUInteger)ih) mipmapLevel:0 withBytes:px bytesPerRow:(NSUInteger)iw * 4];
        free(px);
    }
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = to;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    if (f->options & 2) {
        pass.depthAttachment.texture = texture(w * k, h * k, MTLPixelFormatDepth32Float, MTLTextureUsageRenderTarget);
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.clearDepth = 1;
    }
    /* scene to clip space, scene to the input's texture: each a scale and an offset */
    NSMutableData *own = [NSMutableData dataWithLength:256];
    float t[4][2] = { {(float)(2 / out.size.width), (float)(-1 - 2 * out.origin.x / out.size.width)}, {(float)(-2 / out.size.height), (float)(1 + 2 * out.origin.y / out.size.height)},
                      {0, 0}, {0, 0} };
    if (from.size.width > 0 && from.size.height > 0) {
        t[2][0] = (float)(1 / from.size.width); t[2][1] = (float)(-from.origin.x / from.size.width);
        t[3][0] = (float)(1 / from.size.height); t[3][1] = (float)(-from.origin.y / from.size.height);
    }
    for (int i = 0; i < 4; i++) if (v->at[i] >= 0 && v->at[i] <= 248) memcpy((uint8_t *)own.mutableBytes + v->at[i], t[i], 8);

    id<MTLCommandBuffer> work = [queue commandBuffer];
    id<MTLRenderCommandEncoder> g = [work renderCommandEncoderWithDescriptor:pass];
    [g setRenderPipelineState:(__bridge id<MTLRenderPipelineState>)f->state];
    [g setDepthStencilState:(__bridge id<MTLDepthStencilState>)f->depth];
    [g setBlendColorRed:f->factor[0] green:f->factor[1] blue:f->factor[2] alpha:f->factor[3]];
    [g setVertexBuffer:buffer([NSData dataWithBytesNoCopy:f->vertices->bytes length:f->vertices->n_bytes freeWhenDone:NO]) offset:0 atIndex:30];
    for (int i = 0; i < v->info.cb_buf_n; i++) [g setVertexBuffer:buffer(v->info.cb_buf_reg[i] ? (__bridge NSData *)f->constants[0] : own) offset:0 atIndex:v->info.cb_buf_slot[i]];
    for (int i = 0; i < s->info.cb_buf_n; i++) [g setFragmentBuffer:buffer((__bridge NSData *)f->constants[1]) offset:0 atIndex:s->info.cb_buf_slot[i]];
    if (source) { [g setVertexTexture:source atIndex:0]; [g setFragmentTexture:source atIndex:0]; }
    [g setVertexSamplerState:(__bridge id<MTLSamplerState>)f->sampler atIndex:0];
    [g setFragmentSamplerState:(__bridge id<MTLSamplerState>)f->sampler atIndex:0];
    uint32_t all = (uint32_t)(f->vertices->n_bytes / (size_t)MAX(f->vertices->count, 1));
    uint32_t n = f->count ? f->count : all;
    if (f->first + n <= all) [g drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:f->first vertexCount:n];
    [g endEncoding];
    [work commit];
    [work waitUntilCompleted];
    if (work.error) { fprintf(stderr, "[draw] an effect of the program's own failed: %s\n", work.error.localizedDescription.UTF8String); return p; }
    uint8_t *px = malloc((size_t)(w * k) * (size_t)(h * k) * 4);
    [to getBytes:px bytesPerRow:(NSUInteger)(w * k) * 4 fromRegion:MTLRegionMake2D(0, 0, (NSUInteger)(w * k), (NSUInteger)(h * k)) mipmapLevel:0];
    p.img = draw_wrap(px, w * k, h * k);
    p.at = out.origin;
    p.k = k;
    return p;
}
static void to_rect(int32_t *r, CGRect q) { r[0] = (int32_t)floor(CGRectGetMinX(q)); r[1] = (int32_t)floor(CGRectGetMinY(q)); r[2] = (int32_t)ceil(CGRectGetMaxX(q)); r[3] = (int32_t)ceil(CGRectGetMaxY(q)); }
Pic draw_effect_run(Obj *e) {
    Fx *f = e->fx;
    Pic in = draw_pic(e->inputs[0]), p = {0};
    if (f->self && f->transform && g_tls_cpu) {
        CPU64 before = *g_tls_cpu;
        call(f->self, 4, f->changed == 2 ? 2 : 1, 0, 0, 0, 0);      /* PrepareForRender: a new context, or changed properties */
        int32_t *r = calloc(4 * 6, 4);                              /* input, its opaque part, output, its opaque part, wanted, needed */
        CGRect from = in.img ? CGRectMake(in.at.x, in.at.y, (double)CGImageGetWidth(in.img) / in.k, (double)CGImageGetHeight(in.img) / in.k) : CGRectZero;
        to_rect(r, from);
        call(f->transform, 5, VA(r), VA(r + 4), 1, VA(r + 8), VA(r + 12));      /* MapInputRectsToOutputRect */
        CGRect out = CGRectMake(r[8], r[9], (double)r[10] - r[8], (double)r[11] - r[9]);
        memcpy(r + 16, r + 8, 16);
        call(f->transform, 4, VA(r + 16), VA(r + 20), 1, 0, 0);     /* MapOutputRectToInputRects */
        free(r);
        *g_tls_cpu = before;
        @autoreleasepool { p = render(e, &in, out, from); }
        f->changed = 0;
    }
    CGImageRelease(in.img);
    return p;
}
#endif
