#import "K93KitDemoShell.h"
#import "K93KitSelfTest.h"

#import <CoreVideo/CoreVideo.h>
#import <math.h>
#import <stdlib.h>
#import <string.h>

/* Weak NSTimer proxy prevents NSTimer -> ViewController strong retain cycles. */
@interface K93DemoTimerProxy : NSObject
@property (nonatomic, weak) id target;
@property (nonatomic, assign) SEL selector;
- (void)onFire:(NSTimer *)timer;
@end

@implementation K93DemoTimerProxy
- (void)onFire:(NSTimer *)timer {
    id strongTarget = self.target;
    if (strongTarget && [strongTarget respondsToSelector:self.selector]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Warc-performSelector-leaks"
        [strongTarget performSelector:self.selector];
#pragma clang diagnostic pop
    } else {
        [timer invalidate];
    }
}
@end

static uint32_t k93_demo_uicolor_to_rgba(UIColor *color) {
    CGFloat r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    if (![color getRed:&r green:&g blue:&b alpha:&a]) {
        CGFloat w = 0.0f;
        if ([color getWhite:&w alpha:&a]) {
            r = g = b = w;
        }
    }
    uint32_t ri = (uint32_t)lrintf((float)(r * 255.0f)) & 0xFFu;
    uint32_t gi = (uint32_t)lrintf((float)(g * 255.0f)) & 0xFFu;
    uint32_t bi = (uint32_t)lrintf((float)(b * 255.0f)) & 0xFFu;
    uint32_t ai = (uint32_t)lrintf((float)(a * 255.0f)) & 0xFFu;
    return (ri << 24) | (gi << 16) | (bi << 8) | ai;
}

static UIButton *k93_demo_make_pill_button(NSString *title, NSString * _Nullable iconName, K93Theme *theme) {
    UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
    btn.titleLabel.font = [UIFont systemFontOfSize:13.0f];
    btn.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    btn.contentEdgeInsets = UIEdgeInsetsMake(0.0f, 12.0f, 0.0f, 12.0f);
    [btn setTitle:title forState:UIControlStateNormal];
    [btn setTitleColor:theme.primaryOnGlassColor forState:UIControlStateNormal];
    [btn setBackgroundImage:[K93GlassAssetFactory pillImageForTheme:theme] forState:UIControlStateNormal];
    if (iconName.length > 0) {
        UIImage *icon = [K93GlassAssetFactory vectorIconNamed:iconName size:15.0f color:theme.accentOnGlassColor];
        if (icon) {
            [btn setImage:icon forState:UIControlStateNormal];
            btn.imageEdgeInsets = UIEdgeInsetsMake(0.0f, -4.0f, 0.0f, 4.0f);
        }
    }
    return btn;
}

#pragma mark - Tab 1: K93DemoDashboardViewController

@interface K93DemoDashboardViewController ()
@property (nonatomic, strong, readwrite) K93DashboardGridView *gridView;
@property (nonatomic, strong) K93MetricTileView *rssTile;
@property (nonatomic, strong) K93MetricTileView *peakTile;
@property (nonatomic, strong) K93MetricTileView *tlsTile;
@property (nonatomic, strong) K93MetricTileView *batteryTile;
@property (nonatomic, strong) K93SparklineView *throughputSparkline;
@property (nonatomic, strong) K93ArcGaugeView *ramGauge;
@property (nonatomic, strong) K93ArcGaugeView *gpuGauge;
@property (nonatomic, strong) UIView *controlsTile;
@property (nonatomic, strong) UIImageView *controlsBgView;
@property (nonatomic, strong) UILabel *controlsTitleLabel;
@property (nonatomic, strong) K93StatusBadgeView *badgeOS;
@property (nonatomic, strong) K93StatusBadgeView *badgeTLS;
@property (nonatomic, strong) K93StatusBadgeView *badgeGPU;
@property (nonatomic, strong) UIButton *alertButton;
@property (nonatomic, strong) UIButton *menuButton;
@property (nonatomic, strong) UIButton *pickerButton;
@property (nonatomic, strong) UIButton *inputButton;
@property (nonatomic, strong) UIButton *toastButton;
@property (nonatomic, strong) UIButton *themeButton;
@property (nonatomic, strong, nullable) NSTimer *telemetryTimer;
@property (nonatomic, assign) NSInteger sampleTick;
@property (nonatomic, assign) NSInteger selectedIntervalSec;
@end

@implementation K93DemoDashboardViewController

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _topContentInset = 76.0f;
        _selectedIntervalSec = 15;
    }
    return self;
}

- (void)setTopContentInset:(CGFloat)topContentInset {
    if (fabs((double)(_topContentInset - topContentInset)) < 0.5) return;
    _topContentInset = topContentInset;
    if (self.isViewLoaded) {
        [self.view setNeedsLayout];
    }
}

- (UIEdgeInsets)computedGridInsetsForSize:(CGSize)size {
    BOOL isPortrait = (size.height > size.width + 20.0f);
    CGFloat top = (self.topContentInset > 0.0f)
        ? (self.topContentInset + (isPortrait ? 4.0f : 8.0f))
        : 16.0f;
    return UIEdgeInsetsMake(top, 16.0f, 16.0f, 16.0f);
}

