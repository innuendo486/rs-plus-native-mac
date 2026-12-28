/* SVG pictures: AppKit draws them, and the program may first change attributes in them, such as a colour. */
#import <AppKit/AppKit.h>
#include "pc_draw.h"

#if !PC_GAME
void draw_xml_free(Obj *o) { if (o->xml) CFRelease(o->xml); o->xml = NULL; }
Obj *draw_svg_new(CFDataRef d, float w, float h) {
    Obj *s = draw_new(K_SVG);
    s->max_w = w; s->max_h = h;
    NSError *e = nil;
    NSXMLDocument *x = d ? [[NSXMLDocument alloc] initWithData:(__bridge NSData *)d options:NSXMLNodeLoadExternalEntitiesNever error:&e] : nil;
    if (x) s->xml = (void *)CFBridgingRetain(x); else if (d) fprintf(stderr, "[draw] an SVG picture could not be read\n");
    return s;
}
CGImageRef draw_svg(Obj *s, double scale) {
    size_t w = (size_t)ceil(s->max_w * scale), h = (size_t)ceil(s->max_h * scale);
    if (!s->xml || !w || !h || w > 8192 || h > 8192) return NULL;
    if (s->img && s->w == (int)w && s->h == (int)h) return CGImageRetain(s->img);
    @autoreleasepool {
        NSImage *i = [[NSImage alloc] initWithData:[(__bridge NSXMLDocument *)s->xml XMLData]];
        if (!i || i.size.width <= 0 || i.size.height <= 0) return NULL;
        CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef g = CGBitmapContextCreate(NULL, w, h, 8, w * 4, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
        CGColorSpaceRelease(rgb);
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:g flipped:NO];
        double k = fmin((double)w / i.size.width, (double)h / i.size.height), iw = i.size.width * k, ih = i.size.height * k;
        [i drawInRect:NSMakeRect(((double)w - iw) / 2, ((double)h - ih) / 2, iw, ih)];
        [NSGraphicsContext restoreGraphicsState];
        CGImageRelease(s->img);
        s->img = CGBitmapContextCreateImage(g);
        s->w = (int)w; s->h = (int)h;
        CGContextRelease(g);
    }
    return CGImageRetain(s->img);
}

