/* The app that a player opens: installs the game the first time, then starts it.

   The work is done by install.py and launch.py, which run under the Python in this app (build_app.py puts it all
   together). This is only their window. */
#import <Cocoa/Cocoa.h>
#import "update.h"
#import <fcntl.h>

#define TITLE @"Rocksmith+ Native"
#define OLD @"Play the Old Version"

@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end
@implementation App {
    NSWindow *win;
    NSTextField *head, *text, *where, *detail, *percent;
    NSProgressIndicator *bar;
    NSButton *go, *second, *more;
    NSStackView *place, *sound, *under;     /* under the bar: what exactly, and how far */
    NSScrollView *lines;                    /* the installation log as it grows */
    NSTimer *look;
    unsigned long long seen;                /* how far lines shows the log; it begins where this installation does */
    NSTask *task;
    NSMutableData *input;
    NSString *folder, *failed, *shown;
    NSDictionary *asked;                    /* what the player has to do now */
    NSDictionary *newer;                    /* a release that came up while the game ran */
    BOOL ready, stopping, updating, playing, oldNext, installing, wasInstall;        /* the last: what ran last, and so what failed */
}

+ (void)initialize {
    /* Keep an explicit choice from earlier builds, including an opt-out. */
    [NSUserDefaults.standardUserDefaults registerDefaults:@{@"experimentalAudio64": @YES}];
}

