#import "K93DiagnosticsViewController.h"
#import "K93DashboardGridView.h"
#import "K93GlassAssetFactory.h"
#import "K93OverlayViewController.h"
#import "runtime/K93MemoryCoordinator.h"
#import "runtime/K93KioskController.h"
#import "net/K93NetClient.h"
#import <math.h>

typedef NS_ENUM(NSInteger, K93DiagSection) {
    K93DiagSectionMemory    = 0,
    K93DiagSectionDevice    = 1,
    K93DiagSectionTLS       = 2,
    K93DiagSectionActions   = 3,
    K93DiagSectionCount     = 4
};

static NSString *k93_formatBytes(uint64_t bytes) {
    if (bytes < 1024u) {
        return [NSString stringWithFormat:@"%llu B", (unsigned long long)bytes];
    }
    if (bytes < 1024u * 1024u) {
        return [NSString stringWithFormat:@"%.1f KB", (double)bytes / 1024.0];
    }
    return [NSString stringWithFormat:@"%.2f MB", (double)bytes / (1024.0 * 1024.0)];
}

static NSString *k93_formatUptime(NSTimeInterval seconds) {
    if (seconds < 0.0) seconds = 0.0;
    long total = (long)seconds;
    long days = total / 86400L;
    long hours = (total % 86400L) / 3600L;
    long mins = (total % 3600L) / 60L;
    long secs = total % 60L;
    if (days > 0) {
        return [NSString stringWithFormat:@"%ldd %ldh %ldm", days, hours, mins];
    }
    if (hours > 0) {
        return [NSString stringWithFormat:@"%ldh %ldm %lds", hours, mins, secs];
    }
    if (mins > 0) {
        return [NSString stringWithFormat:@"%ldm %lds", mins, secs];
    }
    return [NSString stringWithFormat:@"%lds", secs];
}

static NSString *k93_formatBatteryState(UIDeviceBatteryState state) {
    switch (state) {
        case UIDeviceBatteryStateCharging:  return @"Charging";
        case UIDeviceBatteryStateFull:      return @"Full";
        case UIDeviceBatteryStateUnplugged: return @"Unplugged";
        case UIDeviceBatteryStateUnknown:
        default:                            return @"Unknown";
    }
}

static NSString *k93_formatUTCDate(NSDate * _Nullable date) {
    if (!date) return @"Bundled Mozilla Roots";
    static NSDateFormatter *fmt = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        fmt = [[NSDateFormatter alloc] init];
        fmt.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
        fmt.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"];
        fmt.dateFormat = @"yyyy-MM-dd HH:mm 'UTC'";
    });
    @synchronized(fmt) {
        return [fmt stringFromDate:date] ?: @"Updated";
    }
}

@interface K93DiagnosticsViewController () <UITableViewDataSource, UITableViewDelegate>
@property (nonatomic, strong, readwrite) UITableView *tableView;
@property (nonatomic, strong) UIView *headerContainer;
@property (nonatomic, strong) K93ArcGaugeView *rssGaugeView;
@property (nonatomic, strong) K93MetricTileView *peakTileView;
@property (nonatomic, strong) K93MetricTileView *caTileView;

@property (nonatomic, assign) uint64_t currentRSS;
@property (nonatomic, assign) uint64_t peakRSS;
@property (nonatomic, assign) uint64_t rssBudget;
@property (nonatomic, assign) NSUInteger glassCacheBytes;

@property (nonatomic, copy) NSString *deviceModel;
@property (nonatomic, copy) NSString *osVersion;
@property (nonatomic, copy) NSString *wifiIP;
@property (nonatomic, copy) NSString *batterySummary;
@property (nonatomic, copy) NSString *uptimeSummary;

@property (nonatomic, strong, nullable) K93CABundleMetadata *caMetadata;
@property (nonatomic, copy) NSString *tlsStatusText;
@property (nonatomic, assign) BOOL updatingCA;
@property (nonatomic, copy, nullable) NSString *memoryStatusBanner;
@property (nonatomic, copy, nullable) NSString *tlsStatusBanner;
@property (nonatomic, assign) CGFloat lastHeaderWidth;
@end

