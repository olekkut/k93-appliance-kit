#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

/*
 * K93DiagnosticsViewController
 * Drop-in universal appliance diagnostics & "Immortal App" TLS CA manager screen:
 *   - Live Mach RSS & Peak RSS gauge + budget indicator
 *   - Memory Tier 1 / 2 / 3 manual stress & cache purge buttons
 *   - Device model, iOS version, Wi-Fi IPv4, battery level/state, and uptime cards
 *   - Mbed TLS 3.6.8 CA Bundle status (Bundled vs User Updated, cert count,
 *     one-tap Update Mozilla CA Roots / Reset to Bundled)
 *   - Optional Self-Test trigger callback
 */
@interface K93DiagnosticsViewController : UIViewController

@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, copy, nullable) NSString *appDisplayName;
@property (nonatomic, copy, nullable) NSString *appVersionString;
@property (nonatomic, assign) CGFloat topContentInset;

@property (nonatomic, copy, nullable) void (^onRunSelfTest)(K93DiagnosticsViewController *controller);
@property (nonatomic, copy, nullable) void (^onMemoryTierTriggered)(NSInteger tier);
@property (nonatomic, copy, nullable) void (^onCABundleUpdated)(BOOL success, NSInteger certCount);

@property (nonatomic, strong, readonly) UITableView *tableView;

- (instancetype)initWithTheme:(nullable K93Theme *)theme;

- (void)refreshMetrics;
- (void)applyTheme:(K93Theme *)theme;

@end

NS_ASSUME_NONNULL_END
