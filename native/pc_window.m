/* The Workshop's windows, on AppKit. (The game has one window, which the shared SDL code handles.)

   The program sees Windows' picture: whole pixels from the top left of the main screen, at 96 DPI, because it draws
   one to one whatever the DPI is. One of its pixels is a point here, and pc_draw.m draws finer than that. AppKit runs on the main thread; what the user does is queued for the program's thread, which
   collects it with PeekMessage. */
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include "pc_native.h"
#include "pc_ui.h"
#if !PC_GAME
#include <stdatomic.h>
#include <wctype.h>

#define FN(name) static void name(CPU64 *c, void *ud)
#define A(i) win64_arg_i(c, i)
#define P(v) ((void *)(uintptr_t)(v))
#define ON_MAIN(...) pc_ui_sync(^{ @autoreleasepool { __VA_ARGS__ } })
enum { WM_CREATE = 1, WM_DESTROY = 2, WM_MOVE = 3, WM_SIZE = 5, WM_ACTIVATE = 6, WM_SETFOCUS = 7, WM_KILLFOCUS = 8, WM_PAINT = 15, WM_CLOSE = 16, WM_ENABLE = 10,
       WM_ERASE = 20, WM_SHOW = 24, WM_ACTIVATEAPP = 28, WM_CANCELMODE = 31, WM_SETCURSOR = 32, WM_MINMAX = 36, WM_POSCHANGED = 71, WM_NCCREATE = 0x81, WM_NCDESTROY = 0x82,
       WM_NCHITTEST = 0x84, WM_NCACTIVATE = 0x86, WM_KEYDOWN = 0x100, WM_KEYUP, WM_CHAR, WM_SYSKEYDOWN = 0x104, WM_SYSKEYUP, WM_SYSCOMMAND = 0x112,
       WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN, WM_LBUTTONUP, WM_LBUTTONDBLCLK, WM_MOUSEWHEEL = 0x20a, WM_MOUSEHWHEEL = 0x20e, WM_CAPTURECHANGED = 0x215, WM_DROPFILES = 0x233 };
enum { FIRST = 0x1000, MAX = 256 };

@class PCWindow;
typedef struct { uint16_t name[64]; uint64_t value; } Prop;
typedef struct {
    int used, shown, state, paint, off;     /* state: 1 minimised, 2 maximised */
    uint64_t proc, owner, user;
    uint32_t style, ex, class_style;
    int cx, cy, cw, ch;                     /* the inside, on the screen */
    int x, y, w, h;                         /* with the frame */
    int told[5];                            /* what the program knows: cx, cy, cw, ch, state */
    Prop props[8];
    void *layer;
} Win;
static Win wins[MAX];
static __strong PCWindow *mac[MAX];         /* main thread */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static double S = 1;                        /* the program's pixels in a point */
static int fine = 1;                        /* the screen's */
static double screen_h;                     /* in points */
static uint64_t captured, focus;
static int mouse_x, mouse_y, testing, uncovered;
static uint8_t down[256];

typedef struct { uint64_t hwnd, wp, lp; uint32_t msg; uint16_t text[4]; int x, y; } Msg;
static Msg queue[1024];                     /* mu */
static unsigned head, tail;
static uint16_t typed[4];                   /* what the key now being handled types */

static Win *win(uint64_t h) { return h - FIRST < MAX && wins[h - FIRST].used ? &wins[h - FIRST] : NULL; }
static uint64_t number(Win *w) { return FIRST + (uint64_t)(w - wins); }
static void push(uint64_t h, uint32_t msg, uint64_t wp, uint64_t lp) {
    pthread_mutex_lock(&mu);
    Msg *last = head != tail ? &queue[(tail - 1) % 1024] : NULL;
    if (msg == WM_MOUSEMOVE && last && last->msg == msg && last->hwnd == h) tail--;        /* only the latest place counts */
    if (tail - head < 1024) queue[tail++ % 1024] = (Msg){ .hwnd = h, .msg = msg, .wp = wp, .lp = lp, .x = mouse_x, .y = mouse_y };
    pthread_mutex_unlock(&mu);
}
static uint64_t pair(int lo, int hi) { return (uint16_t)lo | (uint64_t)(uint16_t)hi << 16; }

/* ---- Places ---- */
static NSRect to_mac(int x, int y, int w, int h) { return NSMakeRect(x / S, screen_h - (y + h) / S, w / S, h / S); }
static void measure(NSWindow *n, Win *w) {  /* main thread */
    NSRect f = n.frame, i = [n contentRectForFrameRect:f];
    w->x = (int)lround(f.origin.x * S); w->y = (int)lround((screen_h - NSMaxY(f)) * S); w->w = (int)lround(f.size.width * S); w->h = (int)lround(f.size.height * S);
    w->cx = (int)lround(i.origin.x * S); w->cy = (int)lround((screen_h - NSMaxY(i)) * S); w->cw = (int)lround(i.size.width * S); w->ch = (int)lround(i.size.height * S);
    w->state = n.miniaturized ? 1 : w->state == 1 ? 0 : w->state;
}

/* ---- Keys: the Mac's code, Windows' code, the PC keyboard's code (0x100: an extended one), its name ---- */
static const struct { uint8_t mac, vk; uint16_t scan; const char *name; } keys[] = {
    {36, 0x0d, 0x1c, "Enter"}, {76, 0x0d, 0x11c, "Num Enter"}, {48, 0x09, 0x0f, "Tab"}, {49, 0x20, 0x39, "Space"}, {51, 0x08, 0x0e, "Backspace"}, {53, 0x1b, 0x01, "Esc"},
    {117, 0x2e, 0x153, "Delete"}, {114, 0x2d, 0x152, "Insert"}, {115, 0x24, 0x147, "Home"}, {119, 0x23, 0x14f, "End"}, {116, 0x21, 0x149, "Page Up"}, {121, 0x22, 0x151, "Page Down"},
    {123, 0x25, 0x14b, "Left"}, {124, 0x27, 0x14d, "Right"}, {126, 0x26, 0x148, "Up"}, {125, 0x28, 0x150, "Down"},
    {122, 0x70, 0x3b, "F1"}, {120, 0x71, 0x3c, "F2"}, {99, 0x72, 0x3d, "F3"}, {118, 0x73, 0x3e, "F4"}, {96, 0x74, 0x3f, "F5"}, {97, 0x75, 0x40, "F6"},
    {98, 0x76, 0x41, "F7"}, {100, 0x77, 0x42, "F8"}, {101, 0x78, 0x43, "F9"}, {109, 0x79, 0x44, "F10"}, {103, 0x7a, 0x57, "F11"}, {111, 0x7b, 0x58, "F12"},
    {29, '0', 0x0b, "0"}, {18, '1', 0x02, "1"}, {19, '2', 0x03, "2"}, {20, '3', 0x04, "3"}, {21, '4', 0x05, "4"}, {23, '5', 0x06, "5"}, {22, '6', 0x07, "6"}, {26, '7', 0x08, "7"},
    {28, '8', 0x09, "8"}, {25, '9', 0x0a, "9"},
    {0, 'A', 0x1e, "A"}, {11, 'B', 0x30, "B"}, {8, 'C', 0x2e, "C"}, {2, 'D', 0x20, "D"}, {14, 'E', 0x12, "E"}, {3, 'F', 0x21, "F"}, {5, 'G', 0x22, "G"}, {4, 'H', 0x23, "H"},
    {34, 'I', 0x17, "I"}, {38, 'J', 0x24, "J"}, {40, 'K', 0x25, "K"}, {37, 'L', 0x26, "L"}, {46, 'M', 0x32, "M"}, {45, 'N', 0x31, "N"}, {31, 'O', 0x18, "O"}, {35, 'P', 0x19, "P"},
    {12, 'Q', 0x10, "Q"}, {15, 'R', 0x13, "R"}, {1, 'S', 0x1f, "S"}, {17, 'T', 0x14, "T"}, {32, 'U', 0x16, "U"}, {9, 'V', 0x2f, "V"}, {13, 'W', 0x11, "W"}, {7, 'X', 0x2d, "X"},
    {16, 'Y', 0x15, "Y"}, {6, 'Z', 0x2c, "Z"},
    {82, 0x60, 0x52, "Num 0"}, {83, 0x61, 0x4f, "Num 1"}, {84, 0x62, 0x50, "Num 2"}, {85, 0x63, 0x51, "Num 3"}, {86, 0x64, 0x4b, "Num 4"}, {87, 0x65, 0x4c, "Num 5"}, {88, 0x66, 0x4d, "Num 6"},
    {89, 0x67, 0x47, "Num 7"}, {91, 0x68, 0x48, "Num 8"}, {92, 0x69, 0x49, "Num 9"}, {67, 0x6a, 0x37, "Num *"}, {69, 0x6b, 0x4e, "Num +"}, {78, 0x6d, 0x4a, "Num -"}, {65, 0x6e, 0x53, "Num Del"},
    {75, 0x6f, 0x135, "Num /"}, {41, 0xba, 0x27, ";"}, {24, 0xbb, 0x0d, "="}, {43, 0xbc, 0x33, ","}, {27, 0xbd, 0x0c, "-"}, {47, 0xbe, 0x34, "."}, {44, 0xbf, 0x35, "/"}, {50, 0xc0, 0x29, "`"},
    {33, 0xdb, 0x1a, "["}, {42, 0xdc, 0x2b, "\\"}, {30, 0xdd, 0x1b, "]"}, {39, 0xde, 0x28, "'"}, {10, 0xe2, 0x56, "\\"},
    {255, 0x10, 0x2a, "Shift"}, {255, 0x11, 0x1d, "Ctrl"}, {255, 0x12, 0x38, "Alt"}, {57, 0x14, 0x3a, "Caps Lock"} };