@implementation K93DiagnosticsViewController

- (instancetype)init {
    return [self initWithTheme:nil];
}

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        self.title = @"Diagnostics";
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _tableView.dataSource = nil;
    _tableView.delegate = nil;
}

- (UIStatusBarStyle)preferredStatusBarStyle {
    return self.theme.statusBarStyle;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.automaticallyAdjustsScrollViewInsets = NO;

    [[K93KioskController sharedController] startBatteryMonitoring];

    self.tableView = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStyleGrouped];
    self.tableView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.tableView.dataSource = self;
    self.tableView.delegate = self;
    [self.view addSubview:self.tableView];

    [self buildHeaderCards];
    if (self.topContentInset > 0.0f) {
        UIEdgeInsets ins = UIEdgeInsetsMake(self.topContentInset, 0.0f, 24.0f, 0.0f);
        self.tableView.contentInset = ins;
        self.tableView.scrollIndicatorInsets = ins;
        self.tableView.contentOffset = CGPointMake(0.0f, -self.topContentInset);
    }

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(handleThemeChanged:) name:K93ThemeDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(handleCABundleChanged:) name:K93NetCABundleDidChangeNotification object:nil];

    [self applyTheme:self.theme];
    [self refreshMetrics];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self refreshMetrics];
}

- (void)setTopContentInset:(CGFloat)topContentInset {
    CGFloat prevInset = _topContentInset;
    _topContentInset = topContentInset;
    if (self.isViewLoaded) {
        UIEdgeInsets ins = UIEdgeInsetsMake(topContentInset, 0.0f, 24.0f, 0.0f);
        BOOL atTop = (self.tableView.contentOffset.y <= -prevInset + 1.0f ||
                      fabs((double)self.tableView.contentOffset.y) < 1.0);
        self.tableView.contentInset = ins;
        self.tableView.scrollIndicatorInsets = ins;
        if (atTop) {
            self.tableView.contentOffset = CGPointMake(0.0f, -topContentInset);
        }
    }
}

- (void)buildHeaderCards {
    self.headerContainer = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 768.0f, 172.0f)];
    self.headerContainer.backgroundColor = [UIColor clearColor];

    self.rssGaugeView = [[K93ArcGaugeView alloc] initWithTitle:@"Mach Live RSS" theme:self.theme];
    self.rssGaugeView.warningThreshold = 0.70;
    self.rssGaugeView.dangerThreshold = 0.88;
    [self.headerContainer addSubview:self.rssGaugeView];

    self.peakTileView = [[K93MetricTileView alloc] initWithTitle:@"Peak RSS"
                                                        iconName:@"memory"
                                                           theme:self.theme];
    [self.headerContainer addSubview:self.peakTileView];

    self.caTileView = [[K93MetricTileView alloc] initWithTitle:@"Trusted Root CAs"
                                                      iconName:@"cert"
                                                         theme:self.theme];
    [self.headerContainer addSubview:self.caTileView];

    self.tableView.tableHeaderView = self.headerContainer;
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.view.bounds));
    if (w < 120.0f) return;

    UIEdgeInsets ins = UIEdgeInsetsMake(self.topContentInset, 0.0f, 24.0f, 0.0f);
    if (!UIEdgeInsetsEqualToEdgeInsets(self.tableView.contentInset, ins)) {
        BOOL wasAtTop = (fabs((double)self.tableView.contentOffset.y) < 1.0 ||
                         self.tableView.contentOffset.y <= -self.tableView.contentInset.top + 1.0f);
        self.tableView.contentInset = ins;
        self.tableView.scrollIndicatorInsets = ins;
        if (wasAtTop && self.topContentInset > 0.0f) {
            self.tableView.contentOffset = CGPointMake(0.0f, -self.topContentInset);
        }
    }

    if (fabs((double)w - (double)self.lastHeaderWidth) > 0.5) {
        self.lastHeaderWidth = w;
        BOOL restoreTop = (self.tableView.contentOffset.y <= -self.topContentInset + 1.0f ||
                           fabs((double)self.tableView.contentOffset.y) < 1.0);
        CGFloat pad = 16.0f;
        CGFloat gap = 12.0f;
        CGFloat cardH = 148.0f;
        self.headerContainer.frame = CGRectMake(0.0f, 0.0f, w, cardH + 20.0f);

        CGFloat availW = MAX(180.0f, w - pad * 2.0f - gap * 2.0f);
        CGFloat colW = floorf((float)(availW / 3.0f));
        self.rssGaugeView.frame = CGRectMake(pad, 8.0f, colW, cardH);
        self.peakTileView.frame = CGRectMake(pad + colW + gap, 8.0f, colW, cardH);
        self.caTileView.frame   = CGRectMake(pad + (colW + gap) * 2.0f, 8.0f, w - pad * 2.0f - (colW + gap) * 2.0f, cardH);
        self.tableView.tableHeaderView = self.headerContainer;
        if (restoreTop && self.topContentInset > 0.0f) {
            self.tableView.contentOffset = CGPointMake(0.0f, -self.topContentInset);
        }
    }
}

