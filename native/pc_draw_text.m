/* DirectWrite on Core Text. */
#import <AppKit/AppKit.h>
#include "pc_draw.h"

#if !PC_GAME
typedef struct { uint32_t start, len; int kind; float f; Obj *brush; char name[128]; } Range;
enum { R_FAMILY, R_WEIGHT, R_SLANT, R_SIZE, R_UNDERLINE, R_STRIKE, R_BRUSH };
typedef struct { CTLineRef line; int start, len, blank, newline; float x, y, w, w_all, height, base; int trimmed; } Line;
#define LINES(o) ((Line *)(o)->lines)

/* ---- Fonts ---- */
static CTFontRef font_for(const char *family, float size, int weight, int slant) {       /* not retained */
    static NSMutableDictionary *seen;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (size <= 0) size = 12;
    pthread_mutex_lock(&mu);
    if (!seen) seen = [NSMutableDictionary new];
    NSString *name = [NSString stringWithUTF8String:family] ?: @"", *key = [NSString stringWithFormat:@"%@ %g %d %d", name, size, weight, slant];
    id have = seen[key];
    if (!have) {
        static const CGFloat weights[] = {-0.8, -0.8, -0.6, -0.4, 0, 0.23, 0.3, 0.4, 0.56, 0.62};
        CGFloat w = weights[weight < 0 ? 4 : weight > 999 ? 9 : weight / 100];
        NSDictionary *traits = @{(id)kCTFontWeightTrait: @(w), (id)kCTFontSymbolicTrait: @(slant ? kCTFontItalicTrait : 0)};
        CTFontDescriptorRef d = CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)@{(id)kCTFontFamilyNameAttribute: name, (id)kCTFontTraitsAttribute: traits});
        CTFontDescriptorRef m = CTFontDescriptorCreateMatchingFontDescriptor(d, (__bridge CFSetRef)[NSSet setWithObject:(id)kCTFontFamilyNameAttribute]);
        if (m) { have = CFBridgingRelease(CTFontCreateWithFontDescriptor(m, size, NULL)); CFRelease(m); }
        else {
            static NSMutableSet *said;
            if (!said) said = [NSMutableSet new];
            if (![said containsObject:name]) { [said addObject:name]; fprintf(stderr, "[draw] no font \"%s\": the system's own is used\n", family); }
            have = [NSFont systemFontOfSize:size weight:w];
            if (slant) have = [[NSFontManager sharedFontManager] convertFont:have toHaveTrait:NSItalicFontMask];
        }
        CFRelease(d);
        seen[key] = have;
    }
    pthread_mutex_unlock(&mu);
    return (__bridge CTFontRef)have;
}