- (void)dealloc {
    [_telemetryTimer invalidate];
    _telemetryTimer = nil;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = self.theme.canvasColor;

    self.gridView = [[K93DashboardGridView alloc] initWithFrame:self.view.bounds theme:self.theme];
    self.gridView.columns = 12;
    self.gridView.rows = 8;
    self.gridView.cellGap = 12.0f;
    self.gridView.gridInsets = [self computedGridInsetsForSize:self.view.bounds.size];
    [self.view addSubview:self.gridView];

    /* Row 0..1: Four live KPI tiles */
    self.rssTile = [[K93MetricTileView alloc] initWithTitle:@"Mach RSS" iconName:@"memory" theme:self.theme];
    self.rssTile.unitText = @"MB";
    self.rssTile.deltaText = @"LIVE";
    self.rssTile.deltaLevel = K93SemanticLevelSuccess;

    self.peakTile = [[K93MetricTileView alloc] initWithTitle:@"Peak RSS" iconName:@"cpu" theme:self.theme];
    self.peakTile.unitText = @"MB";
    self.peakTile.deltaText = @"< 25 MB";
    self.peakTile.deltaLevel = K93SemanticLevelInfo;

    self.tlsTile = [[K93MetricTileView alloc] initWithTitle:@"TLS Roots" iconName:@"cert" theme:self.theme];
    self.tlsTile.unitText = @"CAs";
    self.tlsTile.deltaText = @"TLS 1.3";
    self.tlsTile.deltaLevel = K93SemanticLevelSuccess;

    self.batteryTile = [[K93MetricTileView alloc] initWithTitle:@"Power" iconName:@"battery" theme:self.theme];
    self.batteryTile.unitText = @"%";
    self.batteryTile.deltaText = @"24/7 OK";
    self.batteryTile.deltaLevel = K93SemanticLevelSuccess;

    /* Row 2..4: Sparkline + two radial arc gauges */
    self.throughputSparkline = [[K93SparklineView alloc] initWithTitle:@"Wi-Fi Link Throughput"
                                                              capacity:120
                                                                 theme:self.theme];
    self.throughputSparkline.unitText = @"Mbps";
    self.throughputSparkline.autoScale = NO;
    self.throughputSparkline.minValue = 0.0;
    self.throughputSparkline.maxValue = 45.0;
    for (int i = 0; i < 40; i++) {
        double v = 14.0 + 7.5 * sin((double)i * 0.25) + 3.0 * cos((double)i * 0.6);
        [self.throughputSparkline appendSample:v];
    }
    self.throughputSparkline.valueText = @"18.4";

    self.ramGauge = [[K93ArcGaugeView alloc] initWithTitle:@"RAM Budget" theme:self.theme];
    self.ramGauge.warningThreshold = 0.70;
    self.ramGauge.dangerThreshold = 0.85;
    self.ramGauge.subtitleText = @"of 25 MB";

    self.gpuGauge = [[K93ArcGaugeView alloc] initWithTitle:@"SGX543 GPU" theme:self.theme];
    self.gpuGauge.warningThreshold = 0.75;
    self.gpuGauge.dangerThreshold = 0.90;
    self.gpuGauge.value = 0.34;
    self.gpuGauge.valueText = @"34%";
    self.gpuGauge.subtitleText = @"60 FPS 1x";

    /* Row 5..7: Interactive Modals, Badges & Theme Switcher Card (zero-FBO 9-slice) */
    self.controlsTile = [[UIView alloc] initWithFrame:CGRectZero];
    self.controlsTile.opaque = NO;

    self.controlsBgView = [[UIImageView alloc] initWithImage:[K93GlassAssetFactory cardImageForTheme:self.theme]];
    [self.controlsTile addSubview:self.controlsBgView];

    self.controlsTitleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.controlsTitleLabel.font = [UIFont boldSystemFontOfSize:14.0f];
    self.controlsTitleLabel.text = @"Zero-FBO Modals, Overlays & IPS Theme Switcher";
    self.controlsTitleLabel.textColor = self.theme.primaryOnGlassColor;
    [self.controlsTile addSubview:self.controlsTitleLabel];

    self.badgeOS = [[K93StatusBadgeView alloc] initWithText:@"iOS 8.4.1 armv7"
                                                      level:K93SemanticLevelInfo
                                                      theme:self.theme];
    self.badgeTLS = [[K93StatusBadgeView alloc] initWithText:@"Mbed TLS 3.6.8"
                                                       level:K93SemanticLevelSuccess
                                                       theme:self.theme];
    self.badgeGPU = [[K93StatusBadgeView alloc] initWithText:@"1024x768 1x"
                                                       level:K93SemanticLevelNeutral
                                                       theme:self.theme];
    [self.controlsTile addSubview:self.badgeOS];
    [self.controlsTile addSubview:self.badgeTLS];
    [self.controlsTile addSubview:self.badgeGPU];

    self.alertButton  = k93_demo_make_pill_button(@"Alert", @"info", self.theme);
    self.menuButton   = k93_demo_make_pill_button(@"Menu", @"list", self.theme);
    self.pickerButton = k93_demo_make_pill_button(@"Picker", @"sliders", self.theme);
    self.inputButton  = k93_demo_make_pill_button(@"Input", @"keyboard", self.theme);
    self.toastButton  = k93_demo_make_pill_button(@"Toast", @"spark", self.theme);
    self.themeButton  = k93_demo_make_pill_button(self.theme.shortDisplayName ?: @"Theme", @"theme", self.theme);

    [self.alertButton addTarget:self action:@selector(handleAlertTap) forControlEvents:UIControlEventTouchUpInside];
    [self.menuButton addTarget:self action:@selector(handleMenuTap:) forControlEvents:UIControlEventTouchUpInside];
    [self.pickerButton addTarget:self action:@selector(handlePickerTap) forControlEvents:UIControlEventTouchUpInside];
    [self.inputButton addTarget:self action:@selector(handleInputTap) forControlEvents:UIControlEventTouchUpInside];
    [self.toastButton addTarget:self action:@selector(handleToastTap) forControlEvents:UIControlEventTouchUpInside];
    [self.themeButton addTarget:self action:@selector(handleThemeTap:) forControlEvents:UIControlEventTouchUpInside];

    [self.controlsTile addSubview:self.alertButton];
    [self.controlsTile addSubview:self.menuButton];
    [self.controlsTile addSubview:self.pickerButton];
    [self.controlsTile addSubview:self.inputButton];
    [self.controlsTile addSubview:self.toastButton];
    [self.controlsTile addSubview:self.themeButton];

    /* Declarative 12x8 landscape / responsive portrait spans */
    [self.gridView addTileView:self.rssTile
                 landscapeSpan:K93GridSpanMake(0, 0, 3, 2)
                  portraitSpan:K93GridSpanMake(0, 0, 6, 2)];
    [self.gridView addTileView:self.peakTile
                 landscapeSpan:K93GridSpanMake(3, 0, 3, 2)
                  portraitSpan:K93GridSpanMake(6, 0, 6, 2)];
    [self.gridView addTileView:self.tlsTile
                 landscapeSpan:K93GridSpanMake(6, 0, 3, 2)
                  portraitSpan:K93GridSpanMake(0, 2, 6, 2)];
    [self.gridView addTileView:self.batteryTile
                 landscapeSpan:K93GridSpanMake(9, 0, 3, 2)
                  portraitSpan:K93GridSpanMake(6, 2, 6, 2)];

    [self.gridView addTileView:self.throughputSparkline
                 landscapeSpan:K93GridSpanMake(0, 2, 6, 3)
                  portraitSpan:K93GridSpanMake(0, 4, 12, 2)];
    [self.gridView addTileView:self.ramGauge
                 landscapeSpan:K93GridSpanMake(6, 2, 3, 3)
                  portraitSpan:K93GridSpanMake(0, 6, 6, 2)];
    [self.gridView addTileView:self.gpuGauge
                 landscapeSpan:K93GridSpanMake(9, 2, 3, 3)
                  portraitSpan:K93GridSpanMake(6, 6, 6, 2)];

    [self.gridView addTileView:self.controlsTile
                 landscapeSpan:K93GridSpanMake(0, 5, 12, 3)
                  portraitSpan:K93GridSpanMake(0, 8, 12, 3)];

    [self refreshTelemetry];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    [self refreshTelemetry];
    if (!self.telemetryTimer) {
        K93DemoTimerProxy *proxy = [[K93DemoTimerProxy alloc] init];
        proxy.target = self;
        proxy.selector = @selector(handleTelemetryTick);
        self.telemetryTimer = [NSTimer scheduledTimerWithTimeInterval:1.5
                                                               target:proxy
                                                             selector:@selector(onFire:)
                                                             userInfo:nil
                                                              repeats:YES];
    }
}

- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    [self.telemetryTimer invalidate];
    self.telemetryTimer = nil;
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    self.gridView.gridInsets = [self computedGridInsetsForSize:self.view.bounds.size];
    self.gridView.frame = self.view.bounds;
    [self.gridView setNeedsLayout];
    [self.gridView layoutIfNeeded];
    [self layoutControlsTile];
}