- (void)handleThemeChanged:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (void)handleCABundleChanged:(NSNotification *)note {
    (void)note;
    [self refreshMetrics];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    if (!self.isViewLoaded) return;

    self.view.backgroundColor = self.theme.canvasColor;
    self.tableView.backgroundColor = self.theme.canvasColor;
    self.tableView.separatorColor = self.theme.hairlineColor;
    self.tableView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;

    [self.rssGaugeView applyTheme:self.theme];
    [self.peakTileView applyTheme:self.theme];
    [self.caTileView applyTheme:self.theme];
    [self.tableView reloadData];
    [self setNeedsStatusBarAppearanceUpdate];
}

- (void)refreshMetrics {
    K93MemoryCoordinator *mem = [K93MemoryCoordinator sharedCoordinator];
    self.currentRSS = [mem currentRSSBytes];
    self.peakRSS = [mem peakRSSBytes];
    self.rssBudget = (mem.rssBudgetBytes > 0) ? mem.rssBudgetBytes : (30u * 1024u * 1024u);
    self.glassCacheBytes = [K93GlassAssetFactory totalCachedBytes];

    K93KioskController *kiosk = [K93KioskController sharedController];
    self.deviceModel = [K93KioskController deviceModelIdentifier] ?: @"iPad";
    self.osVersion = [K93KioskController osVersionString] ?: @"8.4.1";
    self.wifiIP = [K93KioskController wifiIPv4Address] ?: @"Not connected";

    float pct = kiosk.batteryPercent;
    NSString *bState = k93_formatBatteryState(kiosk.batteryState);
    if (pct >= 0.0f) {
        self.batterySummary = [NSString stringWithFormat:@"%.0f%% (%@)", (double)pct, bState];
    } else {
        self.batterySummary = [NSString stringWithFormat:@"N/A (%@)", bState];
    }
    self.uptimeSummary = [NSString stringWithFormat:@"App %@ | Sys %@",
                          k93_formatUptime([kiosk appUptimeSeconds]),
                          k93_formatUptime([K93KioskController systemUptimeSeconds])];

    self.caMetadata = [K93NetClient currentCABundleMetadata];
    NSString *tlsDesc = [K93NetClient tlsBackendDescription] ?: @"Mbed TLS";
    if ([K93NetClient hasEmbeddedTLS]) {
        NSString *detail = nil;
        BOOL ok = [K93NetClient verifyEmbeddedTLSContext:&detail];
        self.tlsStatusText = ok
            ? [NSString stringWithFormat:@"%@ (Verified)", tlsDesc]
            : [NSString stringWithFormat:@"%@ (%@)", tlsDesc, detail ?: @"Error"];
    } else {
        self.tlsStatusText = [NSString stringWithFormat:@"%@ (Host)", tlsDesc];
    }

    /* Update visual header cards */
    double ratio = (self.rssBudget > 0) ? ((double)self.currentRSS / (double)self.rssBudget) : 0.0;
    self.rssGaugeView.valueText = k93_formatBytes(self.currentRSS);
    self.rssGaugeView.subtitleText = [NSString stringWithFormat:@"Budget: %@", k93_formatBytes(self.rssBudget)];
    [self.rssGaugeView setValue:ratio animated:NO];

    self.peakTileView.valueText = [NSString stringWithFormat:@"%.2f", (double)self.peakRSS / (1024.0 * 1024.0)];
    self.peakTileView.unitText = @"MB";
    BOOL peakOk = (self.peakRSS <= self.rssBudget);
    self.peakTileView.deltaText = peakOk ? @"WITHIN BUDGET" : @"OVER BUDGET";
    self.peakTileView.deltaLevel = peakOk ? K93SemanticLevelSuccess : K93SemanticLevelWarning;

    NSInteger caCount = self.caMetadata ? self.caMetadata.certCount : [K93NetClient loadedRootCACount];
    self.caTileView.valueText = [NSString stringWithFormat:@"%ld", (long)caCount];
    self.caTileView.unitText = @"CAs";
    self.caTileView.deltaText = self.caMetadata.hasUserBundle ? @"USER UPDATED" : @"BUNDLED";
    self.caTileView.deltaLevel = (caCount > 0) ? K93SemanticLevelInfo : K93SemanticLevelDanger;

    if (self.isViewLoaded) {
        [self.tableView reloadData];
    }
}