enum { KEYS = sizeof keys / sizeof *keys };
static int scan_of(int vk) { for (int i = 0; i < KEYS; i++) if (keys[i].vk == vk) return keys[i].scan; return 0; }
static void key_message(uint64_t h, int vk, int on, int again, const uint16_t *text) {
    if (!win(h) || !vk) return;
    int scan = scan_of(vk), alt = down[0x12] && !down[0x11];
    if (on) again |= down[vk] != 0;
    down[vk] = (uint8_t)on;
    push(h, (alt || vk == 0x12 ? WM_SYSKEYDOWN : WM_KEYDOWN) + !on, (uint64_t)vk,
         1 | (uint64_t)(scan & 255) << 16 | (uint64_t)(scan >> 8) << 24 | (uint64_t)alt << 29 | (uint64_t)(on ? again : 1) << 30 | (uint64_t)!on << 31);
    if (text) { pthread_mutex_lock(&mu); memcpy(queue[(tail - 1) % 1024].text, text, 8); pthread_mutex_unlock(&mu); }
}
static void modifiers(uint64_t h, NSEventModifierFlags f) {
    const int now[3][2] = { {0x10, (f & NSEventModifierFlagShift) != 0}, {0x11, (f & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) != 0}, {0x12, (f & NSEventModifierFlagOption) != 0} };
    for (int i = 0; i < 3; i++) if (now[i][1] != (down[now[i][0]] != 0)) key_message(h, now[i][0], now[i][1], 0, NULL);
}
static void key_event(uint64_t h, NSEvent *e, int on) {
    uint16_t text[4] = {0};
    int vk = 0;
    NSString *plain = e.charactersIgnoringModifiers.uppercaseString, *s = e.characters;
    unichar p = plain.length ? [plain characterAtIndex:0] : 0;
    if (p >= 'A' && p <= 'Z') vk = p;       /* letters go by what they are, the rest by where they are */
    for (int i = 0; i < KEYS && !vk; i++) if (keys[i].mac == e.keyCode && !(keys[i].vk >= 'A' && keys[i].vk <= 'Z')) vk = keys[i].vk;
    modifiers(h, e.modifierFlags);
    if (on) {
        NSUInteger n = 0;
        for (NSUInteger i = 0; i < s.length && n < 3; i++) {
            unichar u = [s characterAtIndex:i];
            if (u >= 0xf700 && u < 0xf900) continue;                /* arrows and the like */
            if (vk == 8) u = 8;
            if (vk == 13) u = 13;
            if (down[0x11] && !down[0x12]) { if (vk < 'A' || vk > 'Z') continue; u = (unichar)(vk & 31); }
            text[n++] = u;
        }
        /* Option writes characters here, as AltGr does on Windows: then it is not Alt. */
        if (down[0x12] && text[0] && !(p >= 'A' && p <= 'Z' && text[0] > 126) && text[0] > 32) { key_message(h, 0x12, 0, 0, NULL); }
    }
    key_message(h, vk, on, on && e.isARepeat, on ? text : NULL);
}

/* ---- The mouse ---- */
static uint64_t held(void) { return (uint64_t)((down[1] ? 1 : 0) | (down[2] ? 2 : 0) | (down[0x10] ? 4 : 0) | (down[0x11] ? 8 : 0) | (down[4] ? 16 : 0)); }
/* what: 0 moved, 1 pressed, 2 let go; at a place on the screen */
static void mouse(uint64_t h, int what, int button, int clicks, int x, int y) {
    static const uint8_t vk[] = {1, 2, 4};
    static const uint16_t msg[] = {WM_LBUTTONDOWN, 0x204, 0x207};
    if (captured && win(captured)) h = captured;
    Win *w = win(h);
    if (!w || w->off || button > 2) return;
    mouse_x = x; mouse_y = y;
    if (what) down[vk[button]] = what == 1;
    uint64_t at = pair(x - w->cx, y - w->cy);
    if (!what) { if (!captured) push(h, WM_SETCURSOR, h, pair(1, WM_MOUSEMOVE)); push(h, WM_MOUSEMOVE, held(), at); return; }
    int twice = what == 1 && clicks == 2 && w->class_style & 8;
    push(h, msg[button] + (twice ? 2u : (unsigned)(what - 1)), held(), at);
}

