/* Ask for a Ubisoft two-step verification code and write it to stdout.

   stdout is a pipe that only login/web.py reads; it sends the code to Ubisoft with the login.
   Nothing is saved, logged or sent from here. Exit code 0: written, 2: cancelled, 3: stdout is
   not a pipe. The code is a one-time value, not a password, so a plain field is used. */
#import <Cocoa/Cocoa.h>
#include <sys/stat.h>

@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextFieldDelegate>
@end
@implementation App { NSWindow *win; NSTextField *code; NSButton *go; }

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    NSTextField *title = [NSTextField labelWithString:@"Two-step verification"];
    title.font = [NSFont boldSystemFontOfSize:15];
    NSTextField *note = [NSTextField wrappingLabelWithString:
        @"Enter the code from your authenticator app or the text message Ubisoft sent. "
         "This is not a Ubisoft window; the code goes to the game on this Mac."];
    note.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    note.textColor = NSColor.secondaryLabelColor;
    code = [NSTextField textFieldWithString:@""];
    code.placeholderString = @"Verification code";
    code.delegate = self;
    code.font = [NSFont monospacedDigitSystemFontOfSize:16 weight:NSFontWeightRegular];
    NSButton *cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancel)];
    cancel.keyEquivalent = @"\e";
    go = [NSButton buttonWithTitle:@"Continue" target:self action:@selector(send)];
    go.keyEquivalent = @"\r";
    go.enabled = NO;
    NSStackView *buttons = [NSStackView stackViewWithViews:@[[NSView new], cancel, go]];     /* the empty view pushes them right */
    buttons.distribution = NSStackViewDistributionFill;
    NSStackView *all = [NSStackView stackViewWithViews:@[title, code, note, buttons]];
    all.orientation = NSUserInterfaceLayoutOrientationVertical;
    all.alignment = NSLayoutAttributeLeading;
    all.spacing = 12;
    all.edgeInsets = NSEdgeInsetsMake(20, 20, 20, 20);
    for (NSView *v in @[code, note, buttons]) [v.widthAnchor constraintEqualToConstant:340].active = YES;
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 380, 220)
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
    [win makeFirstResponder:code];
    [NSApp activateIgnoringOtherApps:YES];
}
- (NSString *)value { return [code.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]; }
- (void)controlTextDidChange:(NSNotification *)n { go.enabled = self.value.length > 0; }
- (void)send {
    NSData *d = [[self.value stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
    ssize_t sent = write(STDOUT_FILENO, d.bytes, d.length);
    exit(sent == (ssize_t)d.length ? 0 : 1);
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
        [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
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
    return 2;
}