- (void)layoutControlsTile {
    CGRect b = self.controlsTile.bounds;
    if (CGRectGetWidth(b) < 20.0f || CGRectGetHeight(b) < 20.0f) return;

    self.controlsBgView.frame = b;
    CGFloat pad = 16.0f;
    CGFloat w = CGRectGetWidth(b) - pad * 2.0f;

    self.controlsTitleLabel.frame = CGRectMake(pad, 14.0f, floorf((float)w), 22.0f);

    /* Status badges row */
    NSArray<K93StatusBadgeView *> *badges = @[self.badgeOS, self.badgeTLS, self.badgeGPU];
    CGFloat bx = pad;
    CGFloat by = 44.0f;
    for (K93StatusBadgeView *badge in badges) {
        CGSize sz = [badge sizeThatFits:CGSizeMake(220.0f, 26.0f)];
        CGFloat bw = ceilf((float)MAX(sz.width, 96.0f));
        badge.frame = CGRectMake(floorf((float)bx), by, bw, 26.0f);
        bx += bw + 10.0f;
    }

    /* Interactive modal trigger pills */
    NSArray<UIButton *> *buttons = @[
        self.alertButton, self.menuButton, self.pickerButton,
        self.inputButton, self.toastButton, self.themeButton
    ];
    CGFloat gap = 10.0f;
    NSInteger cols = (w >= 660.0f) ? 6 : 3;
    CGFloat btnW = floorf((float)((w - gap * (cols - 1)) / cols));
    CGFloat btnH = 40.0f;
    CGFloat startY = (cols == 6) ? floorf((float)(CGRectGetHeight(b) - btnH - 18.0f)) : 82.0f;
    if (startY < 80.0f) startY = 80.0f;

    for (NSUInteger i = 0; i < buttons.count; i++) {
        NSInteger col = (NSInteger)(i % (NSUInteger)cols);
        NSInteger row = (NSInteger)(i / (NSUInteger)cols);
        CGFloat x = pad + col * (btnW + gap);
        CGFloat y = startY + row * (btnH + 8.0f);
        buttons[i].frame = CGRectMake(floorf((float)x), floorf((float)y), btnW, btnH);
    }
}

- (void)applyTheme:(K93Theme *)theme {
    if (!theme) return;
    self.theme = theme;
    self.view.backgroundColor = theme.canvasColor;
    [self.gridView applyTheme:theme];
    [self.rssTile applyTheme:theme];
    [self.peakTile applyTheme:theme];
    [self.tlsTile applyTheme:theme];
    [self.batteryTile applyTheme:theme];
    [self.throughputSparkline applyTheme:theme];
    [self.ramGauge applyTheme:theme];
    [self.gpuGauge applyTheme:theme];
    [self.badgeOS applyTheme:theme];
    [self.badgeTLS applyTheme:theme];
    [self.badgeGPU applyTheme:theme];

    self.controlsBgView.image = [K93GlassAssetFactory cardImageForTheme:theme];
    self.controlsTitleLabel.textColor = theme.primaryOnGlassColor;

    NSArray<UIButton *> *buttons = @[
        self.alertButton, self.menuButton, self.pickerButton,
        self.inputButton, self.toastButton, self.themeButton
    ];
    NSArray<NSString *> *icons = @[@"info", @"list", @"sliders", @"keyboard", @"spark", @"theme"];
    UIImage *pillImg = [K93GlassAssetFactory pillImageForTheme:theme];
    for (NSUInteger i = 0; i < buttons.count; i++) {
        UIButton *btn = buttons[i];
        [btn setTitleColor:theme.primaryOnGlassColor forState:UIControlStateNormal];
        [btn setBackgroundImage:pillImg forState:UIControlStateNormal];
        UIImage *ic = [K93GlassAssetFactory vectorIconNamed:icons[i] size:15.0f color:theme.accentOnGlassColor];
        [btn setImage:ic forState:UIControlStateNormal];
    }
    [self.themeButton setTitle:(theme.shortDisplayName ?: @"Theme") forState:UIControlStateNormal];
    [self layoutControlsTile];
}

- (void)handleTelemetryTick {
    self.sampleTick++;
    double sample = 15.0 + 8.5 * sin((double)self.sampleTick * 0.35) + 2.5 * cos((double)self.sampleTick * 0.8);
    if (sample < 2.0) sample = 2.0;
    [self.throughputSparkline appendSample:sample];
    self.throughputSparkline.valueText = [NSString stringWithFormat:@"%.1f", sample];
    [self refreshTelemetry];
}

- (void)refreshTelemetry {
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    double rssMB = (double)[mc currentRSSBytes] / (1024.0 * 1024.0);
    double peakMB = (double)[mc peakRSSBytes] / (1024.0 * 1024.0);
    self.rssTile.valueText = [NSString stringWithFormat:@"%.1f", rssMB];
    self.peakTile.valueText = [NSString stringWithFormat:@"%.1f", peakMB];

    NSInteger caCount = [K93NetClient loadedRootCACount];
    if (caCount <= 0) caCount = (NSInteger)k93_mozilla_ca_cert_count;
    self.tlsTile.valueText = [NSString stringWithFormat:@"%ld", (long)caCount];

    K93KioskController *kiosk = [K93KioskController sharedController];
    float bat = kiosk.batteryPercent;
    if (bat < 0.0f) {
        self.batteryTile.valueText = @"AC";
        self.batteryTile.unitText = @"";
        self.batteryTile.deltaText = @"KIOSK";
    } else {
        self.batteryTile.valueText = [NSString stringWithFormat:@"%.0f", bat];
        self.batteryTile.unitText = @"%";
        self.batteryTile.deltaText = (bat >= 30.0f && bat <= 80.0f) ? @"30-80%" : @"CHECK";
    }

    double budgetFrac = rssMB / 25.0;
    if (budgetFrac > 1.0) budgetFrac = 1.0;
    if (budgetFrac < 0.05) budgetFrac = 0.05;
    self.ramGauge.value = budgetFrac;
    self.ramGauge.valueText = [NSString stringWithFormat:@"%.1f MB", rssMB];
}

- (K93MenuSheetController *)buildShowcaseMenuForTheme:(K93Theme *)theme {
    K93MenuSheetController *menu = [[K93MenuSheetController alloc] initWithTitle:@"Appliance Controls"
                                                                         message:@"Zero-FBO specular menu with vector icons"
                                                                           theme:theme];
    __weak typeof(self) weakSelf = self;
    [menu addAction:[K93MenuAction actionWithTitle:@"Refresh Telemetry"
                                          subtitle:@"Sample Mach RSS & Wi-Fi stats"
                                        detailText:nil
                                          iconName:@"refresh"
                                             style:K93MenuActionStyleDefault
                                           checked:NO
                                           handler:^{
        [weakSelf refreshTelemetry];
        if (weakSelf.view) {
            [K93ToastView showInView:weakSelf.view message:@"Telemetry refreshed" iconName:@"check" theme:weakSelf.theme duration:1.8];
        }
    }]];
    [menu addAction:[K93MenuAction actionWithTitle:@"Memory Tier 1 Trim"
                                          subtitle:@"Drop NSURLCache & SQLite scratch"
                                        detailText:@"T1"
                                          iconName:@"memory"
                                             style:K93MenuActionStyleDefault
                                           checked:NO
                                           handler:^{
        [[K93MemoryCoordinator sharedCoordinator] handleMemoryTier:K93MemoryTier1];
        [weakSelf refreshTelemetry];
    }]];
    [menu addAction:[K93MenuAction actionWithTitle:@"Keep Screen Awake"
                                          subtitle:@"24/7 kiosk idle timer guard"
                                        detailText:[K93KioskController sharedController].keepScreenAwake ? @"ON" : @"OFF"
                                          iconName:@"battery"
                                             style:K93MenuActionStyleDefault
                                           checked:[K93KioskController sharedController].keepScreenAwake
                                           handler:^{
        K93KioskController *kc = [K93KioskController sharedController];
        kc.keepScreenAwake = !kc.keepScreenAwake;
    }]];
    [menu addAction:[K93MenuAction sectionHeaderWithTitle:@"Display Themes"]];
    for (K93Theme *t in [K93Theme allThemes]) {
        K93ThemeMode targetMode = t.mode;
        [menu addAction:[K93MenuAction actionWithTitle:t.displayName
                                              subtitle:nil
                                            detailText:t.isDark ? @"Dark" : @"Light"
                                              iconName:@"theme"
                                                 style:K93MenuActionStyleDefault
                                               checked:(t.mode == theme.mode)
                                               handler:^{
            [K93Theme setSavedThemeMode:targetMode];
        }]];
    }
    [menu addAction:[K93MenuAction sectionHeaderWithTitle:@"Hardware Probes"]];
    [menu addAction:[K93MenuAction actionWithTitle:@"H.264 VideoToolbox Loopback"
                                          iconName:@"video"
                                             style:K93MenuActionStyleDefault
                                           handler:^{
        NSString *summary = nil;
        BOOL ok = [K93KitDemoShell runVideoToolboxLoopbackSummary:&summary];
        [K93AlertSheetController presentNoticeFrom:weakSelf
                                             title:ok ? @"VideoToolbox PASS" : @"VideoToolbox Info"
                                           message:(summary ?: @"Completed")
                                           okTitle:@"Close"
                                             theme:weakSelf.theme
                                        completion:nil];
    }]];
    [menu addAction:[K93MenuAction cancelActionWithTitle:@"Cancel" handler:nil]];
    return menu;
}

