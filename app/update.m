#import <Security/Security.h>
#import "update.h"

static NSString *own(NSString *key) { return [NSBundle.mainBundle objectForInfoDictionaryKey:key]; }
static NSURL *site(void) {                          /* tests have their own */
    return [NSURL URLWithString:own(@"UpdateSite") ?: @"https://api.github.com"];
}
static BOOL newer(NSString *a, NSString *b) { return [a compare:b options:NSNumericSearch] == NSOrderedDescending; }
static NSURL *file(NSDictionary *release, NSString *end) {
    for (NSDictionary *a in release[@"assets"])
        if ([a[@"name"] hasSuffix:end]) return [NSURL URLWithString:a[@"browser_download_url"]];
    return nil;
}

/* Nothing kept from one download to the next: an old signature with a new file would look like a forgery. */
static NSURLSession *session(void) {
    static NSURLSession *s;
    if (!s) s = [NSURLSession sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
    return s;
}

void update_check(void (^then)(NSDictionary *)) {
    NSString *from = own(@"UpdateFrom");
    if (!from.length || !own(@"UpdateKey")) return;
    NSMutableURLRequest *r = [NSMutableURLRequest requestWithURL:[site() URLByAppendingPathComponent:[NSString stringWithFormat:@"repos/%@/releases/latest", from]]
                                                     cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:10];
    [r setValue:@"application/vnd.github+json" forHTTPHeaderField:@"Accept"];
    [[session() dataTaskWithRequest:r completionHandler:^(NSData *d, NSURLResponse *a, NSError *e) {
        NSDictionary *m = e || ((NSHTTPURLResponse *)a).statusCode != 200 ? nil : [NSJSONSerialization JSONObjectWithData:d options:0 error:nil];
        NSString *tag = [m isKindOfClass:NSDictionary.class] ? m[@"tag_name"] : nil;
        NSDictionary *found = nil;
        if ([tag isKindOfClass:NSString.class] && file(m, @".zip") && file(m, @".zip.sig")) {
            NSString *version = [tag hasPrefix:@"v"] ? [tag substringFromIndex:1] : tag;
            if (newer(version, own(@"CFBundleVersion")))
                found = @{ @"version": version, @"notes": [m[@"body"] isKindOfClass:NSString.class] ? m[@"body"] : @"", @"assets": m[@"assets"] };
        }
        dispatch_async(dispatch_get_main_queue(), ^{ then(found); });
    }] resume];
}

static BOOL signed_by_us(NSData *zip, NSData *signature) {
    NSData *key = [[NSData alloc] initWithBase64EncodedString:own(@"UpdateKey") options:0];
    NSDictionary *what = @{ (id)kSecAttrKeyType: (id)kSecAttrKeyTypeECSECPrimeRandom, (id)kSecAttrKeyClass: (id)kSecAttrKeyClassPublic };
    SecKeyRef k = key ? SecKeyCreateWithData((__bridge CFDataRef)key, (__bridge CFDictionaryRef)what, NULL) : NULL;
    if (!k) return NO;
    BOOL ok = signature && SecKeyVerifySignature(k, kSecKeyAlgorithmECDSASignatureMessageX962SHA256, (__bridge CFDataRef)zip, (__bridge CFDataRef)signature, NULL);
    CFRelease(k);
    return ok;
}

/* In the background: what is wrong with it, or nil when it is in place. */
static NSString *put(NSURL *zip, NSData *signature, NSString *version, NSURL *keep) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSURL *here = NSBundle.mainBundle.bundleURL;
    NSError *e = nil;
    if ([here.path containsString:@"/AppTranslocation/"]) return @"Move the app to the Applications folder first, and open it from there.";
    NSData *all = [NSData dataWithContentsOfURL:zip options:NSDataReadingMappedAlways error:nil];
    if (!all || !signed_by_us(all, signature)) return @"The download is not the one that we released, so it was not installed.";
    NSURL *temp = [fm URLForDirectory:NSItemReplacementDirectory inDomain:NSUserDomainMask appropriateForURL:here create:YES error:&e];
    if (!temp) return e.localizedDescription;
    NSString *wrong = nil;
    NSTask *t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:@"/usr/bin/ditto"];
    t.arguments = @[@"-x", @"-k", zip.path, temp.path];
    if ([t launchAndReturnError:&e]) [t waitUntilExit];
    NSURL *app = [temp URLByAppendingPathComponent:[own(@"CFBundleName") stringByAppendingString:@".app"]];
    NSDictionary *info = [NSDictionary dictionaryWithContentsOfURL:[app URLByAppendingPathComponent:@"Contents/Info.plist"]];
    if (e || t.terminationStatus) wrong = @"The new version could not be unpacked. Is the disk full?";
    /* an old release under a new name is signed too */
    else if (![info[@"CFBundleIdentifier"] isEqual:own(@"CFBundleIdentifier")] || ![info[@"CFBundleVersion"] isEqual:version])
        wrong = @"The download is another version than it says, so it was not installed.";
    else if (keep) {
        [fm removeItemAtURL:keep error:nil];
        [fm createDirectoryAtURL:keep.URLByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
        if (![fm copyItemAtURL:[here URLByAppendingPathComponent:@"Contents/Resources"] toURL:keep error:&e]) wrong = e.localizedDescription;
    }
    if (!wrong && ![fm replaceItemAtURL:here withItemAtURL:app backupItemName:nil options:0 resultingItemURL:nil error:&e]) wrong = e.localizedDescription;
    [fm removeItemAtURL:temp error:nil];
    if (wrong && keep) [fm removeItemAtURL:keep error:nil];
    return wrong;
}

void update_install(NSDictionary *release, NSURL *keep, void (^part)(double), void (^then)(NSString *)) {
    void (^end)(NSString *) = ^(NSString *wrong) { dispatch_async(dispatch_get_main_queue(), ^{ then(wrong); }); };
    [[session() dataTaskWithURL:file(release, @".zip.sig") completionHandler:^(NSData *signature, NSURLResponse *a, NSError *e) {
        if (e || ((NSHTTPURLResponse *)a).statusCode != 200) { end(@"The download did not finish. Try again later."); return; }
        __block NSTimer *look = nil;
        NSURLSessionDownloadTask *t = [session() downloadTaskWithURL:file(release, @".zip") completionHandler:^(NSURL *zip, NSURLResponse *b, NSError *f) {
            dispatch_async(dispatch_get_main_queue(), ^{ [look invalidate]; });
            end(f || ((NSHTTPURLResponse *)b).statusCode != 200 ? @"The download did not finish. Try again later." : put(zip, signature, release[@"version"], keep));
        }];
        dispatch_async(dispatch_get_main_queue(), ^{
            look = [NSTimer scheduledTimerWithTimeInterval:0.3 repeats:YES block:^(NSTimer *x) { (void)x; part(t.progress.fractionCompleted); }];
            [t resume];
        });
    }] resume];
}
