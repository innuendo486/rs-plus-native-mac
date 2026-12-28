/* The AppKit side of pc_ui.h. */
#import <AppKit/AppKit.h>

void pc_ui_activate(void) {
    pc_ui_sync(^{
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp activateIgnoringOtherApps:YES];
    });
}

static void item(NSMenu *m, NSString *title, SEL what, NSString *key) { [m addItemWithTitle:title action:what keyEquivalent:key]; }
void pc_ui_menu(SEL quit) {
    NSString *name = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleName"] ?: NSProcessInfo.processInfo.processName;
    NSMenu *bar = [NSMenu new], *app = [NSMenu new], *window = [[NSMenu alloc] initWithTitle:@"Window"];
    item(app, [@"Hide " stringByAppendingString:name], @selector(hide:), @"h");
    [app addItem:NSMenuItem.separatorItem];
    item(app, [@"Quit " stringByAppendingString:name], quit, @"q");
    item(window, @"Minimize", @selector(performMiniaturize:), @"m");
    item(window, @"Zoom", @selector(performZoom:), @"");
    item(window, @"Enter Full Screen", @selector(toggleFullScreen:), @"f");     /* AppKit changes it to Exit */
    window.itemArray.lastObject.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    [bar addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = app;
    [bar addItemWithTitle:@"Window" action:nil keyEquivalent:@""].submenu = window;
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = window;
}

/* The game ends about 2 seconds after it is asked to. Asked while it still starts, it can wait for ever for something that
   is not there yet, and only Force Quit helped. */
void pc_ui_quitting(void) {
#if PC_GAME
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            fprintf(stderr, "[boot] the game did not end in 15 seconds, so it was ended\n");
            fflush(stderr);
            _exit(0);
        });
    });
#endif
}

void pc_ui_no_shop(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        static BOOL open;
        NSWindow *w = NSApp.mainWindow ?: NSApp.orderedWindows.firstObject;
        if (open || !w) return;
        open = YES;
        NSAlert *a = [NSAlert new];
        a.messageText = @"You can't subscribe or buy here";
        a.informativeText = @"This app has no shop. Subscribe in the Rocksmith+ app on your phone, signed in with the same Ubisoft account. "
            "Then quit the game here and start it again.";
        [a addButtonWithTitle:@"OK"];
        [a addButtonWithTitle:@"Other Ways to Subscribe"];
        [a beginSheetModalForWindow:w completionHandler:^(NSModalResponse r) {
            open = NO;
            if (r == NSAlertSecondButtonReturn) [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"https://www.ubisoft.com/help/rocksmith-plus/purchases-and-rewards/article/purchasing-your-rocksmith-subscription/000103019"]];
        }];
    });
}

/* Hooks for upstream's remote-control test driver, which this build leaves out. */
int win32_control_quit(void) { return 0; }
const char *win32_control_take_dump(void) { return NULL; }
void win32_script_input_tick(uint32_t frame) { (void)frame; }