#pragma mark - Interactive Actions

- (void)triggerMemoryTier:(K93MemoryTier)tier {
    [[K93MemoryCoordinator sharedCoordinator] handleMemoryTier:tier];
    self.memoryStatusBanner = [NSString stringWithFormat:@"Triggered Memory Tier %ld. Live RSS: %@.",
                               (long)tier, k93_formatBytes([[K93MemoryCoordinator sharedCoordinator] currentRSSBytes])];
    [self refreshMetrics];
    [K93ToastView showInView:(self.view.window ?: self.view)
                     message:[NSString stringWithFormat:@"Memory Tier %ld executed", (long)tier]
                    iconName:@"memory"
                       theme:self.theme
                    duration:1.8];
    if (self.onMemoryTierTriggered) {
        self.onMemoryTierTriggered((NSInteger)tier);
    }
}

- (void)updateMozillaCARootsAction {
    if (self.updatingCA) return;
    self.updatingCA = YES;
    self.tlsStatusBanner = @"Downloading and validating Mozilla CA roots...";
    [self.tableView reloadData];

    __weak typeof(self) weakSelf = self;
    [[K93NetClient sharedClient] updateCABundleFromURL:nil
                                            completion:^(BOOL success, NSInteger certCount, NSError * _Nullable error) {
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        strongSelf.updatingCA = NO;
        if (success) {
            strongSelf.tlsStatusBanner = [NSString stringWithFormat:@"Installed %ld verified Mozilla root CAs (active immediately).",
                                          (long)certCount];
            [K93ToastView showInView:(strongSelf.view.window ?: strongSelf.view)
                             message:[NSString stringWithFormat:@"Updated %ld root CAs", (long)certCount]
                            iconName:@"cert"
                               theme:strongSelf.theme
                            duration:2.2];
        } else {
            NSString *msg = error.localizedDescription ?: @"Unable to download or validate CA bundle.";
            strongSelf.tlsStatusBanner = [NSString stringWithFormat:@"CA update failed: %@", msg];
            if (strongSelf.isViewLoaded && strongSelf.view.window != nil) {
                [K93AlertSheetController presentNoticeFrom:strongSelf
                                                     title:@"CA Update Failed"
                                                   message:msg
                                                   okTitle:@"OK"
                                                     theme:strongSelf.theme
                                                completion:nil];
            }
        }
        [strongSelf refreshMetrics];
        if (strongSelf.onCABundleUpdated) {
            strongSelf.onCABundleUpdated(success, certCount);
        }
    }];
}