- (K93NumberPickerSheetController *)buildShowcasePickerForTheme:(K93Theme *)theme {
    __weak typeof(self) weakSelf = self;
    K93NumberPickerSheetController *picker =
        [[K93NumberPickerSheetController alloc] initWithTitle:@"Telemetry Poll Interval"
                                                      message:@"Native dark-readable wheel + steppers"
                                                 minimumValue:1
                                                 maximumValue:120
                                                 initialValue:self.selectedIntervalSec
                                                  stepperStep:5
                                                    unitLabel:@"sec"
                                                 confirmTitle:@"Apply"
                                                        theme:theme];
    picker.onConfirm = ^(NSInteger value) {
        weakSelf.selectedIntervalSec = value;
        if (weakSelf.view) {
            NSString *msg = [NSString stringWithFormat:@"Poll interval set to %ld sec", (long)value];
            [K93ToastView showInView:weakSelf.view message:msg iconName:@"check" theme:weakSelf.theme duration:2.0];
        }
    };
    return picker;
}

- (void)handleAlertTap {
    [K93AlertSheetController presentNoticeFrom:self
                                         title:@"K93AlertSheetController"
                                       message:@"Crisp 1x specular glass modal rendered over a sharp unblurred dashboard with 0 KB retained backdrop on dismiss."
                                       okTitle:@"Dismiss"
                                         theme:self.theme
                                    completion:nil];
}

- (void)handleMenuTap:(UIButton *)sender {
    K93MenuSheetController *menu = [self buildShowcaseMenuForTheme:self.theme];
    [menu setAnchorView:sender rect:sender.bounds];
    [menu presentFromViewController:self];
}

- (void)handlePickerTap {
    K93NumberPickerSheetController *picker = [self buildShowcasePickerForTheme:self.theme];
    [picker presentFromViewController:self];
}

- (void)handleInputTap {
    K93PromptFieldConfig *hostField = [K93PromptFieldConfig fieldWithPlaceholder:@"192.168.1.1"
                                                                     initialText:@"127.0.0.1"
                                                                    keyboardType:UIKeyboardTypeURL];
    hostField.label = @"Appliance Host";
    K93PromptFieldConfig *tokenField = [K93PromptFieldConfig secureFieldWithLabel:@"Access Token"
                                                                      placeholder:@"Enter API token"];
    __weak typeof(self) weakSelf = self;
    [K93TextInputSheetController presentTwoFieldPromptFrom:self
                                                     title:@"Connect Endpoint"
                                                   message:@"Themed secure input sheet"
                                                firstField:hostField
                                               secondField:tokenField
                                              confirmTitle:@"Save"
                                                     theme:self.theme
                                                  onSubmit:^(NSString *firstValue, NSString *secondValue) {
        (void)secondValue;
        if (weakSelf.view) {
            NSString *msg = [NSString stringWithFormat:@"Saved endpoint %@", firstValue.length ? firstValue : @"default"];
            [K93ToastView showInView:weakSelf.view message:msg iconName:@"check" theme:weakSelf.theme duration:2.0];
        }
    }];
}

- (void)handleToastTap {
    [K93ToastView showInView:self.view
                     message:@"Specular glass toast -- 60 FPS, zero FBO"
                    iconName:@"spark"
                       theme:self.theme
                    duration:2.2];
}

- (void)handleThemeTap:(UIButton *)sender {
    K93MenuSheetController *menu = [[K93MenuSheetController alloc] initWithTitle:@"Select IPS LCD Theme"
                                                                         message:@"WCAG 2.1 AA/AAA calibrated palettes"
                                                                           theme:self.theme];
    for (K93Theme *t in [K93Theme allThemes]) {
        K93ThemeMode m = t.mode;
        [menu addAction:[K93MenuAction actionWithTitle:t.displayName
                                              subtitle:t.isEInk ? @"Opaque chrome mode" : nil
                                            detailText:t.isDark ? @"Dark" : @"Light"
                                              iconName:@"theme"
                                                 style:K93MenuActionStyleDefault
                                               checked:(t.mode == self.theme.mode)
                                               handler:^{
            [K93Theme setSavedThemeMode:m];
        }]];
    }
    [menu addAction:[K93MenuAction cancelActionWithTitle:@"Cancel" handler:nil]];
    [menu setAnchorView:sender rect:sender.bounds];
    [menu presentFromViewController:self];
}

@end

#pragma mark - Tab 2: K93DemoMarkdownViewController

@interface K93DemoMarkdownViewController ()
@property (nonatomic, strong, readwrite) K93RichTextView *richTextView;
@end

@implementation K93DemoMarkdownViewController

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _topContentInset = 76.0f;
    }
    return self;
}

- (void)setTopContentInset:(CGFloat)topContentInset {
    if (fabs((double)(_topContentInset - topContentInset)) < 0.5) return;
    _topContentInset = topContentInset;
    if (self.isViewLoaded) {
        [self.view setNeedsLayout];
    }
}