static NSString *str(uint64_t va) { const uint16_t *s = (const uint16_t *)(uintptr_t)va; NSUInteger n = 0; while (s && s[n]) n++; return [NSString stringWithCharacters:s length:n]; }
static NSXMLElement *element(Obj *o) { return (__bridge NSXMLElement *)o->xml; }
static uint64_t give(Obj *doc, NSXMLNode *n) {
    if (!n || n.kind != NSXMLElementKind) return 0;
    Obj *e = draw_new(K_ELEMENT);
    e->a = draw_keep(doc);
    e->xml = (void *)CFBridgingRetain(n);
    return VA(e);
}
static NSString *colour(const float *k) {
    return [NSString stringWithFormat:@"rgb(%d,%d,%d)", (int)lroundf(k[0] * 255), (int)lroundf(k[1] * 255), (int)lroundf(k[2] * 255)];
}
static void put(Obj *o, NSString *name, NSString *value) {
    NSXMLElement *e = element(o);
    [e removeAttributeForName:name];
    [e addAttribute:[NSXMLNode attributeWithName:name stringValue:value]];
    CGImageRelease(o->a->img); o->a->img = NULL;                    /* draw it anew */
}
static void put_colour(Obj *o, NSString *name, const float *k) {
    put(o, name, colour(k));
    if (k[3] < 1 && ([name isEqual:@"fill"] || [name isEqual:@"stroke"])) put(o, [name stringByAppendingString:@"-opacity"], [NSString stringWithFormat:@"%g", k[3]]);
}
FN(v_SetView) { ME; CGPoint p = point_of(c->rdx); o->max_w = (float)p.x; o->max_h = (float)p.y; OK; }
FN(v_GetView) { ME; W32F(c->rdx, o->max_w); W32F(c->rdx + 4, o->max_h); c->rax = c->rdx; }
FN(v_Root) { ME; W64(c->rdx, o->xml ? give(o, [(__bridge NSXMLDocument *)o->xml rootElement]) : 0); }
static NSXMLElement *with_id(NSXMLElement *e, NSString *name) {
    if ([[e attributeForName:@"id"].stringValue isEqual:name]) return e;
    for (NSXMLNode *n in e.children) if (n.kind == NSXMLElementKind) { NSXMLElement *f = with_id((NSXMLElement *)n, name); if (f) return f; }
    return nil;
}
FN(v_Find) { ME; W64(c->r8, o->xml ? give(o, with_id([(__bridge NSXMLDocument *)o->xml rootElement], str(c->rdx))) : 0); OK; }
FN(v_Paint) {
    ME;                                                             /* (type, colour, id, out) */
    Obj *p = draw_new(K_PAINT);
    p->style[0] = (uint32_t)c->rdx;
    if (c->r8) memcpy(p->color, P(2), 16); else p->color[3] = 1;
    W64(A(4), VA(p));
    OK;
}
FN(e_Document) { ME; W64(c->rdx, VA(draw_keep(o->a))); }
FN(e_Name) { ME; win32_u8_to_w16(element(o).name.UTF8String, P(1), (uint32_t)c->r8); OK; }
FN(e_NameLen) { ME; c->rax = element(o).name.length; }
FN(e_IsText) { ME; c->rax = 0; }
FN(e_Parent) { ME; W64(c->rdx, give(o->a, element(o).parent)); }
static NSXMLNode *next(NSXMLNode *n, int back) { while (n && n.kind != NSXMLElementKind) n = back ? n.previousSibling : n.nextSibling; return n; }
FN(e_HasChildren) { ME; c->rax = next(element(o).children.firstObject, 0) != nil; }
FN(e_First) { ME; W64(c->rdx, give(o->a, next(element(o).children.firstObject, 0))); }
FN(e_Last) { ME; W64(c->rdx, give(o->a, next(element(o).children.lastObject, 1))); }
FN(e_Previous) { ME; W64(c->r8, give(o->a, next(element(O(1)).previousSibling, 1))); OK; }
FN(e_Next) { ME; W64(c->r8, give(o->a, next(element(O(1)).nextSibling, 0))); OK; }
FN(e_Has) { ME; if (c->r8) W32(c->r8, 0); c->rax = [element(o) attributeForName:str(c->rdx)] != nil; }
FN(e_Remove) { ME; [element(o) removeAttributeForName:str(c->rdx)]; CGImageRelease(o->a->img); o->a->img = NULL; OK; }
/* Three forms of one name: Microsoft's compiler puts them in reverse order. */
FN(e_SetText) { ME; put(o, str(c->rdx), str(c->r9)); OK; }
FN(e_SetValue) {
    ME;                                                             /* (name, type, value, size) */
    uint32_t type = (uint32_t)c->r8, size = (uint32_t)A(4);
    const float *v = FP(3);
    if (type == 1 && size == 16) put_colour(o, str(c->rdx), v);
    else if (type == 0 && size == 4) put(o, str(c->rdx), [NSString stringWithFormat:@"%g", v[0]]);
    else { fprintf(stderr, "[draw] an SVG attribute of type %u and %u bytes is left as it was\n", type, size); }
    OK;
}
/* "#rrggbb", "#rgb", "rgb(r,g,b)" or a few names; NO for "none" and what is unknown. */
static BOOL read_colour(NSString *s, float *k) {
    unsigned v = 0, r, g, b;
    s = s.lowercaseString;
    k[3] = 1;
    if ([s hasPrefix:@"#"]) {
        if (![[NSScanner scannerWithString:[s substringFromIndex:1]] scanHexInt:&v]) return NO;
        if (s.length == 4) v = (v >> 8 & 15) * 0x110000 | (v >> 4 & 15) * 0x1100 | (v & 15) * 0x11;
    } else if (sscanf(s.UTF8String, "rgb(%u ,%u ,%u", &r, &g, &b) == 3) v = r << 16 | g << 8 | b;
    else if ([s isEqual:@"white"]) v = 0xffffff;
    else if (![s isEqual:@"black"]) return NO;
    k[0] = (v >> 16 & 255) / 255.0f; k[1] = (v >> 8 & 255) / 255.0f; k[2] = (v & 255) / 255.0f;
    return YES;
}
FN(e_GetValue) {
    ME;                                                             /* (name, type, value, size) */
    NSString *s = [element(o) attributeForName:str(c->rdx)].stringValue;
    uint32_t type = (uint32_t)c->r8, size = (uint32_t)A(4);
    float v[4] = {0, 0, 0, 1};
    int ok = 0;
    if (s && type == 1 && size == 16) ok = read_colour(s, v);
    else if (s && type == 0 && size == 4) { v[0] = s.floatValue; ok = 1; }
    else if (s && type == 12 && size == 16) { NSString *t = [s stringByReplacingOccurrencesOfString:@"," withString:@" "]; ok = sscanf(t.UTF8String, "%f %f %f %f", v, v + 1, v + 2, v + 3) == 4; }
    else if (s && type == 13 && size == 8) { v[0] = s.floatValue; uint32_t unit = [s hasSuffix:@"%"]; memcpy(v + 1, &unit, 4); ok = 1; }
    else if (s) fprintf(stderr, "[draw] an SVG attribute of type %u and %u bytes was asked for\n", type, size);
    if (ok) memcpy(P(3), v, size);
    c->rax = ok ? 0 : E_INVALIDARG_;
}
FN(e_GetText) { ME; NSString *s = [element(o) attributeForName:str(c->rdx)].stringValue; if (s) win32_u8_to_w16(s.UTF8String, P(3), (uint32_t)A(4)); c->rax = s ? 0 : E_INVALIDARG_; }
FN(e_GetLen) { ME; NSString *s = [element(o) attributeForName:str(c->rdx)].stringValue; W32(c->r9, (uint32_t)s.length); c->rax = s ? 0 : E_INVALIDARG_; }
FN(e_SetPaint) { ME; Obj *p = O(2); if (p && p->kind == K_PAINT) { if (p->style[0] == 0) put(o, str(c->rdx), @"none"); else put_colour(o, str(c->rdx), p->color); } OK; }
FN(p_SetColour) { ME; memcpy(o->color, P(1), 16); OK; }