/* ---- The Mac side ---- */
@interface PCWindow : NSWindow <NSWindowDelegate>
@property int at;
@end
@interface PCView : NSView
@property int at;
@end
@implementation PCWindow
- (BOOL)canBecomeKeyWindow { return !(wins[self.at].ex & 0x08000000) && !wins[self.at].off; }
- (BOOL)canBecomeMainWindow { return self.styleMask & NSWindowStyleMaskTitled ? YES : NO; }
- (NSRect)constrainFrameRect:(NSRect)r toScreen:(NSScreen *)s { return self.styleMask & NSWindowStyleMaskTitled ? [super constrainFrameRect:r toScreen:s] : r; }
- (BOOL)windowShouldClose:(NSWindow *)w { (void)w; if (!wins[self.at].off) push(FIRST + (uint64_t)self.at, WM_CLOSE, 0, 0); return NO; }
- (void)windowDidResize:(NSNotification *)n { (void)n; wins[self.at].state = self.zoomed && self.styleMask & NSWindowStyleMaskTitled ? 2 : 0; measure(self, &wins[self.at]); }
- (void)windowDidMove:(NSNotification *)n { (void)n; measure(self, &wins[self.at]); }
- (void)windowDidMiniaturize:(NSNotification *)n { (void)n; measure(self, &wins[self.at]); }
- (void)windowDidDeminiaturize:(NSNotification *)n { (void)n; measure(self, &wins[self.at]); }
- (void)windowDidBecomeKey:(NSNotification *)n {
    (void)n;
    uint64_t h = FIRST + (uint64_t)self.at;
    focus = h;
    push(h, WM_NCACTIVATE, 1, 0); push(h, WM_ACTIVATE, 1, 0); push(h, WM_SETFOCUS, 0, 0);
}
- (void)windowDidResignKey:(NSNotification *)n {
    (void)n;
    uint64_t h = FIRST + (uint64_t)self.at;
    modifiers(h, 0);
    if (focus == h) focus = 0;
    push(h, WM_NCACTIVATE, 0, 0); push(h, WM_ACTIVATE, 0, 0); push(h, WM_KILLFOCUS, 0, 0);
}
@end
static NSCursor *cursor;
static id<MTLDevice> metal;
static id<MTLCommandQueue> metal_queue;
@implementation PCView
- (CALayer *)makeBackingLayer {
    CAMetalLayer *l = [CAMetalLayer layer];
    l.pixelFormat = MTLPixelFormatBGRA8Unorm;
    l.framebufferOnly = NO;
    l.device = metal;
    l.contentsScale = fine;
    l.contentsGravity = kCAGravityTopLeft;                          /* no stretching while the window's edge is pulled */
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    l.colorspace = srgb;
    CGColorSpaceRelease(srgb);
    return l;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea *a in self.trackingAreas) [self removeTrackingArea:a];
    [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect options:NSTrackingMouseMoved | NSTrackingCursorUpdate | NSTrackingActiveInActiveApp | NSTrackingInVisibleRect owner:self userInfo:nil]];
}
- (void)cursorUpdate:(NSEvent *)e { (void)e; [cursor ?: NSCursor.arrowCursor set]; }
- (void)mouse:(NSEvent *)e what:(int)what {
    NSPoint p = [self.window convertPointToScreen:e.locationInWindow];
    mouse(FIRST + (uint64_t)self.at, what, what ? (int)e.buttonNumber : 0, what ? (int)((e.clickCount + 1) % 2 + 1) : 0, (int)floor(p.x * S), (int)floor((screen_h - p.y) * S));
}
- (void)mouseMoved:(NSEvent *)e { [self mouse:e what:0]; }
- (void)mouseDragged:(NSEvent *)e { [self mouse:e what:0]; }
- (void)rightMouseDragged:(NSEvent *)e { [self mouse:e what:0]; }
- (void)otherMouseDragged:(NSEvent *)e { [self mouse:e what:0]; }
- (void)mouseDown:(NSEvent *)e { modifiers(FIRST + (uint64_t)self.at, e.modifierFlags); [self mouse:e what:1]; }
- (void)mouseUp:(NSEvent *)e { [self mouse:e what:2]; }
- (void)rightMouseDown:(NSEvent *)e { [self mouse:e what:1]; }
- (void)rightMouseUp:(NSEvent *)e { [self mouse:e what:2]; }
- (void)otherMouseDown:(NSEvent *)e { [self mouse:e what:1]; }
- (void)otherMouseUp:(NSEvent *)e { [self mouse:e what:2]; }
- (void)scrollWheel:(NSEvent *)e {
    static double restx, resty;
    uint64_t h = FIRST + (uint64_t)self.at;
    if (wins[self.at].off) return;
    double k = e.hasPreciseScrollingDeltas ? 3 : 120;               /* 120 is one notch */
    resty += e.scrollingDeltaY * k; restx -= e.scrollingDeltaX * k;
    int y = (int)resty, x = (int)restx;
    resty -= y; restx -= x;
    if (y) push(h, WM_MOUSEWHEEL, held() | (uint64_t)(uint16_t)y << 16, pair(mouse_x, mouse_y));
    if (x) push(h, WM_MOUSEHWHEEL, held() | (uint64_t)(uint16_t)x << 16, pair(mouse_x, mouse_y));
}
- (void)keyDown:(NSEvent *)e { if (!wins[self.at].off) key_event(FIRST + (uint64_t)self.at, e, 1); }
- (void)keyUp:(NSEvent *)e { key_event(FIRST + (uint64_t)self.at, e, 0); }
- (void)flagsChanged:(NSEvent *)e { modifiers(FIRST + (uint64_t)self.at, e.modifierFlags); }
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)d { (void)d; return NSDragOperationCopy; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)d {
    NSArray *urls = [d.draggingPasteboard readObjectsForClasses:@[NSURL.class] options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (!urls.count) return NO;
    NSPoint p = [self convertPoint:d.draggingLocation fromView:nil];
    NSDictionary *drop = @{@"files": [urls valueForKey:@"path"], @"x": @((int)(p.x * S)), @"y": @((int)(p.y * S))};
    push(FIRST + (uint64_t)self.at, WM_DROPFILES, (uint64_t)(uintptr_t)CFBridgingRetain(drop), 0);
    return YES;
}
@end

@interface PCApp : NSObject <NSApplicationDelegate>
@end
@implementation PCApp
- (void)tell:(int)on { for (int i = 0; i < MAX; i++) if (wins[i].used && wins[i].shown) push(FIRST + (uint64_t)i, WM_ACTIVATEAPP, (uint64_t)on, 0); }
- (void)applicationDidBecomeActive:(NSNotification *)n { (void)n; [self tell:1]; }
- (void)applicationDidResignActive:(NSNotification *)n { (void)n; [self tell:0]; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a {
    (void)a;
    int main = -1;
    for (int i = 0; i < MAX && main < 0; i++) if (wins[i].used && wins[i].shown && !wins[i].owner) main = i;
    if (main < 0) return NSTerminateNow;
    /* A window locked by a dialog must not close behind it: the dialog gets it, as with Alt+F4. The game crashes if the
       Workshop goes away during a playtest. */
    if (wins[main].off) {
        int front = -1;
        for (NSWindow *n in NSApp.orderedWindows) if ([n isKindOfClass:PCWindow.class] && n.visible && !wins[((PCWindow *)n).at].off) { front = ((PCWindow *)n).at; break; }
        main = front;
    }
    if (main >= 0) push(FIRST + (uint64_t)main, WM_CLOSE, 0, 0);          /* the program may ask to save first */
    return NSTerminateCancel;
}
@end
/* The process's main thread: never returns. */
void pc_window_main(void) {
    @autoreleasepool {
        static PCApp *delegate;
        delegate = [PCApp new];
        [NSApplication sharedApplication];
        NSApp.delegate = delegate;
        pc_ui_menu(@selector(terminate:));
        /* AppKit does not pass on the release of a key while Command is down. */
        [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyUp handler:^(NSEvent *e) {
            if (e.modifierFlags & NSEventModifierFlagCommand) [e.window.firstResponder keyUp:e];
            return e;
        }];
    }
    [NSApp run];
}
static void start(void) {                   /* main thread */
    if (screen_h) return;
    NSScreen *s = NSScreen.screens.firstObject;
    screen_h = s ? s.frame.size.height : 900;
    fine = s ? (int)s.backingScaleFactor : 1;
    if (fine < 1) fine = 1;
    metal = MTLCreateSystemDefaultDevice();
    metal_queue = [metal newCommandQueue];
    pc_ui_activate();
    fprintf(stderr, "[window] screen %.0f points high, %d pixels a point\n", screen_h, fine);
}
static NSUInteger mask_of(uint32_t style) {
    if ((style & 0xc00000) != 0xc00000) return NSWindowStyleMaskBorderless;
    return NSWindowStyleMaskTitled | (style & 0x80000 ? NSWindowStyleMaskClosable : 0) | (style & 0x20000 ? NSWindowStyleMaskMiniaturizable : 0) | (style & 0x40000 ? NSWindowStyleMaskResizable : 0);
}

/* For the generated d3d11_metal.m. */
void pc_window_size(uint64_t h, int *w, int *hh) { Win *q = win(h); if (w) *w = q && q->cw > 0 ? q->cw : 1280; if (hh) *hh = q && q->ch > 0 ? q->ch : 720; }
void pc_window_set_size(uint64_t h, int w, int hh) { (void)h; (void)w; (void)hh; }

int pc_window_scale(void) { if (!screen_h) ON_MAIN(start();); return fine; }
/* Shows what pc_draw.m has drawn for this window. */
uint8_t *pc_draw_finished(uint64_t tex, int *w, int *h);
void pc_window_present(uint64_t h, uint64_t tex, int wait) {
    Win *q = win(h);
    int w = 0, hh = 0;
    uint8_t *px = pc_draw_finished(tex, &w, &hh);
    if (!q || !q->shown || !px) return;
    @autoreleasepool {
        CAMetalLayer *l = (__bridge CAMetalLayer *)q->layer;
        if (l.drawableSize.width != w || l.drawableSize.height != hh) l.drawableSize = CGSizeMake(w, hh);
        l.displaySyncEnabled = wait != 0;
        id<CAMetalDrawable> d = [l nextDrawable];
        if (!d) return;
        [d.texture replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)w, (NSUInteger)hh) mipmapLevel:0 withBytes:px bytesPerRow:(NSUInteger)w * 4];
        static atomic_int said, lost;
        if (!said) [d addPresentedHandler:^(id<MTLDrawable> x) {
            if (x.presentedTime > 0 && !atomic_exchange(&said, 1)) fprintf(stderr, "[window] a picture is on the screen, after %d that were not\n", lost);
            else if (x.presentedTime <= 0) lost++;
        }];
        id<MTLCommandBuffer> b = [metal_queue commandBuffer];
        [b presentDrawable:d];
        [b commit];
    }
}