/* ---- Layout ---- */
void draw_layout_free(Obj *o) {
    Line *l = LINES(o);
    for (int i = 0; i < o->n_lines; i++) if (l[i].line) CFRelease(l[i].line);
    free(l);
    o->lines = NULL; o->n_lines = 0;
}
void draw_ranges_free(Obj *o) {
    Range *r = o->ranges;
    for (int i = 0; i < o->n_ranges; i++) draw_drop(r[i].brush);
    free(r);
    o->ranges = NULL; o->n_ranges = 0;
}
static int blank(uint16_t u) { return u == ' ' || u == '\t' || u == '\r' || u == '\n' || u == 0x3000; }
static void shape(Obj *o) {
    if (o->lines) return;
    @autoreleasepool {
        NSString *s = [[NSString alloc] initWithCharacters:o->text length:(NSUInteger)o->len];
        NSMutableAttributedString *a = [[NSMutableAttributedString alloc] initWithString:s];
        /* Font properties can overlap, so each stretch between the ends of ranges gets its own font. */
        const Range *r = o->ranges;
        NSMutableIndexSet *cuts = [NSMutableIndexSet indexSetWithIndex:0];
        for (int i = 0; i < o->n_ranges; i++) {
            if (r[i].start < (uint32_t)o->len) [cuts addIndex:r[i].start];
            uint64_t end = (uint64_t)r[i].start + r[i].len;
            if (end < (uint64_t)o->len) [cuts addIndex:(NSUInteger)end];
        }
        for (NSUInteger at = 0; at < (NSUInteger)o->len;) {
            NSUInteger next = [cuts indexGreaterThanIndex:at];
            if (next == NSNotFound) next = (NSUInteger)o->len;
            const char *family = o->family;
            float size = o->size;
            int weight = o->weight, slant = o->slant;
            for (int i = 0; i < o->n_ranges; i++) {
                if (r[i].start > at || (uint64_t)r[i].start + r[i].len <= at) continue;
                if (r[i].kind == R_FAMILY) family = r[i].name;
                if (r[i].kind == R_SIZE) size = r[i].f;
                if (r[i].kind == R_WEIGHT) weight = (int)r[i].f;
                if (r[i].kind == R_SLANT) slant = (int)r[i].f;
            }
            [a addAttribute:(id)kCTFontAttributeName value:(__bridge id)font_for(family, size, weight, slant) range:NSMakeRange(at, next - at)];
            [a addAttribute:(id)kCTForegroundColorFromContextAttributeName value:@YES range:NSMakeRange(at, next - at)];
            at = next;
        }
        CTFontRef base = font_for(o->family, o->size, o->weight, o->slant);
        float up = (float)CTFontGetAscent(base), down = (float)CTFontGetDescent(base), gap = (float)CTFontGetLeading(base), y = 0, widest = 0;
        CTTypesetterRef ts = CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)a);
        int room = 8;
        Line *l = calloc((size_t)room, sizeof *l);
        int n = 0, at = 0;
        do {
            if (n == room) { l = realloc(l, (size_t)(room *= 2) * sizeof *l); }
            Line *q = &l[n++];
            memset(q, 0, sizeof *q);
            q->start = at;
            double width = o->wrap == 1 ? 1e7 : o->max_w;
            if (at < o->len) {
                CFIndex k = o->wrap == 4 ? CTTypesetterSuggestClusterBreak(ts, at, width) : CTTypesetterSuggestLineBreak(ts, at, width);
                if (k < 1) k = (CFIndex)[s rangeOfComposedCharacterSequenceAtIndex:(NSUInteger)at].length;
                q->len = (int)k;
                q->line = CTTypesetterCreateLine(ts, CFRangeMake(at, k));
                CGFloat u, d, g;
                q->w_all = (float)CTLineGetTypographicBounds(q->line, &u, &d, &g);
                q->w = q->w_all - (float)CTLineGetTrailingWhitespaceWidth(q->line);
                int e = at + (int)k;
                if (o->text[e - 1] == '\n') q->newline = e - at > 1 && o->text[e - 2] == '\r' ? 2 : 1;
                while (e > at && blank(o->text[e - 1])) { e--; q->blank++; }
                if (o->trim[0] && o->wrap == 1 && q->w > o->max_w && o->max_w > 0) {
                    NSAttributedString *dots = [[NSAttributedString alloc] initWithString:@"\u2026" attributes:[a attributesAtIndex:(NSUInteger)at effectiveRange:NULL]];
                    CTLineRef t = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)dots), cut = CTLineCreateTruncatedLine(q->line, o->max_w, kCTLineTruncationEnd, t);
                    CFRelease(t);
                    if (cut) { CFRelease(q->line); q->line = cut; q->w = q->w_all = (float)CTLineGetTypographicBounds(cut, NULL, NULL, NULL); q->trimmed = 1; }
                }
                q->base = (float)u; q->height = (float)(u + d + g);
                at += (int)k;
            } else { q->base = up; q->height = up + down + gap; }
            if (o->spacing_method == 1) { q->height = o->spacing; q->base = o->baseline; }
            if (o->spacing_method == 2) { q->height *= o->spacing; q->base *= o->baseline; }
            q->y = y;
            y += q->height;
            if (q->w > widest) widest = q->w;
        } while (at < o->len || (at && o->text[at - 1] == '\n' && l[n - 1].len));
        CFRelease(ts);
        o->text_w = widest; o->text_h = y;
        float top = o->para == 1 ? o->max_h - y : o->para == 2 ? (o->max_h - y) / 2 : 0;
        for (int i = 0; i < n; i++) {
            l[i].y += top;
            l[i].x = o->align == 1 ? o->max_w - l[i].w : o->align == 2 ? (o->max_w - l[i].w) / 2 : 0;
        }
        o->lines = l; o->n_lines = n;
    }
}
Obj *draw_layout_new(const uint16_t *s, int n, Obj *f, float w, float h) {
    Obj *o = draw_new(K_LAYOUT);
    o->text = malloc((size_t)n * 2 + 2);
    memcpy(o->text, s, (size_t)n * 2);
    o->text[n] = 0;
    o->len = n;
    if (f) {
        memcpy(o->family, f->family, sizeof o->family);
        o->size = f->size; o->weight = f->weight; o->slant = f->slant; o->stretch = f->stretch; o->align = f->align; o->para = f->para; o->wrap = f->wrap;
        o->spacing_method = f->spacing_method; o->spacing = f->spacing; o->baseline = f->baseline; o->tab = f->tab;
        memcpy(o->trim, f->trim, sizeof o->trim);
    }
    o->max_w = w; o->max_h = h;
    return o;
}

