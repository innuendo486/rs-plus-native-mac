/* Test driver, only with PC_DRIVE=1: reads commands from the file "drive" in the run folder and
   deletes it, so the menus can be worked without the Mac's own mouse and keyboard.

       move X Y | press X Y | release X Y | click X Y | wheel N | key NAME | hold NAME MS | text WORDS | shot NAME |
       frame NAME | wait MS | play NOTE MS | sustain NOTE MS | ping N | skip N | trim 0/1 | catchup 0/1 | mixrt 0/1 | depth
       monitor | midi NOTE MS | swipe POINTS | pointer | shop

   X and Y are pixels of the game's picture. NAME of a key is SDL's (Return, Escape, Up, A).
   play plucks a string in place of the audio input; ping N times N clicks from the input to the output;
   skip loses N frames of the input;
   midi plays a virtual keyboard, which appears with the first one (NOTE 0: only that). NOTE is a MIDI number.
   shop shows what the player sees when the game wants to sell something.
   shot saves the next frame as NAME.png in the run folder.
   frame records every draw of the next frame in the folder NAME: log.txt, the pictures drawn into,
   the shaders and the constants. Slow, and it can take some 100 MB. */
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#include <SDL2/SDL.h>
#include "pc_native.h"
#include <stdatomic.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pc_ui.h"

void pc_pluck(int note, int ms);                    /* pc_audio.c */
void pc_audio_ping(int count);
void pc_audio_skip(int frames);
void pc_audio_trim(int enabled);
void pc_audio_catchup(int enabled);
void pc_audio_mixrt(int enabled);
void pc_audio_depth(void);
void pc_audio_monitor(void);
void pc_audio_monitor_tick(void);
void pc_midi_test(int note, int ms);                /* pc_midi.c */

void pc_frame_test(int w, int h);
extern int pc_gfx_free;                             /* recomp/runtime.py */
void pc_gfx_fps(const char *what);
void pc_frame_test_swipe(int points);
static char shot[64];
static atomic_int wanted;
static atomic_uint pic_w, pic_h;

/* The frame recorder in d3d11_metal.m: a recording starts at one frame's end and stops at the next. */
static char frame_dir[64];
static atomic_int frame_state;                      /* 2 asked for, 1 recording */
int pc_frame_pending(void) { return atomic_load(&frame_state) > 0; }
const char *win32_control_take_frame(void) {
    int s = atomic_load(&frame_state);
    if (s) atomic_store(&frame_state, s - 1);
    return s == 2 ? frame_dir : NULL;
}

