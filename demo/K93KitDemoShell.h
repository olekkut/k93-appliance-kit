#import <UIKit/UIKit.h>
#import <K93ApplianceKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface K93DemoDashboardViewController : UIViewController

@property (nonatomic, strong, readonly) K93DashboardGridView *gridView;
@property (nonatomic, assign) CGFloat topContentInset;
@property (nonatomic, strong) K93Theme *theme;

- (instancetype)initWithTheme:(nullable K93Theme *)theme;
- (void)applyTheme:(K93Theme *)theme;
- (void)refreshTelemetry;

- (K93MenuSheetController *)buildShowcaseMenuForTheme:(K93Theme *)theme;
- (K93NumberPickerSheetController *)buildShowcasePickerForTheme:(K93Theme *)theme;

@end

@interface K93DemoMarkdownViewController : UIViewController

@property (nonatomic, strong, readonly) K93RichTextView *richTextView;
@property (nonatomic, assign) CGFloat topContentInset;
@property (nonatomic, strong) K93Theme *theme;

- (instancetype)initWithTheme:(nullable K93Theme *)theme;
- (void)applyTheme:(K93Theme *)theme;
+ (NSString *)showcaseMarkdownDocument;

@end

@interface K93DemoGPUTermViewController : UIViewController

@property (nonatomic, strong, readonly) K93GLESTerminalView *terminalView;
@property (nonatomic, strong, readonly) K93GLESFramebufferView *framebufferView;
@property (nonatomic, strong, readonly) K93KeyboardAccessoryBar *accessoryBar;
@property (nonatomic, assign, readonly, getter=isWaterfallMode) BOOL waterfallMode;
@property (nonatomic, assign) CGFloat topContentInset;
@property (nonatomic, strong) K93Theme *theme;

- (instancetype)initWithTheme:(nullable K93Theme *)theme;
- (void)applyTheme:(K93Theme *)theme;
- (void)setWaterfallMode:(BOOL)enabled;
- (void)seedTerminalShowcaseOutput;
- (void)stepWaterfallRow;

@end

/*
 * K93DemoWorkspaceViewController (v2.0.0 Showcase)
 * Hosts K93SplitViewController combining:
 *   - Master pane: Live Bonjour/mDNS LAN Discovery (K93LANDiscovery)
 *   - Detail pane: Declarative K93SettingsFormViewController + K93SecretStore
 */
@interface K93DemoWorkspaceViewController : UIViewController

@property (nonatomic, strong, readonly) K93SplitViewController *splitViewController;
@property (nonatomic, strong, readonly) K93SettingsFormViewController *settingsFormVC;
@property (nonatomic, strong, readonly) K93LANDiscovery *lanDiscovery;
@property (nonatomic, assign) CGFloat topContentInset;
@property (nonatomic, strong) K93Theme *theme;

- (instancetype)initWithTheme:(nullable K93Theme *)theme;
- (void)applyTheme:(K93Theme *)theme;
- (void)seedDemoLANServices;

@end

@interface K93KitDemoShell : K93ApplianceShellViewController

@property (nonatomic, strong, readonly) K93DemoDashboardViewController *dashboardVC;
@property (nonatomic, strong, readonly) K93DemoMarkdownViewController *markdownVC;
@property (nonatomic, strong, readonly) K93DemoGPUTermViewController *gpuTermVC;
@property (nonatomic, strong, readonly) K93DemoWorkspaceViewController *workspaceVC;
@property (nonatomic, strong, readonly) K93TelemetryInspectorViewController *telemetryVC;
@property (nonatomic, strong, readonly) K93DiagnosticsViewController *diagnosticsVC;
@property (nonatomic, strong, readonly, nullable) K93ShortcutHUDView *shortcutHUD;

- (instancetype)initWithTheme:(nullable K93Theme *)theme;
- (void)toggleShortcutHUD;

/* Runs a real VideoToolbox H.264 encode -> decode loopback and returns summary string. */
+ (BOOL)runVideoToolboxLoopbackSummary:(NSString * _Nullable * _Nullable)outSummary;

@end

NS_ASSUME_NONNULL_END
