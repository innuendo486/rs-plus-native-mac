/* Ask for a Ubisoft email and password and write them to stdout, one per line. This is for when Ubisoft's own page
   (websignin.m), which comes first, does not work.

   stdout is a pipe that only the game reads (launch.py), and the game sends them to Ubisoft
   with its own login code. Nothing is saved, logged or sent from here. "Use Ubisoft's Page" writes
   only the word "web": login/web.py then opens that page again. Exit code 0:
   written, 2: cancelled, 3: stdout is not a pipe, so the password would be visible. */
#define __STDC_WANT_LIB_EXT1__ 1         /* memset_s */
#import <Cocoa/Cocoa.h>
#include <sys/stat.h>

@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextFieldDelegate>
@end
@implementation App {
    NSWindow *win;
    NSTextField *email;
    NSSecureTextField *password;
    NSButton *go, *saveBox, *autoBox;
    BOOL web;                       /* web mode (launch.py --online): we can save the login and do our own 2FA */
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    web = [NSProcessInfo.processInfo.environment[@"RSPLUS_WEB"] isEqual:@"1"];
    NSString *prefill = NSProcessInfo.processInfo.environment[@"RSPLUS_SAVED_EMAIL"];
    NSTextField *title = [NSTextField labelWithString:@"Sign in with your Ubisoft account"];
    title.font = [NSFont boldSystemFontOfSize:15];
    NSTextField *note = [NSTextField wrappingLabelWithString:
        web ? @"This is not a Ubisoft window. Your details go to this Mac and are sent to Ubisoft, encrypted; "
               "your password is not saved. Saving the login keeps a sign-in token from Ubisoft instead.\n\n"
               "If your account uses two-step verification, you'll be asked for a code next."
            : @"This is not a Ubisoft window. Your details go to the game on this Mac, and the game sends them "
               "to Ubisoft, encrypted. They are not saved.\n\n"
               "Accounts with two-step verification are not supported yet."];
    note.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    note.textColor = NSColor.secondaryLabelColor;
    email = [NSTextField textFieldWithString:prefill ?: @""];
    email.placeholderString = @"Email";
    email.contentType = NSTextContentTypeUsername;
    email.delegate = self;
    password = [NSSecureTextField new];
    password.placeholderString = @"Password";
    password.contentType = NSTextContentTypePassword;
    password.delegate = self;
    NSButton *cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancel)];
    cancel.keyEquivalent = @"\e";
    go = [NSButton buttonWithTitle:@"Sign In" target:self action:@selector(send)];
    go.keyEquivalent = @"\r";
    go.enabled = NO;
    NSMutableArray *row = [@[[NSView new], cancel, go] mutableCopy];      /* the empty view pushes them right */
    if (web) {
        NSButton *other = [NSButton buttonWithTitle:@"Use Ubisoft's Page" target:self action:@selector(page)];
        other.toolTip = @"Go back to Ubisoft's own page, also for PlayStation, Facebook, Steam, Xbox and Twitch.";
        [row insertObject:other atIndex:0];
    }
    NSStackView *buttons = [NSStackView stackViewWithViews:row];
    buttons.distribution = NSStackViewDistributionFill;
    NSMutableArray *rows = [@[title, email, password] mutableCopy];
    if (web) {
        saveBox = [NSButton checkboxWithTitle:@"Save this login in my Keychain"
                                       target:self action:@selector(saveToggled)];
        autoBox = [NSButton checkboxWithTitle:@"Sign in automatically next time" target:nil action:nil];
        autoBox.enabled = NO;
        [rows addObject:saveBox];
        [rows addObject:autoBox];
    }
    [rows addObject:note];
    [rows addObject:buttons];
    NSStackView *all = [NSStackView stackViewWithViews:rows];
    all.orientation = NSUserInterfaceLayoutOrientationVertical;
    all.alignment = NSLayoutAttributeLeading;
    all.spacing = 12;
    all.edgeInsets = NSEdgeInsetsMake(20, 20, 20, 20);
    for (NSView *v in @[email, password, note, buttons]) [v.widthAnchor constraintEqualToConstant:360].active = YES;
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 380, 260)
                                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                        backing:NSBackingStoreBuffered defer:NO];
    win.releasedWhenClosed = NO;
    win.title = @"Rocksmith+ (native test build)";
    win.contentView = all;
    win.delegate = self;
    win.sharingType = NSWindowSharingNone;          /* not in screenshots or screen sharing */
    [win setContentSize:all.fittingSize];
    [win center];
    [win makeKeyAndOrderFront:nil];
    [win makeFirstResponder:email];
    [NSApp activateIgnoringOtherApps:YES];
}
- (NSString *)address { return [email.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]; }
- (void)controlTextDidChange:(NSNotification *)n {
    go.enabled = [self.address containsString:@"@"] && password.stringValue.length;
}
- (void)saveToggled {
    autoBox.enabled = (saveBox.state == NSControlStateValueOn);
    if (!autoBox.enabled) autoBox.state = NSControlStateValueOff;
}
- (void)send {
    const char *a = self.address.UTF8String, *b = password.stringValue.UTF8String;
    NSMutableData *out = [NSMutableData data];
    if (web) [out appendBytes:"login\n" length:6];         /* web mode: a marked, richer line for web.py */
    [out appendBytes:a length:strlen(a)];
    [out appendBytes:"\n" length:1];
    [out appendBytes:b length:strlen(b)];
    [out appendBytes:"\n" length:1];
    if (web) {
        [out appendBytes:(saveBox.state == NSControlStateValueOn ? "1\n" : "0\n") length:2];
        [out appendBytes:(autoBox.state == NSControlStateValueOn ? "1\n" : "0\n") length:2];
    }
    ssize_t sent = write(STDOUT_FILENO, out.mutableBytes, out.length);   /* small enough for the pipe's buffer */
    memset_s(out.mutableBytes, out.length, 0, out.length);
    password.stringValue = @"";
    exit(sent == (ssize_t)out.length ? 0 : 1);
}
- (void)page {
    password.stringValue = @"";
    exit(write(STDOUT_FILENO, "web\n", 4) == 4 ? 0 : 1);
}
- (void)cancel { exit(2); }
- (void)windowWillClose:(NSNotification *)n { exit(2); }
@end

int main(void) {
    struct stat st;
    if (fstat(STDOUT_FILENO, &st) || !S_ISFIFO(st.st_mode)) return 3;
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSMenu *bar = [NSMenu new], *app = [NSMenu new], *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
        [app addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
        [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
        [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
        [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];     /* password managers */
        [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
        for (NSMenu *m in @[app, edit]) {
            NSMenuItem *i = [NSMenuItem new];
            i.submenu = m;
            [bar addItem:i];
        }
        NSApp.mainMenu = bar;
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        App *d = [App new];
        NSApp.delegate = d;
        [NSApp run];
    }
    return 2;       /* Quit ends the process with 0 before this; launch.py checks the pipe too */
}
