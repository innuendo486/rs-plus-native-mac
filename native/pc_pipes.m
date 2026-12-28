/* Metal compiles each pair of shaders again for the settings it draws with, and only learns those at the first draw: up to
   0.06 s in the middle of a song. So the pairs and settings met so far are kept in a list, one in a line, and made in the
   background as soon as the game has created both shaders, which it does while it starts. The app comes with a list; what
   is missing there is added to the player's own. Shaders are named by the checksum in their file, nothing of them is in it. */
#import <Metal/Metal.h>
#include <pthread.h>
#include "pc_native.h"

#define OWN "My Games/pipelines.txt"
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t done = PTHREAD_COND_INITIALIZER;
static NSMutableDictionary<NSString *, id> *ready;                              /* line: the pipeline, or null while it is made */
static NSMutableDictionary<NSString *, id<MTLFunction>> *functions;             /* by name, those with layers have an L after it */
static NSMutableDictionary<NSString *, NSMutableArray<NSString *> *> *wanted;   /* by function: lines */
static NSMutableSet<NSString *> *known;                                         /* lines in the lists */
static NSOperationQueue *queue;
static int samples_now, n_early, n_used, n_late;

static NSString *name_of(const void *dxbc, int layered) {
    const uint8_t *h = (const uint8_t *)dxbc + 4;
    NSMutableString *s = [NSMutableString string];
    for (int i = 0; i < 16; i++) [s appendFormat:@"%02x", h[i]];
    if (layered) [s appendString:@"L"];
    return s;
}
static NSString *with_samples(NSString *line, int n) {      /* the list has S* where a picture has several samples a pixel */
    return [line stringByReplacingOccurrencesOfString:@" S*" withString:[NSString stringWithFormat:@" S%d", n]];
}

static NSString *text_of(MTLRenderPipelineDescriptor *d, NSString *vertex, NSString *pixel) {
    NSMutableString *s = [NSMutableString stringWithFormat:@"%@ %@ S%lu A%d T%lu D%lu E%lu", vertex, pixel, (unsigned long)d.rasterSampleCount, d.alphaToCoverageEnabled,
                          (unsigned long)d.inputPrimitiveTopology, (unsigned long)d.depthAttachmentPixelFormat, (unsigned long)d.stencilAttachmentPixelFormat];
    for (int i = 0; i < 8; i++) {
        MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[i];
        if (c.pixelFormat == MTLPixelFormatInvalid) continue;
        [s appendFormat:@" C%d:%lu:%lu", i, (unsigned long)c.pixelFormat, (unsigned long)c.writeMask];
        if (c.blendingEnabled) [s appendFormat:@":%lu:%lu:%lu:%lu:%lu:%lu", (unsigned long)c.sourceRGBBlendFactor, (unsigned long)c.destinationRGBBlendFactor, (unsigned long)c.rgbBlendOperation,
                                (unsigned long)c.sourceAlphaBlendFactor, (unsigned long)c.destinationAlphaBlendFactor, (unsigned long)c.alphaBlendOperation];
    }
    MTLVertexDescriptor *v = d.vertexDescriptor;
    for (int i = 0; v && i < 31; i++) {
        if (v.attributes[i].format != MTLVertexFormatInvalid)
            [s appendFormat:@" V%d:%lu:%lu:%lu", i, (unsigned long)v.attributes[i].format, (unsigned long)v.attributes[i].offset, (unsigned long)v.attributes[i].bufferIndex];
        if (v.layouts[i].stride)
            [s appendFormat:@" L%d:%lu:%lu:%lu", i, (unsigned long)v.layouts[i].stride, (unsigned long)v.layouts[i].stepFunction, (unsigned long)v.layouts[i].stepRate];
    }
    return s;
}
static MTLRenderPipelineDescriptor *from_text(NSString *line) {
    NSArray<NSString *> *part = [line componentsSeparatedByString:@" "];
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    MTLVertexDescriptor *v = nil;
    d.vertexFunction = functions[part[0]];
    d.fragmentFunction = [part[1] isEqual:@"-"] ? nil : functions[part[1]];
    for (NSUInteger k = 2; k < part.count; k++) {
        const char *p = part[k].UTF8String;
        unsigned long n[9] = {0};
        int got = 0;
        for (char *q = (char *)p + 1; got < 9; q++) { n[got++] = strtoul(q, &q, 10); if (*q != ':') break; }
        NSUInteger i = n[0];
        if ((*p == 'C' && i > 7) || ((*p == 'V' || *p == 'L') && (i > 30 || got != 4))) return nil;
        switch (*p) {
            case 'S': d.rasterSampleCount = i; break;
            case 'A': d.alphaToCoverageEnabled = i != 0; break;
            case 'T': d.inputPrimitiveTopology = i; break;
            case 'D': d.depthAttachmentPixelFormat = i; break;
            case 'E': d.stencilAttachmentPixelFormat = i; break;
            case 'C': {
                MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[i];
                c.pixelFormat = n[1]; c.writeMask = n[2];
                if (got == 9) {
                    c.blendingEnabled = YES;
                    c.sourceRGBBlendFactor = n[3]; c.destinationRGBBlendFactor = n[4]; c.rgbBlendOperation = n[5];
                    c.sourceAlphaBlendFactor = n[6]; c.destinationAlphaBlendFactor = n[7]; c.alphaBlendOperation = n[8];
                }
                break;
            }
            case 'V':
                if (!v) v = [MTLVertexDescriptor vertexDescriptor];
                v.attributes[i].format = n[1]; v.attributes[i].offset = n[2]; v.attributes[i].bufferIndex = n[3];
                break;
            case 'L':
                if (!v) v = [MTLVertexDescriptor vertexDescriptor];
                v.layouts[i].stride = n[1]; v.layouts[i].stepFunction = n[2]; v.layouts[i].stepRate = n[3];
                break;
            default: return nil;
        }
    }
    if (v) d.vertexDescriptor = v;
    return d;
}