/* ---- Messages ---- */
static uint64_t deliver(CPU64 *c, uint64_t h, uint32_t msg, uint64_t wp, uint64_t lp) {
    Win *w = win(h);
    return w && w->proc > 0x10000 ? rt_invoke_win64(c, w->proc, h, msg, wp, lp, 0, 0) : 0;
}
/* The program learns of a new place or size as if it had been sent. */
static void tell(CPU64 *c, Win *w) {
    if (!w->shown) return;
    const int now[5] = {w->cx, w->cy, w->cw, w->ch, w->state};
    int moved = w->told[0] != now[0] || w->told[1] != now[1], sized = w->told[2] != now[2] || w->told[3] != now[3] || w->told[4] != now[4];
    if (!moved && !sized) return;
    memcpy(w->told, now, sizeof now);
    uint64_t h = number(w);
    struct { uint64_t hwnd, after; int32_t x, y, w, h; uint32_t flags, pad; } pos = { h, 0, w->x, w->y, w->w, w->h, (sized ? 0 : 1) | (moved ? 0 : 2) | 0x14, 0 };
    deliver(c, h, WM_POSCHANGED, 0, (uint64_t)(uintptr_t)&pos);
    if (moved) deliver(c, h, WM_MOVE, 0, pair(now[0], now[1]));
    if (sized) deliver(c, h, WM_SIZE, (uint64_t)w->state, now[4] == 1 ? 0 : pair(now[2], now[3]));
    if (sized) w->paint = 1;
}
extern void win32_poll_audio_callbacks(CPU64 *c);
/* A window has gone: Windows tells the one now under the mouse that the mouse is there, without it having moved. */
static void mouse_again(void) {
    __block int at = -1, x = mouse_x, y = mouse_y;
    uncovered = 0;
    ON_MAIN(
        NSPoint p = testing ? NSMakePoint(mouse_x / S, screen_h - mouse_y / S) : NSEvent.mouseLocation;
        if (!testing) { x = (int)floor(p.x * S); y = (int)floor((screen_h - p.y) * S); }
        NSInteger top = [NSWindow windowNumberAtPoint:p belowWindowWithWindowNumber:0];
        for (NSWindow *n in NSApp.orderedWindows)
            if ([n isKindOfClass:PCWindow.class] && n.visible && (testing ? NSPointInRect(p, n.frame) : n.windowNumber == top)) { at = ((PCWindow *)n).at; break; }
    );
    if (at >= 0) mouse(FIRST + (uint64_t)at, 0, 0, 0, x, y);
}
FN(u_Peek) {
    (void)ud;
    if (uncovered) mouse_again();
    uint64_t out = c->rcx, only = c->rdx;
    uint32_t lo = (uint32_t)c->r8, hi = (uint32_t)c->r9, take = (uint32_t)A(4) & 1;
    win32_poll_audio_callbacks(c);
    for (int i = 0; i < MAX; i++) if (wins[i].used) tell(c, &wins[i]);
    Msg m;
    int found = 0;
    pthread_mutex_lock(&mu);
    for (unsigned i = head; i != tail && !found; i++) {
        m = queue[i % 1024];
        if ((only && m.hwnd != only) || ((lo || hi) && (m.msg < lo || m.msg > hi))) continue;
        found = 1;
        if (take) { for (unsigned k = i; k != head; k--) queue[k % 1024] = queue[(k - 1) % 1024]; head++; }
    }
    pthread_mutex_unlock(&mu);
    if (!found && !((lo || hi) && (WM_PAINT < lo || WM_PAINT > hi)))
        for (int i = 0; i < MAX && !found; i++) if (wins[i].used && wins[i].shown && wins[i].paint) {
            m = (Msg){ .hwnd = FIRST + (uint64_t)i, .msg = WM_PAINT };
            if (take) wins[i].paint = 0;
            found = 1;
        }
    c->rax = (uint64_t)found;
    if (!found) return;
    if (take) memcpy(typed, m.text, sizeof typed);
    memset(P(out), 0, 48);
    W64(out, m.hwnd); W32(out + 8, m.msg); W64(out + 16, m.wp); W64(out + 24, m.lp); W32(out + 32, (uint32_t)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000));
    W32(out + 36, (uint32_t)m.x); W32(out + 40, (uint32_t)m.y);
}
FN(u_Translate) {
    (void)ud;
    uint32_t msg = R32(c->rcx + 8);
    c->rax = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    if (!c->rax) return;
    int n = 0;
    while (n < 4 && typed[n]) n++;
    pthread_mutex_lock(&mu);
    while (n-- > 0 && tail - head < 1024) queue[--head % 1024] = (Msg){ .hwnd = R64(c->rcx), .msg = msg == WM_KEYDOWN ? WM_CHAR : 0x106, .wp = typed[n], .lp = R64(c->rcx + 24) };
    pthread_mutex_unlock(&mu);
    memset(typed, 0, sizeof typed);
}
FN(u_Dispatch) { (void)ud; uint64_t m = c->rcx; c->rax = deliver(c, R64(m), R32(m + 8), R64(m + 16), R64(m + 24)); }
FN(u_Send) {
    (void)ud;
    if (c->rcx == 0xffff) { for (int i = 0; i < MAX; i++) if (wins[i].used) push(FIRST + (uint64_t)i, (uint32_t)c->rdx, c->r8, c->r9); c->rax = 1; return; }
    c->rax = deliver(c, c->rcx, (uint32_t)c->rdx, c->r8, c->r9);
}

