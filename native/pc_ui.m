/* The AppKit side of pc_ui.h. */
#import <AppKit/AppKit.h>

void pc_ui_activate(void) {
    pc_ui_sync(^{
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp activateIgnoringOtherApps:YES];
    });
}

/* Hooks for upstream's remote-control test driver, which this build leaves out. */
int win32_control_quit(void) { return 0; }
const char *win32_control_take_dump(void) { return NULL; }
const char *win32_control_take_frame(void) { return NULL; }
void win32_script_input_tick(uint32_t frame) { (void)frame; }