/* ---- Drawing ---- */
static const float *colour(Obj *b) { static const float black[4] = {0, 0, 0, 1}; return !b ? black : b->kind == K_SOLID ? b->color : b->a && b->a->stops ? b->a->stops + 1 : black; }
void draw_layout(Obj *rt, CGPoint at, Obj *o, Obj *brush, int options) {
    if (!rt->a || !rt->a->cg || !o) return;
    CGContextRef g = rt->a->cg;
    shape(o);
    draw_begin(rt);
    if (options & 2) CGContextClipToRect(g, CGRectMake(at.x, at.y, o->max_w, o->max_h));
    CGContextSetTextMatrix(g, CGAffineTransformMakeScale(1, -1));
    CGContextSetTextDrawingMode(g, kCGTextFill);
    const Range *rg = o->ranges;
    CGRect all = CGRectNull;
    for (int i = 0; i < o->n_lines; i++) {
        const Line *l = &LINES(o)[i];
        if (!l->line) continue;
        double x = at.x + l->x, y = at.y + l->y + l->base;
        if (!(options & 1) && rt->t.b == 0 && rt->t.c == 0 && rt->t.d == 1) { int k = rt->a->k ? rt->a->k : 1; y = round((y + rt->t.ty) * k) / k - rt->t.ty; }
        all = CGRectUnion(all, CGRectMake(x - 2, y - l->height, l->w_all + 4, l->height * 2));
        CFArrayRef runs = CTLineGetGlyphRuns(l->line);
        for (CFIndex k = 0; k < CFArrayGetCount(runs); k++) {
            CTRunRef run = CFArrayGetValueAtIndex(runs, k);
            CFIndex n = CTRunGetGlyphCount(run);
            if (!n) continue;
            /* The program may colour or underline a part of a run. */
            CFIndex *idx = malloc((size_t)n * sizeof *idx);
            CGPoint *pos = malloc((size_t)n * sizeof *pos);
            CTRunGetStringIndices(run, CFRangeMake(0, 0), idx);
            CTRunGetPositions(run, CFRangeMake(0, 0), pos);
            double end = pos[0].x + CTRunGetTypographicBounds(run, CFRangeMake(0, 0), NULL, NULL, NULL);
            CTFontRef font = CFDictionaryGetValue(CTRunGetAttributes(run), kCTFontAttributeName);
            for (CFIndex a = 0, b; a < n; a = b) {
                Obj *use = brush;
                int under = 0, strike = 0, first = 1;
                for (b = a; b < n; b++) {
                    Obj *u = brush;
                    int un = 0, st = 0;
                    for (int q = 0; q < o->n_ranges; q++) {
                        if ((uint32_t)idx[b] < rg[q].start || (uint64_t)idx[b] >= (uint64_t)rg[q].start + rg[q].len) continue;
                        if (rg[q].kind == R_BRUSH) u = rg[q].brush ? rg[q].brush : brush;
                        if (rg[q].kind == R_UNDERLINE) un = rg[q].f != 0;
                        if (rg[q].kind == R_STRIKE) st = rg[q].f != 0;
                    }
                    if (first) { use = u; under = un; strike = st; first = 0; }
                    else if (u != use || un != under || st != strike) break;
                }
                const float *q = colour(use);
                CGContextSetRGBFillColor(g, q[0], q[1], q[2], q[3] * (use ? use->opacity : 1));
                CGContextSetTextPosition(g, x, y);
                CTRunDraw(run, g, CFRangeMake(a, b - a));
                double from = x + pos[a].x, to = x + (b < n ? pos[b].x : end), thick = font ? fmax(1, CTFontGetUnderlineThickness(font)) : 1;
                if (under) CGContextFillRect(g, CGRectMake(from, y - (font ? CTFontGetUnderlinePosition(font) : -2), to - from, thick));
                if (strike) CGContextFillRect(g, CGRectMake(from, y - (font ? CTFontGetXHeight(font) / 2 : 4), to - from, thick));
            }
            free(idx); free(pos);
        }
    }
    draw_end(rt);
    if (rt->a->kind == K_LIST) rt->a->drawn = CGRectUnion(rt->a->drawn, CGRectApplyAffineTransform(all, rt->t));
}

/* ---- Text format ---- */
static void changed(Obj *o) { if (o->kind == K_LAYOUT) draw_layout_free(o); }
static float ret_f(CPU64 *c, float v) { memset(&c->xmm[0], 0, 16); return c->xmm[0].f[0] = v; }
FN(f_SetAlign) { ME; o->align = (int)c->rdx; changed(o); OK; }
FN(f_SetPara) { ME; o->para = (int)c->rdx; changed(o); OK; }
FN(f_SetWrap) { ME; o->wrap = (int)c->rdx; changed(o); OK; }
FN(f_SetReading) { ME; o->reading = (int)c->rdx; OK; }
FN(f_SetFlow) { ME; o->flow = (int)c->rdx; OK; }
FN(f_SetTab) { ME; o->tab = F(1); OK; }
FN(f_SetTrim) { ME; memcpy(o->trim, P(1), 12); changed(o); OK; }
FN(f_SetSpacing) { ME; o->spacing_method = (int)c->rdx; o->spacing = F(2); o->baseline = F(3); changed(o); OK; }
FN(f_GetAlign) { ME; c->rax = (uint32_t)o->align; }
FN(f_GetPara) { ME; c->rax = (uint32_t)o->para; }
FN(f_GetWrap) { ME; c->rax = (uint32_t)o->wrap; }
FN(f_GetReading) { ME; c->rax = (uint32_t)o->reading; }
FN(f_GetFlow) { ME; c->rax = (uint32_t)o->flow; }
FN(f_GetTab) { ME; ret_f(c, o->tab); }
FN(f_GetTrim) { ME; memcpy(P(1), o->trim, 12); if (c->r8) W64(c->r8, 0); OK; }
FN(f_GetSpacing) { ME; if (c->rdx) W32(c->rdx, (uint32_t)o->spacing_method); if (c->r8) W32F(c->r8, o->spacing); if (c->r9) W32F(c->r9, o->baseline); OK; }
FN(f_GetNameLen) { ME; uint16_t w[128]; c->rax = (uint32_t)win32_u8_to_w16(o->family, w, 128); uint32_t n = 0; while (w[n]) n++; c->rax = n; }
FN(f_GetName) { ME; win32_u8_to_w16(o->family, P(1), (uint32_t)c->r8); OK; }
FN(f_GetWeight) { ME; c->rax = (uint32_t)o->weight; }
FN(f_GetSlant) { ME; c->rax = (uint32_t)o->slant; }
FN(f_GetStretch) { ME; c->rax = (uint32_t)(o->stretch ? o->stretch : 5); }
FN(f_GetSize) { ME; ret_f(c, o->size); }
FN(f_LocaleLen) { (void)ud; c->rax = 5; }
FN(f_Locale) { (void)ud; win32_u8_to_w16("en-us", P(1), (uint32_t)c->r8); OK; }

