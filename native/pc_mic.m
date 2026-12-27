/* The microphone permission. Without it CoreAudio runs the input and delivers silence, so say so. */
#import <AVFoundation/AVFoundation.h>
#include <stdio.h>

void pc_mic_permission(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        AVAuthorizationStatus s = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        fprintf(stderr, "[audio] microphone permission: %s\n", s == AVAuthorizationStatusAuthorized ? "granted"
                : s == AVAuthorizationStatusNotDetermined ? "macOS asks now" : "refused: allow it in System Settings > Privacy & Security > Microphone");
        if (s != AVAuthorizationStatusNotDetermined) return;
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL ok) {
            fprintf(stderr, "[audio] microphone permission: %s\n", ok ? "granted" : "refused");
        }];
    });
}
