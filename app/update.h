/* Updates from the project's releases on GitHub. A release holds the app as a zip and that file's signature
   (build_app.py --release). Without UpdateFrom and UpdateKey in Info.plist there are no updates. */
#import <Foundation/Foundation.h>

/* On the main queue: a newer version and what is new in it, or nil. */
void update_check(void (^then)(NSDictionary *release));
/* Fetches it, checks it, and puts it in this app's place. What this app runs with (its Resources) is copied to `keep` first,
   unless that is nil. On the main queue: how far (0 to 1), and at the end what went wrong, or nil. The caller starts the new app. */
void update_install(NSDictionary *release, NSURL *keep, void (^part)(double), void (^then)(NSString *wrong));
