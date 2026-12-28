/* Offer the saved Ubisoft login: sign in with one click, and let it be forgotten.

   login/web.py runs this when a login is saved (a "remember me" ticket in the Keychain). The
   window shows which account is saved and writes one line to stdout: "remember" (use the saved
   login; "remember auto" also turns automatic sign-in on, without it off), "different" (type another email and password instead) or "forget" (delete the saved
   login). Cancel or closing the window exits 2 (sign in later). Nothing is saved, logged or sent
   from here; the ticket itself is never shown.

   RSPLUS_SAVED_EMAIL  the account to show.
   RSPLUS_AUTO=1       auto-login: a countdown signs in on its own unless the player steps in.

   So forgetting it stays possible even with auto-login: every auto sign-in shows this window first,
   with Forget this login and Cancel, before the countdown proceeds. Exit 0: a word written,
   2: cancelled, 3: stdout is not a pipe. */
#import <Cocoa/Cocoa.h>
#include <sys/stat.h>

@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end
@implementation App {
    NSWindow *win;
    NSButton *go, *autoBox;
    NSTextField *status;
    NSTimer *timer;
    int left;               /* seconds remaining on the auto countdown, -1 if not auto */
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    NSString *email = NSProcessInfo.processInfo.environment[@"RSPLUS_SAVED_EMAIL"] ?: @"your Ubisoft account";
    BOOL automatic = [NSProcessInfo.processInfo.environment[@"RSPLUS_AUTO"] isEqual:@"1"];
    left = automatic ? 5 : -1;

    NSTextField *title = [NSTextField labelWithString:@"Rocksmith+ (native test build)"];
    title.font = [NSFont boldSystemFontOfSize:15];
    NSTextField *who = [NSTextField wrappingLabelWithString:[@"Saved login: " stringByAppendingString:email]];
    status = [NSTextField wrappingLabelWithString:
        automatic ? @"Signing in automatically\u2026" :
                    @"Use this saved login, or choose another account."];
    status.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    status.textColor = NSColor.secondaryLabelColor;

    autoBox = [NSButton checkboxWithTitle:@"Sign in automatically next time" target:self action:@selector(stopTimer)];
    autoBox.state = automatic ? NSControlStateValueOn : NSControlStateValueOff;

    NSButton *forget = [NSButton buttonWithTitle:@"Forget this login" target:self action:@selector(forget)];
    NSButton *other = [NSButton buttonWithTitle:@"Use a different account" target:self action:@selector(different)];
    go = [NSButton buttonWithTitle:@"Sign In" target:self action:@selector(go)];
    go.keyEquivalent = @"\r";
    NSButton *cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancel)];
    cancel.keyEquivalent = @"\e";

    NSStackView *left2 = [NSStackView stackViewWithViews:@[forget, other]];
    NSStackView *right = [NSStackView stackViewWithViews:@[cancel, go]];
    NSView *spacer = [NSView new];
    NSStackView *buttons = [NSStackView stackViewWithViews:@[left2, spacer, right]];
    buttons.distribution = NSStackViewDistributionFill;
    NSStackView *all = [NSStackView stackViewWithViews:@[title, who, status, autoBox, buttons]];
    all.orientation = NSUserInterfaceLayoutOrientationVertical;
    all.alignment = NSLayoutAttributeLeading;
    all.spacing = 12;
    all.edgeInsets = NSEdgeInsetsMake(20, 20, 20, 20);
    [who.widthAnchor constraintEqualToConstant:500].active = YES;
    [status.widthAnchor constraintEqualToConstant:500].active = YES;
    [buttons.widthAnchor constraintEqualToConstant:500].active = YES;

    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 460, 200)
                                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                        backing:NSBackingStoreBuffered defer:NO];
    win.releasedWhenClosed = NO;
    win.title = @"Rocksmith+ (native test build)";
    win.contentView = all;
    win.delegate = self;
    win.sharingType = NSWindowSharingNone;
    [win setContentSize:all.fittingSize];
    [win center];
    [win makeKeyAndOrderFront:nil];
    [win makeFirstResponder:go];
    [NSApp activateIgnoringOtherApps:YES];

    if (automatic) {
        [self tick];
        timer = [NSTimer scheduledTimerWithTimeInterval:1.0 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    }
}
- (void)tick {
    if (left <= 0) { [self go]; return; }
    status.stringValue = [NSString stringWithFormat:@"Signing in automatically in %d\u2026 (Cancel or Forget to stop)", left];
    left--;
}
- (void)stopTimer {
    if (timer) status.stringValue = @"Use this saved login, or choose another account.";
    [timer invalidate]; timer = nil;
}
- (void)emit:(const char *)word {
    [self stopTimer];
    ssize_t n = strlen(word);
    exit(write(STDOUT_FILENO, word, n) == n ? 0 : 1);
}
- (void)go { [self emit:autoBox.state == NSControlStateValueOn ? "remember auto\n" : "remember\n"]; }
- (void)different { [self emit:"different\n"]; }
- (void)forget { [self emit:"forget\n"]; }
- (void)cancel { [self stopTimer]; exit(2); }
- (void)windowWillClose:(NSNotification *)n { [self stopTimer]; exit(2); }
@end

int main(void) {
    struct stat st;
    if (fstat(STDOUT_FILENO, &st) || !S_ISFIFO(st.st_mode)) return 3;
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSMenu *bar = [NSMenu new], *app = [NSMenu new];
        [app addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
        NSMenuItem *i = [NSMenuItem new];
        i.submenu = app;
        [bar addItem:i];
        NSApp.mainMenu = bar;
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        App *d = [App new];
        NSApp.delegate = d;
        [NSApp run];
    }
    return 2;
}