+ (NSString *)showcaseMarkdownDocument {
    return
        @"<thinking>\n"
        @"Checking Apple A5 (S5L8942X) memory envelope: 512 MB shared LPDDR2 RAM.\n"
        @"Routing CommonMark + GFM parsing through pure-C99 md4c into CoreText recycled cells.\n"
        @"Zero browser engine allocation keeps peak RSS below 25 MB at locked 60 FPS.\n"
        @"</thinking>\n\n"
        @"# K93ApplianceKit Native CoreText Markdown\n\n"
        @"Built on **md4c** (pure C99) and native *CoreText* inside a recycled table view. "
        @"Inline `code spans`, ~~deprecated stacks~~, and [API links](https://example.org/k93) "
        @"render cleanly on 1024x768 1x IPS LCD displays.\n\n"
        @"> Hardware Rule: Keep steady-state RSS between 18 MB and 40 MB with zero offscreen "
        @"drop-shadow passes and zero live blur layers.\n\n"
        @"## Verified Hardware Budgets\n\n"
        @"| Subsystem | Target Budget | Engine | Status |\n"
        @"| :--- | :---: | :--- | ---: |\n"
        @"| Core + SQLite | 3.0 MB | C99 WAL + yyjson | PASS |\n"
        @"| Immortal TLS | 1.8 MB | Mbed TLS 3.6.8 | PASS |\n"
        @"| GLES2 Terminal | 256 KB VRAM | libvterm + Atlas | PASS |\n"
        @"| VideoToolbox | Zero-Copy | H.264 Baseline 3.1 | PASS |\n\n"
        @"## Checklist\n\n"
        @"- [x] Pure-C99 Core, Net, Markdown, Terminal, H.264 & DSP\n"
        @"- [x] Updatable Mozilla Root CA bundle over TLS 1.3\n"
        @"- [x] 1-tap Copy on horizontally scrollable fenced code blocks\n"
        @"- [ ] Optional sysroot add-ons (libssh 0.12.x, libzstd, PocketPy)\n\n"
        @"## Minimal Appliance Loop (C99)\n\n"
        @"```c\n"
        @"#include \"K93ApplianceKit.h\"\n\n"
        @"int k93_demo_compute_spectrum(const float *pcm, float *out_db) {\n"
        @"    K93DSPFFTPlan *plan = k93_dsp_fft_create(256);\n"
        @"    float re[256], im[256];\n"
        @"    k93_dsp_fft_forward(plan, pcm, NULL, re, im);\n"
        @"    k93_dsp_power_spectrum_db(re, im, 256, out_db, 129, -110.0f);\n"
        @"    k93_dsp_fft_destroy(plan);\n"
        @"    return 0;\n"
        @"}\n"
        @"```\n";
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = self.theme.canvasColor;

    self.richTextView = [[K93RichTextView alloc] initWithFrame:self.view.bounds theme:self.theme];
    self.richTextView.baseFontSize = 15.0f;
    CGFloat mdTop = (self.topContentInset > 0.0f) ? (self.topContentInset + 8.0f) : 16.0f;
    self.richTextView.contentInsets = UIEdgeInsetsMake(mdTop, 20.0f, 24.0f, 20.0f);
    self.richTextView.markdownText = [K93DemoMarkdownViewController showcaseMarkdownDocument];
    [self.richTextView setThinkingBlockExpanded:YES atBlockIndex:0];

    __weak typeof(self) weakSelf = self;
    self.richTextView.onCodeCopied = ^(NSString *code, NSString * _Nullable language) {
        (void)code;
        if (weakSelf.view) {
            NSString *msg = [NSString stringWithFormat:@"Copied %@ code block", language.length ? language : @"fenced"];
            [K93ToastView showInView:weakSelf.view message:msg iconName:@"copy" theme:weakSelf.theme duration:1.8];
        }
    };
    self.richTextView.onLinkTapped = ^(NSURL *url) {
        if (weakSelf.view && url.absoluteString.length > 0) {
            [K93ToastView showInView:weakSelf.view
                             message:[NSString stringWithFormat:@"Link: %@", url.absoluteString]
                            iconName:@"network"
                               theme:weakSelf.theme
                            duration:2.0];
        }
    };
    [self.view addSubview:self.richTextView];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGFloat mdTop = (self.topContentInset > 0.0f) ? (self.topContentInset + 8.0f) : 16.0f;
    self.richTextView.contentInsets = UIEdgeInsetsMake(mdTop, 20.0f, 24.0f, 20.0f);
    self.richTextView.frame = self.view.bounds;
}

- (void)applyTheme:(K93Theme *)theme {
    if (!theme) return;
    self.theme = theme;
    self.view.backgroundColor = theme.canvasColor;
    [self.richTextView applyTheme:theme];
}

@end

#pragma mark - Tab 3: K93DemoGPUTermViewController

@interface K93DemoGPUTermViewController ()
@property (nonatomic, strong, readwrite) K93GLESTerminalView *terminalView;
@property (nonatomic, strong, readwrite) K93GLESFramebufferView *framebufferView;
@property (nonatomic, strong, readwrite) K93KeyboardAccessoryBar *accessoryBar;
@property (nonatomic, assign, readwrite, getter=isWaterfallMode) BOOL waterfallMode;
@property (nonatomic, strong) UIButton *modeToggleButton;
@property (nonatomic, strong) UILabel *gpuStatsLabel;
@property (nonatomic, strong, nullable) NSTimer *waterfallTimer;
@property (nonatomic, assign) K93DSPFFTPlan *fftPlan;
@property (nonatomic, assign) NSInteger waterfallRow;
@property (nonatomic, assign) double sweepPhase;
@property (nonatomic, assign) BOOL waterfallConfigured;
@end

@implementation K93DemoGPUTermViewController

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _topContentInset = 76.0f;
        _fftPlan = k93_dsp_fft_create(256);
    }
    return self;
}

- (void)setTopContentInset:(CGFloat)topContentInset {
    if (fabs((double)(_topContentInset - topContentInset)) < 0.5) return;
    _topContentInset = topContentInset;
    if (self.isViewLoaded) {
        [self.view setNeedsLayout];
    }
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_waterfallTimer invalidate];
    _waterfallTimer = nil;
    if (_fftPlan) {
        k93_dsp_fft_destroy(_fftPlan);
        _fftPlan = NULL;
    }
}

- (void)handleAppDidPause:(NSNotification *)note {
    (void)note;
    [self.waterfallTimer invalidate];
    self.waterfallTimer = nil;
    [self.terminalView pauseRendering];
}

