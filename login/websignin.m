/* Show Ubisoft's own sign-in page: the first window of a sign-in, for an e-mail address or Steam, PlayStation, Xbox, Facebook or Twitch.

   Those services know only Ubisoft's page, so the page has to do it. It asks for the two-step code itself, and can make an
   account. When it is done it goes to NEXT; we stop it there and read the session that it keeps in its own storage
   (PRODloginData, and PRODrememberMe if it has one). Nothing that is typed is read.

   login/web.py runs this with RSPLUS_APPID, the Ubisoft app ID that decides which buttons the page has. One line of JSON goes to
   stdout, a pipe that only web.py reads: {"login", "remember", "save", "auto"}. "Page not working?" writes only
   the word "own", and web.py opens our own window (signin.m). The page's cookies and storage are in memory only and
   end with this program. Exit 0: written, 2: cancelled, 3: stdout is not a pipe, 4: the page ended without a session. */
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#include <sys/stat.h>

static NSString *const PAGE = @"connect.ubisoft.com";
static NSString *const NEXT = @"https://ubisoft.com/";      /* never loaded: getting there means that the page is done */
static NSString *const READ = @"JSON.stringify({login: JSON.parse(localStorage.getItem('PRODloginData')), "
                               "remember: JSON.parse(localStorage.getItem('PRODrememberMe'))})";

/* Ubisoft's check for robots stops the first try to sign in. When the player has passed it, the page only goes back to its form, without a
   word, and the player has to click again: so we say it. These events are the check's own; we only listen. */
static NSString *const PASSED = @"Ubisoft's robot check passed. Click Log in, or the service's button, again.";
/* PC_PAGE_TRACE=1: how far the page got, once a second, one line for each change. It runs beside the page's own scripts and does not touch them.
   No form field, cookie or token: only the page's step, the kinds of request it made, its error texts (without e-mail addresses), which
   checks for robots are shown, and whether there is a session yet. */
static NSString *const LISTEN = @"window.seen = []; for (const e of ['dd_blocked', 'dd_response_displayed', 'dd_response_passed', 'dd_response_error', 'dd_response_unload'])"
                                 "window.addEventListener(e, () => { seen.push('robot check: ' + e); webkit.messageHandlers.robotCheck.postMessage(e); });";
static NSString *const TRACE = @"(() => { const shown = e => e.getClientRects().length && getComputedStyle(e).visibility != 'hidden', "
    "clean = t => t.trim().replace(/\\s+/g, ' ').replace(/\\S+@\\S+/g, 'E-MAIL').replace(/[0-9a-f]{8}-[0-9a-f-]{20,}/gi, 'ID').slice(0, 160), out = ['step ' + clean(location.pathname)]; "
    "for (const e of document.querySelectorAll('[class*=error], [class*=invalid-feedback], [role=alert]')) if (!e.querySelector('input') && shown(e) && clean(e.innerText || '')) out.push('says: ' + clean(e.innerText)); "
    "for (const f of document.querySelectorAll('iframe')) if (shown(f) && f.src.startsWith('https:')) { const b = f.getBoundingClientRect(); if (b.width > 99 && b.height > 99 && b.top > -99) out.push('shows a part from ' + new URL(f.src).host); } "
    "const asked = {}; for (const r of performance.getEntriesByType('resource')) if (['xmlhttprequest', 'fetch'].includes(r.initiatorType)) { "
    "const u = new URL(r.name), k = u.host + clean(u.pathname); if (/ubi(soft)?[.]com$/.test(u.host)) asked[k] = (asked[k] || 0) + 1; } "
    "for (const k in asked) out.push('asked ' + k + ' x' + asked[k]); "
    "if (localStorage.getItem('PRODloginData')) out.push('has a session'); return out.concat(window.seen || []); })()";
static BOOL tracing(void) {
    const char *v = getenv("PC_PAGE_TRACE");
    return v && *v == '1';
}
static void trace(NSString *line) {
    if (tracing()) fprintf(stderr, "[page] %s\n", line.UTF8String);       /* web.py passes on only lines that start so */
}