/* ---- What is where ---- */
- (NSString *)resource:(NSString *)name { return [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:name]; }
- (NSString *)in:(NSString *)name { return [folder stringByAppendingPathComponent:name]; }
- (NSURL *)log { return [NSURL fileURLWithPath:[self in:@"install.log"]]; }
- (NSURL *)playLog { return [NSURL fileURLWithPath:[self in:@"play.log"]]; }
- (BOOL)installed {
    /* install.py writes this last; another version of the app converts what has changed first */
    NSString *of = [NSString stringWithContentsOfFile:[self in:@"installed"] encoding:NSUTF8StringEncoding error:nil];
    return [of isEqual:[NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleVersion"]];
}
/* After an update, until this version is converted: the one before, as update.m and install.py kept it. */
- (BOOL)previous { return !ready && [NSFileManager.defaultManager fileExistsAtPath:[self in:@"previous/ready"]]; }
- (BOOL)updated { return !ready && [NSFileManager.defaultManager fileExistsAtPath:[self in:@"previous/app"]]; }
- (NSDictionary *)previousEnvironment {
    NSMutableDictionary *e = self.environment.mutableCopy;
    if ([NSFileManager.defaultManager fileExistsAtPath:[self in:@"previous/game"]]) e[@"RSPLUS_GAME"] = [self in:@"previous/game"];
    e[@"RSPLUS_WORK"] = [self in:@"previous/work"];
    e[@"RSPLUS_APP"] = [self in:@"previous/app/apps"];
    return e;
}
- (NSDictionary *)environment {
    return @{ @"HOME": NSHomeDirectory(), @"TMPDIR": NSTemporaryDirectory(), @"PATH": @"/usr/bin:/bin", @"LANG": @"en_US.UTF-8",
              @"PYTHONDONTWRITEBYTECODE": @"1", @"PYTHONNOUSERSITE": @"1", @"PYTHONUNBUFFERED": @"1",      /* the app's own files stay as signed */
              @"RSPLUS_GAME": [self in:@"game"], @"RSPLUS_WORK": [self in:@"work"],
              @"RSPLUS_APP": [self resource:@"apps"],
              @"RSPLUS_VERSION": [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleVersion"],
              @"PC_AUDIO_BLOCK": [NSUserDefaults.standardUserDefaults boolForKey:@"experimentalAudio64"] ? @"64" : @"128",
              @"PC_AUDIO_BUFFER": [NSString stringWithFormat:@"%ld", self.delay] };      /* read when the game starts (native/pc_audio.c) */
}

/* ---- The window ---- */
/* Frames the sound devices work with at a time. */
- (NSInteger)delay {
    NSInteger n = [NSUserDefaults.standardUserDefaults integerForKey:@"delay"];
    return n == 16 || n == 32 || n == 128 ? n : 64;
}
- (void)chooseDelay:(NSPopUpButton *)p { [NSUserDefaults.standardUserDefaults setInteger:p.selectedTag forKey:@"delay"]; }
- (void)toggleAudioBlock:(NSMenuItem *)item {
    [NSUserDefaults.standardUserDefaults setBool:item.state != NSControlStateValueOn forKey:@"experimentalAudio64"];
}
- (NSButton *)button:(SEL)what {
    NSButton *b = [NSButton buttonWithTitle:@"" target:self action:what];
    b.controlSize = NSControlSizeLarge;
    return b;
}
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    (void)n;
    folder = [NSUserDefaults.standardUserDefaults stringForKey:@"folder"]
        ?: [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject stringByAppendingPathComponent:TITLE];
    [self menu];
    head = [NSTextField labelWithString:@""];
    head.font = [NSFont systemFontOfSize:20 weight:NSFontWeightSemibold];
    text = [NSTextField wrappingLabelWithString:@""];
    text.selectable = NO;
    bar = [NSProgressIndicator new];
    bar.indeterminate = NO;                 /* never YES: on macOS 27 it goes on sweeping after a change back */
    bar.minValue = 0; bar.maxValue = 1;
    detail = [NSTextField labelWithString:@""];
    detail.lineBreakMode = NSLineBreakByTruncatingTail;
    [detail setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [detail setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    percent = [NSTextField labelWithString:@""];
    detail.textColor = percent.textColor = NSColor.secondaryLabelColor;
    detail.font = percent.font = [NSFont monospacedDigitSystemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightRegular];
    under = [NSStackView stackViewWithViews:@[detail, percent]];
    lines = [NSTextView scrollableTextView];
    lines.borderType = NSBezelBorder;
    lines.hidden = YES;
    [lines.heightAnchor constraintEqualToConstant:220].active = YES;
    ((NSTextView *)lines.documentView).editable = NO;
    where = [NSTextField labelWithString:@""];
    where.lineBreakMode = NSLineBreakByTruncatingMiddle;
    where.textColor = NSColor.secondaryLabelColor;
    [where setContentCompressionResistancePriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    place = [NSStackView stackViewWithViews:@[[NSTextField labelWithString:@"Folder:"], where, [NSButton buttonWithTitle:@"Change…" target:self action:@selector(choose:)]]];
    NSPopUpButton *pick = [NSPopUpButton new];
    [@[@"Minimum", @"Very short", @"Short", @"Safe"] enumerateObjectsUsingBlock:^(NSString *name, NSUInteger i, BOOL *stop) {
        (void)stop;
        [pick addItemWithTitle:name];
        pick.lastItem.tag = 16 << i;
    }];
    [pick selectItemWithTag:self.delay];
    pick.target = self;
    pick.action = @selector(chooseDelay:);
    NSTextField *about = [NSTextField labelWithString:@"Crackles? Choose a safer one."];
    about.textColor = NSColor.secondaryLabelColor;
    sound = [NSStackView stackViewWithViews:@[[NSTextField labelWithString:@"Sound delay:"], pick, about]];
    sound.toolTip = @"From your guitar to the speakers. Used from the game's next start. The game has a setting of its own as well: PC Settings, Audio Tools, Audio Engine Buffer Size.";
    go = [self button:@selector(go:)];
    go.keyEquivalent = @"\r";
    second = [self button:@selector(second:)];
    more = [self button:@selector(details:)];
    NSView *gap = [NSView new];
    [gap setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView *buttons = [NSStackView stackViewWithViews:@[more, gap, second, go]];
    NSStackView *all = [NSStackView stackViewWithViews:@[head, text, bar, under, lines, place, sound, buttons]];
    all.orientation = NSUserInterfaceLayoutOrientationVertical;
    all.alignment = NSLayoutAttributeLeading;
    all.spacing = 14;
    [all setCustomSpacing:6 afterView:bar];
    all.edgeInsets = NSEdgeInsetsMake(24, 28, 24, 28);
    [all.widthAnchor constraintEqualToConstant:520].active = YES;
    for (NSView *v in @[text, bar, under, lines, place, buttons]) [v.widthAnchor constraintEqualToAnchor:all.widthAnchor constant:-56].active = YES;
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 520, 260) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                                        backing:NSBackingStoreBuffered defer:NO];
    win.title = TITLE;
    win.releasedWhenClosed = NO;
    win.delegate = self;
    win.contentView = all;
    ready = [self installed];
    [self show];
    [win center];
    [win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    if (ready && [NSProcessInfo.processInfo.arguments containsObject:@"--play"]) [self play:NO];       /* from the game's own Dock icon (native/pc_start.m) */
    if (self.updated) [self install];
    update_check(^(NSDictionary *release) { [self offer:release]; });
}
- (void)menu {
    NSMenu *bar_ = [NSMenu new], *app = [NSMenu new], *help = [[NSMenu alloc] initWithTitle:@"Help"];
    [app addItemWithTitle:@"About " TITLE action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [app addItemWithTitle:@"Use 64-frame game audio" action:@selector(toggleAudioBlock:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Sign Out of Ubisoft" action:@selector(signOut:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Hide " TITLE action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:@"Quit " TITLE action:@selector(terminate:) keyEquivalent:@"q"];
    [help addItemWithTitle:@"Show Installation Log" action:@selector(showLog:) keyEquivalent:@""];
    [help addItemWithTitle:@"Show Log of the Last Start" action:@selector(showPlayLog:) keyEquivalent:@""];
    [help addItemWithTitle:@"Show Game Folder" action:@selector(showFolder:) keyEquivalent:@""];
    [help addItem:NSMenuItem.separatorItem];
    [help addItemWithTitle:@"Licences" action:@selector(showLicences:) keyEquivalent:@""];
    [bar_ addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = app;
    [bar_ addItemWithTitle:@"Help" action:nil keyEquivalent:@""].submenu = help;
    NSApp.mainMenu = bar_;
}
- (void)showLicences:(id)x { (void)x; [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:[self resource:@"licences"]]]; }
- (BOOL)validateMenuItem:(NSMenuItem *)i {
    if (i.action == @selector(toggleAudioBlock:)) {
        i.state = [NSUserDefaults.standardUserDefaults boolForKey:@"experimentalAudio64"] ? NSControlStateValueOn : NSControlStateValueOff;
        return !task && !updating;
    }
    if (i.action == @selector(signOut:)) return ready && !task;
    if (i.action == @selector(showPlayLog:)) return [self.playLog checkResourceIsReachableAndReturnError:nil];
    if (i.action == @selector(showLog:)) return [self.log checkResourceIsReachableAndReturnError:nil];
    if (i.action == @selector(showFolder:)) return [NSFileManager.defaultManager fileExistsAtPath:folder];
    return YES;
}
/* The window for the state we are in; while something runs, its own lines change it (heard:). */
- (void)show {
    BOOL busy = task || updating;
    asked = nil;
    shown = nil;
    bar.hidden = !busy;
    under.hidden = YES;                     /* until the installer says how far it is */
    more.hidden = !installing && !(failed && wasInstall);
    if (more.hidden) lines.hidden = YES;
    more.title = lines.hidden ? @"Show Details" : @"Hide Details";
    place.hidden = busy || ready || failed;
    sound.hidden = busy || failed;
    where.stringValue = folder.stringByAbbreviatingWithTildeInPath;
    where.toolTip = folder;
    second.hidden = (!busy && !failed && !self.previous) || updating;
    second.title = busy ? @"Stop" : self.previous ? OLD : @"Show Log";
    go.hidden = busy;
    go.title = failed ? @"Try Again" : ready ? @"Play" : self.updated ? @"Finish the Update" : @"Install";
    if (failed) { head.stringValue = @"That did not work"; text.stringValue = !wasInstall ? failed : [failed stringByAppendingString:
        @"\n\nIf you ask for help, send the file install.log along: Help > Show Installation Log. It has every step, but not your user name or any password."]; }
    else if (busy) { head.stringValue = @"Installing"; text.stringValue = @"Getting ready"; bar.doubleValue = 0; }
    else if (ready) { head.stringValue = @"Ready to play"; text.stringValue = @"Open this app whenever you want to play. The first start opens Ubisoft's own page, where you sign in to your Ubisoft account.\n\n"
            "Rocksmith Workshop, for making your own arrangements, opens from the game: choose Settings, then Rocksmith Workshop. It needs a subscription."; }
    else if (self.updated) {
        head.stringValue = @"The update is not finished";
        text.stringValue = @"What has changed in the game's conversion still has to be made on this Mac. It goes on where it stopped.";
    }
    else {
        head.stringValue = @"Install Rocksmith+";
        text.stringValue = @"This has your Steam app download the Windows game and converts it for this Mac. "
            "You need Steam, signed in with an account that has Rocksmith+, Apple's free Command Line Tools, about 9 GB of free space, "
            "and some patience: converting takes 10 to 30 minutes. If Apple's tools are missing, this helps you install them.\n\n"
            "Use at your own risk. The game connects to Ubisoft's live services, and this is a modified way of running it. "
            "Ubisoft could suspend or ban your account for using modified software.";
    }
    [self fit];
}
- (void)fit {
    [win.contentView layoutSubtreeIfNeeded];
    NSRect f = [win frameRectForContentRect:(NSRect){ NSZeroPoint, win.contentView.fittingSize }], was = win.frame;
    [win setFrame:NSMakeRect(was.origin.x, NSMaxY(was) - f.size.height, f.size.width, f.size.height) display:YES];
}
/* ---- The scripts ---- */
/* Does this log begin as journal.py writes it? Version 0.1.0 left the player's name and lines of the game's code in its log:
   that one must not go on, since the player is asked to send it. */
- (BOOL)clean:(NSString *)path {
    NSData *d = [[NSFileHandle fileHandleForReadingAtPath:path] readDataUpToLength:200 error:nil];
    NSString *s = [[NSString alloc] initWithData:d ?: NSData.data encoding:NSISOLatin1StringEncoding];
    return [s rangeOfString:@"^\\d\\d:\\d\\d:\\d\\d  ---- \\d{4}-\\d\\d-\\d\\d, version " options:NSRegularExpressionSearch].location == 0;
}
/* line gets what the script says on stdout; without one, that goes in the log too. */
- (void)run:(NSArray<NSString *> *)what old:(BOOL)old log:(NSString *)log line:(void (^)(NSData *))line then:(void (^)(int))then {
    [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil];
    NSString *path = [self in:log];
    /* The installer goes on where it was, so its log does too: what went wrong the first time is still there after Try Again. */
    BOOL keep = [path isEqual:self.log.path] && [self clean:path];
    if (keep && [NSFileManager.defaultManager attributesOfItemAtPath:path error:nil].fileSize > 4 << 20) keep = NO;
    int fd = open(path.fileSystemRepresentation, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | (keep ? 0 : O_TRUNC), 0644);
    NSFileHandle *errors = fd < 0 ? NSFileHandle.fileHandleWithNullDevice : [[NSFileHandle alloc] initWithFileDescriptor:fd closeOnDealloc:YES];
    if (installing) seen = fd < 0 ? 0 : (unsigned long long)lseek(fd, 0, SEEK_END);
    NSString *own = old ? [self in:@"previous/app"] : NSBundle.mainBundle.resourcePath;
    NSTask *t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:[own stringByAppendingPathComponent:@"python/bin/python3"]];
    t.arguments = [@[[own stringByAppendingPathComponent:[@"project/app/" stringByAppendingString:what[0]]]] arrayByAddingObjectsFromArray:[what subarrayWithRange:NSMakeRange(1, what.count - 1)]];
    t.environment = old ? self.previousEnvironment : self.environment;
    t.currentDirectoryURL = [NSURL fileURLWithPath:folder];
    t.standardInput = NSFileHandle.fileHandleWithNullDevice;
    t.standardError = errors;
    NSPipe *out = [NSPipe pipe];
    t.standardOutput = out;
    input = [NSMutableData new];
    dispatch_group_t both = dispatch_group_create();
    dispatch_group_enter(both); dispatch_group_enter(both);
    out.fileHandleForReading.readabilityHandler = ^(NSFileHandle *h) {
        NSData *d = h.availableData;
        if (!d.length) { h.readabilityHandler = nil; dispatch_group_leave(both); return; }
        dispatch_async(dispatch_get_main_queue(), ^{
            [self->input appendData:d];
            for (;;) {
                NSRange end = [self->input rangeOfData:[NSData dataWithBytes:"\n" length:1] options:0 range:NSMakeRange(0, self->input.length)];
                if (end.location == NSNotFound) break;
                NSData *one = [self->input subdataWithRange:NSMakeRange(0, end.location)];
                if (line) line(one);
                else if (one.length) [self note:[[NSString alloc] initWithData:one encoding:NSUTF8StringEncoding] ?: @"(unreadable)" in:errors];
                [self->input replaceBytesInRange:NSMakeRange(0, NSMaxRange(end)) withBytes:NULL length:0];
            }
        });
    };
    t.terminationHandler = ^(NSTask *x) { (void)x; dispatch_group_leave(both); };
    dispatch_group_notify(both, dispatch_get_main_queue(), ^{
        int status = t.terminationStatus;
        if (status) [self note:[NSString stringWithFormat:t.terminationReason == NSTaskTerminationReasonUncaughtSignal ? @"%@ was ended by signal %d" : @"%@ ended with %d", what[0], status] in:errors];
        self->task = nil;
        then(status);
    });
    NSError *e = nil;
    if (![t launchAndReturnError:&e]) { out.fileHandleForReading.readabilityHandler = nil; failed = e.localizedDescription; installing = NO; [self note:e.description in:errors]; [self show]; return; }
    task = t;
}
- (void)note:(NSString *)what in:(NSFileHandle *)file {
    NSDateFormatter *f = [NSDateFormatter new];
    f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    f.dateFormat = @"HH:mm:ss";
    what = [what stringByReplacingOccurrencesOfString:NSHomeDirectory() withString:@"~"];
    [file writeData:[[NSString stringWithFormat:@"%@  %@\n", [f stringFromDate:NSDate.date], what] dataUsingEncoding:NSUTF8StringEncoding] error:nil];
}
/* What is new in the log since the last look, whole lines only. */
- (void)readLog {
    if (lines.hidden) return;
    NSFileHandle *f = [NSFileHandle fileHandleForReadingFromURL:self.log error:nil];
    NSData *d = [f seekToOffset:seen error:nil] ? [f readDataToEndOfFileAndReturnError:nil] : nil;
    NSRange end = [d rangeOfData:[NSData dataWithBytes:"\n" length:1] options:NSDataSearchBackwards range:NSMakeRange(0, d.length)];
    if (!d.length || end.location == NSNotFound) return;
    seen += NSMaxRange(end);
    NSTextView *t = lines.documentView;
    BOOL last = NSMaxY(t.visibleRect) >= NSMaxY(t.bounds) - 20;       /* else the player is reading further up */
    NSString *s = [[NSString alloc] initWithData:[d subdataWithRange:NSMakeRange(0, NSMaxRange(end))] encoding:NSUTF8StringEncoding] ?: @"(unreadable)\n";
    [t.textStorage appendAttributedString:[[NSAttributedString alloc] initWithString:s attributes:@{
        NSFontAttributeName: [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightRegular], NSForegroundColorAttributeName: NSColor.textColor }]];
    if (last) [t scrollToEndOfDocument:nil];
}
- (void)details:(id)x {
    (void)x;
    lines.hidden = !lines.hidden;
    more.title = lines.hidden ? @"Show Details" : @"Hide Details";
    [self fit];
    [self readLog];
}
- (void)heard:(NSData *)d {
    NSDictionary *m = [NSJSONSerialization JSONObjectWithData:d options:0 error:nil];
    if (![m isKindOfClass:NSDictionary.class]) return;
    if (m[@"error"]) failed = m[@"error"];
    if (m[@"ready"]) ready = YES;
    NSString *title = m[@"ask"];
    if (title || m[@"step"]) {
        BOOL old = self.previous;
        head.stringValue = title ?: old ? @"Finishing the update" : @"Installing";
        text.stringValue = old && !title ? [m[@"text"] stringByAppendingString:@"\n\nYou can play the version from before the update meanwhile. This stops then, and goes on when you quit the game."] : m[@"text"];
        bar.hidden = under.hidden = title != nil;
        asked = title ? m : nil;
        go.hidden = ![m[@"button"] isKindOfClass:NSString.class];
        if (!go.hidden) go.title = m[@"button"];
        else if (old) { go.hidden = NO; go.title = OLD; }
        NSNumber *part = m[@"part"];
        if ([part isKindOfClass:NSNumber.class]) {
            bar.doubleValue = part.doubleValue;
            percent.stringValue = [NSString stringWithFormat:@"%d%%", (int)(part.doubleValue * 100)];
            detail.stringValue = m[@"detail"];
        }
        [self fit];
        if (title && ![title isEqual:shown]) [NSApp requestUserAttention:NSInformationalRequest];
        shown = title;
    }
}
- (void)install {
    failed = nil;
    stopping = NO;
    installing = wasInstall = YES;
    ((NSTextView *)lines.documentView).string = @"";
    look = [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:YES block:^(NSTimer *x) { (void)x; [self readLog]; }];
    id awake = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleSystemSleepDisabled reason:@"Installing the game"];
    [self run:@[@"install.py"] old:NO log:@"install.log" line:^(NSData *d) { [self heard:d]; } then:^(int status) {
        [NSProcessInfo.processInfo endActivity:awake];
        self->installing = NO;
        [self->look invalidate];
        [self readLog];
        if (self->ready) [[NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleVersion"] writeToFile:[self in:@"installed"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
        else if (self->stopping) self->failed = nil;
        if (self->oldNext) { self->oldNext = NO; [self play:!self->ready]; return; }
        if (!self->ready && !self->stopping && status && !self->failed) self->failed = @"The installer stopped unexpectedly. The log has the details.";
        [self show];
        if (self->ready) [NSApp requestUserAttention:NSInformationalRequest];
    }];
    if (!task) { [look invalidate]; [NSProcessInfo.processInfo endActivity:awake]; }
    [self show];
}
- (void)play:(BOOL)old {
    failed = nil;
    wasInstall = NO;
    [self run:@[@"launch.py", @"--online", @"--tail", @"200"] old:old log:@"play.log" line:nil then:^(int status) {
        self->playing = NO;
        if (status) self->failed = @"The game stopped unexpectedly, or the sign-in was not finished. The log has the details.";
        [self show];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        [self->win makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        if (old && !status) { [self install]; return; }
        [self offer:self->newer];
    }];
    if (!task) return;
    playing = YES;
    [win orderOut:nil];
    NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;       /* the game has a Dock icon of its own */
}

/* ---- Updates: before the game starts, never while it runs ---- */
- (void)offer:(NSDictionary *)release {
    newer = release;
    if (!release || task || updating) return;
    NSAlert *a = [NSAlert new];
    a.messageText = [NSString stringWithFormat:@"Version %@ is available", release[@"version"]];
    a.informativeText = [release[@"notes"] length] > 1500 ? [[release[@"notes"] substringToIndex:1500] stringByAppendingString:@"…"] : release[@"notes"];
    [a addButtonWithTitle:@"Update"];
    [a addButtonWithTitle:@"Later"];
    [a beginSheetModalForWindow:win completionHandler:^(NSModalResponse r) {
        if (r != NSAlertFirstButtonReturn || self->task) return;
        self->updating = YES;
        [self show];
        self->head.stringValue = @"Updating";
        self->text.stringValue = [@"Downloading version " stringByAppendingString:release[@"version"]];
        update_install(release, self->ready ? [NSURL fileURLWithPath:[self in:@"previous/app"]] : nil, ^(double part) { self->bar.doubleValue = part; }, ^(NSString *wrong) {
            self->updating = NO;
            if (wrong) {
                [self show];
                NSAlert *no = [NSAlert new];
                no.messageText = @"The update was not installed";
                no.informativeText = wrong;
                [no beginSheetModalForWindow:self->win completionHandler:nil];
                return;
            }
            NSWorkspaceOpenConfiguration *c = [NSWorkspaceOpenConfiguration configuration];
            c.createsNewApplicationInstance = YES;
            [NSWorkspace.sharedWorkspace openApplicationAtURL:NSBundle.mainBundle.bundleURL configuration:c completionHandler:^(NSRunningApplication *app, NSError *e) {
                (void)app; (void)e;
                dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
            }];
        });
    }];
}

/* ---- Buttons ---- */
- (void)go:(id)x {
    (void)x;
    if (self.previous && task && ![asked[@"button"] isKindOfClass:NSString.class]) { stopping = oldNext = YES; [task terminate]; return; }        /* the version before, once the installer has stopped */
    if (task) {                             /* the button of what the player is asked to do */
        if ([asked[@"copy"] isKindOfClass:NSString.class]) {
            [NSPasteboard.generalPasteboard clearContents];
            [NSPasteboard.generalPasteboard setString:asked[@"copy"] forType:NSPasteboardTypeString];
        }
        if ([asked[@"url"] isKindOfClass:NSString.class]) [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:asked[@"url"]]];
        NSArray *start = asked[@"start"];
        if ([start isKindOfClass:NSArray.class])
            [NSTask launchedTaskWithExecutableURL:[NSURL fileURLWithPath:start[0]] arguments:[start subarrayWithRange:NSMakeRange(1, start.count - 1)] error:nil terminationHandler:nil];
        return;
    }
    if (ready) [self play:NO]; else [self install];
}
- (void)second:(id)x { (void)x; if (task) { stopping = YES; [task terminate]; } else if (self.previous) [self play:YES]; else if (wasInstall) [self showLog:x]; else [self showPlayLog:x]; }
- (void)choose:(id)x {
    (void)x;
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseDirectories = p.canCreateDirectories = YES;
    p.canChooseFiles = NO;
    p.message = @"The game goes into a folder of its own in here.";
    [p beginSheetModalForWindow:win completionHandler:^(NSModalResponse r) {
        if (r != NSModalResponseOK) return;
        self->folder = [p.URL.path.lastPathComponent isEqual:TITLE] ? p.URL.path : [p.URL.path stringByAppendingPathComponent:TITLE];
        [NSUserDefaults.standardUserDefaults setObject:self->folder forKey:@"folder"];
        self->ready = [self installed];
        [self show];
    }];
}
- (void)showLog:(id)x { (void)x; [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[self.log]]; }
- (void)showPlayLog:(id)x { (void)x; [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[self.playLog]]; }
- (void)showFolder:(id)x { (void)x; [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:folder]]; }
- (void)signOut:(id)x {
    (void)x;
    [self run:@[@"launch.py", @"--logout"] old:NO log:@"signout.log" line:nil then:^(int status) {
        [self show];
        if (!status) return;
        NSAlert *no = [NSAlert new];
        no.messageText = @"You may still be signed in";
        no.informativeText = @"The Mac's Keychain did not let this app remove the saved login. Try again, and allow it if the Mac asks. "
            "Or open the app Keychain Access and delete the item \"com.rsplus.native.ubisoft\".";
        [no beginSheetModalForWindow:self->win completionHandler:nil];
    }];
}

/* Opened again while the game runs: the game comes to the front, or the sign-in window before it. */
- (BOOL)applicationShouldHandleReopen:(NSApplication *)a hasVisibleWindows:(BOOL)any {
    (void)a;
    if (!playing) return any || !task;
    NSString *apps = [self resource:@"apps"], *old = [self in:@"previous/app/apps"];
    for (NSRunningApplication *r in NSWorkspace.sharedWorkspace.runningApplications)
        if (([r.executableURL.path hasPrefix:apps] || [r.executableURL.path hasPrefix:old]) && r.processIdentifier != getpid() && ![r.bundleIdentifier isEqual:@"local.rsplus.workshop"]) {
            if (@available(macOS 14, *)) [NSApp yieldActivationToApplication:r];
            [r activateWithOptions:NSApplicationActivateAllWindows];
        }
    return NO;
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { (void)a; return task == nil; }
- (BOOL)windowShouldClose:(NSWindow *)w { (void)w; [NSApp terminate:nil]; return NO; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a {
    (void)a;
    if (!task) return NSTerminateNow;
    stopping = YES;
    [task terminate];                       /* the scripts end what they started */
    [task waitUntilExit];
    return NSTerminateNow;
}
@end

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        static App *app;
        app = [App new];
        NSApp.delegate = app;
        [NSApp run];
    }
}