/* ---- Windows ---- */
static struct { uint16_t name[128]; uint64_t proc; uint32_t style; } classes[32];
static int n_classes;
static int same(const uint16_t *a, const uint16_t *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static void copy16(uint16_t *to, uint64_t from, int max) { int i = 0; if (from > 0xffff) for (const uint16_t *s = P(from); s[i] && i < max - 1; i++) to[i] = s[i]; else to[i++] = (uint16_t)from; to[i] = 0; }
static NSString *string(uint64_t s) { if (!s) return @""; const unichar *u = P(s); NSUInteger n = 0; while (u[n]) n++; return [NSString stringWithCharacters:u length:n]; }
FN(u_Register) {
    (void)ud;
    if (n_classes == 32) { c->rax = 0; return; }
    copy16(classes[n_classes].name, R64(c->rcx + 64), 128);
    classes[n_classes].style = R32(c->rcx + 4);
    classes[n_classes].proc = R64(c->rcx + 8);
    c->rax = 0xc000 + (uint64_t)n_classes++;
}
FN(u_Create) {
    (void)ud;                               /* (ex, class, title, style, x, y, w, h, owner, menu, module, param) */
    struct { uint64_t param, module, menu, parent; int32_t h, w, y, x; int32_t style, pad; uint64_t name, class; uint32_t ex, pad2; } made = {
        A(11), A(10), A(9), A(8), (int32_t)A(7), (int32_t)A(6), (int32_t)A(5), (int32_t)A(4), (int32_t)c->r9, 0, c->r8, c->rdx, (uint32_t)c->rcx, 0 };
    int at = 0, k = -1;
    while (at < MAX && wins[at].used) at++;
    if (at == MAX) { c->rax = 0; return; }
    if (c->rdx - 0xc000 < 0x100) k = (int)(c->rdx - 0xc000);
    else { uint16_t name[128]; copy16(name, c->rdx, 128); for (int i = 0; i < n_classes; i++) if (same(name, classes[i].name)) k = i; }
    if (k < 0 || k >= n_classes) { c->rax = 0; win32_set_last_error(1407); return; }
    NSString *title = string(c->r8);
    Win *w = &wins[at];
    memset(w, 0, sizeof *w);
    w->used = 1; w->proc = classes[k].proc; w->class_style = classes[k].style; w->style = (uint32_t)made.style; w->ex = made.ex; w->owner = win(made.parent) ? made.parent : 0;
    memset(w->told, 0x80, sizeof w->told);
    ON_MAIN(
        start();
        NSRect area = NSScreen.screens.firstObject.visibleFrame, r;
        NSUInteger mask = mask_of(w->style);
        if (made.w == INT32_MIN || made.w <= 0 || made.h <= 0) r = [NSWindow frameRectForContentRect:NSMakeRect(0, 0, fmin(1280, area.size.width - 40), fmin(800, area.size.height - 60)) styleMask:mask];
        else r = to_mac(0, 0, made.w, made.h);
        if (r.size.width > area.size.width && mask) r.size.width = area.size.width;
        if (r.size.height > area.size.height && mask) r.size.height = area.size.height;
        if (made.x == INT32_MIN || mask) r.origin = NSMakePoint(NSMidX(area) - r.size.width / 2, NSMidY(area) - r.size.height / 2);
        else r = to_mac(made.x, made.y, (int)(r.size.width * S), (int)(r.size.height * S));
        PCWindow *n = [[PCWindow alloc] initWithContentRect:[NSWindow contentRectForFrameRect:r styleMask:mask] styleMask:mask backing:NSBackingStoreBuffered defer:NO];
        n.at = at;
        PCView *v = [PCView new];
        v.at = at;
        v.wantsLayer = YES;
        n.contentView = v;
        n.releasedWhenClosed = NO;
        n.title = title;
        n.tabbingMode = NSWindowTabbingModeDisallowed;
        n.acceptsMouseMovedEvents = YES;
        n.backgroundColor = NSColor.blackColor;
        n.hasShadow = YES;
        n.animationBehavior = NSWindowAnimationBehaviorNone;
        mac[at] = n;
        w->layer = (__bridge void *)v.layer;
        [n makeFirstResponder:v];
        measure(n, w);
        n.delegate = n;
    );
    uint64_t h = FIRST + (uint64_t)at, info = (uint64_t)(uintptr_t)&made;
    made.w = w->w; made.h = w->h; made.x = w->x; made.y = w->y;
    deliver(c, h, WM_NCCREATE, 0, info);
    deliver(c, h, WM_CREATE, 0, info);
    c->rax = h;
    if (w->style & 0x10000000) { c->rcx = h; c->rdx = 5; c->rax = h; }
}
static void smallest(CPU64 *c, Win *w) {
    int32_t m[10] = {0, 0, w->w, w->h, 0, 0, 0, 0, 1 << 15, 1 << 15};
    deliver(c, number(w), WM_MINMAX, 0, (uint64_t)(uintptr_t)m);
    if (m[6] > 0 && m[7] > 0 && m[6] < 8192) { int at = (int)(w - wins); double sx = m[6] / S, sy = m[7] / S; ON_MAIN(mac[at].minSize = NSMakeSize(sx, sy);); }
}
static void show(CPU64 *c, Win *w, int how) {
    int at = (int)(w - wins), was = w->shown, active = how != 4 && how != 7 && how != 8 && !(w->ex & 0x08000000);
    if (!how) {
        if (!was) return;
        w->shown = 0;
        if (captured == number(w)) captured = 0;
        ON_MAIN([mac[at].parentWindow removeChildWindow:mac[at]]; [mac[at] orderOut:nil];);
        deliver(c, number(w), WM_SHOW, 0, 0);
        uncovered = 1;
        return;
    }
    w->shown = 1;
    if (!was) { w->paint = 1; deliver(c, number(w), WM_SHOW, 1, 0); }
    if (!was && w->style & 0x40000) smallest(c, w);
    ON_MAIN(
        PCWindow *n = mac[at];
        if (how == 3 && !n.zoomed && !(n.styleMask & NSWindowStyleMaskFullScreen)) { [n setFrame:(n.screen ?: NSScreen.mainScreen).visibleFrame display:YES]; w->state = 2; }
        if (how == 2 || how == 6 || how == 7) { [n miniaturize:nil]; }
        else {
            if (n.miniaturized) [n deminiaturize:nil];
            if (win(w->owner) && wins[w->owner - FIRST].shown && !n.parentWindow) [mac[w->owner - FIRST] addChildWindow:n ordered:NSWindowAbove];
            if (active) [n makeKeyAndOrderFront:nil]; else [n orderFront:nil];
        }
        int state = w->state;
        measure(n, w);
        if (how == 3) w->state = state;
    );
    tell(c, w);
}
FN(u_Show) { (void)ud; Win *w = win(c->rcx); int was = w && w->shown, how = (int)c->rdx; if (w) show(c, w, how); c->rax = (uint64_t)was; }
static void destroy(CPU64 *c, Win *w) {
    uint64_t h = number(w);
    int at = (int)(w - wins);
    for (int i = 0; i < MAX; i++) if (wins[i].used && wins[i].owner == h) destroy(c, &wins[i]);
    show(c, w, 0);
    deliver(c, h, WM_DESTROY, 0, 0);
    deliver(c, h, WM_NCDESTROY, 0, 0);
    ON_MAIN(mac[at].delegate = nil; [mac[at] close]; mac[at] = nil;);
    if (focus == h) focus = 0;
    pthread_mutex_lock(&mu);
    for (unsigned i = head; i != tail; i++) if (queue[i % 1024].hwnd == h) queue[i % 1024].msg = 0;
    pthread_mutex_unlock(&mu);
    w->used = 0;
}
FN(u_Destroy) { (void)ud; Win *w = win(c->rcx); if (w) destroy(c, w); c->rax = w != NULL; }
FN(u_SetPos) {
    (void)ud;                               /* (window, after, x, y, w, h, flags) */
    Win *w = win(c->rcx);
    c->rax = w != NULL;
    if (!w) return;
    int x = (int)c->r8, y = (int)c->r9, ww = (int)A(4), hh = (int)A(5), at = (int)(w - wins);
    uint32_t flags = (uint32_t)A(6);
    uint64_t after = c->rdx;
    if (flags & 1) { ww = w->w; hh = w->h; }
    if (flags & 2) { x = w->x; y = w->y; }
    ON_MAIN(
        PCWindow *n = mac[at];
        if ((flags & 3) != 3 && !(n.styleMask & NSWindowStyleMaskFullScreen)) [n setFrame:to_mac(x, y, ww, hh) display:NO];
        if (!(flags & 4)) {
            if (after == (uint64_t)-1) n.level = NSFloatingWindowLevel;
            else if (after == (uint64_t)-2) n.level = NSNormalWindowLevel;
            else if (!after && w->shown) [n orderFront:nil];
        }
        measure(n, w);
    );
    if (flags & 0x40) show(c, w, flags & 0x10 ? 4 : 5);
    if (flags & 0x80) show(c, w, 0);
    tell(c, w);
    c->rax = 1;
}
static void set_style(Win *w, uint32_t style) {
    int at = (int)(w - wins);
    uint32_t old = w->style;
    w->style = style;
    if (mask_of(old) != mask_of(style)) ON_MAIN(NSRect f = mac[at].frame; mac[at].styleMask = mask_of(style) | (mac[at].styleMask & NSWindowStyleMaskFullScreen); [mac[at] setFrame:f display:YES]; measure(mac[at], w););
}
FN(u_GetLong) {
    (void)ud;
    Win *w = win(c->rcx);
    switch (w ? (int)c->rdx : 0) {
        case -16: c->rax = w->style | (w->shown ? 0x10000000u : 0) | (w->state == 1 ? 0x20000000u : 0) | (w->state == 2 ? 0x1000000u : 0); break;
        case -20: c->rax = w->ex; break;
        case -21: c->rax = w->user; break;
        case -4: c->rax = w->proc; break;
        case -8: c->rax = w->owner; break;
        default: c->rax = 0;
    }
}
FN(u_SetLong) {
    uint64_t to = c->r8;
    Win *w = win(c->rcx);
    int what = (int)c->rdx;
    u_GetLong(c, ud);
    if (!w) return;
    if (what == -16) set_style(w, (uint32_t)to);
    if (what == -20) w->ex = (uint32_t)to;
    if (what == -21) w->user = to;
    if (what == -4) w->proc = to;
    if (what == -8) w->owner = to;
}
FN(u_DefProc) {
    (void)ud;
    Win *w = win(c->rcx);
    uint64_t wp = c->r8;
    uint32_t msg = (uint32_t)c->rdx;
    c->rax = msg == WM_NCCREATE || msg == WM_ERASE || msg == WM_NCHITTEST || msg == 0x21 || msg == WM_NCACTIVATE;
    if (!w) return;
    if (msg == WM_CLOSE) { destroy(c, w); c->rax = 0; }
    if (msg == WM_SYSCOMMAND) {
        switch (wp & 0xfff0) { case 0xf060: push(number(w), WM_CLOSE, 0, 0); break; case 0xf030: show(c, w, 3); break; case 0xf020: show(c, w, 6); break; case 0xf120: show(c, w, 9); }
        c->rax = 0;
    }
}
FN(u_GetRect) { (void)ud; Win *w = win(c->rcx); if (w && c->rdx) { W32(c->rdx, (uint32_t)w->x); W32(c->rdx + 4, (uint32_t)w->y); W32(c->rdx + 8, (uint32_t)(w->x + w->w)); W32(c->rdx + 12, (uint32_t)(w->y + w->h)); } c->rax = w != NULL; }
FN(u_GetClient) { (void)ud; Win *w = win(c->rcx); if (w && c->rdx) { W64(c->rdx, 0); W32(c->rdx + 8, (uint32_t)w->cw); W32(c->rdx + 12, (uint32_t)w->ch); } c->rax = w != NULL; }
FN(u_ToScreen) { int k = ud ? -1 : 1; Win *w = win(c->rcx); if (w) { W32(c->rdx, R32(c->rdx) + (uint32_t)(k * w->cx)); W32(c->rdx + 4, R32(c->rdx + 4) + (uint32_t)(k * w->cy)); } c->rax = w != NULL; }
FN(u_Placement) {
    (void)ud;
    Win *w = win(c->rcx);
    c->rax = w != NULL;
    if (!w) return;
    const uint32_t p[11] = {44, 0, w->state == 1 ? 2u : w->state == 2 ? 3u : 1u, ~0u, ~0u, ~0u, ~0u, (uint32_t)w->x, (uint32_t)w->y, (uint32_t)(w->x + w->w), (uint32_t)(w->y + w->h)};
    memcpy(P(c->rdx), p, sizeof p);
}
FN(u_Dpi) { (void)ud; ON_MAIN(start();); c->rax = (uint64_t)lround(96 * S); }
FN(u_Metrics) {
    (void)ud;
    __block NSRect f, every = NSZeroRect;       /* the main screen, and what all of them cover */
    __block int screens;
    ON_MAIN(start(); f = NSScreen.screens.firstObject.frame; screens = (int)NSScreen.screens.count;
            for (NSScreen *s in NSScreen.screens) every = NSUnionRect(every, s.frame););
    int w = (int)(f.size.width * S), h = (int)(f.size.height * S), i = (int)c->rcx, v = 0;
    switch (i) {
        case 0: case 16: case 61: v = w; break;
        case 1: case 17: case 62: v = h; break;
        case 76: v = (int)floor(every.origin.x * S); break;
        case 77: v = (int)floor((NSMaxY(f) - NSMaxY(every)) * S); break;
        case 78: v = (int)(every.size.width * S); break;
        case 79: v = (int)(every.size.height * S); break;
        case 80: v = screens; break;
        case 4: v = (int)(28 * S); break;
        case 11: case 12: case 13: case 14: v = (int)(32 * S); break;
        case 49: case 50: v = (int)(16 * S); break;
        case 36: case 37: case 68: case 69: v = 4; break;
        case 19: case 75: v = 1; break;
        case 43: v = 3; break;
    }
    c->rax = (uint64_t)(int64_t)v;
}
FN(u_Title) { (void)ud; Win *w = win(c->rcx); if (w) { int at = (int)(w - wins); NSString *t = string(c->rdx); ON_MAIN(mac[at].title = t;); } c->rax = 1; }
FN(u_GetTitle) {
    (void)ud;
    Win *w = win(c->rcx);
    __block NSString *t = @"";
    if (w) { int at = (int)(w - wins); ON_MAIN(t = [mac[at].title copy];); }
    NSUInteger n = c->r8 ? MIN(t.length, (NSUInteger)(uint32_t)c->r8 - 1) : 0;
    if (c->r8) { [t getCharacters:P(c->rdx) range:NSMakeRange(0, n)]; W16(c->rdx + 2 * n, 0); }
    c->rax = n;
}
FN(u_SetProp) {
    (void)ud;
    Win *w = win(c->rcx);
    uint16_t name[64];
    copy16(name, c->rdx, 64);
    c->rax = 0;
    for (int i = 0; w && i < 8 && !c->rax; i++) if (!w->props[i].name[0] || same(w->props[i].name, name)) { memcpy(w->props[i].name, name, sizeof name); w->props[i].value = c->r8; c->rax = 1; }
}
FN(u_GetProp) {
    (void)ud;
    Win *w = win(c->rcx);
    uint16_t name[64];
    copy16(name, c->rdx, 64);
    c->rax = 0;
    for (int i = 0; w && i < 8; i++) if (w->props[i].name[0] && same(w->props[i].name, name)) { c->rax = w->props[i].value; return; }
}
FN(u_Related) { (void)ud; Win *w = win(c->rcx); c->rax = w && (uint32_t)c->rdx == 4 ? w->owner : 0; }
FN(u_Front) { (void)ud; Win *w = win(c->rcx); if (w && w->shown) { int at = (int)(w - wins); ON_MAIN([mac[at] makeKeyAndOrderFront:nil];); } c->rax = w != NULL; }
FN(u_Focus) { u_Front(c, ud); c->rax = focus; }
FN(u_Enable) {
    (void)ud;
    Win *w = win(c->rcx);
    int was = w && w->off, off = !(uint32_t)c->rdx;
    if (w && off != was) {
        uint64_t h = number(w);
        if (off) deliver(c, h, WM_CANCELMODE, 0, 0);
        w->off = off;
        deliver(c, h, WM_ENABLE, !off, 0);
    }
    c->rax = (uint64_t)was;
}
FN(u_Capture) { (void)ud; uint64_t was = captured, to = c->rcx; captured = to; if (was && was != to) deliver(c, was, WM_CAPTURECHANGED, 0, to); c->rax = was; }
FN(u_Release) { (void)ud; uint64_t was = captured; captured = 0; if (was) deliver(c, was, WM_CAPTURECHANGED, 0, 0); c->rax = 1; }
FN(u_Cursor) {
    (void)ud;
    if (testing) { W32(c->rcx, (uint32_t)mouse_x); W32(c->rcx + 4, (uint32_t)mouse_y); c->rax = 1; return; }
    NSPoint p = NSEvent.mouseLocation;
    W32(c->rcx, (uint32_t)(int)floor(p.x * S)); W32(c->rcx + 4, (uint32_t)(int)floor((screen_h - p.y) * S));
    c->rax = 1;
}
FN(u_SetCursor) {
    (void)ud;
    static uint64_t now;
    uint64_t was = now, to = c->rcx;
    c->rax = was;
    if (to == was) return;
    now = to;
    dispatch_async(dispatch_get_main_queue(), ^{
        switch (to) {
            case 32513: cursor = NSCursor.IBeamCursor; break;
            case 32515: cursor = NSCursor.crosshairCursor; break;
            case 32644: cursor = NSCursor.resizeLeftRightCursor; break;
            case 32645: cursor = NSCursor.resizeUpDownCursor; break;
            case 32646: cursor = NSCursor.openHandCursor; break;
            case 32648: cursor = NSCursor.operationNotAllowedCursor; break;
            case 32649: cursor = NSCursor.pointingHandCursor; break;
            default: cursor = NSCursor.arrowCursor;
        }
        [cursor set];
    });
}
FN(u_LoadCursor) { (void)ud; c->rax = c->rcx ? 32512 : c->rdx; }
FN(u_One) { (void)ud; c->rax = 1; }
FN(u_Zero) { (void)ud; c->rax = 0; }
FN(u_KeyState) { (void)ud; uint32_t k = (uint32_t)c->rcx & 255; if (k >= 0xa0 && k <= 0xa5) k = 0x10 + (k - 0xa0) / 2; c->rax = down[k] ? 0xffffffffffff8000ull : 0; }
FN(u_MapKey) {
    (void)ud;
    uint32_t code = (uint32_t)c->rcx, how = (uint32_t)c->rdx, v = 0;
    for (int i = 0; i < KEYS && !v; i++) {
        if ((how == 0 || how == 4) && keys[i].vk == code) v = (keys[i].scan & 0xffu) | (how == 4 && keys[i].scan > 255 ? 0xe000 : 0);
        if ((how == 1 || how == 3) && (keys[i].scan & 0xffu) == (code & 255) && (keys[i].scan > 255) == (code >> 8 == 0xe0)) v = keys[i].vk;
        if (how == 2 && keys[i].vk == code && !keys[i].name[1]) v = (uint8_t)keys[i].name[0];
    }
    c->rax = v;
}
FN(u_KeyName) {
    (void)ud;
    uint32_t scan = (uint32_t)c->rcx >> 16 & 0x1ff, n = 0;
    const char *name = "";
    /* Asked for by the plain code, the arrows and their neighbours share those of the number pad: name the former. */
    for (int i = 0; i < KEYS && !*name; i++) if (keys[i].scan == scan) name = keys[i].name;
    if (!strncmp(name, "Num ", 4) || !*name) for (int i = 0; i < KEYS; i++) if (keys[i].scan == (scan | 0x100) && strcmp(keys[i].name, "Num Enter")) name = keys[i].name;
    uint16_t *out = P(c->rdx);
    if (c->r8) { for (; name[n] && n + 1 < (uint32_t)c->r8; n++) out[n] = (uint8_t)name[n]; out[n] = 0; }
    c->rax = n;
}
FN(u_Upper) { (void)ud; uint16_t *s = P(c->rcx); for (uint32_t i = 0; i < (uint32_t)c->rdx; i++) { wint_t u = towupper(s[i]); if (u < 0x10000) s[i] = (uint16_t)u; } c->rax = (uint32_t)c->rdx; }
FN(u_DwmGet) { (void)ud; Win *w = win(c->rcx); uint32_t n = (uint32_t)c->r9; memset(P(c->r8), 0, n); if (w && (uint32_t)c->rdx == 9 && n >= 16) { c->rdx = c->r8; u_GetRect(c, NULL); } c->rax = w ? 0 : 0x80070006; }
FN(u_DwmSet) {
    (void)ud;
    Win *w = win(c->rcx);
    uint32_t what = (uint32_t)c->rdx;
    if (w && (what == 20 || what == 19)) { int at = (int)(w - wins), dark = R32(c->r8) != 0; ON_MAIN(mac[at].appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];); }
    c->rax = 0;
}
FN(u_Message) {
    NSString *text = string(c->rdx), *title = string(c->r8);
    uint32_t type = (uint32_t)c->r9;
    static NSString *const labels[][3] = { {@"OK"}, {@"OK", @"Cancel"}, {@"Abort", @"Retry", @"Ignore"}, {@"Yes", @"No", @"Cancel"}, {@"Yes", @"No"}, {@"Retry", @"Cancel"}, {@"Cancel", @"Try Again", @"Continue"} };
    static const uint8_t answers[][3] = { {1}, {1, 2}, {3, 4, 5}, {6, 7, 2}, {6, 7}, {4, 2}, {2, 10, 11} };
    uint32_t k = (type & 15) < 7 ? type & 15 : 0;
    __block NSInteger r = 0;
    (void)ud;
    fprintf(stderr, "[message box] %s: %s\n", title.UTF8String, text.UTF8String);
    ON_MAIN(
        start();
        NSAlert *a = [NSAlert new];
        a.messageText = title.length ? title : @"Rocksmith Workshop";
        a.informativeText = text;
        a.alertStyle = (type & 0xf0) == 0x10 ? NSAlertStyleCritical : NSAlertStyleWarning;
        for (int i = 0; i < 3 && labels[k][i]; i++) [a addButtonWithTitle:labels[k][i]];
        r = [a runModal] - NSAlertFirstButtonReturn;
    );
    memset(down, 0, sizeof down);
    c->rax = answers[k][r < 0 || r > 2 ? 0 : r];
}