- (void)confirmResetCABundle {
    __weak typeof(self) weakSelf = self;
    [K93AlertSheetController presentConfirmFrom:self
                                          title:@"Reset to Bundled CAs?"
                                        message:@"Remove user-updated cacert.pem and extra *.pem files and restore the compiled-in Mozilla CA roots?"
                                   confirmTitle:@"Reset to Bundled"
                                    destructive:YES
                                    cancelTitle:@"Cancel"
                                          theme:self.theme
                                      onConfirm:^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        NSError *err = nil;
        if ([K93NetClient resetCABundleToBundledIncludingExtras:YES error:&err]) {
            strongSelf.tlsStatusBanner = @"Restored bundled Mozilla CA roots (active immediately).";
            [K93ToastView showInView:(strongSelf.view.window ?: strongSelf.view)
                             message:@"Restored bundled CA roots"
                            iconName:@"cert"
                               theme:strongSelf.theme
                            duration:1.8];
        } else {
            strongSelf.tlsStatusBanner = err.localizedDescription ?: @"Failed to reset CA bundle.";
        }
        [strongSelf refreshMetrics];
    }];
}

#pragma mark - UITableViewDataSource / Delegate

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tableView {
    (void)tableView;
    return K93DiagSectionCount;
}

- (BOOL)hasAppInfoRow {
    return (self.appDisplayName.length > 0 || self.appVersionString.length > 0);
}

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section {
    (void)tableView;
    switch (section) {
        case K93DiagSectionMemory:  return 7; /* Cur, Peak, Budget, Glass cache, Tier 1, Tier 2, Tier 3 */
        case K93DiagSectionDevice:  return [self hasAppInfoRow] ? 6 : 5; /* [App], Model, OS, Wi-Fi IP, Battery, Uptime */
        case K93DiagSectionTLS:     return 5; /* Backend, CA Source, Updated, Update Action, Reset Action */
        case K93DiagSectionActions: return self.onRunSelfTest ? 2 : 1;
        default:                    return 0;
    }
}

- (NSString *)tableView:(UITableView *)tableView titleForHeaderInSection:(NSInteger)section {
    (void)tableView;
    switch (section) {
        case K93DiagSectionMemory:  return @"Memory & Jetsam Guard";
        case K93DiagSectionDevice:  return @"Device & Kiosk Telemetry";
        case K93DiagSectionTLS:     return @"Immortal TLS & Root CAs";
        case K93DiagSectionActions: return @"Diagnostics Actions";
        default:                    return @"";
    }
}

- (NSString *)tableView:(UITableView *)tableView titleForFooterInSection:(NSInteger)section {
    (void)tableView;
    if (section == K93DiagSectionMemory && self.memoryStatusBanner.length > 0) {
        return self.memoryStatusBanner;
    }
    if (section == K93DiagSectionTLS) {
        if (self.tlsStatusBanner.length > 0) return self.tlsStatusBanner;
        return @"Update Mozilla root CAs over verified TLS without restarting the appliance.";
    }
    return nil;
}

- (void)tableView:(UITableView *)tableView willDisplayHeaderView:(UIView *)view forSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    if ([view isKindOfClass:[UITableViewHeaderFooterView class]]) {
        ((UITableViewHeaderFooterView *)view).textLabel.textColor = self.theme.mutedColor;
    }
}

- (void)tableView:(UITableView *)tableView willDisplayFooterView:(UIView *)view forSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    if ([view isKindOfClass:[UITableViewHeaderFooterView class]]) {
        ((UITableViewHeaderFooterView *)view).textLabel.textColor = self.theme.mutedColor;
    }
}

