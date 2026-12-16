#import "K93KitDemoAppDelegate.h"
#import "K93KitDemoShell.h"
#import "K93KitSelfTest.h"
#import <K93ApplianceKit.h>
#import <stdlib.h>

static NSString * _Nullable k93_demo_cli_value_for_flag(NSArray<NSString *> *args, NSString *flag) {
    NSString *prefix = [flag stringByAppendingString:@"="];
    for (NSUInteger i = 1; i < args.count; i++) {
        NSString *arg = args[i];
        if ([arg isEqualToString:flag] && i + 1 < args.count) {
            return args[i + 1];
        }
        if ([arg hasPrefix:prefix]) {
            return [arg substringFromIndex:prefix.length];
        }
    }
    return nil;
}

@interface K93KitDemoAppDelegate ()
@property (nonatomic, strong, readwrite, nullable) K93KitDemoShell *demoShell;
@end

@implementation K93KitDemoAppDelegate

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)launchOptions {
    (void)application;
    (void)launchOptions;

    /* Initialize Jetsam defense & kiosk telemetry before UI allocation */
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    mc.rssBudgetBytes = 25u * 1024u * 1024u;
    [mc startObserving];
    [[K93KioskController sharedController] startBatteryMonitoring];

    K93Theme *theme = [K93Theme currentTheme];
    [K93GlassAssetFactory prebakeAssetsForTheme:theme];

    self.window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    self.window.backgroundColor = theme.canvasColor;
    self.window.tintColor = theme.accentColor;

    self.demoShell = [[K93KitDemoShell alloc] initWithTheme:theme];
    self.window.rootViewController = self.demoShell;
    [self.window makeKeyAndVisible];

    NSArray<NSString *> *args = [[NSProcessInfo processInfo] arguments];
    NSString *previewDir = k93_demo_cli_value_for_flag(args, @"--render-previews");
    BOOL alsoSelfTest = [args containsObject:@"--self-test"];
    if (previewDir.length > 0 || alsoSelfTest) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.25 * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
            int rc = 0;
            if (alsoSelfTest) {
                rc = [K93KitSelfTest runSelfTest];
            }
            int prc = 0;
            if (previewDir.length > 0) {
                prc = [K93KitSelfTest renderPreviewsToDirectory:previewDir window:self.window];
            }
            exit((rc == 0 && prc == 0) ? 0 : 1);
        });
    }

    return YES;
}

- (void)applicationDidEnterBackground:(UIApplication *)application {
    (void)application;
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    if (!mc.isObserving) {
        [mc notifyDidEnterBackground];
    }
}

- (void)applicationDidReceiveMemoryWarning:(UIApplication *)application {
    (void)application;
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    if (!mc.isObserving) {
        [mc handleDidReceiveMemoryWarning];
    }
}

@end
