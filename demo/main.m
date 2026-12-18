#import <UIKit/UIKit.h>
#import <K93ApplianceKit.h>
#import <stdlib.h>
#import <string.h>

#import "K93KitDemoAppDelegate.h"
#import "K93KitSelfTest.h"

int main(int argc, char *argv[]) {
    @autoreleasepool {
        BOOL selfTestMode = NO;
        NSString *previewDir = nil;

        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--self-test") == 0) {
                selfTestMode = YES;
            } else if (strcmp(argv[i], "--render-previews") == 0 && i + 1 < argc) {
                previewDir = [NSString stringWithUTF8String:argv[++i]];
            } else if (strncmp(argv[i], "--render-previews=", 18) == 0) {
                previewDir = [NSString stringWithUTF8String:(argv[i] + 18)];
            }
        }

        if (selfTestMode || previewDir.length > 0) {
            K93TelemetryRecorder *telemetry =
                [K93TelemetryRecorder configureSharedRecorderWithAppName:@"K93KitDemo"
                                                              appVersion:@K93_APPLIANCE_KIT_VERSION_STRING
                                                           baseDirectory:nil];
            [telemetry startSessionWithMetadata:@{
                @"mode": @"cli",
                @"sdk": @K93_APPLIANCE_KIT_VERSION_STRING,
                @"self_test": @(selfTestMode),
                @"render_previews": @(previewDir.length > 0)
            }];
            [[K93NetClient sharedClient] attachTelemetryRecorder:telemetry];

            int rc = 0;
            if (selfTestMode) {
                rc = [K93KitSelfTest runSelfTest];
            }
            int prc = 0;
            if (previewDir.length > 0) {
                prc = [K93KitSelfTest renderPreviewsToDirectory:previewDir window:nil];
            }
            [telemetry endSessionWithReason:@"cli_exit" metadata:@{
                @"self_test_rc": @(rc),
                @"preview_rc": @(prc)
            }];
            return (rc == 0 && prc == 0) ? 0 : 1;
        }

        return UIApplicationMain(argc, argv, nil, NSStringFromClass([K93KitDemoAppDelegate class]));
    }
}
