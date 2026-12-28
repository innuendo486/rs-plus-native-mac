/* These programs run only when app/launch.py starts them, with the sign-in and the sandbox. A player can still open one by
   itself, for instance from a Dock icon that was kept while it ran: then the app around it takes over. */
#import <AppKit/AppKit.h>
#include "pc_ui.h"

int pc_opened_alone(void) {
    @autoreleasepool {
        NSString *here = NSBundle.mainBundle.bundlePath;
        NSRange in = [here rangeOfString:@".app/Contents/Resources/apps/"];
        if (getenv("PC_LIBRARY") || in.location == NSNotFound) return 0;
        NSURL *app = [NSURL fileURLWithPath:[here substringToIndex:in.location + 4]];
        [NSApplication sharedApplication];
#if !PC_GAME
        NSAlert *a = [NSAlert new];
        a.messageText = @"Rocksmith Workshop opens from the game";
        a.informativeText = @"In Rocksmith+, open Settings and choose Rocksmith Workshop. Keep the game open while you use it. It needs a subscription.";
        [a addButtonWithTitle:@"Start Rocksmith+"];
        [a addButtonWithTitle:@"Cancel"];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        [NSApp finishLaunching];                                /* or accessibility does not see the question */
        [NSApp activateIgnoringOtherApps:YES];
        if ([a runModal] != NSAlertFirstButtonReturn) return 1;
#endif
        NSWorkspaceOpenConfiguration *c = [NSWorkspaceOpenConfiguration configuration];
        c.arguments = @[@"--play"];                             /* left out by macOS if it is open already: then it comes to the front */
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [NSWorkspace.sharedWorkspace openApplicationAtURL:app configuration:c completionHandler:^(NSRunningApplication *r, NSError *e) {
            (void)r;
            if (e) fprintf(stderr, "[boot] cannot open the app around this one: %s\n", e.localizedDescription.UTF8String);
            dispatch_semaphore_signal(done);
        }];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC));
        return 1;
    }
}
