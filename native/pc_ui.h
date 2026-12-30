/* Force-included into every runtime source (build.py). macOS allows window and event
   calls on the process main thread only, but a Windows game makes them from whichever
   thread it likes (this one creates its window on a worker while WinMain waits). So the
   game's WinMain runs on a thread of its own, the main thread runs the AppKit loop
   (pc_main.c), and each SDL call that reaches AppKit is sent there. */
#ifndef PC_UI_H
#define PC_UI_H
#include <SDL2/SDL.h>
#include <SDL2/SDL_metal.h>
#include <dispatch/dispatch.h>
#include <pthread.h>

static inline void pc_ui_sync(dispatch_block_t work) {
    if (pthread_main_np()) work(); else dispatch_sync(dispatch_get_main_queue(), work);
}
void pc_ui_activate(void);   /* make the process a regular foreground app */
void pc_ui_quitting(void);   /* the game was asked to end: see that it does */
void pc_ui_no_shop(void);    /* says that nothing can be bought here; does not wait for the answer */
#ifdef __OBJC__
#import <objc/objc.h>
void pc_ui_menu(SEL quit);   /* the menu bar */
#endif

#define PC_UI_RET(T, name, params, args) \
    static inline T pc_ui_##name params { __block T r; pc_ui_sync(^{ r = name args; }); return r; }
#define PC_UI_VOID(name, params, args) \
    static inline void pc_ui_##name params { pc_ui_sync(^{ name args; }); }

PC_UI_RET(int, SDL_Init, (Uint32 f), (f))
PC_UI_RET(SDL_Window *, SDL_CreateWindow, (const char *t, int x, int y, int w, int h, Uint32 f), (t, x, y, w, h, f))
PC_UI_VOID(SDL_DestroyWindow, (SDL_Window *w), (w))
PC_UI_VOID(SDL_ShowWindow, (SDL_Window *w), (w))
PC_UI_VOID(SDL_HideWindow, (SDL_Window *w), (w))
PC_UI_VOID(SDL_RaiseWindow, (SDL_Window *w), (w))
PC_UI_VOID(SDL_MaximizeWindow, (SDL_Window *w), (w))
PC_UI_VOID(SDL_MinimizeWindow, (SDL_Window *w), (w))
PC_UI_VOID(SDL_RestoreWindow, (SDL_Window *w), (w))
PC_UI_VOID(SDL_SetWindowTitle, (SDL_Window *w, const char *t), (w, t))
PC_UI_VOID(SDL_SetWindowSize, (SDL_Window *w, int x, int y), (w, x, y))
PC_UI_VOID(SDL_SetWindowPosition, (SDL_Window *w, int x, int y), (w, x, y))
PC_UI_VOID(SDL_SetWindowBordered, (SDL_Window *w, SDL_bool b), (w, b))
PC_UI_RET(int, SDL_SetWindowFullscreen, (SDL_Window *w, Uint32 f), (w, f))
PC_UI_VOID(SDL_SetWindowMouseGrab, (SDL_Window *w, SDL_bool b), (w, b))
PC_UI_VOID(SDL_WarpMouseInWindow, (SDL_Window *w, int x, int y), (w, x, y))
PC_UI_RET(int, SDL_SetRelativeMouseMode, (SDL_bool b), (b))
PC_UI_RET(int, SDL_ShowCursor, (int t), (t))
PC_UI_RET(int, SDL_GetDesktopDisplayMode, (int i, SDL_DisplayMode *m), (i, m))
PC_UI_RET(int, SDL_GetDisplayUsableBounds, (int i, SDL_Rect *r_), (i, r_))
#if PC_GAME
void pc_cursor_motion(int moved);
static inline int pc_ui_SDL_PollEvent(SDL_Event *e) {
    __block int got;
    pc_ui_sync(^{
        got = SDL_PollEvent(e);
        pc_cursor_motion(got && e && ((e->type == SDL_MOUSEMOTION && (e->motion.xrel || e->motion.yrel)) ||
                                     e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP));
    });
    return got;
}
#else
PC_UI_RET(int, SDL_PollEvent, (SDL_Event *e), (e))
#endif
PC_UI_VOID(SDL_PumpEvents, (void), ())
PC_UI_RET(SDL_MetalView, SDL_Metal_CreateView, (SDL_Window *w), (w))
PC_UI_RET(void *, SDL_Metal_GetLayer, (SDL_MetalView v), (v))
PC_UI_VOID(SDL_Metal_GetDrawableSize, (SDL_Window *w, int *x, int *y), (w, x, y))