/* ---- Text layout ---- */
static Range *range(Obj *o, uint64_t where, int kind) {
    o->ranges = realloc(o->ranges, (size_t)(o->n_ranges + 1) * sizeof(Range));
    Range *r = (Range *)o->ranges + o->n_ranges++;
    memset(r, 0, sizeof *r);
    r->start = (uint32_t)where; r->len = (uint32_t)(where >> 32); r->kind = kind;
    if (kind < R_UNDERLINE) changed(o);
    return r;
}
FN(l_SetMaxW) { ME; if (o->max_w != F(1)) { o->max_w = F(1); changed(o); } OK; }
FN(l_SetMaxH) { ME; if (o->max_h != F(1)) { o->max_h = F(1); changed(o); } OK; }
FN(l_GetMaxW) { ME; ret_f(c, o->max_w); }
FN(l_GetMaxH) { ME; ret_f(c, o->max_h); }
FN(l_SetFamily) { ME; Range *r = range(o, c->r8, R_FAMILY); win32_w16_to_u8(P(1), r->name, sizeof r->name); OK; }
FN(l_SetNumber) { ME; range(o, c->r8, (int)(uintptr_t)ud)->f = (float)(int32_t)c->rdx; OK; }
FN(l_SetSize) { ME; range(o, c->r8, R_SIZE)->f = F(1); OK; }
FN(l_SetBrush) { ME; range(o, c->r8, R_BRUSH)->brush = draw_keep(O(1)); OK; }
FN(l_Ok) { (void)ud; OK; }
static double before(const Line *l, int i) { return l->line ? CTLineGetOffsetForStringIndex(l->line, i, NULL) : 0; }
FN(l_Metrics) {
    ME;
    shape(o);
    float w_all = 0, left = 1e9f, *m = P(1);
    for (int i = 0; i < o->n_lines; i++) { const Line *l = &LINES(o)[i]; if (l->w_all > w_all) w_all = l->w_all; if (l->x < left) left = l->x; }
    m[0] = left; m[1] = LINES(o)[0].y; m[2] = o->text_w; m[3] = w_all; m[4] = o->text_h; m[5] = o->max_w; m[6] = o->max_h;
    W32(c->rdx + 28, 1); W32(c->rdx + 32, (uint32_t)o->n_lines);
    OK;
}
FN(l_LineMetrics) {
    ME;
    shape(o);
    uint32_t max = (uint32_t)c->r8;
    W32(c->r9, (uint32_t)o->n_lines);
    for (int i = 0; i < o->n_lines && (uint32_t)i < max; i++) {
        const Line *l = &LINES(o)[i];
        uint64_t p = c->rdx + 24ul * (unsigned)i;
        W32(p, (uint32_t)l->len); W32(p + 4, (uint32_t)l->blank); W32(p + 8, (uint32_t)l->newline); W32F(p + 12, l->height); W32F(p + 16, l->base); W32(p + 20, (uint32_t)l->trimmed);
    }
    c->rax = max < (uint32_t)o->n_lines ? 0x8007007Au : 0;
}
FN(l_Overhang) { ME; shape(o); float *m = P(1); m[0] = 0; m[1] = 0; m[2] = o->text_w - o->max_w; m[3] = o->text_h - o->max_h; OK; }
/* One character as the reader sees it. */
static int step(Obj *o, int i) {
    if (o->text[i] == '\r' && i + 1 < o->len && o->text[i + 1] == '\n') return 2;
    NSString *s = [[NSString alloc] initWithCharactersNoCopy:o->text length:(NSUInteger)o->len freeWhenDone:NO];
    NSRange r = [s rangeOfComposedCharacterSequenceAtIndex:(NSUInteger)i];
    return (int)(r.location + r.length) - i;
}
FN(l_Clusters) {
    ME;
    shape(o);
    uint32_t max = (uint32_t)c->r8, n = 0;
    for (int k = 0; k < o->n_lines; k++) {
        const Line *l = &LINES(o)[k];
        for (int i = l->start, s; i < l->start + l->len; i += s, n++) {
            s = step(o, i);
            if (n >= max) continue;
            uint64_t p = c->rdx + 8ul * n;
            int b = blank(o->text[i]), nl = o->text[i] == '\n' || o->text[i] == '\r';
            W32F(p, (float)fabs(before(l, i + s) - before(l, i)));
            W16(p + 4, (uint16_t)s); W16(p + 6, (uint16_t)((b || i + s == l->start + l->len) | b << 1 | nl << 2));
        }
    }
    W32(c->r9, n);
    c->rax = max < n ? 0x8007007Au : 0;
}
static void hit(uint64_t p, Obj *o, const Line *l, int i, int n) {
    double a = i < o->len ? before(l, i) : l->w_all, b = n ? before(l, i + n) : a;
    W32(p, (uint32_t)i); W32(p + 4, (uint32_t)n); W32F(p + 8, l->x + (float)fmin(a, b)); W32F(p + 12, l->y); W32F(p + 16, (float)fabs(b - a)); W32F(p + 20, l->height);
    W32(p + 24, 0); W32(p + 28, 1); W32(p + 32, (uint32_t)l->trimmed);
}
FN(l_HitPoint) {
    ME;
    shape(o);
    float x = F(1), y = F(2);
    int k = 0;
    while (k + 1 < o->n_lines && y >= LINES(o)[k + 1].y) k++;
    const Line *l = &LINES(o)[k];
    double at = x - l->x;
    int i = l->start, end = l->start + l->len - l->newline, s = 0, trail = 0;
    while (i < end) { s = step(o, i); if (at < before(l, i + s) || i + s >= end) break; i += s; }
    if (i < end) trail = at >= (before(l, i) + before(l, i + s)) / 2; else s = 0;
    if (c->r9) W32(c->r9, (uint32_t)trail);
    if (A(4)) W32(A(4), at >= 0 && at <= l->w_all && y >= LINES(o)[0].y && y < l->y + l->height);
    if (A(5)) hit(A(5), o, l, i, s);
    OK;
}
static const Line *line_of(Obj *o, int i) { int k = 0; while (k + 1 < o->n_lines && i >= LINES(o)[k + 1].start) k++; return &LINES(o)[k]; }
FN(l_HitPosition) {
    ME;
    shape(o);
    int i = (int)c->rdx, s = 0;
    if (i > o->len) i = o->len;
    const Line *l = line_of(o, i);
    if (i < o->len) s = step(o, i);
    double x = l->x + before(l, i + ((uint32_t)c->r8 ? s : 0));
    if (c->r9) W32F(c->r9, (float)x);
    if (A(4)) W32F(A(4), l->y);
    if (A(5)) hit(A(5), o, l, i, s);
    OK;
}
FN(l_HitRange) {
    ME;
    shape(o);
    int from = (int)c->rdx, to = from + (int)(uint32_t)c->r8;
    float ox = F(3), oy = F(4);
    uint32_t max = (uint32_t)A(6), n = 0;
    if (to > o->len || to < from) to = o->len;
    for (int k = 0; k < o->n_lines; k++) {
        const Line *l = &LINES(o)[k];
        int a = from > l->start ? from : l->start, b = to < l->start + l->len ? to : l->start + l->len;
        if (a >= b && !(from == to && k == (int)(line_of(o, from) - LINES(o)))) continue;
        if (n < max) { uint64_t p = A(5) + 36ul * n; hit(p, o, l, a, b > a ? b - a : 0); W32F(p + 8, l->x + (float)before(l, a) + ox); W32F(p + 12, l->y + oy); }
        n++;
    }
    W32(A(7), n);
    c->rax = max < n ? 0x8007007Au : 0;
}
FN(l_MinWidth) {
    ME;
    float w = 0;
    for (int i = 0; i < o->len;) {
        int e = i;
        while (e < o->len && !blank(o->text[e])) e++;
        if (e > i) { Obj *q = draw_layout_new(o->text + i, e - i, o, 1e6f, 1e6f); q->wrap = 1; shape(q); if (q->text_w > w) w = q->text_w; draw_drop(q); }
        i = e + 1;
    }
    W32F(c->rdx, w);
    OK;
}