/* ---- Files dropped on a window, the clipboard, links ---- */
FN(d_Accept) { (void)ud; Win *w = win(c->rcx); if (w) { int at = (int)(w - wins), on = (uint32_t)c->rdx != 0; ON_MAIN([mac[at].contentView registerForDraggedTypes:on ? @[NSPasteboardTypeFileURL] : @[]];); } }
uint64_t pc_path16(NSString *path, uint16_t *out, size_t max) {        /* a Mac path as the program knows it */
    NSString *s = [@"C:" stringByAppendingString:[path stringByReplacingOccurrencesOfString:@"/" withString:@"\\"]];
    if (out && max) { NSUInteger n = MIN(s.length, max - 1); [s getCharacters:out range:NSMakeRange(0, n)]; out[n] = 0; }
    return s.length;
}
NSString *pc_mac_path(uint64_t s) {
    NSString *p = [string(s) stringByReplacingOccurrencesOfString:@"\\" withString:@"/"];
    return p.length > 1 && [p characterAtIndex:1] == ':' ? [p substringFromIndex:2] : p;
}
FN(d_Query) {
    (void)ud;
    NSArray *files = ((__bridge NSDictionary *)P(c->rcx))[@"files"];
    uint32_t i = (uint32_t)c->rdx;
    c->rax = i == ~0u ? files.count : i < files.count ? pc_path16(files[i], P(c->r8), c->r8 ? (uint32_t)c->r9 : 0) : 0;
}
FN(d_Point) { (void)ud; NSDictionary *d = (__bridge NSDictionary *)P(c->rcx); W32(c->rdx, [d[@"x"] unsignedIntValue]); W32(c->rdx + 4, [d[@"y"] unsignedIntValue]); c->rax = 1; }
FN(d_Finish) { (void)ud; if (c->rcx) CFRelease(P(c->rcx)); }
static struct { uint32_t format; uint64_t data; NSInteger turn; } kept[16];        /* what other programs would not understand */
FN(b_Empty) { (void)ud; memset(kept, 0, sizeof kept); ON_MAIN([NSPasteboard.generalPasteboard clearContents];); c->rax = 1; }
FN(b_Set) {
    (void)ud;
    uint32_t f = (uint32_t)c->rcx;
    uint64_t data = c->rdx;
    c->rax = data;
    if (!data) return;
    if (f == 13 || f == 1) {
        NSString *s = f == 13 ? string(data) : [NSString stringWithCString:P(data) encoding:NSWindowsCP1252StringEncoding] ?: @"";
        ON_MAIN([NSPasteboard.generalPasteboard clearContents]; [NSPasteboard.generalPasteboard setString:s forType:NSPasteboardTypeString];);
        return;
    }
    for (int i = 0; i < 16; i++) if (!kept[i].data || kept[i].format == f) { kept[i].format = f; kept[i].data = data; kept[i].turn = NSPasteboard.generalPasteboard.changeCount; return; }
}
FN(b_Get) {
    (void)ud;
    uint32_t f = (uint32_t)c->rcx;
    c->rax = 0;
    if (f == 13 || f == 1) {
        __block NSString *s = nil;
        ON_MAIN(s = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];);
        if (!s) return;
        static uint8_t *last;
        free(last);
        last = calloc(s.length + 1, 4);
        if (f == 13) [s getCharacters:(unichar *)(void *)last range:NSMakeRange(0, s.length)];
        else [s getCString:(char *)last maxLength:s.length * 4 encoding:NSWindowsCP1252StringEncoding];
        c->rax = (uint64_t)(uintptr_t)last;
        return;
    }
    for (int i = 0; i < 16; i++) if (kept[i].data && kept[i].format == f && kept[i].turn == NSPasteboard.generalPasteboard.changeCount) c->rax = kept[i].data;
}
FN(b_Has) {
    (void)ud;
    uint32_t f = (uint32_t)c->rcx;
    __block int yes = 0;
    if (f == 13 || f == 1) ON_MAIN(yes = [NSPasteboard.generalPasteboard availableTypeFromArray:@[NSPasteboardTypeString]] != nil;);
    for (int i = 0; i < 16; i++) yes |= kept[i].data && kept[i].format == f && kept[i].turn == NSPasteboard.generalPasteboard.changeCount;
    c->rax = (uint64_t)yes;
}
/* A web page or a folder, opened by the user's click: their browser or the Finder does it. Nothing is started here. */
static int open_it(uint64_t what) {
    NSString *s = string(what);
    int web = [s hasPrefix:@"https://"] || [s hasPrefix:@"http://"];
    NSURL *u = web ? [NSURL URLWithString:s] : [NSURL fileURLWithPath:pc_mac_path(what)];
    BOOL folder = NO;
    if (!web && !([NSFileManager.defaultManager fileExistsAtPath:u.path isDirectory:&folder] && folder)) u = nil;
    fprintf(stderr, "[window] open %s: %s\n", web ? "a web page" : "a folder", u ? "ok" : "refused");
    __block BOOL ok = NO;
    if (u) ON_MAIN(ok = [NSWorkspace.sharedWorkspace openURL:u];);
    return ok;
}
FN(x_Open) { (void)ud; c->rax = open_it(c->r8) ? 42 : 2; }
FN(x_OpenEx) { (void)ud; uint64_t i = c->rcx; int ok = open_it(R64(i + 24)); W64(i + 56, ok ? 42 : 2); if (!ok) win32_set_last_error(2); c->rax = (uint64_t)ok; }

