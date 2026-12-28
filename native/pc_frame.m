/* The game's window, as a Mac's: title bar, resizing, Minimise, Zoom and Full Screen.

   The game asks for a borderless window as large as the screen. It gets a normal one that starts in full screen, or
   the way the player left it last time. The game is not told: its own window cannot be resized on Windows either, and the
   size of its picture is one of its settings. The picture is scaled to fit our window, with black around it where the
   shape differs, and the mouse goes the same way back. */
#import <QuartzCore/QuartzCore.h>
#import <AppKit/AppKit.h>
#include <SDL_syswm.h>
#include <math.h>
#include "pc_native.h"
#if PC_GAME

#define PLACE "My Games/window.txt"         /* in the run's folder; kept with the player's settings */
static SDL_Window *frame;
static int full, place[4];                  /* not in full screen: x, y, w, h */

static NSWindow *mac(void) {
    SDL_SysWMinfo i;
    SDL_VERSION(&i.version);
    return SDL_GetWindowWMInfo(frame, &i) ? i.info.cocoa.window : nil;
}
/* macOS animates this and needs its main queue meanwhile, so nobody waits for it: SDL_SetWindowFullscreen would, and
   hang when that queue called us. */
static void toggle(void) {
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ [mac() toggleFullScreen:nil]; });
    CFRunLoopWakeUp(CFRunLoopGetMain());
}
static void save(void) {
    FILE *f = fopen(PLACE ".new", "w");
    if (!f) return;
    fprintf(f, "%s %d %d %d %d\n", full ? "full" : "window", place[0], place[1], place[2], place[3]);
    fclose(f);
    rename(PLACE ".new", PLACE);
}
/* Between a point in the window and one in the game's picture of w by h. */
void pc_frame_point(SDL_Window *win, int w, int h, int to_game, int *x, int *y) {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    if (ww < 1 || wh < 1 || w < 1 || h < 1) return;
    double k = fmin((double)ww / w, (double)wh / h), left = (ww - w * k) / 2, top = (wh - h * k) / 2;
    if (to_game) {
        *x = (int)fmin(fmax((*x - left) / k, 0), w - 1);
        *y = (int)fmin(fmax((*y - top) / k, 0), h - 1);
    } else {
        *x = (int)lround(*x * k + left);
        *y = (int)lround(*y * k + top);
    }
}

/* What the main screen can show, in its own pixels, and the usual sizes that fit in it, which a graphics driver on Windows
   offers too. The size macOS calls the desktop's is there as well: the game starts with that one. */
static int by_size(const void *a, const void *b) {
    const int *x = a, *y = b;
    return x[0] != y[0] ? x[0] - y[0] : x[1] != y[1] ? x[1] - y[1] : x[2] - y[2];
}
int pc_modes(int (*to)[3], int max) {
    static const int usual[][2] = { {800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1280, 960}, {1366, 768}, {1440, 900}, {1600, 900},
                                    {1680, 1050}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}, {3840, 2160} };
    int size[64][2], n = 0, count = 0, most_w = 0, most_h = 0, rate = 60;
    CGDisplayModeRef now = CGDisplayCopyDisplayMode(kCGDirectMainDisplay);
    if (now) {
        most_w = (int)CGDisplayModeGetPixelWidth(now); most_h = (int)CGDisplayModeGetPixelHeight(now);
        if (CGDisplayModeGetRefreshRate(now) > 1) rate = (int)lround(CGDisplayModeGetRefreshRate(now));
        CGDisplayModeRelease(now);
    }
    int w = 0, h = 0;
    win32_desktop_size(&w, &h);
    size[n][0] = w; size[n++][1] = h;
    if (most_w >= 800) { size[n][0] = most_w; size[n++][1] = most_h; }
    for (size_t i = 0; i < sizeof usual / sizeof *usual; i++)
        if (usual[i][0] <= most_w && usual[i][1] <= most_h) { size[n][0] = usual[i][0]; size[n++][1] = usual[i][1]; }
    for (int i = 0; i < n; i++) {
        int seen = 0;
        for (int k = 0; k < i; k++) seen |= size[k][0] == size[i][0] && size[k][1] == size[i][1];
        for (int r = 0; !seen && r < (rate > 60 ? 2 : 1) && count < max; r++) {
            to[count][0] = size[i][0]; to[count][1] = size[i][1]; to[count++][2] = r ? rate : rate < 60 ? rate : 60;
        }
    }
    qsort(to, (size_t)count, sizeof *to, by_size);
    return count;
}

/* The game moves one row for each wheel message, however far it says, and none for less than a notch. SDL passes a trackpad's
   small steps on as they are: a slow scroll did nothing and a quick one ran past everything. So: a notch for every
   40 points, as in the Workshop (pc_window.m). A mouse's wheel comes in whole notches already. */
