/* Shared by the PC native runtime pieces. */
#ifndef PC_NATIVE_H
#define PC_NATIVE_H
#include "runtime64.h"                   /* with pc_tables.h, in the app */
#include "win32_common.h"
#include "win64_abi.h"
#include <pthread.h>
#include <stdio.h>


int  rt_dyn_exec64(CPU64 *c, uint64_t target);
const PcDll *pc_dll_named(const char *name);
const PcDll *pc_dll_at(size_t index);
uint64_t pc_dll_export(const char *dll, const char *name);
void pc_rebase_image(void);
void pc_boot(void);                       /* after rt_init: image alias, imports */
int  pc_thread_create(pthread_t *t, void *(*fn)(void *), void *arg);
void pc_thread_attach(CPU64 *c);
void pc_register_core(void);              /* kernel32/ntdll pieces, after upstream's */
void pc_register_win(void);              /* pc_win.c, after core's */
void pc_register_time(void);             /* pc_time.c */
void pc_register_lang(void);             /* pc_lang.c */
void pc_register_cursor(void);           /* pc_cursor.m, the game's */
void pc_watch_register(void);            /* the last of all */
void pc_register_net(void);              /* sockets, certificates, sign-in ticket */
int  pc_is_socket(uint64_t handle);
void pc_queue_done(int fd, uint64_t ov, uint32_t bytes, uint32_t error);   /* pc_core.c: completion ports */
void pc_curl_setopt(CPU64 *c);
void pc_http_header(CPU64 *c);
void pc_http_body(CPU64 *c);
void pc_wrap_curl_getinfo(uint64_t target);
int  pc_session_intercepted(uint64_t easy);
void pc_register_audio(void);             /* WASAPI on CoreAudio */
void pc_audio_callback(unsigned frames, int capture);
void pc_audio_queue(unsigned requested, unsigned available);
extern _Thread_local int pc_audio_timing;
void pc_audio_api(const char *name, uint64_t start);
void pc_register_midi(void);              /* MIDI keyboards on CoreMIDI */
void pc_register_app(void);               /* window, UPC, misc */
struct SDL_Window;
void pc_frame_fit(struct SDL_Window *win);       /* pc_frame.m: the game's window */
void pc_frame_full(int on);
void pc_frame_covers(int yes);
void pc_frame_pace(unsigned interval);
void pc_frame_changed(void);
int pc_modes(int (*to)[3], int max);              /* the screen's sizes in pixels and rates, smallest first */
void pc_frame_point(struct SDL_Window *win, int w, int h, int to_game, int *x, int *y);
void pc_register_draw(void);              /* Direct2D for the Workshop, after audio's */
void pc_register_window(void);            /* and its windows */
void pc_window_main(void);
void pc_log_ring(CPU64 *c);               /* recent API calls of this thread */
void pc_ring_add(const char *name, uint64_t caller, const CPU64 *c);
void pc_ring_result(uint64_t rax);
extern int pc_trace;
void pc_device_change(int came);   /* pc_app.c: tell the game's window that a keyboard came or went */
#endif