- (void)handleAppDidBecomeActive:(NSNotification *)note {
    (void)note;
    if (self.isViewLoaded && self.view.window != nil) {
        if (self.waterfallMode) {
            [self startWaterfallTimer];
        } else {
            [self.terminalView startRendering];
        }
    }
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = self.theme.canvasColor;

    self.terminalView = [[K93GLESTerminalView alloc] initWithFrame:CGRectZero
                                                              rows:36
                                                              cols:118
                                                   scrollbackLines:500];
    self.terminalView.targetFPS = 60;
    [self applyTerminalPaletteForTheme:self.theme];
    [self seedTerminalShowcaseOutput];
    [self.view addSubview:self.terminalView];

    self.framebufferView = [[K93GLESFramebufferView alloc] initWithFrame:CGRectZero];
    self.framebufferView.hidden = YES;
    [self.view addSubview:self.framebufferView];

    self.accessoryBar = [[K93KeyboardAccessoryBar alloc] initWithPreset:K93KeyboardBarPresetTerminal
                                                                  theme:self.theme];
    __weak typeof(self) weakSelf = self;
    self.accessoryBar.onKeyText = ^(NSString *text, K93KeyModifierFlags mods) {
        if (!weakSelf) return;
        if (mods & K93KeyModifierControl) {
            NSString *echo = [NSString stringWithFormat:@"^%@", text.uppercaseString];
            [weakSelf.terminalView feedUTF8String:echo];
        } else {
            [weakSelf.terminalView feedUTF8String:text];
        }
        [weakSelf.terminalView renderFrameNow];
    };
    self.accessoryBar.onSpecialKey = ^(K93SpecialKey key, K93KeyModifierFlags mods) {
        (void)mods;
        if (!weakSelf) return;
        if (key == K93SpecialKeyEnter) {
            [weakSelf.terminalView feedUTF8String:@"\r\n\x1b[32mk93@ipad2\x1b[0m:\x1b[34m~\x1b[0m$ "];
        } else if (key == K93SpecialKeyEscape) {
            [weakSelf.terminalView feedUTF8String:@"<ESC>"];
        } else if (key == K93SpecialKeyTab) {
            [weakSelf.terminalView feedUTF8String:@"    "];
        } else if (key == K93SpecialKeyDismissKeyboard) {
            [weakSelf.terminalView resignFirstResponder];
        }
        [weakSelf.terminalView renderFrameNow];
    };
    /* Keep accessoryBar strictly as a docked subview (avoid inputAccessoryView reparenting) */
    [self.view addSubview:self.accessoryBar];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(handleAppDidPause:) name:UIApplicationWillResignActiveNotification object:nil];
    [nc addObserver:self selector:@selector(handleAppDidPause:) name:UIApplicationDidEnterBackgroundNotification object:nil];
    [nc addObserver:self selector:@selector(handleAppDidBecomeActive:) name:UIApplicationDidBecomeActiveNotification object:nil];

    self.gpuStatsLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.gpuStatsLabel.font = [UIFont fontWithName:@"Menlo" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
    self.gpuStatsLabel.textColor = self.theme.secondaryOnGlassColor;
    self.gpuStatsLabel.text = @"GLES2 60 FPS | 512x512 GL_ALPHA (256 KB VRAM) | 2 Draw Calls";
    [self.view addSubview:self.gpuStatsLabel];

    self.modeToggleButton = k93_demo_make_pill_button(@"FFT Waterfall", @"radio", self.theme);
    [self.modeToggleButton addTarget:self action:@selector(handleToggleMode) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:self.modeToggleButton];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (!self.waterfallMode) {
        [self.terminalView startRendering];
    } else {
        [self startWaterfallTimer];
    }
}

- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    [self.terminalView pauseRendering];
    [self.waterfallTimer invalidate];
    self.waterfallTimer = nil;
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGRect b = self.view.bounds;
    CGFloat topY = (self.topContentInset > 0.0f) ? (self.topContentInset + 6.0f) : 12.0f;
    CGFloat barH = 34.0f;
    CGFloat keyBarH = 44.0f;
    CGFloat pad = 12.0f;

    CGFloat btnW = 148.0f;
    self.modeToggleButton.frame = CGRectMake(floorf((float)(CGRectGetWidth(b) - pad - btnW)),
                                             floorf((float)topY),
                                             btnW,
                                             barH);
    self.gpuStatsLabel.frame = CGRectMake(pad,
                                          floorf((float)topY),
                                          floorf((float)(CGRectGetWidth(b) - pad * 3.0f - btnW)),
                                          barH);

    CGFloat canvasY = topY + barH + 8.0f;
    CGFloat canvasH = CGRectGetHeight(b) - canvasY - keyBarH;
    if (canvasH < 80.0f) canvasH = 80.0f;
    CGRect canvasFrame = CGRectMake(pad, floorf((float)canvasY), floorf((float)(CGRectGetWidth(b) - pad * 2.0f)), floorf((float)canvasH));
    self.terminalView.frame = canvasFrame;
    self.framebufferView.frame = canvasFrame;
    self.accessoryBar.frame = CGRectMake(0.0f, floorf((float)(CGRectGetHeight(b) - keyBarH)), CGRectGetWidth(b), keyBarH);
}

- (void)applyTerminalPaletteForTheme:(K93Theme *)theme {
    uint32_t fg = theme.isDark ? 0xE8EDF5FFu : 0x16181DFFu;
    uint32_t bg = theme.isDark ? 0x0F1318FFu : 0xF7F5F0FFu;
    uint32_t cur = k93_demo_uicolor_to_rgba(theme.accentColor);
    [self.terminalView applyThemeForegroundRGBA:fg backgroundRGBA:bg cursorRGBA:cur];
}

- (void)applyTheme:(K93Theme *)theme {
    if (!theme) return;
    self.theme = theme;
    self.view.backgroundColor = theme.canvasColor;
    [self applyTerminalPaletteForTheme:theme];
    [self.accessoryBar applyTheme:theme];
    self.gpuStatsLabel.textColor = theme.secondaryOnGlassColor;
    [self.modeToggleButton setTitleColor:theme.primaryOnGlassColor forState:UIControlStateNormal];
    [self.modeToggleButton setBackgroundImage:[K93GlassAssetFactory pillImageForTheme:theme] forState:UIControlStateNormal];
    UIImage *ic = [K93GlassAssetFactory vectorIconNamed:(self.waterfallMode ? @"terminal" : @"radio")
                                                  size:15.0f
                                                 color:theme.accentOnGlassColor];
    [self.modeToggleButton setImage:ic forState:UIControlStateNormal];
}

- (void)seedTerminalShowcaseOutput {
    [self.terminalView resetTerminal:YES];
    NSMutableString *s = [NSMutableString string];
    [s appendString:@"\x1b[1;36m+----------------------------------------------------------------------------------+\r\n"];
    [s appendString:@"| K93ApplianceKit v1.0.0  |  PowerVR SGX543MP2 OpenGL ES 2.0 Terminal (libvterm)   |\r\n"];
    [s appendString:@"+----------------------------------------------------------------------------------+\x1b[0m\r\n\r\n"];
    [s appendString:@"\x1b[32mk93@ipad2\x1b[0m:\x1b[34m~/appliance\x1b[0m$ uname -a && k93-status --brief\r\n"];
    [s appendString:@"Darwin iPad2,4 14.0.0 armv7 Apple A5 1.0GHz NEON | 512 MB LPDDR2 | iOS 8.4.1\r\n"];
    [s appendString:@"\x1b[1;32m[OK]\x1b[0m Mbed TLS 3.6.8 TLS 1.3 + Mozilla CA Roots active\r\n"];
    [s appendString:@"\x1b[1;32m[OK]\x1b[0m Glyph Atlas: 512x512 GL_ALPHA (256 KB VRAM) | Batched 2-pass renderer\r\n"];
    [s appendString:@"\x1b[1;33m[TX]\x1b[0m Dirty-row bitmap tracking + bounded scrollback ring buffer\r\n\r\n"];
    [s appendString:@"ANSI 16-Color Palette: "];
    for (int i = 0; i < 8; i++) {
        [s appendFormat:@"\x1b[4%dm  \x1b[0m", i];
    }
    [s appendString:@"  "];
    for (int i = 0; i < 8; i++) {
        [s appendFormat:@"\x1b[10%dm  \x1b[0m", i];
    }
    [s appendString:@"\r\n256-Color Cube Sweep:  "];
    for (int c = 16; c < 52; c++) {
        [s appendFormat:@"\x1b[48;5;%dm \x1b[0m", c];
    }
    [s appendString:@"\r\n24-Bit Truecolor Bar:  "];
    for (int i = 0; i < 36; i++) {
        int r = (i * 7) & 255;
        int g = (255 - i * 6) & 255;
        int b = (120 + i * 3) & 255;
        [s appendFormat:@"\x1b[48;2;%d;%d;%dm \x1b[0m", r, g, b];
    }
    [s appendString:@"\r\n\r\n\x1b[32mk93@ipad2\x1b[0m:\x1b[34m~/appliance\x1b[0m$ ssh -i id_ed25519 ops@homelab.lan -- 'top -b -n 1'\r\n"];
    [s appendString:@"  PID  USER    RSS    CPU%  COMMAND\r\n"];
    [s appendString:@"  412  kiosk  18.4M   1.8%  K93KitDemo --60fps-gles2\r\n"];
    [s appendString:@"  418  net     2.1M   0.4%  mbedtls-3.6.8-tls13-worker\r\n"];
    [s appendString:@"\x1b[32mk93@ipad2\x1b[0m:\x1b[34m~/appliance\x1b[0m$ "];
    [self.terminalView feedUTF8String:s];
}