static NSString *setting(const char *name) {
    const char *v = getenv(name);
    return v ? @(v) : @"";
}
#ifdef RSPLUS_TEST                      /* tests/test_websignin.py puts a small server on this Mac in the page's place */
static BOOL ours(NSURL *u) { return [u.host isEqual:@"127.0.0.1"]; }
static BOOL loads(NSURL *u) { return ours(u); }
#else
static BOOL ours(NSURL *u) { return [u.scheme isEqual:@"https"] && [u.host isEqual:PAGE]; }
static BOOL loads(NSURL *u) { return [u.scheme isEqual:@"https"]; }
#endif

@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler>
@end
@implementation App {
    NSWindow *win;
    WKWebView *page;
    NSTextField *where;                 /* whose page this is: there is no address bar to see it in */
    NSButton *saveBox, *autoBox;
    NSMutableDictionary<NSValue *, NSWindow *> *popups;     /* the other services' pages */
    BOOL done;
    NSMutableSet<NSString *> *traced;
}

- (NSURL *)address {
    NSString *base = [@"https://" stringByAppendingString:PAGE];
#ifdef RSPLUS_TEST
    base = setting("RSPLUS_TEST_PAGE");
#endif
    NSURLComponents *u = [NSURLComponents componentsWithString:[base stringByAppendingString:@"/login"]];
    u.queryItems = @[[NSURLQueryItem queryItemWithName:@"appId" value:setting("RSPLUS_APPID")],
                     [NSURLQueryItem queryItemWithName:@"lang" value:NSLocale.preferredLanguages.firstObject ?: @"en-US"],
                     [NSURLQueryItem queryItemWithName:@"nextUrl" value:NEXT]];
    return u.URL;
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    popups = [NSMutableDictionary new];
    NSTextField *note = [NSTextField wrappingLabelWithString:
        @"This is Ubisoft's own page, shown by Rocksmith+ Native. The app does not read what you type. It takes only the "
         "session that Ubisoft gives when you are signed in."];
    note.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    note.textColor = NSColor.secondaryLabelColor;
    [note setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    where = [NSTextField labelWithString:@""];
    where.font = [NSFont boldSystemFontOfSize:NSFont.smallSystemFontSize];
    where.lineBreakMode = NSLineBreakByTruncatingTail;
    [where setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    WKWebViewConfiguration *c = [WKWebViewConfiguration new];
    c.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    c.applicationNameForUserAgent = @"rsplus-native/0.1";       /* honest, as in web.py */
#ifdef RSPLUS_TEST
    c.preferences.javaScriptCanOpenWindowsAutomatically = YES;
#endif
    [c.userContentController addScriptMessageHandler:self contentWorld:WKContentWorld.defaultClientWorld name:@"robotCheck"];
    [c.userContentController addUserScript:[[WKUserScript alloc] initWithSource:LISTEN injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                               forMainFrameOnly:YES inContentWorld:WKContentWorld.defaultClientWorld]];
    if (tracing()) {
        traced = [NSMutableSet new];
        [NSTimer scheduledTimerWithTimeInterval:1 target:self selector:@selector(look) userInfo:nil repeats:YES];
    }
    page = [self view:c];

    saveBox = [NSButton checkboxWithTitle:@"Save this login in my Keychain" target:self action:@selector(saveToggled)];
    autoBox = [NSButton checkboxWithTitle:@"Sign in automatically next time" target:nil action:nil];
    autoBox.enabled = NO;
#ifdef RSPLUS_TEST
    if (setting("RSPLUS_TEST_SAVE").length) { saveBox.state = NSControlStateValueOn; [self saveToggled]; }
#endif
    NSButton *again = [NSButton buttonWithTitle:@"Start Over" target:self action:@selector(load)];
    NSButton *own = [NSButton buttonWithTitle:@"Page not working? Sign in by e-mail" target:self action:@selector(own)];
    own.toolTip = @"Opens a small window of this app for the e-mail address and password of your Ubisoft account.";
    NSButton *cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(cancel)];
    cancel.keyEquivalent = @"\e";
    NSStackView *buttons = [NSStackView stackViewWithViews:@[again, own, [NSView new], cancel]];     /* the empty view pushes them apart */
    buttons.distribution = NSStackViewDistributionFill;

    NSStackView *all = [NSStackView stackViewWithViews:@[note, where, page, saveBox, autoBox, buttons]];
    all.orientation = NSUserInterfaceLayoutOrientationVertical;
    all.alignment = NSLayoutAttributeLeading;
    all.spacing = 10;
    all.edgeInsets = NSEdgeInsetsMake(14, 14, 14, 14);
    for (NSView *v in @[note, page, buttons]) [v.widthAnchor constraintEqualToAnchor:all.widthAnchor constant:-28].active = YES;
    [page.heightAnchor constraintGreaterThanOrEqualToConstant:300].active = YES;
    win = [self window:all size:NSMakeSize(560, 840)];
    win.title = @"Sign in through Ubisoft";
    [self load];
#ifdef RSPLUS_TEST
    [win orderFront:nil];
    if (setting("RSPLUS_TEST_OWN").length) [own performClick:nil];
#else
    [win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
#endif
}

- (WKWebView *)view:(WKWebViewConfiguration *)c {
    WKWebView *v = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, 520, 620) configuration:c];
    v.navigationDelegate = self;
    v.UIDelegate = self;
    return v;
}
- (NSWindow *)window:(NSView *)content size:(NSSize)size {
    NSSize most = (NSScreen.mainScreen ?: NSScreen.screens.firstObject).visibleFrame.size;
    if (most.height) size = NSMakeSize(MIN(size.width, most.width), MIN(size.height, most.height - 40));
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, size.width, size.height)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered defer:NO];
    w.releasedWhenClosed = NO;
    w.contentView = content;
    w.delegate = self;
    w.sharingType = NSWindowSharingNone;            /* not in screenshots or screen sharing */
    [w setContentSize:size];
    [w center];
    return w;
}
- (void)userContentController:(WKUserContentController *)c didReceiveScriptMessage:(WKScriptMessage *)m {
    if (![m.body isEqual:@"dd_response_passed"]) return;
    [self say:PASSED];
    trace([@"we say: " stringByAppendingString:PASSED]);
}
- (void)look {
    if (!ours(page.URL)) return;
    [page evaluateJavaScript:TRACE inFrame:nil inContentWorld:WKContentWorld.defaultClientWorld completionHandler:^(id lines, NSError *e) {
        if (![lines isKindOfClass:NSArray.class]) return;
        for (NSString *l in lines) if (![self->traced containsObject:l]) { [self->traced addObject:l]; trace(l); }
    }];
}
- (void)load {
    done = NO;
    [self say:nil];
    [page loadRequest:[NSURLRequest requestWithURL:self.address]];
}
- (void)say:(NSString *)problem {
    where.stringValue = problem ?: page.URL.host ?: PAGE;
    where.textColor = problem ? NSColor.systemRedColor : NSColor.labelColor;
}