/* ---- Fonts that the program brings along ----
   It gives a loader that lists files, and one that reads them. Each font is registered for this process, and is
   then found by its family's name like any other. */
static uint64_t method(uint64_t object, int slot) { return R64(R64(object) + 8ul * (unsigned)slot); }
FN(w_FontFile) {
    ME;                                                             /* (key, size, loader, out) */
    Obj *f = draw_new(K_FONT_FILE);
    f->n_bytes = (uint32_t)c->r8;
    f->bytes = malloc(f->n_bytes + 1);
    memcpy(f->bytes, P(1), f->n_bytes);
    f->tags[0] = c->r9;
    W64(A(4), VA(f));
    OK;
}
FN(ff_Analyze) { ME; W32(c->rdx, 1); if (c->r8) W32(c->r8, o->n_bytes > 4 && !memcmp(o->bytes, "OTTO", 4) ? 1 : 2); if (c->r9) W32(c->r9, o->n_bytes > 4 && !memcmp(o->bytes, "OTTO", 4) ? 0 : 1); if (A(4)) W32(A(4), 1); OK; }
static void use_font(const void *data, size_t size) {
    CFDataRef d = CFDataCreate(NULL, data, (CFIndex)size);
    CGDataProviderRef p = CGDataProviderCreateWithCFData(d);
    CGFontRef font = CGFontCreateWithDataProvider(p);
    CFErrorRef e = NULL;
    if (!font || !CTFontManagerRegisterGraphicsFont(font, &e)) fprintf(stderr, "[draw] a font of the program's own was refused\n");
    else { CTFontRef t = CTFontCreateWithGraphicsFont(font, 12, NULL, NULL); NSString *n = CFBridgingRelease(CTFontCopyFamilyName(t)); fprintf(stderr, "[draw] font \"%s\"\n", n.UTF8String); CFRelease(t); }
    if (e) CFRelease(e);
    CGFontRelease(font); CGDataProviderRelease(p); CFRelease(d);
}
/* Straight from memory: a loader makes a file of it, a builder collects the files. */
FN(w_MemoryLoader) { ME; W64(c->rdx, VA(draw_new(K_FONT_LOADER))); OK; }
FN(w_Builder) { ME; W64(c->rdx, VA(draw_new(K_FONT_BUILDER))); OK; }
FN(w_FromSet) { ME; W64(ud ? c->r9 : c->r8, VA(draw_new(K_FONTS))); OK; }
FN(ml_File) {
    ME;                                                             /* (factory, data, size, owner, out) */
    Obj *f = draw_new(K_FONT_FILE);
    f->n_bytes = (uint32_t)c->r9;
    f->bytes = malloc(f->n_bytes + 1);
    memcpy(f->bytes, P(2), f->n_bytes);
    W64(A(5), VA(f));
    OK;
}
/* One font of a file, for drawing single glyphs (the notation's signs). Its CTFont, at the size of the design, is in `source`. */
#define FACE(o) ((CTFontRef)(const void *)(o)->source)
FN(w_CreateFace) {
    ME;                                                             /* (type, count, files, index, simulations, out) */
    Obj *file = c->r8 && c->r9 ? (Obj *)(uintptr_t)R64(c->r9) : NULL;
    c->rax = E_INVALIDARG_;
    if (!file || file->kind != K_FONT_FILE) return;
    CFDataRef d = CFDataCreate(NULL, file->bytes, (CFIndex)file->n_bytes);
    CGDataProviderRef p = CGDataProviderCreateWithCFData(d);
    CGFontRef g = CGFontCreateWithDataProvider(p);
    CFRelease(d); CGDataProviderRelease(p);
    if (!g) return;
    Obj *f = draw_new(K_FACE);
    f->source = (CGImageSourceRef)(const void *)CTFontCreateWithGraphicsFont(g, CGFontGetUnitsPerEm(g), NULL, NULL);
    f->fmt = (int)c->rdx;
    CGFontRelease(g);
    W64(A(6), VA(f));
    OK;
}
FN(fa_Type) { ME; c->rax = (uint32_t)o->fmt; }
FN(fa_Zero) { ME; OK; }
FN(fa_Count) { ME; c->rax = (uint32_t)CTFontGetGlyphCount(FACE(o)); }
FN(fa_Metrics) {
    ME;
    CTFontRef f = FACE(o);
    int16_t m[10] = { (int16_t)CTFontGetUnitsPerEm(f), (int16_t)CTFontGetAscent(f), (int16_t)CTFontGetDescent(f), (int16_t)CTFontGetLeading(f), (int16_t)CTFontGetCapHeight(f),
                      (int16_t)CTFontGetXHeight(f), (int16_t)CTFontGetUnderlinePosition(f), (int16_t)CTFontGetUnderlineThickness(f), (int16_t)(CTFontGetXHeight(f) / 2), (int16_t)CTFontGetUnderlineThickness(f) };
    memcpy(P(1), m, sizeof m);
}
FN(fa_GlyphMetrics) {
    ME;                                                             /* (glyphs, count, out, sideways) */
    CTFontRef f = FACE(o);
    const uint16_t *g = P(1);
    int32_t *m = P(3);
    for (uint32_t i = 0; i < (uint32_t)c->r8; i++, m += 7) {
        CGRect r;
        CGSize a;
        CTFontGetBoundingRectsForGlyphs(f, kCTFontOrientationHorizontal, g + i, &r, 1);
        CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, g + i, &a, 1);
        double up = CTFontGetAscent(f), down = CTFontGetDescent(f);
        m[0] = (int32_t)r.origin.x; m[1] = (int32_t)a.width; m[2] = (int32_t)(a.width - CGRectGetMaxX(r));
        m[3] = (int32_t)(up - CGRectGetMaxY(r)); m[4] = (int32_t)(up + down); m[5] = (int32_t)(r.origin.y + down); m[6] = (int32_t)up;
    }
    OK;
}
FN(fa_Indices) {
    ME;                                                             /* (code points, count, out) */
    const uint32_t *code = P(1);
    uint16_t *out = P(3);
    for (uint32_t i = 0; i < (uint32_t)c->r8; i++) {
        UniChar u[2];
        CGGlyph g[2] = {0, 0};
        int n = CFStringGetSurrogatePairForLongCharacter(code[i], u) ? 2 : 1;
        if (n == 1) u[0] = (UniChar)code[i];
        CTFontGetGlyphsForCharacters(FACE(o), u, g, n);
        out[i] = g[0];
    }
    OK;
}
CGPathRef draw_glyphs(Obj *face, float size, const uint16_t *glyphs, const float *advances, const float *offsets, uint32_t n) {
    CTFontRef f = FACE(face);
    CGMutablePathRef all = CGPathCreateMutable();
    double k = size / CTFontGetUnitsPerEm(f), x = 0;
    for (uint32_t i = 0; i < n; i++) {
        CGSize a;
        CGAffineTransform m = CGAffineTransformMake(k, 0, 0, -k, x + (offsets ? offsets[2 * i] : 0), offsets ? -offsets[2 * i + 1] : 0);
        CGPathRef p = CTFontCreatePathForGlyph(f, glyphs[i], &m);
        if (p) { CGPathAddPath(all, NULL, p); CGPathRelease(p); }
        CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, glyphs + i, &a, 1);
        x += advances ? advances[i] : a.width * k;
    }
    return all;
}
FN(fa_Outline) {
    ME;                                                             /* (size, glyphs, advances, offsets, count, sideways, right to left, sink) */
    Obj *sink = O(8);
    c->rax = E_INVALIDARG_;
    if (!sink || sink->kind != K_SINK || !sink->building) { fprintf(stderr, "[draw] glyphs into a sink of the program's own\n"); return; }
    CGPathRef p = draw_glyphs(o, F(1), P(2), FP(3), FP(4), (uint32_t)A(5));
    CGPathAddPath(sink->building, NULL, p);
    CGPathRelease(p);
    OK;
}
FN(sb_Add) { ME; Obj *f = O(1); if (f && f->kind == K_FONT_FILE) use_font(f->bytes, f->n_bytes); OK; }
FN(sb_Set) { ME; W64(c->rdx, VA(draw_new(K_FONTS))); OK; }
static void add_font(CPU64 *c, Obj *f) {
    uint64_t *box = calloc(4, 8), loader = f->tags[0];              /* on the heap: the program writes into it */
    rt_invoke_win64(c, method(loader, 3), loader, VA(f->bytes), f->n_bytes, VA(&box[0]), 0, 0);
    uint64_t stream = box[0];
    if (!stream) { fprintf(stderr, "[draw] a font of the program's own could not be read\n"); free(box); return; }
    rt_invoke_win64(c, method(stream, 5), stream, VA(&box[1]), 0, 0, 0, 0);
    rt_invoke_win64(c, method(stream, 3), stream, VA(&box[2]), 0, box[1], VA(&box[3]), 0);
    if (box[2]) {
        use_font((const void *)(uintptr_t)box[2], box[1]);
        rt_invoke_win64(c, method(stream, 4), stream, box[3], 0, 0, 0, 0);
    }
    rt_invoke_win64(c, method(stream, 2), stream, 0, 0, 0, 0, 0);
    free(box);
}
FN(w_CustomFonts) {
    ME;                                                             /* (loader, key, size, out) */
    uint64_t loader = c->rdx, key = c->r8, size = (uint32_t)c->r9, out = A(4), *box = calloc(4, 8);
    rt_invoke_win64(c, method(loader, 3), loader, VA(o), key, size, VA(&box[0]), 0);
    uint64_t list = box[0];
    for (int i = 0; list && i < 100; i++) {
        box[1] = box[2] = 0;
        rt_invoke_win64(c, method(list, 3), list, VA(&box[1]), 0, 0, 0, 0);
        if (!(uint32_t)box[1]) break;
        rt_invoke_win64(c, method(list, 4), list, VA(&box[2]), 0, 0, 0, 0);
        Obj *f = (Obj *)(uintptr_t)box[2];
        if (f && f->kind == K_FONT_FILE) { add_font(c, f); draw_drop(f); }
    }
    if (list) rt_invoke_win64(c, method(list, 2), list, 0, 0, 0, 0, 0);
    free(box);
    W64(out, VA(draw_new(K_FONTS)));
    OK;
}