void draw_svg_register(void) {
#define S(slot, name, fn) draw_set(k, slot, name, fn)
    Kind k = K_SVG;
    draw_table(k, "ID2D1SvgDocument", 16);
    draw_same(k, 3, 3, K_BITMAP);
    S(4, "ID2D1SvgDocument::SetViewportSize", v_SetView); S(5, "ID2D1SvgDocument::GetViewportSize", v_GetView); S(7, "ID2D1SvgDocument::GetRoot", v_Root); S(8, "ID2D1SvgDocument::FindElementById", v_Find);
    S(11, "ID2D1SvgDocument::CreatePaint", v_Paint);
    k = K_ELEMENT;
    draw_table(k, "ID2D1SvgElement", 34);
    draw_same(k, 3, 3, K_BITMAP);
    S(4, "ID2D1SvgElement::GetDocument", e_Document); S(5, "ID2D1SvgElement::GetTagName", e_Name); S(6, "ID2D1SvgElement::GetTagNameLength", e_NameLen); S(7, "ID2D1SvgElement::IsTextContent", e_IsText);
    S(8, "ID2D1SvgElement::GetParent", e_Parent); S(9, "ID2D1SvgElement::HasChildNodes", e_HasChildren); S(10, "ID2D1SvgElement::GetFirstChild", e_First); S(11, "ID2D1SvgElement::GetLastChild", e_Last);
    S(12, "ID2D1SvgElement::GetPreviousChild", e_Previous); S(13, "ID2D1SvgElement::GetNextChild", e_Next); S(19, "ID2D1SvgElement::IsAttributeSpecified", e_Has); S(23, "ID2D1SvgElement::RemoveAttribute", e_Remove);
    S(27, "ID2D1SvgElement::SetAttributeValue(text)", e_SetText); S(28, "ID2D1SvgElement::SetAttributeValue(value)", e_SetValue); S(29, "ID2D1SvgElement::SetAttributeValue(paint)", e_SetPaint);
    S(30, "ID2D1SvgElement::GetAttributeValue(text)", e_GetText); S(31, "ID2D1SvgElement::GetAttributeValue(value)", e_GetValue); S(33, "ID2D1SvgElement::GetAttributeValueLength", e_GetLen);
    k = K_PAINT;
    draw_table(k, "ID2D1SvgPaint", 12);
    draw_same(k, 3, 3, K_BITMAP);
    S(8, "ID2D1SvgPaint::SetColor", p_SetColour);
}
#endif