/* ---- Tests (pc_drive.m): places in the front window, or in the one chosen with `on` ---- */
static int chosen = -1;
void pc_window_test_on(int n) { chosen = n; }
static int test_window(void) {
    __block int at = chosen;
    if (at < 0) ON_MAIN(for (NSWindow *n in NSApp.orderedWindows) if ([n isKindOfClass:PCWindow.class] && n.visible) { at = ((PCWindow *)n).at; break; });
    return at;
}
void pc_window_test_size(int w, int h) {             /* 0 0: to or from full screen */
    int at = test_window();
    ON_MAIN(if (at >= 0 && w) [mac[at] setContentSize:NSMakeSize(w, h)];);
    if (at >= 0 && !w) dispatch_async(dispatch_get_main_queue(), ^{ [mac[at] toggleFullScreen:nil]; });
}
void pc_window_test_mouse(int what, int x, int y) {
    int at = test_window();
    if (at < 0) return;
    testing = 1;
    static uint64_t last;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (what == 1) { mouse(FIRST + (uint64_t)at, 1, 0, now - last < 250000000 ? 2 : 1, wins[at].cx + x, wins[at].cy + y); last = now; }
    else mouse(FIRST + (uint64_t)at, what, 0, 1, wins[at].cx + x, wins[at].cy + y);
}
void pc_window_test_wheel(int n) { int at = test_window(); if (at >= 0) push(FIRST + (uint64_t)at, WM_MOUSEWHEEL, held() | (uint64_t)(uint16_t)(n * 120) << 16, pair(mouse_x, mouse_y)); }
void pc_window_test_key(const char *name, int on) {
    int at = test_window(), vk = 0;
    uint64_t h = FIRST + (uint64_t)at;
    int ctrl = !strncmp(name, "Ctrl+", 5);
    if (at < 0) return;
    if (ctrl) name += 5;
    for (int i = 0; i < KEYS && !vk; i++) if (!strcasecmp(name, keys[i].name)) vk = keys[i].vk;
    if (ctrl && on) key_message(h, 0x11, 1, 0, NULL);
    uint16_t text[4] = { (uint16_t)(vk == 13 || vk == 8 || vk == 9 || vk == 27 || vk == 32 ? vk : ctrl && vk >= 'A' && vk <= 'Z' ? vk & 31 : 0) };
    key_message(h, vk, on, 0, on ? text : NULL);
    if (ctrl && !on) key_message(h, 0x11, 0, 0, NULL);
}
void pc_window_test_char(int ch) { int at = test_window(); if (at >= 0) push(FIRST + (uint64_t)at, WM_CHAR, (uint64_t)ch, 1); }