/* ---- Factory ---- */
FN(w_CreateFormat) {
    ME;
    Obj *f = draw_new(K_FORMAT);
    win32_w16_to_u8(P(1), f->family, sizeof f->family);
    f->weight = (int)c->r9; f->slant = (int)A(4); f->stretch = (int)A(5); f->size = F(6);
    W64(A(8), VA(f));
    OK;
}
FN(w_CreateLayout) { ME; W64(A(6), VA(draw_layout_new(P(1), (int)(uint32_t)c->r8, O(3), F(4), F(5)))); OK; }
FN(w_CreateSign) { ME; W64(c->r8, VA(draw_new(K_TRIM))); OK; }
FN(w_CreateTypography) { ME; W64(c->rdx, VA(draw_new(K_TYPOGRAPHY))); OK; }
FN(w_CreateParams) { ME; W64(ud ? A(ud == (void *)1 ? 2 : 6) : c->rdx, VA(draw_new(K_PARAMS))); OK; }
static Obj *the_dwrite;
static void w_DWriteCreateFactory(CPU64 *c, void *ud) { (void)ud; W64(c->r8, VA(draw_keep(the_dwrite))); OK; }

void draw_text_register(void) {
#undef S
#define S(slot, name, fn) draw_set(k, slot, name, fn)
    Kind k = K_FORMAT;
    for (int pass = 0; pass < 2; pass++) {
        k = pass ? K_LAYOUT : K_FORMAT;
        draw_table(k, pass ? "IDWriteTextLayout" : "IDWriteTextFormat", pass ? 67 : 28);
        static const struct { const char *name; RTShimFn fn; } both[] = {
            {"SetTextAlignment", f_SetAlign}, {"SetParagraphAlignment", f_SetPara}, {"SetWordWrapping", f_SetWrap}, {"SetReadingDirection", f_SetReading}, {"SetFlowDirection", f_SetFlow},
            {"SetIncrementalTabStop", f_SetTab}, {"SetTrimming", f_SetTrim}, {"SetLineSpacing", f_SetSpacing}, {"GetTextAlignment", f_GetAlign}, {"GetParagraphAlignment", f_GetPara},
            {"GetWordWrapping", f_GetWrap}, {"GetReadingDirection", f_GetReading}, {"GetFlowDirection", f_GetFlow}, {"GetIncrementalTabStop", f_GetTab}, {"GetTrimming", f_GetTrim},
            {"GetLineSpacing", f_GetSpacing}, {NULL, NULL}, {"GetFontFamilyNameLength", f_GetNameLen}, {"GetFontFamilyName", f_GetName}, {"GetFontWeight", f_GetWeight}, {"GetFontStyle", f_GetSlant},
            {"GetFontStretch", f_GetStretch}, {"GetFontSize", f_GetSize}, {"GetLocaleNameLength", f_LocaleLen}, {"GetLocaleName", f_Locale}};
        for (int i = 0; i < 25; i++) if (both[i].fn) S(3 + i, both[i].name, both[i].fn);
    }
    S(28, "IDWriteTextLayout::SetMaxWidth", l_SetMaxW); S(29, "IDWriteTextLayout::SetMaxHeight", l_SetMaxH); S(30, "IDWriteTextLayout::SetFontCollection", l_Ok);
    S(31, "IDWriteTextLayout::SetFontFamilyName", l_SetFamily); S(35, "IDWriteTextLayout::SetFontSize", l_SetSize); S(38, "IDWriteTextLayout::SetDrawingEffect", l_SetBrush);
    S(34, "IDWriteTextLayout::SetFontStretch", l_Ok); S(40, "IDWriteTextLayout::SetTypography", l_Ok); S(41, "IDWriteTextLayout::SetLocaleName", l_Ok);
    static const struct { int slot; const char *name; int kind; } number[] = {{32, "IDWriteTextLayout::SetFontWeight", R_WEIGHT}, {33, "IDWriteTextLayout::SetFontStyle", R_SLANT},
        {36, "IDWriteTextLayout::SetUnderline", R_UNDERLINE}, {37, "IDWriteTextLayout::SetStrikethrough", R_STRIKE}};
    for (int i = 0; i < 4; i++) draw_with(k, number[i].slot, number[i].name, l_SetNumber, (uintptr_t)number[i].kind);
    S(42, "IDWriteTextLayout::GetMaxWidth", l_GetMaxW); S(43, "IDWriteTextLayout::GetMaxHeight", l_GetMaxH); S(59, "IDWriteTextLayout::GetLineMetrics", l_LineMetrics);
    S(60, "IDWriteTextLayout::GetMetrics", l_Metrics); S(61, "IDWriteTextLayout::GetOverhangMetrics", l_Overhang); S(62, "IDWriteTextLayout::GetClusterMetrics", l_Clusters);
    S(63, "IDWriteTextLayout::DetermineMinWidth", l_MinWidth); S(64, "IDWriteTextLayout::HitTestPoint", l_HitPoint); S(65, "IDWriteTextLayout::HitTestTextPosition", l_HitPosition);
    S(66, "IDWriteTextLayout::HitTestTextRange", l_HitRange);
    k = K_TRIM; draw_table(k, "IDWriteInlineObject", 7);
    k = K_TYPOGRAPHY; draw_table(k, "IDWriteTypography", 6); S(3, "IDWriteTypography::AddFontFeature", l_Ok);
    k = K_PARAMS; draw_table(k, "IDWriteRenderingParams", 8);
    k = K_DWRITE;
    draw_table(k, "IDWriteFactory", 24);
    S(10, "IDWriteFactory::CreateRenderingParams", w_CreateParams); draw_with(k, 11, "IDWriteFactory::CreateMonitorRenderingParams", w_CreateParams, 1);
    draw_with(k, 12, "IDWriteFactory::CreateCustomRenderingParams", w_CreateParams, 2); S(15, "IDWriteFactory::CreateTextFormat", w_CreateFormat);
    S(16, "IDWriteFactory::CreateTypography", w_CreateTypography); S(18, "IDWriteFactory::CreateTextLayout", w_CreateLayout); S(20, "IDWriteFactory::CreateEllipsisTrimmingSign", w_CreateSign);
    S(4, "IDWriteFactory::CreateCustomFontCollection", w_CustomFonts); S(5, "IDWriteFactory::RegisterFontCollectionLoader", l_Ok); S(6, "IDWriteFactory::UnregisterFontCollectionLoader", l_Ok);
    S(8, "IDWriteFactory::CreateCustomFontFileReference", w_FontFile); S(9, "IDWriteFactory::CreateFontFace", w_CreateFace); S(13, "IDWriteFactory::RegisterFontFileLoader", l_Ok); S(14, "IDWriteFactory::UnregisterFontFileLoader", l_Ok);
    S(36, "IDWriteFactory3::CreateFontSetBuilder", w_Builder); S(37, "IDWriteFactory3::CreateFontCollectionFromFontSet", w_FromSet); S(43, "IDWriteFactory5::CreateFontSetBuilder", w_Builder);
    S(44, "IDWriteFactory5::CreateInMemoryFontFileLoader", w_MemoryLoader); draw_with(k, 52, "IDWriteFactory6::CreateFontCollectionFromFontSet", w_FromSet, 1); S(53, "IDWriteFactory6::CreateFontSetBuilder", w_Builder);
    k = K_FONT_LOADER; draw_table(k, "IDWriteInMemoryFontFileLoader", 6); S(4, "IDWriteInMemoryFontFileLoader::CreateInMemoryFontFileReference", ml_File);
    k = K_FONT_BUILDER; draw_table(k, "IDWriteFontSetBuilder1", 8); S(6, "IDWriteFontSetBuilder::CreateFontSet", sb_Set); S(7, "IDWriteFontSetBuilder1::AddFontFile", sb_Add);
    k = K_FONT_FILE; draw_table(k, "IDWriteFontFile", 6); S(5, "IDWriteFontFile::Analyze", ff_Analyze);
    k = K_FACE; draw_table(k, "IDWriteFontFace", 18);
    S(3, "IDWriteFontFace::GetType", fa_Type); S(5, "IDWriteFontFace::GetIndex", fa_Zero); S(6, "IDWriteFontFace::GetSimulations", fa_Zero); S(7, "IDWriteFontFace::IsSymbolFont", fa_Zero);
    S(8, "IDWriteFontFace::GetMetrics", fa_Metrics); S(9, "IDWriteFontFace::GetGlyphCount", fa_Count); S(10, "IDWriteFontFace::GetDesignGlyphMetrics", fa_GlyphMetrics);
    S(11, "IDWriteFontFace::GetGlyphIndices", fa_Indices); S(14, "IDWriteFontFace::GetGlyphRunOutline", fa_Outline);
    k = K_FONTS; draw_table(k, "IDWriteFontCollection", 7);
    the_dwrite = draw_new(K_DWRITE);
    rt_register_shim("DWriteCreateFactory", w_DWriteCreateFactory, NULL);
}
#endif
