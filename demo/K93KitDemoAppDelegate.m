#import "K93KitDemoAppDelegate.h"
#import "K93KitDemoShell.h"
#import <K93ApplianceKit.h>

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

    /* Initialize v2.0.0 Postmortem Telemetry Flight Recorder */
    K93TelemetryRecorder *telemetry =
        [K93TelemetryRecorder configureSharedRecorderWithAppName:@"K93KitDemo"
                                                      appVersion:@K93_APPLIANCE_KIT_VERSION_STRING
                                                   baseDirectory:nil];
    [telemetry installCrashAndExceptionHandlers];
    [telemetry startObservingMemoryAndLifecycle];
    [telemetry startSessionWithMetadata:@{
        @"sdk": @K93_APPLIANCE_KIT_VERSION_STRING,
        @"device": [K93KioskController deviceModelIdentifier] ?: @"unknown",
        @"os": [K93KioskController osVersionString] ?: @"unknown"
    }];
    [[K93NetClient sharedClient] attachTelemetryRecorder:telemetry];

    K93Theme *theme = [K93Theme currentTheme];
    [K93GlassAssetFactory prebakeAssetsForTheme:theme];

    self.window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    self.window.backgroundColor = theme.canvasColor;
    self.window.tintColor = theme.accentColor;

    self.demoShell = [[K93KitDemoShell alloc] initWithTheme:theme];
    self.window.rootViewController = self.demoShell;
    [self.window makeKeyAndVisible];

    return YES;
}

- (void)applicationDidEnterBackground:(UIApplication *)application {
    (void)application;
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    if (!mc.isObserving) {
        [mc notifyDidEnterBackground];
    }
    [[K93TelemetryRecorder sharedRecorder] flush];
}

- (void)applicationWillTerminate:(UIApplication *)application {
    (void)application;
    [[K93TelemetryRecorder sharedRecorder] endSessionWithReason:@"application_will_terminate" metadata:nil];
}

- (void)applicationDidReceiveMemoryWarning:(UIApplication *)application {
    (void)application;
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    if (!mc.isObserving) {
        [mc handleDidReceiveMemoryWarning];
    }
}

@end