/* Controllers: SDL's device list is not thread-safe either, and the event pump walks it. */
PC_UI_RET(int, SDL_InitSubSystem, (Uint32 f), (f))
PC_UI_RET(int, SDL_NumJoysticks, (void), ())
PC_UI_RET(SDL_bool, SDL_IsGameController, (int i), (i))
PC_UI_RET(const char *, SDL_GameControllerNameForIndex, (int i), (i))
PC_UI_RET(SDL_GameController *, SDL_GameControllerOpen, (int i), (i))
PC_UI_VOID(SDL_GameControllerClose, (SDL_GameController *g), (g))
PC_UI_RET(SDL_bool, SDL_GameControllerGetAttached, (SDL_GameController *g), (g))
PC_UI_VOID(SDL_GameControllerUpdate, (void), ())
PC_UI_RET(Uint8, SDL_GameControllerGetButton, (SDL_GameController *g, SDL_GameControllerButton b), (g, b))
PC_UI_RET(Sint16, SDL_GameControllerGetAxis, (SDL_GameController *g, SDL_GameControllerAxis a), (g, a))
PC_UI_RET(int, SDL_GameControllerRumble, (SDL_GameController *g, Uint16 lo, Uint16 hi, Uint32 ms), (g, lo, hi, ms))

#define SDL_Init pc_ui_SDL_Init
#define SDL_InitSubSystem pc_ui_SDL_InitSubSystem
#define SDL_NumJoysticks pc_ui_SDL_NumJoysticks
#define SDL_IsGameController pc_ui_SDL_IsGameController
#define SDL_GameControllerNameForIndex pc_ui_SDL_GameControllerNameForIndex
#define SDL_GameControllerOpen pc_ui_SDL_GameControllerOpen
#define SDL_GameControllerClose pc_ui_SDL_GameControllerClose
#define SDL_GameControllerGetAttached pc_ui_SDL_GameControllerGetAttached
#define SDL_GameControllerUpdate pc_ui_SDL_GameControllerUpdate
#define SDL_GameControllerGetButton pc_ui_SDL_GameControllerGetButton
#define SDL_GameControllerGetAxis pc_ui_SDL_GameControllerGetAxis
#define SDL_GameControllerRumble pc_ui_SDL_GameControllerRumble
#define SDL_CreateWindow pc_ui_SDL_CreateWindow
#define SDL_DestroyWindow pc_ui_SDL_DestroyWindow
#define SDL_ShowWindow pc_ui_SDL_ShowWindow
#define SDL_RaiseWindow pc_ui_SDL_RaiseWindow
#define SDL_MinimizeWindow pc_ui_SDL_MinimizeWindow
#define SDL_RestoreWindow pc_ui_SDL_RestoreWindow
#define SDL_SetWindowTitle pc_ui_SDL_SetWindowTitle
#define SDL_SetWindowSize pc_ui_SDL_SetWindowSize
#define SDL_SetWindowPosition pc_ui_SDL_SetWindowPosition
#define SDL_SetWindowFullscreen pc_ui_SDL_SetWindowFullscreen
#define SDL_SetWindowMouseGrab pc_ui_SDL_SetWindowMouseGrab
#define SDL_WarpMouseInWindow pc_ui_SDL_WarpMouseInWindow
#define SDL_SetRelativeMouseMode pc_ui_SDL_SetRelativeMouseMode
#define SDL_ShowCursor pc_ui_SDL_ShowCursor
#define SDL_GetDesktopDisplayMode pc_ui_SDL_GetDesktopDisplayMode
#define SDL_GetDisplayUsableBounds pc_ui_SDL_GetDisplayUsableBounds
#define SDL_PollEvent pc_ui_SDL_PollEvent
#define SDL_PumpEvents pc_ui_SDL_PumpEvents
#define SDL_Metal_CreateView pc_ui_SDL_Metal_CreateView
#define SDL_Metal_GetLayer pc_ui_SDL_Metal_GetLayer
#define SDL_Metal_GetDrawableSize pc_ui_SDL_Metal_GetDrawableSize
#if PC_GAME         /* its window is the player's: pc_frame.m */
#define SDL_SetWindowBordered(w, b) ((void)(w), (void)(b))
#define SDL_HideWindow(w) ((void)(w))
#define SDL_MaximizeWindow(w) ((void)(w))
#else
#define SDL_SetWindowBordered pc_ui_SDL_SetWindowBordered
#define SDL_HideWindow pc_ui_SDL_HideWindow
#define SDL_MaximizeWindow pc_ui_SDL_MaximizeWindow
#endif
#endif