/* --- where the pages may go --- */
- (void)webView:(WKWebView *)v decidePolicyForNavigationAction:(WKNavigationAction *)a decisionHandler:(void (^)(WKNavigationActionPolicy))answer {
    NSURL *u = a.request.URL;
    if (!a.targetFrame.isMainFrame) return answer(WKNavigationActionPolicyAllow);       /* a part of a page, or a new window (below) */
    if (v != page) return answer(loads(u) || [u.absoluteString isEqual:@"about:blank"] ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
    if (ours(u)) return answer(WKNavigationActionPolicyAllow);
    answer(WKNavigationActionPolicyCancel);
    trace([@"goes to " stringByAppendingString:u.host ?: @"?"]);
    if ([u.scheme isEqual:@"https"] && [u.host isEqual:[NSURL URLWithString:NEXT].host]) {
        if ([u.query containsString:@"isCanceling=true"]) exit(2);
        [self finish];
    } else if (a.navigationType == WKNavigationTypeLinkActivated && [u.scheme isEqual:@"https"]) {
        [NSWorkspace.sharedWorkspace openURL:u];
    }
}
- (void)webView:(WKWebView *)v decidePolicyForNavigationResponse:(WKNavigationResponse *)r decisionHandler:(void (^)(WKNavigationResponsePolicy))answer {
    NSInteger status = [r.response isKindOfClass:NSHTTPURLResponse.class] ? ((NSHTTPURLResponse *)r.response).statusCode : 200;
    if (v == page && r.isForMainFrame && status >= 400) [self say:[NSString stringWithFormat:@"Ubisoft's page answered with error %ld.", (long)status]];
    answer(r.canShowMIMEType ? WKNavigationResponsePolicyAllow : WKNavigationResponsePolicyCancel);     /* no downloads */
}
- (void)webView:(WKWebView *)v didCommitNavigation:(WKNavigation *)n {
    if (v != page) popups[[NSValue valueWithNonretainedObject:v]].title = v.URL.host ?: @"";
}
- (void)webView:(WKWebView *)v didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e {
    BOOL stopped = ([e.domain isEqual:NSURLErrorDomain] && e.code == NSURLErrorCancelled)
        || ([e.domain isEqual:@"WebKitErrorDomain"] && e.code == 102);      /* 102: we stopped it ourselves, above */
    if (v == page && !stopped) [self say:[@"Ubisoft's page did not open: " stringByAppendingString:e.localizedDescription]];
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)v {
    if (v == page) [self say:@"The page stopped. Click Start Over."];
}

/* --- the windows that the page opens for the other services --- */
- (WKWebView *)webView:(WKWebView *)v createWebViewWithConfiguration:(WKWebViewConfiguration *)c
        forNavigationAction:(WKNavigationAction *)a windowFeatures:(WKWindowFeatures *)f {
    trace([NSString stringWithFormat:@"opens a window at %@%@", a.request.URL.host, a.request.URL.path]);        /* the path names the service */
    WKWebView *new = [self view:c];             /* with C it shares the page's storage, and can talk to it */
    NSWindow *w = [self window:new size:NSMakeSize(MAX(f.width.doubleValue, 520), MAX(f.height.doubleValue, 700))];
    w.title = a.request.URL.host ?: @"";
    popups[[NSValue valueWithNonretainedObject:new]] = w;
#ifdef RSPLUS_TEST
    [w orderFront:nil];
#else
    [w makeKeyAndOrderFront:nil];
#endif
    return new;
}
- (void)webViewDidClose:(WKWebView *)v {
    if (v != page) [popups[[NSValue valueWithNonretainedObject:v]] close];
}
- (void)windowWillClose:(NSNotification *)n {
    if (n.object == win) exit(2);
    for (NSValue *k in popups.allKeys) {
        if (popups[k] != n.object) continue;
        NSWindow *w = popups[k];
        [popups removeObjectForKey:k];
        trace(@"that window closed");
        dispatch_async(dispatch_get_main_queue(), ^{ w.contentView = nil; });       /* not while it is closing */
    }
}

/* --- the end --- */
- (void)finish {
    if (done) return;
    done = YES;
    if (!ours(page.URL)) exit(4);
    [page evaluateJavaScript:READ completionHandler:^(id text, NSError *e) {
        NSDictionary *got = [text isKindOfClass:NSString.class]
            ? [NSJSONSerialization JSONObjectWithData:[text dataUsingEncoding:NSUTF8StringEncoding] options:0 error:nil] : nil;
        NSDictionary *login = [got isKindOfClass:NSDictionary.class] ? got[@"login"] : nil;
        if (![login isKindOfClass:NSDictionary.class] || ![login[@"ticket"] isKindOfClass:NSString.class] || ![login[@"ticket"] length]) exit(4);
        NSMutableDictionary *out = [got mutableCopy];
        out[@"save"] = @(self->saveBox.state == NSControlStateValueOn);
        out[@"auto"] = @(self->autoBox.state == NSControlStateValueOn);
        NSMutableData *line = [[NSJSONSerialization dataWithJSONObject:out options:0 error:nil] mutableCopy];
        [line appendBytes:"\n" length:1];
        const char *p = line.bytes;
        for (size_t left = line.length; left;) {
            ssize_t sent = write(STDOUT_FILENO, p, left);
            if (sent <= 0) exit(1);
            p += sent;
            left -= (size_t)sent;
        }
        exit(0);
    }];
}
- (void)saveToggled {
    autoBox.enabled = (saveBox.state == NSControlStateValueOn);
    if (!autoBox.enabled) autoBox.state = NSControlStateValueOff;
}
- (void)own { exit(write(STDOUT_FILENO, "own\n", 4) == 4 ? 0 : 1); }
- (void)cancel { exit(2); }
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
#ifdef RSPLUS_TEST
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
#else
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
#endif
        App *d = [App new];
        NSApp.delegate = d;
        [NSApp run];
    }
    return 2;       /* Quit ends the process with 0 before this; web.py finds no line then */
}