static void read_list(NSString *path) {
    NSString *all = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil];
    for (NSString *line in [all componentsSeparatedByString:@"\n"]) {
        NSArray<NSString *> *part = [line componentsSeparatedByString:@" "];
        if (part.count < 7 || part[0].length < 32 || [known containsObject:line]) continue;
        [known addObject:line];
        for (int i = 0; i < 2; i++) {
            if ([part[(NSUInteger)i] isEqual:@"-"]) continue;
            if (!wanted[part[(NSUInteger)i]]) wanted[part[(NSUInteger)i]] = [NSMutableArray array];
            [wanted[part[(NSUInteger)i]] addObject:line];
        }
    }
}
static void start(void) {                                   /* with the lock */
    if (ready) return;
    ready = [NSMutableDictionary dictionary]; functions = [NSMutableDictionary dictionary]; wanted = [NSMutableDictionary dictionary]; known = [NSMutableSet set];
    queue = [NSOperationQueue new];
    queue.maxConcurrentOperationCount = 3;
    queue.qualityOfService = NSQualityOfServiceUserInitiated;
#if PC_GAME
    NSString *with_app = [NSBundle.mainBundle pathForResource:@"pipelines" ofType:@"txt"];
    if (with_app) read_list(with_app);
    read_list(@OWN);
    fprintf(stderr, "[pipes] %lu in the list\n", (unsigned long)known.count);
#endif
}
static void make_early(id<MTLDevice> device, NSString *line) {      /* with the lock */
    if ([line containsString:@" S*"]) { if (!samples_now) return; line = with_samples(line, samples_now); }
    NSArray<NSString *> *part = [line componentsSeparatedByString:@" "];
    if (ready[line] || !functions[part[0]] || (![part[1] isEqual:@"-"] && !functions[part[1]])) return;
    MTLRenderPipelineDescriptor *d = from_text(line);
    if (!d) { fprintf(stderr, "[pipes] a line is wrong\n"); return; }
    ready[line] = NSNull.null;
    [queue addOperationWithBlock:^{
        NSError *error = nil;
        id<MTLRenderPipelineState> p = [device newRenderPipelineStateWithDescriptor:d error:&error];
        if (!p) fprintf(stderr, "[pipes] could not be made early: %.200s\n", error.localizedDescription.UTF8String);
        pthread_mutex_lock(&mu);
        if (p) { ready[line] = p; n_early++; } else [ready removeObjectForKey:line];
        pthread_cond_broadcast(&done);
        pthread_mutex_unlock(&mu);
    }];
}

/* A shader is compiled. */
void pc_pipes_shader(id<MTLDevice> device, const void *dxbc, id<MTLFunction> f, id<MTLFunction> layered) {
    if (!f) return;
    pthread_mutex_lock(&mu);
    start();
    for (int i = 0; i < 2; i++) {
        id<MTLFunction> one = i ? layered : f;
        if (!one) continue;
        NSString *name = name_of(dxbc, i);
        functions[name] = one;
        for (NSString *line in wanted[name]) make_early(device, line);
    }
    pthread_mutex_unlock(&mu);
}
/* The game makes pictures with this many samples a pixel (its Anti-Aliasing setting). */
void pc_pipes_samples(id<MTLDevice> device, int n) {
    pthread_mutex_lock(&mu);
    start();
    if (n > 1 && n != samples_now) {
        samples_now = n;
        for (NSString *line in known) if ([line containsString:@" S*"]) make_early(device, line);
    }
    pthread_mutex_unlock(&mu);
}
/* The pipeline for a draw. */
id<MTLRenderPipelineState> pc_pipes_make(id<MTLDevice> device, MTLRenderPipelineDescriptor *d, const void *vertex, int layered, const void *pixel, NSError **error) {
    NSString *line = text_of(d, name_of(vertex, layered), d.fragmentFunction && pixel ? name_of(pixel, 0) : @"-");
    pthread_mutex_lock(&mu);
    start();
    while (ready[line] == NSNull.null) pthread_cond_wait(&done, &mu);
    id<MTLRenderPipelineState> p = ready[line];
    if (p) n_used++;
    pthread_mutex_unlock(&mu);
    if (p) return p;
    p = [device newRenderPipelineStateWithDescriptor:d error:error];
    if (!p) return nil;
    pthread_mutex_lock(&mu);
    ready[line] = p;
    n_late++;
    NSString *general = d.rasterSampleCount > 1 ? [line stringByReplacingOccurrencesOfString:[NSString stringWithFormat:@" S%lu ", (unsigned long)d.rasterSampleCount] withString:@" S* "] : line;
#if PC_GAME
    if (![known containsObject:general]) {
        [known addObject:general];
        FILE *f = fopen(OWN, "a");
        if (f) { fprintf(f, "%s\n", general.UTF8String); fclose(f); }
    }
#endif
    pthread_mutex_unlock(&mu);
    return p;
}
void pc_pipes_count(int *early, int *used, int *late) {
    pthread_mutex_lock(&mu);
    *early = n_early; *used = n_used; *late = n_late;
    pthread_mutex_unlock(&mu);
}