- (void)handleToggleMode {
    [self setWaterfallMode:!self.waterfallMode];
}

- (void)setWaterfallMode:(BOOL)enabled {
    self.waterfallMode = enabled;
    self.terminalView.hidden = enabled;
    self.framebufferView.hidden = !enabled;
    if (enabled) {
        [self.terminalView pauseRendering];
        [self.modeToggleButton setTitle:@"Terminal" forState:UIControlStateNormal];
        UIImage *ic = [K93GlassAssetFactory vectorIconNamed:@"terminal" size:15.0f color:self.theme.accentOnGlassColor];
        [self.modeToggleButton setImage:ic forState:UIControlStateNormal];
        self.gpuStatsLabel.text = @"GLES2 Dirty-Rect FFT Waterfall (glTexSubImage2D 128x1 row/tick)";
        if (!self.waterfallConfigured) {
            self.waterfallConfigured = [self.framebufferView configureWithWidth:128
                                                                         height:96
                                                                    pixelFormat:K93GLESPixelFormatRGBA8];
        }
        [self stepWaterfallRow];
        [self startWaterfallTimer];
    } else {
        [self.waterfallTimer invalidate];
        self.waterfallTimer = nil;
        [self.modeToggleButton setTitle:@"FFT Waterfall" forState:UIControlStateNormal];
        UIImage *ic = [K93GlassAssetFactory vectorIconNamed:@"radio" size:15.0f color:self.theme.accentOnGlassColor];
        [self.modeToggleButton setImage:ic forState:UIControlStateNormal];
        self.gpuStatsLabel.text = @"GLES2 60 FPS | 512x512 GL_ALPHA (256 KB VRAM) | 2 Draw Calls";
        [self.terminalView startRendering];
    }
}

- (void)startWaterfallTimer {
    if (self.waterfallTimer) return;
    K93DemoTimerProxy *proxy = [[K93DemoTimerProxy alloc] init];
    proxy.target = self;
    proxy.selector = @selector(stepWaterfallRow);
    self.waterfallTimer = [NSTimer scheduledTimerWithTimeInterval:(1.0 / 20.0)
                                                           target:proxy
                                                         selector:@selector(onFire:)
                                                         userInfo:nil
                                                          repeats:YES];
}

- (void)stepWaterfallRow {
    if (!self.waterfallConfigured || !self.fftPlan) return;
    const size_t N = 256;
    float sig[256], re[256], im[256], db[128];
    self.sweepPhase += 0.12;
    double carrier1 = 18.0 + 10.0 * sin(self.sweepPhase);
    double carrier2 = 72.0 + 14.0 * cos(self.sweepPhase * 0.7);
    const double twoPi = 6.28318530717958647692;
    for (size_t i = 0; i < N; i++) {
        sig[i] = 0.65f * (float)cos(twoPi * carrier1 * (double)i / (double)N)
               + 0.45f * (float)cos(twoPi * carrier2 * (double)i / (double)N);
    }
    k93_dsp_hann_window(sig, N);
    k93_dsp_fft_forward(self.fftPlan, sig, NULL, re, im);
    k93_dsp_power_spectrum_db(re, im, N, db, 128, -90.0f);

    uint8_t rowPixels[128 * 4];
    for (int x = 0; x < 128; x++) {
        float norm = (db[x] + 90.0f) / 90.0f;
        if (norm < 0.0f) norm = 0.0f;
        if (norm > 1.0f) norm = 1.0f;
        uint8_t r = (uint8_t)(norm > 0.55f ? ((norm - 0.55f) / 0.45f) * 255.0f : 16.0f);
        uint8_t g = (uint8_t)(norm * 220.0f);
        uint8_t b = (uint8_t)((1.0f - norm * 0.6f) * 180.0f);
        rowPixels[x * 4 + 0] = r;
        rowPixels[x * 4 + 1] = g;
        rowPixels[x * 4 + 2] = b;
        rowPixels[x * 4 + 3] = 255;
    }
    CGRect dirty = CGRectMake(0.0f, (CGFloat)self.waterfallRow, 128.0f, 1.0f);
    [self.framebufferView updateDirtyRect:dirty pixels:rowPixels stride:(128 * 4)];
    [self.framebufferView renderNow];
    self.waterfallRow = (self.waterfallRow + 1) % 96;
}

@end

#pragma mark - K93KitDemoShell (4-Tab Universal Showcase Shell)

@interface K93KitDemoShell ()
@property (nonatomic, strong, readwrite) K93DemoDashboardViewController *dashboardVC;
@property (nonatomic, strong, readwrite) K93DemoMarkdownViewController *markdownVC;
@property (nonatomic, strong, readwrite) K93DemoGPUTermViewController *gpuTermVC;
@property (nonatomic, strong, readwrite) K93DiagnosticsViewController *diagnosticsVC;
@end

@implementation K93KitDemoShell

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    K93Theme *resolved = theme ?: [K93Theme currentTheme];

    K93DemoDashboardViewController *dash = [[K93DemoDashboardViewController alloc] initWithTheme:resolved];
    K93DemoMarkdownViewController *md = [[K93DemoMarkdownViewController alloc] initWithTheme:resolved];
    K93DemoGPUTermViewController *gpu = [[K93DemoGPUTermViewController alloc] initWithTheme:resolved];
    K93DiagnosticsViewController *diag = [[K93DiagnosticsViewController alloc] initWithTheme:resolved];
    diag.appDisplayName = @"K93KitDemo";
    diag.appVersionString = @K93_APPLIANCE_KIT_VERSION_STRING;
    diag.topContentInset = 76.0f;

    NSArray<K93ShellTabItem *> *items = @[
        [K93ShellTabItem itemWithTitle:@"Dashboard" iconName:@"dashboard" viewController:dash],
        [K93ShellTabItem itemWithTitle:@"Markdown" iconName:@"markdown" viewController:md],
        [K93ShellTabItem itemWithTitle:@"GPU & Term" iconName:@"terminal" viewController:gpu],
        [K93ShellTabItem itemWithTitle:@"Diagnostics" iconName:@"diagnostics" viewController:diag]
    ];

    self = [super initWithItems:items theme:resolved];
    if (self) {
        _dashboardVC = dash;
        _markdownVC = md;
        _gpuTermVC = gpu;
        _diagnosticsVC = diag;
        self.diagnosticsVC.topContentInset = 76.0f;

        self.leftStatusText = @"K93Kit v1.0";
        self.leftStatusIconName = @"spark";
        self.leftStatusAccentBarVisible = YES;

        __weak typeof(self) weakSelf = self;
        K93ShellActionItem *h264Act = [K93ShellActionItem pillActionWithTitle:@"H.264 Test"
                                                                     iconName:@"video"
                                                                      handler:^(UIView *anchorView) {
            (void)anchorView;
            NSString *summary = nil;
            BOOL ok = [K93KitDemoShell runVideoToolboxLoopbackSummary:&summary];
            [K93AlertSheetController presentNoticeFrom:weakSelf
                                                 title:ok ? @"H.264 Loopback PASS" : @"H.264 Loopback Info"
                                               message:(summary ?: @"Completed")
                                               okTitle:@"OK"
                                                 theme:weakSelf.currentTheme
                                            completion:nil];
        }];
        K93ShellActionItem *menuAct = [K93ShellActionItem circleActionWithIconName:@"settings"
                                                                accessibilityLabel:@"Controls"
                                                                           handler:^(UIView *anchorView) {
            K93MenuSheetController *menu = [weakSelf.dashboardVC buildShowcaseMenuForTheme:weakSelf.currentTheme];
            [menu setAnchorView:anchorView rect:anchorView.bounds];
            [menu presentFromViewController:weakSelf];
        }];
        self.rightActionItems = @[h264Act, menuAct];

        diag.onRunSelfTest = ^(K93DiagnosticsViewController *controller) {
            (void)controller;
            [weakSelf showToast:@"Running 80+ silicon self-tests..." iconName:@"cpu"];
            dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
                K93SelfTestSummary summary = [K93KitSelfTest runSelfTestWithSummary];
                dispatch_async(dispatch_get_main_queue(), ^{
                    NSString *msg = [NSString stringWithFormat:@"Passed: %ld | Failed: %ld | Peak RSS: %.2f MB",
                                     (long)summary.passed, (long)summary.failed, summary.peakRSSMB];
                    [K93AlertSheetController presentNoticeFrom:weakSelf
                                                         title:(summary.failed == 0) ? @"Self-Test PASS" : @"Self-Test FAIL"
                                                       message:msg
                                                       okTitle:@"OK"
                                                         theme:weakSelf.currentTheme
                                                    completion:nil];
                    [weakSelf.diagnosticsVC refreshMetrics];
                });
            });
        };
    }
    return self;
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGFloat inset = self.topContentInset;
    self.dashboardVC.topContentInset = inset;
    self.markdownVC.topContentInset = inset;
    self.gpuTermVC.topContentInset = inset;
    self.diagnosticsVC.topContentInset = inset;
}