static void trackpad(void) {
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskScrollWheel handler:^NSEvent *(NSEvent *e) {
        static double rest[2];
        if (!e.hasPreciseScrollingDeltas || (e.window && e.window != mac())) return e;
        if (e.phase == NSEventPhaseBegan) rest[0] = rest[1] = 0;
        double d[2] = { -e.scrollingDeltaX, e.scrollingDeltaY };
        for (int i = 0; i < 2; i++) {
            if (d[i] * rest[i] < 0) rest[i] = 0;            /* the other way */
            rest[i] += d[i];
            for (int one = rest[i] < 0 ? -1 : 1; fabs(rest[i]) >= 40; rest[i] -= 40 * one) {
                SDL_Event w = {0};
                w.type = SDL_MOUSEWHEEL; w.wheel.windowID = SDL_GetWindowID(frame);
                *(i ? &w.wheel.y : &w.wheel.x) = one; *(i ? &w.wheel.preciseY : &w.wheel.preciseX) = (float)one;
                SDL_PushEvent(&w);
            }
        }
        return nil;
    }];
}
/* The game sets its window's size: only the first time counts. */
void pc_frame_fit(SDL_Window *win) {
    if (frame == win) return;
    frame = win;
    pc_ui_sync(^{
        SDL_Rect all;
        SDL_GetDisplayUsableBounds(0, &all);
        full = 1;
        place[2] = all.w * 4 / 5; place[3] = place[2] * 9 / 16;
        if (place[3] > all.h - 60) place[3] = all.h - 60;
        place[0] = all.x + (all.w - place[2]) / 2; place[1] = all.y + (all.h - place[3]) / 2;
        FILE *f = fopen(PLACE, "r");
        char how[16];
        int p[4];
        if (f) {
            if (fscanf(f, "%15s %d %d %d %d", how, p, p + 1, p + 2, p + 3) == 5) {
                full = !strcmp(how, "full");
                SDL_Rect was = { p[0], p[1], p[2], p[3] }, seen;
                int on = 0;
                for (int i = 0; i < SDL_GetNumVideoDisplays(); i++) {      /* its screen may have gone */
                    SDL_Rect d;
                    SDL_GetDisplayBounds(i, &d);
                    on |= SDL_IntersectRect(&was, &d, &seen) && seen.w > 200 && seen.h > 100;
                }
                if (on && p[2] >= 640 && p[3] >= 360) memcpy(place, p, sizeof place);
            }
            fclose(f);
        }
        SDL_SetWindowMinimumSize(win, 640, 360);
        SDL_SetWindowSize(win, place[2], place[3]);
        SDL_SetWindowPosition(win, place[0], place[1]);
        SDL_ShowWindow(win);
        if (full) toggle();
        pc_ui_menu(NSSelectorFromString(@"terminate:"));
        trackpad();
    });
}
/* The game fills the screen, exclusively or with a borderless window as large as it, or not: its Windowed Mode setting.
   A new resolution turns that off and on again, so wait a moment for what it settles on. What it does at the start does not
   count: the player's window is as they left it. */
static void settle(int exclusive, int covers) {     /* -1: as before */
    static int asked = -1, now[2], changes;         /* main thread only */
    dispatch_async(dispatch_get_main_queue(), ^{
        if (exclusive >= 0) now[0] = exclusive;
        if (covers >= 0) now[1] = covers;
        int mine = ++changes;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_main_queue(), ^{
            int want = now[0] || now[1];
            if (mine != changes || want == asked || !frame) return;
            int first = asked < 0;
            asked = want;
            if (!first && ((mac().styleMask & NSWindowStyleMaskFullScreen) != 0) != want) toggle();
        });
    });
}
void pc_frame_full(int on) { settle(on, -1); }
void pc_frame_covers(int yes) { settle(-1, yes); }
/* As on Windows, frames shown with sync on come no faster than the screen takes them. macOS sees to that itself, but not
   always (seen: 119 a second on a 60 Hz screen). While it does, this never waits. */
void pc_frame_pace(unsigned interval) {
    static double due, period;          /* the game shows its frames from one thread */
    static unsigned n;
    if (!interval) { due = 0; return; }
    if (n++ % 256 == 0) {
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(kCGDirectMainDisplay);
        double rate = mode ? CGDisplayModeGetRefreshRate(mode) : 0;
        CGDisplayModeRelease(mode);
        period = 0.98 / (rate > 20 ? rate : 60);
    }
    double now = CACurrentMediaTime(), step = period * interval;
    if (due - now > step) {             /* one frame ahead is usual, two are not */
        usleep((useconds_t)((due - now - step) * 1e6));
        now = CACurrentMediaTime();
    }
    due = (due > now ? due : now) + step;
}
/* The window was moved or its size changed (SDL's event, on the game's thread). */
void pc_frame_changed(void) {
    if (!frame) return;
    Uint32 now = SDL_GetWindowFlags(frame);
    if (now & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) return;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{     /* after the animation */
        full = (mac().styleMask & NSWindowStyleMaskFullScreen) != 0;
        if (!full) { SDL_GetWindowPosition(frame, place, place + 1); SDL_GetWindowSize(frame, place + 2, place + 3); }
        save();
    });
}
/* For tests (pc_drive.m): a size in points, or 0 to change to and from full screen. */
void pc_frame_test(int w, int h) {
    if (!frame) return;
    pc_ui_sync(^{
        if (!w) { toggle(); return; }
        [mac() setContentSize:NSMakeSize(w, h)];
        int a = 0, b = 0, x = w / 2, y = h / 2;
        SDL_GetWindowSize(frame, &a, &b);
        pc_frame_point(frame, 1470, 956, 1, &x, &y);
        fprintf(stderr, "[frame] window asked %dx%d, now %dx%d, SDL says %dx%d, middle is %d,%d\n", w, h, (int)mac().contentView.frame.size.width,
                (int)mac().contentView.frame.size.height, a, b, x, y);
    });
}
void pc_frame_test_swipe(int points) {      /* two fingers on a trackpad, 4 points at a time */
    for (int n = abs(points) / 4; n > 0; n--) {
        pc_ui_sync(^{
            CGEventRef c = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 1, points < 0 ? -4 : 4);
            NSEvent *e = [NSEvent eventWithCGEvent:c];
            static int told;
            if (!told++) fprintf(stderr, "[frame] a swipe's step: %.1f points, precise %d\n", e.scrollingDeltaY, e.hasPreciseScrollingDeltas);
            [NSApp sendEvent:e];
            CFRelease(c);
        });
        usleep(8000);
    }
}
#endif