void pc_register_window(void) {
#define R(name, fn) rt_register_shim(name, fn, NULL)
    R("RegisterClassExW", u_Register); R("UnregisterClassW", u_One); R("CreateWindowExW", u_Create); R("DestroyWindow", u_Destroy); R("ShowWindow", u_Show);
    R("SetWindowPos", u_SetPos); R("GetWindowRect", u_GetRect); R("GetClientRect", u_GetClient); R("ClientToScreen", u_ToScreen); rt_register_shim("ScreenToClient", u_ToScreen, (void *)1);
    R("GetWindowPlacement", u_Placement); R("GetDpiForWindow", u_Dpi); R("GetSystemMetrics", u_Metrics); R("GetWindowLongW", u_GetLong); R("GetWindowLongPtrW", u_GetLong);
    R("SetWindowLongW", u_SetLong); R("SetWindowLongPtrW", u_SetLong); R("SetWindowTextW", u_Title); R("GetWindowTextW", u_GetTitle); R("SetPropW", u_SetProp); R("GetPropW", u_GetProp);
    R("GetWindow", u_Related); R("SetForegroundWindow", u_Front); R("BringWindowToTop", u_Front); R("SetFocus", u_Focus); R("EnableWindow", u_Enable); R("FindWindowW", u_Zero);
    R("PeekMessageW", u_Peek); R("TranslateMessage", u_Translate); R("DispatchMessageW", u_Dispatch); R("SendMessageW", u_Send); R("DefWindowProcW", u_DefProc);
    R("SetCapture", u_Capture); R("ReleaseCapture", u_Release); R("GetCursorPos", u_Cursor); R("SetCursor", u_SetCursor); R("LoadCursorW", u_LoadCursor); R("LoadImageW", u_One);
    R("GetKeyState", u_KeyState); R("MapVirtualKeyA", u_MapKey); R("MapVirtualKeyW", u_MapKey); R("GetKeyNameTextW", u_KeyName); R("CharUpperBuffW", u_Upper);
    R("DwmGetWindowAttribute", u_DwmGet); R("DwmSetWindowAttribute", u_DwmSet); R("MessageBoxW", u_Message);
    R("DragAcceptFiles", d_Accept); R("DragQueryFileW", d_Query); R("DragQueryPoint", d_Point); R("DragFinish", d_Finish);
    R("OpenClipboard", u_One); R("CloseClipboard", u_One); R("EmptyClipboard", b_Empty); R("SetClipboardData", b_Set); R("GetClipboardData", b_Get); R("IsClipboardFormatAvailable", b_Has);
    R("ShellExecuteW", x_Open); R("ShellExecuteExW", x_OpenEx);
#undef R
}
#endif
