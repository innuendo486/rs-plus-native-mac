/* Store the saved Ubisoft login in the macOS Keychain, so the next sign-in needs no password.

       rsplus-vault get        prints the saved JSON {email, ticket, auto} to stdout, or nothing
       rsplus-vault set        reads that JSON from stdin and stores it
       rsplus-vault del        removes it

   What is kept is a Ubisoft "remember me" ticket, never the password: it re-mints a session
   (login/web.py, rm_v1) and Ubisoft can revoke it. It lives in the login Keychain as a generic
   password item, so it is encrypted at rest and only this user can read it. The secret is passed
   on stdin / stdout, never on the command line, so it is not visible to other processes. This is
   a command-line tool, not a window; it prints nothing but the stored value and no error detail. */
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <unistd.h>

static NSString *const kService = @"com.rsplus.native.ubisoft";
static NSString *const kAccount = @"default";

static NSMutableDictionary *query(void) {
    return [@{
        (id)kSecClass: (id)kSecClassGenericPassword,
        (id)kSecAttrService: kService,
        (id)kSecAttrAccount: kAccount,
    } mutableCopy];
}

static int get(void) {
    NSMutableDictionary *q = query();
    q[(id)kSecReturnData] = @YES;
    q[(id)kSecMatchLimit] = (id)kSecMatchLimitOne;
    CFTypeRef out = NULL;
    OSStatus s = SecItemCopyMatching((__bridge CFDictionaryRef)q, &out);
    if (s == errSecItemNotFound) return 0;          /* nothing saved: print nothing, succeed */
    if (s != errSecSuccess || !out) return 1;
    NSData *data = (__bridge_transfer NSData *)out;
    fwrite(data.bytes, 1, data.length, stdout);
    return 0;
}

static int set(void) {
    NSMutableData *in = [NSMutableData data];
    char buf[4096];
    ssize_t r;
    while ((r = read(STDIN_FILENO, buf, sizeof buf)) > 0) [in appendBytes:buf length:(NSUInteger)r];
    memset(buf, 0, sizeof buf);
    if (!in.length) return 2;
    SecItemDelete((__bridge CFDictionaryRef)query());           /* replace any existing */
    NSMutableDictionary *add = query();
    add[(id)kSecValueData] = in;
    add[(id)kSecAttrAccessible] = (id)kSecAttrAccessibleWhenUnlocked;
    OSStatus s = SecItemAdd((__bridge CFDictionaryRef)add, NULL);
    return s == errSecSuccess ? 0 : 1;
}

static int del(void) {
    OSStatus s = SecItemDelete((__bridge CFDictionaryRef)query());
    return (s == errSecSuccess || s == errSecItemNotFound) ? 0 : 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2) return 64;
        NSString *cmd = @(argv[1]);
        if ([cmd isEqual:@"get"]) return get();
        if ([cmd isEqual:@"set"]) return set();
        if ([cmd isEqual:@"del"]) return del();
        return 64;
    }
}