- (void)applyTheme:(K93Theme *)theme {
    [super applyTheme:theme];
    [self.dashboardVC applyTheme:theme];
    [self.markdownVC applyTheme:theme];
    [self.gpuTermVC applyTheme:theme];
    [self.diagnosticsVC applyTheme:theme];
}

+ (BOOL)runVideoToolboxLoopbackSummary:(NSString * _Nullable * _Nullable)outSummary {
    const int32_t width = 320;
    const int32_t height = 240;

    K93FrameRing ring;
    if (k93_frame_ring_init(&ring, 256u * 1024u, 16u) != 0) {
        if (outSummary) *outSummary = @"Failed to initialize K93FrameRing";
        return NO;
    }

    K93H264EncoderConfig cfg = K93H264EncoderConfigDefault();
    cfg.width = width;
    cfg.height = height;
    cfg.fps = 30;
    cfg.bitrateBps = 800000;
    cfg.keyFrameIntervalSeconds = 1;

    K93H264Encoder *encoder = [[K93H264Encoder alloc] initWithConfig:cfg frameRing:&ring];
    K93H264Decoder *decoder = [[K93H264Decoder alloc] initWithMode:K93H264DecoderModePixelBuffer];

    __block NSInteger decodedCount = 0;
    __block size_t decodedW = 0;
    __block size_t decodedH = 0;
    decoder.onDecodedPixelBuffer = ^(CVPixelBufferRef pb, uint64_t ptsUs) {
        (void)ptsUs;
        if (pb) {
            decodedCount++;
            decodedW = CVPixelBufferGetWidth(pb);
            decodedH = CVPixelBufferGetHeight(pb);
        }
    };

    NSError *err = nil;
    if (![encoder startSessionError:&err]) {
        if (outSummary) *outSummary = [NSString stringWithFormat:@"Encoder start failed: %@", err.localizedDescription ?: @"unknown"];
        k93_frame_ring_free(&ring);
        return NO;
    }

    NSDictionary *pbAttrs = @{
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    CVPixelBufferRef srcPB = NULL;
    CVReturn cvrc = CVPixelBufferCreate(kCFAllocatorDefault,
                                        (size_t)width,
                                        (size_t)height,
                                        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                        (__bridge CFDictionaryRef)pbAttrs,
                                        &srcPB);
    if (cvrc != kCVReturnSuccess || !srcPB) {
        [encoder stopSession];
        k93_frame_ring_free(&ring);
        if (outSummary) *outSummary = @"CVPixelBufferCreate failed";
        return NO;
    }

    CVPixelBufferLockBaseAddress(srcPB, 0);
    uint8_t *yPlane = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(srcPB, 0);
    size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(srcPB, 0);
    uint8_t *uvPlane = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(srcPB, 1);
    size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(srcPB, 1);
    if (yPlane) {
        for (int32_t y = 0; y < height; y++) {
            memset(yPlane + (size_t)y * yStride, (y * 255) / height, (size_t)width);
        }
    }
    if (uvPlane) {
        for (int32_t y = 0; y < height / 2; y++) {
            memset(uvPlane + (size_t)y * uvStride, 128, (size_t)width);
        }
    }
    CVPixelBufferUnlockBaseAddress(srcPB, 0);

    for (int i = 0; i < 3; i++) {
        [encoder encodePixelBuffer:srcPB ptsUs:(uint64_t)i * 33333ull forceKeyframe:(i == 0) error:&err];
    }
    [encoder flushFramesError:&err];
    CVPixelBufferRelease(srcPB);

    NSData *sps = encoder.latestSPS;
    NSData *pps = encoder.latestPPS;
    BOOL configured = NO;
    if (sps.length > 0 && pps.length > 0) {
        configured = [decoder configureWithSPS:sps pps:pps error:&err];
    }

    K93FrameCursor cur;
    [encoder initFrameCursor:&cur startAtLatestKeyframe:NO];
    const size_t frameBufCap = 256u * 1024u;
    uint8_t *frameBuf = (uint8_t *)malloc(frameBufCap);
    K93FrameMeta meta;
    while (configured && frameBuf != NULL &&
           [encoder readFrameWithCursor:&cur into:frameBuf capacity:frameBufCap meta:&meta] == 1) {
        NSData *avcc = [NSData dataWithBytes:frameBuf length:meta.size];
        BOOL isKF = (meta.flags & K93_FRAME_FLAG_KEYFRAME) != 0;
        [decoder decodeAVCCFrame:avcc ptsUs:meta.pts_us isKeyframe:isKF error:&err];
    }
    free(frameBuf);
    [decoder flush];

    uint64_t encCount = encoder.encodedFrameCount;
    [decoder invalidate];
    [encoder stopSession];
    k93_frame_ring_free(&ring);

    BOOL ok = (encCount > 0 && sps.length > 0 && pps.length > 0 && configured && decodedCount > 0 &&
               decodedW == (size_t)width && decodedH == (size_t)height);
    if (outSummary) {
        *outSummary = [NSString stringWithFormat:@"Encoded=%llu SPS=%luB PPS=%luB Decoded=%ld (%lux%lu NV12)",
                       (unsigned long long)encCount,
                       (unsigned long)sps.length,
                       (unsigned long)pps.length,
                       (long)decodedCount,
                       (unsigned long)decodedW,
                       (unsigned long)decodedH];
    }
    return ok;
}

@end