- (UITableViewCell *)kvCellForTableView:(UITableView *)tableView
                                  title:(NSString *)title
                                 detail:(NSString *)detail
                               iconName:(nullable NSString *)iconName {
    UITableViewCell *cell = [tableView dequeueReusableCellWithIdentifier:@"K93DiagKVCell"];
    if (!cell) {
        cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:@"K93DiagKVCell"];
    }
    cell.backgroundColor = self.theme.elevatedColor;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    cell.textLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:14.5f] ?: [UIFont systemFontOfSize:14.5f];
    cell.textLabel.textColor = self.theme.inkColor;
    cell.textLabel.text = title;
    cell.detailTextLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
    cell.detailTextLabel.textColor = self.theme.mutedColor;
    cell.detailTextLabel.text = detail ?: @"-";
    cell.imageView.image = iconName.length > 0
        ? [K93GlassAssetFactory vectorIconNamed:iconName size:16.0f color:self.theme.mutedColor]
        : nil;
    return cell;
}

- (UITableViewCell *)actionCellForTableView:(UITableView *)tableView
                                      title:(NSString *)title
                                      color:(UIColor *)color
                                   iconName:(nullable NSString *)iconName {
    UITableViewCell *cell = [tableView dequeueReusableCellWithIdentifier:@"K93DiagActCell"];
    if (!cell) {
        cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"K93DiagActCell"];
        cell.selectedBackgroundView = [[UIView alloc] initWithFrame:CGRectZero];
    }
    cell.backgroundColor = self.theme.elevatedColor;
    cell.selectedBackgroundView.backgroundColor = self.theme.activePillFillColor;
    cell.selectionStyle = UITableViewCellSelectionStyleDefault;
    cell.textLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    cell.textLabel.textColor = color;
    cell.textLabel.text = title;
    cell.imageView.image = iconName.length > 0
        ? [K93GlassAssetFactory vectorIconNamed:iconName size:16.0f color:color]
        : nil;
    return cell;
}

- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)indexPath {
    if (indexPath.section == K93DiagSectionMemory) {
        switch (indexPath.row) {
            case 0: return [self kvCellForTableView:tableView title:@"Current Mach RSS" detail:k93_formatBytes(self.currentRSS) iconName:@"memory"];
            case 1: return [self kvCellForTableView:tableView title:@"Peak Mach RSS" detail:k93_formatBytes(self.peakRSS) iconName:@"diagnostics"];
            case 2: return [self kvCellForTableView:tableView title:@"Soft RSS Budget" detail:k93_formatBytes(self.rssBudget) iconName:@"sliders"];
            case 3: return [self kvCellForTableView:tableView title:@"Specular Glass Cache" detail:k93_formatBytes((uint64_t)self.glassCacheBytes) iconName:@"theme"];
            case 4: return [self actionCellForTableView:tableView title:@"Trigger Memory Tier 1 (Trim)" color:self.theme.accentColor iconName:@"refresh"];
            case 5: return [self actionCellForTableView:tableView title:@"Trigger Memory Tier 2 (Clear Caches)" color:self.theme.warningColor iconName:@"warning"];
            default: return [self actionCellForTableView:tableView title:@"Trigger Memory Tier 3 (Aggressive Purge)" color:self.theme.dangerColor iconName:@"trash"];
        }
    }

    if (indexPath.section == K93DiagSectionDevice) {
        NSInteger row = indexPath.row;
        if ([self hasAppInfoRow]) {
            if (row == 0) {
                NSString *appDesc = (self.appDisplayName.length > 0 && self.appVersionString.length > 0)
                    ? [NSString stringWithFormat:@"%@ %@", self.appDisplayName, self.appVersionString]
                    : (self.appDisplayName.length > 0 ? self.appDisplayName : self.appVersionString);
                return [self kvCellForTableView:tableView title:@"Application" detail:appDesc iconName:@"modules"];
            }
            row -= 1;
        }
        switch (row) {
            case 0: return [self kvCellForTableView:tableView title:@"Device Model" detail:self.deviceModel iconName:@"cpu"];
            case 1: return [self kvCellForTableView:tableView title:@"Operating System" detail:self.osVersion iconName:@"info"];
            case 2: return [self kvCellForTableView:tableView title:@"Wi-Fi LAN IPv4" detail:self.wifiIP iconName:@"wifi"];
            case 3: return [self kvCellForTableView:tableView title:@"Battery & Charge" detail:self.batterySummary iconName:@"battery"];
            default: return [self kvCellForTableView:tableView title:@"Uptime" detail:self.uptimeSummary iconName:@"clock"];
        }
    }

    if (indexPath.section == K93DiagSectionTLS) {
        if (indexPath.row == 0) {
            return [self kvCellForTableView:tableView title:@"TLS Backend" detail:self.tlsStatusText iconName:@"lock"];
        }
        if (indexPath.row == 1) {
            NSString *src = self.caMetadata.sourceDisplayName ?: @"Bundled";
            NSInteger cnt = self.caMetadata ? self.caMetadata.certCount : [K93NetClient loadedRootCACount];
            NSString *val = [NSString stringWithFormat:@"%@ (%ld CAs)", src, (long)cnt];
            return [self kvCellForTableView:tableView title:@"CA Bundle Source" detail:val iconName:@"cert"];
        }
        if (indexPath.row == 2) {
            return [self kvCellForTableView:tableView title:@"Last Updated" detail:k93_formatUTCDate(self.caMetadata.lastUpdatedDate) iconName:@"sync"];
        }
        if (indexPath.row == 3) {
            NSString *lbl = self.updatingCA ? @"Updating Mozilla CA Roots..." : @"Update Mozilla CA Roots";
            UIColor *col = self.updatingCA ? self.theme.mutedColor : self.theme.accentColor;
            UITableViewCell *cell = [self actionCellForTableView:tableView title:lbl color:col iconName:@"sync"];
            cell.selectionStyle = self.updatingCA ? UITableViewCellSelectionStyleNone : UITableViewCellSelectionStyleDefault;
            return cell;
        }
        BOOL canReset = (self.caMetadata.hasUserBundle || self.caMetadata.extraCertCount > 0) && !self.updatingCA;
        UITableViewCell *cell = [self actionCellForTableView:tableView
                                                       title:@"Reset to Bundled CAs"
                                                       color:(canReset ? self.theme.dangerColor : self.theme.mutedColor)
                                                    iconName:@"trash"];
        cell.selectionStyle = canReset ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
        return cell;
    }

    if (indexPath.row == 0) {
        return [self actionCellForTableView:tableView title:@"Refresh Live Telemetry" color:self.theme.accentColor iconName:@"refresh"];
    }
    return [self actionCellForTableView:tableView title:@"Run Appliance Self-Test" color:self.theme.successColor iconName:@"check"];
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath {
    [tableView deselectRowAtIndexPath:indexPath animated:YES];

    if (indexPath.section == K93DiagSectionMemory) {
        if (indexPath.row == 4) [self triggerMemoryTier:K93MemoryTier1];
        else if (indexPath.row == 5) [self triggerMemoryTier:K93MemoryTier2];
        else if (indexPath.row == 6) [self triggerMemoryTier:K93MemoryTier3];
        return;
    }

    if (indexPath.section == K93DiagSectionTLS) {
        if (indexPath.row == 3 && !self.updatingCA) {
            [self updateMozillaCARootsAction];
        } else if (indexPath.row == 4) {
            BOOL canReset = (self.caMetadata.hasUserBundle || self.caMetadata.extraCertCount > 0) && !self.updatingCA;
            if (canReset) {
                [self confirmResetCABundle];
            }
        }
        return;
    }

    if (indexPath.section == K93DiagSectionActions) {
        if (indexPath.row == 0) {
            [self refreshMetrics];
            [K93ToastView showInView:(self.view.window ?: self.view)
                             message:@"Telemetry refreshed"
                            iconName:@"refresh"
                               theme:self.theme
                            duration:1.4];
        } else if (indexPath.row == 1 && self.onRunSelfTest) {
            self.onRunSelfTest(self);
        }
    }
}

@end