/* The present hook asks this every frame. */
int pc_shot_wanted(uint32_t w, uint32_t h) {
    atomic_store(&pic_w, w); atomic_store(&pic_h, h);
    return atomic_load(&wanted);
}
void pc_shot_save(uint8_t *px, uint32_t w, uint32_t h, int bgra) {
    if (!atomic_load(&wanted)) return;
    @autoreleasepool {
        CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef c = CGBitmapContextCreate(px, w, h, 8, w * 4, rgb, bgra
            ? (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little : (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
        CGImageRef i = c ? CGBitmapContextCreateImage(c) : NULL;
        NSURL *to = [NSURL fileURLWithPath:[NSString stringWithFormat:@"%s.png", shot]];
        CGImageDestinationRef d = i ? CGImageDestinationCreateWithURL((__bridge CFURLRef)to, CFSTR("public.png"), 1, NULL) : NULL;
        if (d) { CGImageDestinationAddImage(d, i, NULL); CGImageDestinationFinalize(d); CFRelease(d); }
        if (i) CGImageRelease(i);
        if (c) CGContextRelease(c);
        CGColorSpaceRelease(rgb);
        fprintf(stderr, "[drive] saved %s.png\n", shot);
    }
    atomic_store(&wanted, 0);
}

#if !PC_GAME
uint8_t *pc_draw_shown(int i, int *w, int *h);     /* pc_draw.m */
#endif
static Uint32 window_id(int *w, int *h) {
    __block Uint32 id = 0;
    pc_ui_sync(^{
        for (Uint32 i = 1; i < 16 && !id; i++) {
            SDL_Window *win = SDL_GetWindowFromID(i);
            if (win && SDL_GetWindowFlags(win) & SDL_WINDOW_SHOWN) { id = i; SDL_GetWindowSize(win, w, h); }
        }
    });
    return id;
}
#if !PC_GAME
void pc_window_test_on(int n);                      /* pc_window.m */
void pc_window_test_mouse(int what, int x, int y);
void pc_window_test_wheel(int n);
void pc_window_test_size(int w, int h);
void pc_window_test_key(const char *name, int on);
void pc_window_test_char(int ch);
/* The Workshop has windows of its own: `on N` picks one, -1 the front one. */
static int workshop(const char *l) {
    float x, y;
    int n;
    char name[64];
    if (sscanf(l, "on %d", &n) == 1) pc_window_test_on(n);
    else if (sscanf(l, "move %f %f", &x, &y) == 2) pc_window_test_mouse(0, (int)x, (int)y);
    else if (sscanf(l, "press %f %f", &x, &y) == 2) { pc_window_test_mouse(0, (int)x, (int)y); usleep(30000); pc_window_test_mouse(1, (int)x, (int)y); }
    else if (sscanf(l, "release %f %f", &x, &y) == 2) { pc_window_test_mouse(0, (int)x, (int)y); usleep(30000); pc_window_test_mouse(2, (int)x, (int)y); }
    else if (sscanf(l, "click %f %f", &x, &y) == 2) for (int i = 0; i < 3; i++) { pc_window_test_mouse(i, (int)x, (int)y); usleep(60000); }
    else if (sscanf(l, "wheel %d", &n) == 1) pc_window_test_wheel(n);
    else if (sscanf(l, "size %f %f", &x, &y) == 2) pc_window_test_size((int)x, (int)y);
    else if (sscanf(l, "key %63[^\n]", name) == 1) { pc_window_test_key(name, 1); usleep(50000); pc_window_test_key(name, 0); }
    else if (!strncmp(l, "text ", 5)) for (const char *p = l + 5; *p; p++) { pc_window_test_char((unsigned char)*p); usleep(20000); }
    else return 0;
    usleep(60000);
    fprintf(stderr, "[drive] %s\n", l);
    return 1;
}
#endif
static void push(SDL_Event *e) { SDL_PushEvent(e); usleep(60000); }        /* longer than a frame: the game sees each one */
static void mouse(int type, float x, float y) {
    static int lx, ly;
    __block int w = 0, h = 0;
    Uint32 id = window_id(&w, &h), pw = atomic_load(&pic_w), ph = atomic_load(&pic_h);
    if (!id || !pw || !ph) return;
    __block int px = (int)x, py = (int)y;                       /* in the picture, and then in the window */
#if PC_GAME
    pc_ui_sync(^{ pc_frame_point(SDL_GetWindowFromID(id), (int)pw, (int)ph, 0, &px, &py); });
#endif
    SDL_Event e = {0};
    e.type = (Uint32)type;
    if (type == SDL_MOUSEMOTION) {
        e.motion.windowID = id; e.motion.x = px; e.motion.y = py; e.motion.xrel = px - lx; e.motion.yrel = py - ly;
        lx = px; ly = py;
    } else {
        e.button.windowID = id; e.button.button = SDL_BUTTON_LEFT; e.button.clicks = 1; e.button.x = px; e.button.y = py;
        e.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
    }
    push(&e);
}
static void key(const char *name, int ms) {
    int w, h;
    SDL_Event e = {0};
    e.key.keysym.sym = SDL_GetKeyFromName(name);
    e.key.keysym.scancode = SDL_GetScancodeFromName(name);
    e.key.windowID = window_id(&w, &h);
    if (e.key.keysym.sym == SDLK_UNKNOWN) { fprintf(stderr, "[drive] no key %s\n", name); return; }
    e.type = SDL_KEYDOWN; e.key.state = SDL_PRESSED;
    push(&e);
    if (ms > 60) usleep((useconds_t)(ms - 60) * 1000);
    e.type = SDL_KEYUP; e.key.state = SDL_RELEASED;
    push(&e);
}
static void run(char *l) {
    char name[64] = "";
    float x = 0, y = 0;
    int n = 0, ms = 0;
    l[strcspn(l, "\r\n")] = 0;
    if (!*l) return;
#if !PC_GAME
    if (workshop(l)) return;
#endif
    if (sscanf(l, "move %f %f", &x, &y) == 2) mouse(SDL_MOUSEMOTION, x, y);
    /* A stationary click, without the two motion events that wake mouse navigation. */
    else if (sscanf(l, "press %f %f", &x, &y) == 2) mouse(SDL_MOUSEBUTTONDOWN, x, y);
    else if (sscanf(l, "release %f %f", &x, &y) == 2) mouse(SDL_MOUSEBUTTONUP, x, y);
    else if (sscanf(l, "click %f %f", &x, &y) == 2) {
        mouse(SDL_MOUSEMOTION, x + 1, y); mouse(SDL_MOUSEMOTION, x, y);
        mouse(SDL_MOUSEBUTTONDOWN, x, y); mouse(SDL_MOUSEBUTTONUP, x, y);
    } else if (sscanf(l, "wheel %f", &y) == 1) {          /* less than 1: what a trackpad sends */
        int w, h;
        SDL_Event e = {0};
        e.type = SDL_MOUSEWHEEL; e.wheel.windowID = window_id(&w, &h); e.wheel.y = (int)y; e.wheel.preciseY = y;
        push(&e);
    } else if (sscanf(l, "wait %d", &n) == 1) usleep((useconds_t)n * 1000);
    else if (sscanf(l, "play %d %d", &n, &ms) == 2 && ms > 0) { pc_pluck(n, ms); usleep((useconds_t)ms * 1000); }
    else if (sscanf(l, "sustain %d %d", &n, &ms) == 2 && n >= 0 && n <= 127 && ms > 0) pc_pluck(n, -ms);
    else if (sscanf(l, "catchup %d", &n) == 1 && (n == 0 || n == 1)) pc_audio_catchup(n);
    else if (sscanf(l, "mixrt %d", &n) == 1 && (n == 0 || n == 1)) pc_audio_mixrt(n);
    else if (!strcmp(l, "depth")) pc_audio_depth();
    else if (!strcmp(l, "monitor")) pc_audio_monitor();
    else if (sscanf(l, "ping %d", &n) == 1 && n > 0) pc_audio_ping(n);
    else if (sscanf(l, "skip %d", &n) == 1 && n > 0) pc_audio_skip(n);
    else if (sscanf(l, "trim %d", &n) == 1 && (n == 0 || n == 1)) pc_audio_trim(n);
    else if (sscanf(l, "midi %d %d", &n, &ms) == 2 && ms >= 0) pc_midi_test(n, ms);
    else if (sscanf(l, "hold %63s %d", name, &n) == 2) key(name, n);
#if PC_GAME
    else if (!strcmp(l, "pointer")) pc_ui_sync(^{
        fprintf(stderr, "[drive] pointer relative=%d visible=%d\n", SDL_GetRelativeMouseMode(), SDL_ShowCursor(SDL_QUERY));
    });
    else if (sscanf(l, "size %d %d", &n, &ms) == 2) pc_frame_test(n, ms);       /* 0 0: to or from full screen */
    else if (sscanf(l, "swipe %d", &n) == 1) pc_frame_test_swipe(n);
    else if (sscanf(l, "free %d", &n) == 1) pc_gfx_free = n;                   /* 1: not held to the screen's rate */
    else if (sscanf(l, "fps %63s", name) == 1) pc_gfx_fps(name);               /* since the last one; with PC_SLOW */
    else if (!strcmp(l, "shop")) pc_ui_no_shop();
#endif
    else if (sscanf(l, "shot %63[A-Za-z0-9_-]", name) == 1) {
        while (atomic_load(&wanted)) usleep(10000);
        strcpy(shot, name);
        atomic_store(&wanted, 1);
#if !PC_GAME
        for (int i = 0, w, h; i < 4; i++) {
            uint8_t *px = pc_draw_shown(i, &w, &h);
            if (!px) continue;
            atomic_store(&wanted, 1);
            pc_shot_save(px, (uint32_t)w, (uint32_t)h, 1);
            snprintf(shot, sizeof shot, "%.58s-%d", name, i + 2);
        }
        atomic_store(&wanted, 0);
#endif
        for (int i = 0; i < 300 && atomic_load(&wanted); i++) usleep(10000);
    } else if (sscanf(l, "frame %63[A-Za-z0-9_-]", name) == 1) {
        strcpy(frame_dir, name);
        mkdir(frame_dir, 0755);
        atomic_store(&frame_state, 2);
        for (int i = 0; i < 6000 && atomic_load(&frame_state); i++) usleep(10000);
    } else if (!strncmp(l, "key ", 4)) key(l + 4, 0);
    else if (!strncmp(l, "text ", 5)) for (const char *p = l + 5; *p; p++) {
        int w, h;
        SDL_Event e = {0};
        e.type = SDL_TEXTINPUT; e.text.windowID = window_id(&w, &h); e.text.text[0] = *p;
        push(&e);
    } else { fprintf(stderr, "[drive] what is \"%s\"?\n", l); return; }
    fprintf(stderr, "[drive] %s\n", l);
}
void pc_drive_start(void) {
    if (!getenv("PC_DRIVE")) return;
    [NSThread detachNewThreadWithBlock:^{
        for (;; usleep(50000)) {
            pc_audio_monitor_tick();
            if (rename("drive", "drive.now")) continue;      /* the writer renames it into place too */
            FILE *f = fopen("drive.now", "r");
            char line[256];
            while (f && fgets(line, sizeof line, f)) run(line);
            if (f) fclose(f);
            unlink("drive.now");
        }
    }];
}
