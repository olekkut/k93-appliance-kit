/*
 * K93TelemetryInspectorViewController.m
 * K93ApplianceKit v2.0.0 - iOS 8.4.1-Safe Live Telemetry & Postmortem Inspector
 *
 * Strictly zero UIAlertController, zero UIVisualEffectView, zero UIPickerView,
 * zero iOS 9+ layout anchors/stack views, zero offscreen FBO drop shadows.
 */

#import "ui/K93TelemetryInspectorViewController.h"
#import "ui/K93OverlayViewController.h"
#include <math.h>

/* Safe theme color accessors with graceful fallbacks across Kit & downstream theme classes */
static UIColor *k93_tel_color(K93Theme *theme, SEL primary, SEL fallback, UIColor *defaultColor) {
    if (theme && primary && [theme respondsToSelector:primary]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Warc-performSelector-leaks"
        id val = [theme performSelector:primary];
#pragma clang diagnostic pop
        if ([val isKindOfClass:[UIColor class]]) return (UIColor *)val;
    }
    if (theme && fallback && [theme respondsToSelector:fallback]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Warc-performSelector-leaks"
        id val = [theme performSelector:fallback];
#pragma clang diagnostic pop
        if ([val isKindOfClass:[UIColor class]]) return (UIColor *)val;
    }
    return defaultColor;
}

static NSString *k93_tel_format_bytes(uint64_t bytes) {
    if (bytes < 1024u) {
        return [NSString stringWithFormat:@"%llu B", (unsigned long long)bytes];
    }
    if (bytes < 1024u * 1024u) {
        return [NSString stringWithFormat:@"%.1f KB", (double)bytes / 1024.0];
    }
    return [NSString stringWithFormat:@"%.2f MB", (double)bytes / (1024.0 * 1024.0)];
}

static NSString *k93_tel_format_duration_ms(uint64_t ms) {
    double s = (double)ms / 1000.0;
    if (s < 60.0) return [NSString stringWithFormat:@"%.1fs", s];
    long total = (long)s;
    long mins = total / 60L;
    long remS = total % 60L;
    if (mins < 60L) return [NSString stringWithFormat:@"%ldm %lds", mins, remS];
    long hrs = mins / 60L;
    long remM = mins % 60L;
    return [NSString stringWithFormat:@"%ldh %ldm", hrs, remM];
}

static NSString *k93_tel_short_level(K93TelemetryLevel level) {
    switch (level) {
        case K93_TELEMETRY_LEVEL_DEBUG: return @"DBG";
        case K93_TELEMETRY_LEVEL_INFO:  return @"INF";
        case K93_TELEMETRY_LEVEL_WARN:  return @"WRN";
        case K93_TELEMETRY_LEVEL_ERROR: return @"ERR";
        case K93_TELEMETRY_LEVEL_FATAL: return @"FTL";
        default:                        return @"INF";
    }
}

@interface K93TelemetryEventCell : UITableViewCell
@property (nonatomic, strong) UILabel *badgeLabel;
@property (nonatomic, strong) UILabel *headerLabel;
@property (nonatomic, strong) UILabel *detailLabel;
- (void)configureWithRecord:(K93TelemetryEventRecord *)record theme:(K93Theme *)theme;
@end

@implementation K93TelemetryEventCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectedBackgroundView = [[UIView alloc] initWithFrame:CGRectZero];

        _badgeLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _badgeLabel.textAlignment = NSTextAlignmentCenter;
        _badgeLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:10.5f] ?: [UIFont boldSystemFontOfSize:10.5f];
        _badgeLabel.layer.cornerRadius = 4.0f;
        _badgeLabel.layer.borderWidth = 1.0f;
        [self.contentView addSubview:_badgeLabel];

        _headerLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _headerLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
        _headerLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        [self.contentView addSubview:_headerLabel];

        _detailLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _detailLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:12.5f] ?: [UIFont systemFontOfSize:12.5f];
        _detailLabel.numberOfLines = 2;
        _detailLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        [self.contentView addSubview:_detailLabel];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = CGRectGetWidth(self.contentView.bounds);
    CGFloat pad = 12.0f;
    CGFloat badgeW = 36.0f;
    CGFloat badgeH = 18.0f;
    self.badgeLabel.frame = CGRectMake(pad, 10.0f, badgeW, badgeH);
    CGFloat textX = pad + badgeW + 8.0f;
    CGFloat textW = MAX(80.0f, w - textX - pad);
    self.headerLabel.frame = CGRectMake(textX, 9.0f, textW, 18.0f);
    self.detailLabel.frame = CGRectMake(textX, 29.0f, textW, 34.0f);
}

- (void)configureWithRecord:(K93TelemetryEventRecord *)record theme:(K93Theme *)theme {
    UIColor *bg = k93_tel_color(theme, @selector(elevatedColor), @selector(cardColor), [UIColor whiteColor]);
    UIColor *ink = k93_tel_color(theme, @selector(inkColor), @selector(textColor), [UIColor blackColor]);
    UIColor *muted = k93_tel_color(theme, @selector(mutedColor), @selector(secondaryTextColor), [UIColor grayColor]);
    UIColor *accent = k93_tel_color(theme, @selector(accentColor), nil, [UIColor blueColor]);
    UIColor *warn = k93_tel_color(theme, @selector(warningColor), nil, [UIColor orangeColor]);
    UIColor *danger = k93_tel_color(theme, @selector(dangerColor), nil, [UIColor redColor]);
    UIColor *info = k93_tel_color(theme, @selector(infoColor), @selector(accentColor), accent);
    UIColor *pill = k93_tel_color(theme, @selector(activePillFillColor), nil, [UIColor colorWithWhite:0.5f alpha:0.15f]);

    self.backgroundColor = bg;
    self.contentView.backgroundColor = bg;
    self.selectedBackgroundView.backgroundColor = pill;

    UIColor *lvlColor = muted;
    switch (record.level) {
        case K93_TELEMETRY_LEVEL_FATAL:
        case K93_TELEMETRY_LEVEL_ERROR: lvlColor = danger; break;
        case K93_TELEMETRY_LEVEL_WARN:  lvlColor = warn; break;
        case K93_TELEMETRY_LEVEL_INFO:  lvlColor = info; break;
        case K93_TELEMETRY_LEVEL_DEBUG:
        default:                        lvlColor = muted; break;
    }

    self.badgeLabel.text = k93_tel_short_level(record.level);
    self.badgeLabel.textColor = lvlColor;
    self.badgeLabel.backgroundColor = bg;
    self.badgeLabel.layer.borderColor = lvlColor.CGColor;

    NSMutableString *hdr = [NSMutableString stringWithFormat:@"%@ [%@] %@",
                            [record formattedTimestamp], record.subsystem, record.eventName];
    if (record.errorCode != 0) [hdr appendFormat:@" err=%d", (int)record.errorCode];
    if (record.sysErrno != 0) [hdr appendFormat:@" errno=%d", (int)record.sysErrno];
    if (record.durationMs >= 0.0) [hdr appendFormat:@" %.1fms", record.durationMs];
    self.headerLabel.text = hdr;
    self.headerLabel.textColor = (record.level >= K93_TELEMETRY_LEVEL_ERROR) ? danger : ink;

    NSString *body = (record.message.length > 0)
        ? record.message
        : (record.fieldsJSON.length > 0 ? record.fieldsJSON : [record categoryString]);
    self.detailLabel.text = body;
    self.detailLabel.textColor = muted;
}

@end

@interface K93TelemetryInspectorViewController () <UITableViewDataSource, UITableViewDelegate, UITextFieldDelegate>

@property (nonatomic, strong, readwrite) UITableView *tableView;
@property (nonatomic, strong) UIView *headerContainer;

/* Postmortem Summary Card */
@property (nonatomic, strong) UIView *summaryCard;
@property (nonatomic, strong) UILabel *summaryTitleLabel;
@property (nonatomic, strong) UILabel *summaryMetaLabel;
@property (nonatomic, strong) UILabel *kpiEventsLabel;
@property (nonatomic, strong) UILabel *kpiErrorsLabel;
@property (nonatomic, strong) UILabel *kpiWarnsLabel;
@property (nonatomic, strong) UILabel *kpiMemLabel;
@property (nonatomic, strong) UILabel *perfStatsLabel;
@property (nonatomic, strong) UILabel *lastErrorLabel;
@property (nonatomic, strong) UILabel *crashBannerLabel;
@property (nonatomic, strong) UILabel *lanHintLabel;

/* Controls Bar */
@property (nonatomic, strong) UIView *controlsContainer;
@property (nonatomic, strong) UITextField *searchField;
@property (nonatomic, strong) UISegmentedControl *filterControl;
@property (nonatomic, strong) UIButton *exportButton;
@property (nonatomic, strong) UIButton *sessionsButton;
@property (nonatomic, strong) UIButton *liveButton;
@property (nonatomic, strong) UIButton *summaryCopyButton;
@property (nonatomic, strong) UILabel *streamCountLabel;

@property (nonatomic, copy) NSArray<K93TelemetryEventRecord *> *displayedEvents;
@property (nonatomic, assign) K93TelemetryPostmortemSummary latestSummary;
@property (nonatomic, assign) CGFloat lastLayoutWidth;

@end

@implementation K93TelemetryInspectorViewController

- (instancetype)init {
    return [self initWithRecorder:nil theme:nil];
}

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    return [self initWithRecorder:nil theme:theme];
}

- (instancetype)initWithRecorder:(nullable K93TelemetryRecorder *)recorder
                           theme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _recorder = recorder ?: [K93TelemetryRecorder sharedRecorder];
        _theme = theme ?: [K93Theme currentTheme];
        _filterMode = K93TelemetryFilterModeAll;
        _liveAutoRefresh = YES;
        _displayedEvents = @[];
        self.title = @"Telemetry Inspector";
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _tableView.dataSource = nil;
    _tableView.delegate = nil;
    _searchField.delegate = nil;
}

- (UIStatusBarStyle)preferredStatusBarStyle {
    if (self.theme && [self.theme respondsToSelector:@selector(statusBarStyle)]) {
        return self.theme.statusBarStyle;
    }
    return UIStatusBarStyleDefault;
}

- (BOOL)errorsOnly {
    return (self.filterMode == K93TelemetryFilterModeErrorsOnly);
}

- (void)setErrorsOnly:(BOOL)errorsOnly {
    self.filterMode = errorsOnly ? K93TelemetryFilterModeErrorsOnly : K93TelemetryFilterModeAll;
}

- (void)setRecorder:(K93TelemetryRecorder *)recorder {
    K93TelemetryRecorder *next = recorder ?: [K93TelemetryRecorder sharedRecorder];
    if (_recorder == next) return;
    if (self.isViewLoaded && _recorder) {
        [[NSNotificationCenter defaultCenter] removeObserver:self
                                                        name:K93TelemetryRecorderDidRecordEventNotification
                                                      object:_recorder];
    }
    _recorder = next;
    if (self.isViewLoaded) {
        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(handleRecorderEvent:)
                                                     name:K93TelemetryRecorderDidRecordEventNotification
                                                   object:_recorder];
        [self refreshTelemetry];
    }
}

- (void)setFilterMode:(K93TelemetryFilterMode)filterMode {
    if (filterMode < K93TelemetryFilterModeAll || filterMode > K93TelemetryFilterModeNetwork) {
        filterMode = K93TelemetryFilterModeAll;
    }
    _filterMode = filterMode;
    if (self.filterControl && self.filterControl.selectedSegmentIndex != (NSInteger)filterMode) {
        self.filterControl.selectedSegmentIndex = (NSInteger)filterMode;
    }
    if (self.isViewLoaded) {
        [self refreshTelemetry];
    }
}

- (void)setSearchText:(nullable NSString *)searchText {
    _searchText = [searchText copy];
    if (self.searchField && ![self.searchField.text isEqualToString:(searchText ?: @"")]) {
        self.searchField.text = searchText ?: @"";
    }
    if (self.isViewLoaded) {
        [self refreshTelemetry];
    }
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

- (void)viewDidLoad {
    [super viewDidLoad];
    self.automaticallyAdjustsScrollViewInsets = NO;

    self.tableView = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStylePlain];
    self.tableView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.tableView.dataSource = self;
    self.tableView.delegate = self;
    self.tableView.rowHeight = 68.0f;
    self.tableView.keyboardDismissMode = UIScrollViewKeyboardDismissModeOnDrag;
    self.tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectZero];
    [self.view addSubview:self.tableView];

    [self buildHeaderViews];

    if (self.topContentInset > 0.0f) {
        UIEdgeInsets ins = UIEdgeInsetsMake(self.topContentInset, 0.0f, 24.0f, 0.0f);
        self.tableView.contentInset = ins;
        self.tableView.scrollIndicatorInsets = ins;
        self.tableView.contentOffset = CGPointMake(0.0f, -self.topContentInset);
    }

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(handleThemeChanged:) name:K93ThemeDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(handleRecorderEvent:) name:K93TelemetryRecorderDidRecordEventNotification object:self.recorder];

    [self applyTheme:self.theme];
    [self refreshTelemetry];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self refreshTelemetry];
}

- (UILabel *)makeKPILabel {
    UILabel *lbl = [[UILabel alloc] initWithFrame:CGRectZero];
    lbl.font = [UIFont fontWithName:@"Menlo-Bold" size:12.0f] ?: [UIFont boldSystemFontOfSize:12.0f];
    lbl.textAlignment = NSTextAlignmentCenter;
    lbl.layer.cornerRadius = 6.0f;
    lbl.layer.borderWidth = 1.0f;
    return lbl;
}

- (UIButton *)makeToolbarButtonWithTitle:(NSString *)title action:(SEL)action {
    UIButton *btn = [UIButton buttonWithType:UIButtonTypeSystem];
    [btn setTitle:title forState:UIControlStateNormal];
    btn.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:13.0f] ?: [UIFont boldSystemFontOfSize:13.0f];
    btn.layer.cornerRadius = 7.0f;
    btn.layer.borderWidth = 1.0f;
    [btn addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    return btn;
}

- (void)buildHeaderViews {
    self.headerContainer = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 768.0f, 340.0f)];

    /* Postmortem Summary Card */
    self.summaryCard = [[UIView alloc] initWithFrame:CGRectZero];
    self.summaryCard.layer.cornerRadius = 10.0f;
    self.summaryCard.layer.borderWidth = 1.0f;
    [self.headerContainer addSubview:self.summaryCard];

    self.summaryTitleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.summaryTitleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f];
    [self.summaryCard addSubview:self.summaryTitleLabel];

    self.summaryMetaLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.summaryMetaLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:11.5f] ?: [UIFont systemFontOfSize:11.5f];
    [self.summaryCard addSubview:self.summaryMetaLabel];

    self.kpiEventsLabel = [self makeKPILabel];
    self.kpiErrorsLabel = [self makeKPILabel];
    self.kpiWarnsLabel  = [self makeKPILabel];
    self.kpiMemLabel    = [self makeKPILabel];
    [self.summaryCard addSubview:self.kpiEventsLabel];
    [self.summaryCard addSubview:self.kpiErrorsLabel];
    [self.summaryCard addSubview:self.kpiWarnsLabel];
    [self.summaryCard addSubview:self.kpiMemLabel];

    self.perfStatsLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.perfStatsLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:11.0f] ?: [UIFont systemFontOfSize:11.0f];
    self.perfStatsLabel.numberOfLines = 2;
    [self.summaryCard addSubview:self.perfStatsLabel];

    self.lastErrorLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.lastErrorLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:11.5f] ?: [UIFont systemFontOfSize:11.5f];
    self.lastErrorLabel.numberOfLines = 2;
    [self.summaryCard addSubview:self.lastErrorLabel];

    self.crashBannerLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.crashBannerLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:11.5f] ?: [UIFont boldSystemFontOfSize:11.5f];
    self.crashBannerLabel.numberOfLines = 2;
    self.crashBannerLabel.hidden = YES;
    [self.summaryCard addSubview:self.crashBannerLabel];

    self.lanHintLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.lanHintLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:10.5f] ?: [UIFont systemFontOfSize:10.5f];
    self.lanHintLabel.hidden = YES;
    [self.summaryCard addSubview:self.lanHintLabel];

    /* Search, Filter & Action Bar */
    self.controlsContainer = [[UIView alloc] initWithFrame:CGRectZero];
    [self.headerContainer addSubview:self.controlsContainer];

    self.searchField = [[UITextField alloc] initWithFrame:CGRectZero];
    self.searchField.delegate = self;
    self.searchField.placeholder = @"Search subsystem, event, error, or JSON field...";
    self.searchField.font = [UIFont fontWithName:@"HelveticaNeue" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
    self.searchField.clearButtonMode = UITextFieldViewModeWhileEditing;
    self.searchField.autocorrectionType = UITextAutocorrectionTypeNo;
    self.searchField.autocapitalizationType = UITextAutocapitalizationTypeNone;
    self.searchField.returnKeyType = UIReturnKeySearch;
    self.searchField.layer.cornerRadius = 8.0f;
    self.searchField.layer.borderWidth = 1.0f;
    self.searchField.leftView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 10.0f, 10.0f)];
    self.searchField.leftViewMode = UITextFieldViewModeAlways;
    [self.searchField addTarget:self action:@selector(searchFieldDidChange:) forControlEvents:UIControlEventEditingChanged];
    [self.controlsContainer addSubview:self.searchField];

    self.filterControl = [[UISegmentedControl alloc] initWithItems:@[@"All", @"Warn+", @"Errors Only", @"Perf", @"Net"]];
    self.filterControl.selectedSegmentIndex = (NSInteger)self.filterMode;
    [self.filterControl addTarget:self action:@selector(filterControlChanged:) forControlEvents:UIControlEventValueChanged];
    [self.controlsContainer addSubview:self.filterControl];

    self.exportButton   = [self makeToolbarButtonWithTitle:@"Export JSONL Bundle" action:@selector(exportButtonTapped:)];
    self.sessionsButton = [self makeToolbarButtonWithTitle:@"Sessions" action:@selector(sessionsButtonTapped:)];
    self.liveButton     = [self makeToolbarButtonWithTitle:@"Live: ON" action:@selector(liveButtonTapped:)];
    self.summaryCopyButton = [self makeToolbarButtonWithTitle:@"Copy Summary" action:@selector(copySummaryTapped:)];

    [self.controlsContainer addSubview:self.exportButton];
    [self.controlsContainer addSubview:self.sessionsButton];
    [self.controlsContainer addSubview:self.liveButton];
    [self.controlsContainer addSubview:self.summaryCopyButton];

    self.streamCountLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.streamCountLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:11.0f] ?: [UIFont systemFontOfSize:11.0f];
    [self.controlsContainer addSubview:self.streamCountLabel];

    self.tableView.tableHeaderView = self.headerContainer;
}

- (void)layoutHeaderForWidth:(CGFloat)w {
    if (w < 240.0f) return;
    CGFloat pad = 14.0f;
    CGFloat cardW = w - pad * 2.0f;
    CGFloat innerW = cardW - 24.0f;

    CGFloat y = 10.0f;
    self.summaryTitleLabel.frame = CGRectMake(12.0f, y, innerW, 20.0f);
    y += 22.0f;

    self.summaryMetaLabel.frame = CGRectMake(12.0f, y, innerW, 16.0f);
    y += 22.0f;

    CGFloat kpiGap = 8.0f;
    CGFloat kpiW = floorf((float)((innerW - kpiGap * 3.0f) / 4.0f));
    CGFloat kpiH = 26.0f;
    self.kpiEventsLabel.frame = CGRectMake(12.0f, y, kpiW, kpiH);
    self.kpiErrorsLabel.frame = CGRectMake(12.0f + (kpiW + kpiGap), y, kpiW, kpiH);
    self.kpiWarnsLabel.frame  = CGRectMake(12.0f + (kpiW + kpiGap) * 2.0f, y, kpiW, kpiH);
    self.kpiMemLabel.frame    = CGRectMake(12.0f + (kpiW + kpiGap) * 3.0f, y, innerW - (kpiW + kpiGap) * 3.0f, kpiH);
    y += kpiH + 8.0f;

    self.perfStatsLabel.frame = CGRectMake(12.0f, y, innerW, 28.0f);
    y += 30.0f;

    self.lastErrorLabel.frame = CGRectMake(12.0f, y, innerW, 28.0f);
    y += 30.0f;

    if (!self.crashBannerLabel.hidden) {
        self.crashBannerLabel.frame = CGRectMake(12.0f, y, innerW, 28.0f);
        y += 30.0f;
    }
    if (!self.lanHintLabel.hidden) {
        self.lanHintLabel.frame = CGRectMake(12.0f, y, innerW, 16.0f);
        y += 20.0f;
    }

    CGFloat cardH = y + 8.0f;
    self.summaryCard.frame = CGRectMake(pad, 10.0f, cardW, cardH);

    CGFloat cy = 0.0f;
    self.searchField.frame = CGRectMake(0.0f, cy, cardW, 34.0f);
    cy += 42.0f;

    self.filterControl.frame = CGRectMake(0.0f, cy, cardW, 30.0f);
    cy += 38.0f;

    CGFloat btnGap = 8.0f;
    CGFloat exportW = floorf((float)(cardW * 0.36f));
    CGFloat remW = cardW - exportW - btnGap * 3.0f;
    CGFloat otherW = floorf((float)(remW / 3.0f));
    CGFloat btnH = 34.0f;
    self.exportButton.frame   = CGRectMake(0.0f, cy, exportW, btnH);
    self.sessionsButton.frame = CGRectMake(exportW + btnGap, cy, otherW, btnH);
    self.liveButton.frame     = CGRectMake(exportW + btnGap * 2.0f + otherW, cy, otherW, btnH);
    self.summaryCopyButton.frame = CGRectMake(exportW + btnGap * 3.0f + otherW * 2.0f, cy,
                                              cardW - (exportW + btnGap * 3.0f + otherW * 2.0f), btnH);
    cy += btnH + 8.0f;

    self.streamCountLabel.frame = CGRectMake(2.0f, cy, cardW - 4.0f, 16.0f);
    cy += 20.0f;

    CGFloat ctrlTop = CGRectGetMaxY(self.summaryCard.frame) + 10.0f;
    self.controlsContainer.frame = CGRectMake(pad, ctrlTop, cardW, cy);

    CGFloat totalH = CGRectGetMaxY(self.controlsContainer.frame) + 6.0f;
    if (fabs((double)CGRectGetHeight(self.headerContainer.frame) - (double)totalH) > 0.5 ||
        fabs((double)CGRectGetWidth(self.headerContainer.frame) - (double)w) > 0.5) {
        self.headerContainer.frame = CGRectMake(0.0f, 0.0f, w, totalH);
        self.tableView.tableHeaderView = self.headerContainer;
    }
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

    if (fabs((double)w - (double)self.lastLayoutWidth) > 0.5) {
        self.lastLayoutWidth = w;
        [self layoutHeaderForWidth:w];
    }
}

#pragma mark - Theme & Notifications

- (void)handleThemeChanged:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (void)handleRecorderEvent:(NSNotification *)note {
    (void)note;
    if (self.liveAutoRefresh && self.isViewLoaded) {
        [self refreshTelemetry];
    }
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    if (!self.isViewLoaded) return;

    UIColor *canvas = k93_tel_color(self.theme, @selector(canvasColor), @selector(backgroundColor), [UIColor whiteColor]);
    UIColor *elev = k93_tel_color(self.theme, @selector(elevatedColor), @selector(cardColor), [UIColor colorWithWhite:0.96f alpha:1.0f]);
    UIColor *hair = k93_tel_color(self.theme, @selector(hairlineColor), @selector(borderColor), [UIColor lightGrayColor]);
    UIColor *ink = k93_tel_color(self.theme, @selector(inkColor), @selector(textColor), [UIColor blackColor]);
    UIColor *muted = k93_tel_color(self.theme, @selector(mutedColor), @selector(secondaryTextColor), [UIColor grayColor]);
    UIColor *accent = k93_tel_color(self.theme, @selector(accentColor), nil, [UIColor blueColor]);
    UIColor *onAccent = k93_tel_color(self.theme, @selector(onAccentButtonColor), nil, [UIColor whiteColor]);
    UIColor *danger = k93_tel_color(self.theme, @selector(dangerColor), nil, [UIColor redColor]);
    BOOL isDark = ([self.theme respondsToSelector:@selector(isDark)] && self.theme.isDark);

    self.view.backgroundColor = canvas;
    self.tableView.backgroundColor = canvas;
    self.tableView.separatorColor = hair;
    self.tableView.indicatorStyle = isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;
    self.headerContainer.backgroundColor = canvas;
    self.controlsContainer.backgroundColor = canvas;

    self.summaryCard.backgroundColor = elev;
    self.summaryCard.layer.borderColor = hair.CGColor;
    self.summaryTitleLabel.textColor = ink;
    self.summaryMetaLabel.textColor = muted;
    self.perfStatsLabel.textColor = ink;
    self.crashBannerLabel.textColor = danger;
    self.lanHintLabel.textColor = muted;

    self.searchField.backgroundColor = elev;
    self.searchField.textColor = ink;
    self.searchField.tintColor = accent;
    self.searchField.layer.borderColor = hair.CGColor;
    self.searchField.keyboardAppearance = isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceDefault;
    self.searchField.attributedPlaceholder = [[NSAttributedString alloc]
        initWithString:@"Search subsystem, event, error, or JSON field..."
            attributes:@{NSForegroundColorAttributeName: muted}];

    self.filterControl.tintColor = accent;

    self.exportButton.backgroundColor = accent;
    [self.exportButton setTitleColor:onAccent forState:UIControlStateNormal];
    self.exportButton.layer.borderColor = accent.CGColor;

    UIButton *secondaryBtns[3] = { self.sessionsButton, self.liveButton, self.summaryCopyButton };
    for (size_t i = 0u; i < 3u; i++) {
        UIButton *b = secondaryBtns[i];
        if (!b) continue;
        b.backgroundColor = elev;
        [b setTitleColor:ink forState:UIControlStateNormal];
        b.layer.borderColor = hair.CGColor;
    }

    self.streamCountLabel.textColor = muted;
    [self updateSummaryCardVisuals];
    [self.tableView reloadData];
    [self setNeedsStatusBarAppearanceUpdate];
}

#pragma mark - Refresh & Filtering

- (void)updateSummaryCardVisuals {
    K93TelemetryPostmortemSummary sum = self.latestSummary;
    UIColor *elev = k93_tel_color(self.theme, @selector(elevatedColor), @selector(cardColor), [UIColor whiteColor]);
    UIColor *hair = k93_tel_color(self.theme, @selector(hairlineColor), @selector(borderColor), [UIColor lightGrayColor]);
    UIColor *ink = k93_tel_color(self.theme, @selector(inkColor), @selector(textColor), [UIColor blackColor]);
    UIColor *muted = k93_tel_color(self.theme, @selector(mutedColor), @selector(secondaryTextColor), [UIColor grayColor]);
    UIColor *warn = k93_tel_color(self.theme, @selector(warningColor), nil, [UIColor orangeColor]);
    UIColor *danger = k93_tel_color(self.theme, @selector(dangerColor), nil, [UIColor redColor]);
    UIColor *okCol = k93_tel_color(self.theme, @selector(successColor), @selector(accentColor), [UIColor greenColor]);

    self.summaryTitleLabel.text = [NSString stringWithFormat:@"Postmortem Summary - %s %s",
                                   sum.app_name[0] ? sum.app_name : "K93App",
                                   sum.app_version[0] ? sum.app_version : "2.0.0"];
    self.summaryMetaLabel.text = [NSString stringWithFormat:@"%s | up %@ | %u file(s) (%@)",
                                  sum.session_id[0] ? sum.session_id : "-",
                                  k93_tel_format_duration_ms(sum.duration_ms),
                                  (unsigned int)sum.disk_session_count,
                                  k93_tel_format_bytes(sum.disk_total_bytes)];

    self.kpiEventsLabel.text = [NSString stringWithFormat:@"EVT %llu", (unsigned long long)sum.total_events];
    self.kpiEventsLabel.textColor = ink;
    self.kpiEventsLabel.backgroundColor = elev;
    self.kpiEventsLabel.layer.borderColor = hair.CGColor;

    UIColor *errCol = (sum.error_count > 0u) ? danger : okCol;
    self.kpiErrorsLabel.text = [NSString stringWithFormat:@"ERR %llu", (unsigned long long)sum.error_count];
    self.kpiErrorsLabel.textColor = errCol;
    self.kpiErrorsLabel.backgroundColor = elev;
    self.kpiErrorsLabel.layer.borderColor = errCol.CGColor;

    UIColor *wrnCol = (sum.warn_count > 0u) ? warn : muted;
    self.kpiWarnsLabel.text = [NSString stringWithFormat:@"WRN %llu", (unsigned long long)sum.warn_count];
    self.kpiWarnsLabel.textColor = wrnCol;
    self.kpiWarnsLabel.backgroundColor = elev;
    self.kpiWarnsLabel.layer.borderColor = wrnCol.CGColor;

    UIColor *memCol = (sum.memory_warning_count > 0u) ? warn : muted;
    self.kpiMemLabel.text = [NSString stringWithFormat:@"MEM %llu", (unsigned long long)sum.memory_warning_count];
    self.kpiMemLabel.textColor = memCol;
    self.kpiMemLabel.backgroundColor = elev;
    self.kpiMemLabel.layer.borderColor = memCol.CGColor;

    const K93TelemetryHistStats *fps = &sum.metrics[K93_TELEMETRY_METRIC_FPS];
    const K93TelemetryHistStats *rtt = &sum.metrics[K93_TELEMETRY_METRIC_RTT_MS];
    const K93TelemetryHistStats *dec = &sum.metrics[K93_TELEMETRY_METRIC_DECODE_MS];
    const K93TelemetryHistStats *rss = &sum.metrics[K93_TELEMETRY_METRIC_RSS_MB];
    if (fps->window_count > 0 || rtt->window_count > 0 || dec->window_count > 0 || rss->window_count > 0) {
        self.perfStatsLabel.text = [NSString stringWithFormat:
            @"Perf p50/p95 | FPS %.1f/%.1f | RTT %.1f/%.1f (p99 %.1f) ms\n"
            @"Dec %.1f/%.1f ms | RSS %.2f/%.2f MB | Drop %llu | KF %llu",
            fps->p50, fps->p95,
            rtt->p50, rtt->p95, rtt->p99,
            dec->p50, dec->p95,
            rss->p50, rss->max_val,
            (unsigned long long)sum.dropped_frames_total,
            (unsigned long long)sum.keyframe_requests_total];
    } else {
        self.perfStatsLabel.text = @"Perf histograms: waiting for telemetry samples (fps/rtt/decode/rss)";
    }

    if (sum.has_last_error) {
        self.lastErrorLabel.text = [NSString stringWithFormat:@"Last Error: [%s] %s (err=%d errno=%d) %s",
                                    sum.last_error_event.subsystem,
                                    sum.last_error_event.event_name,
                                    (int)sum.last_error_event.error_code,
                                    (int)sum.last_error_event.sys_errno,
                                    sum.last_error_event.message];
        self.lastErrorLabel.textColor = danger;
    } else {
        self.lastErrorLabel.text = @"Last Error: None recorded in active session";
        self.lastErrorLabel.textColor = okCol;
    }

    BOOL showCrash = sum.has_recovered_crash ? YES : NO;
    BOOL showLan = (self.lanEndpointHint.length > 0);
    BOOL layoutChanged = (self.crashBannerLabel.hidden == showCrash) || (self.lanHintLabel.hidden == showLan);
    self.crashBannerLabel.hidden = !showCrash;
    if (showCrash) {
        self.crashBannerLabel.text = [NSString stringWithFormat:@"CRASH BREADCRUMB RECOVERED: %s",
                                      sum.recovered_crash_summary];
    }
    self.lanHintLabel.hidden = !showLan;
    if (showLan) {
        self.lanHintLabel.text = [NSString stringWithFormat:@"LAN Pull: %@", self.lanEndpointHint];
    }
    if (layoutChanged && self.isViewLoaded) {
        [self layoutHeaderForWidth:CGRectGetWidth(self.view.bounds)];
    }
}

- (void)refreshTelemetry {
    if (!self.recorder) return;
    self.latestSummary = [self.recorder postmortemSummary];

    BOOL errorsOnly = (self.filterMode == K93TelemetryFilterModeErrorsOnly);
    NSString *query = self.searchText;
    NSArray<K93TelemetryEventRecord *> *raw = [self.recorder recentEventsWithLimit:512
                                                                        errorsOnly:errorsOnly
                                                                       searchQuery:query];

    NSMutableArray<K93TelemetryEventRecord *> *filtered = [NSMutableArray arrayWithCapacity:raw.count];
    for (NSInteger i = (NSInteger)raw.count - 1; i >= 0; i--) {
        K93TelemetryEventRecord *rec = raw[(NSUInteger)i];
        BOOL keep = YES;
        switch (self.filterMode) {
            case K93TelemetryFilterModeWarningsUp:
                keep = (rec.level >= K93_TELEMETRY_LEVEL_WARN);
                break;
            case K93TelemetryFilterModeErrorsOnly:
                keep = (rec.level >= K93_TELEMETRY_LEVEL_ERROR);
                break;
            case K93TelemetryFilterModePerf:
                keep = (rec.category == K93_TELEMETRY_CAT_PERF || rec.category == K93_TELEMETRY_CAT_MEMORY);
                break;
            case K93TelemetryFilterModeNetwork:
                keep = (rec.category == K93_TELEMETRY_CAT_NETWORK ||
                        rec.category == K93_TELEMETRY_CAT_AUTH ||
                        rec.category == K93_TELEMETRY_CAT_PROTOCOL);
                break;
            case K93TelemetryFilterModeAll:
            default:
                keep = YES;
                break;
        }
        if (keep) [filtered addObject:rec];
    }

    self.displayedEvents = filtered;
    [self updateSummaryCardVisuals];
    self.streamCountLabel.text = [NSString stringWithFormat:@"Showing %lu event(s) (newest first)",
                                  (unsigned long)self.displayedEvents.count];
    [self.liveButton setTitle:(self.liveAutoRefresh ? @"Live: ON" : @"Paused") forState:UIControlStateNormal];

    if (self.isViewLoaded) {
        [self.tableView reloadData];
    }
}

#pragma mark - User Actions

- (void)searchFieldDidChange:(UITextField *)field {
    _searchText = [field.text copy];
    [self refreshTelemetry];
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField {
    [textField resignFirstResponder];
    return YES;
}

- (void)filterControlChanged:(UISegmentedControl *)control {
    _filterMode = (K93TelemetryFilterMode)control.selectedSegmentIndex;
    [self refreshTelemetry];
}

- (void)liveButtonTapped:(id)sender {
    (void)sender;
    self.liveAutoRefresh = !self.liveAutoRefresh;
    [self.liveButton setTitle:(self.liveAutoRefresh ? @"Live: ON" : @"Paused") forState:UIControlStateNormal];
    if (self.liveAutoRefresh) {
        [self refreshTelemetry];
    }
}

- (void)copySummaryTapped:(id)sender {
    (void)sender;
    NSString *summary = [self.recorder postmortemSummaryText];
    [UIPasteboard generalPasteboard].string = summary ?: @"";
    if (self.isViewLoaded && (self.view.window || self.view)) {
        [K93ToastView showInView:(self.view.window ?: self.view)
                         message:@"Postmortem summary copied"
                        iconName:@"copy"
                           theme:self.theme
                        duration:1.6];
    }
}

- (nullable NSString *)triggerExportBundle {
    NSError *err = nil;
    NSString *bundlePath = [self.recorder exportJSONLBundleToPath:nil error:&err];
    if (self.onExportedBundle) {
        self.onExportedBundle(bundlePath, err);
    }

    if (!self.isViewLoaded || self.view.window == nil) {
        return bundlePath;
    }

    if (bundlePath.length > 0) {
        NSDictionary *attrs = [[NSFileManager defaultManager] attributesOfItemAtPath:bundlePath error:nil];
        uint64_t fsize = [attrs[NSFileSize] unsignedLongLongValue];
        NSString *msg = [NSString stringWithFormat:@"Exported redacted JSONL bundle (%@):\n%@",
                         k93_tel_format_bytes(fsize), bundlePath];

        [K93ToastView showInView:(self.view.window ?: self.view)
                         message:@"JSONL bundle exported"
                        iconName:@"check"
                           theme:self.theme
                        duration:1.8];

        __weak typeof(self) weakSelf = self;
        K93AlertButton *shareBtn = [K93AlertButton buttonWithTitle:@"Share File"
                                                             style:K93AlertButtonStylePrimary
                                                           handler:^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            NSURL *url = [NSURL fileURLWithPath:bundlePath];
            UIActivityViewController *avc = [[UIActivityViewController alloc] initWithActivityItems:@[url]
                                                                              applicationActivities:nil];
            if ([avc respondsToSelector:@selector(popoverPresentationController)] &&
                avc.popoverPresentationController != nil) {
                avc.popoverPresentationController.sourceView = strongSelf.exportButton ?: strongSelf.view;
                avc.popoverPresentationController.sourceRect = strongSelf.exportButton
                    ? strongSelf.exportButton.bounds
                    : CGRectMake(CGRectGetMidX(strongSelf.view.bounds), 100.0f, 1.0f, 1.0f);
            }
            [strongSelf presentViewController:avc animated:YES completion:nil];
        }];
        K93AlertButton *copyBtn = [K93AlertButton buttonWithTitle:@"Copy Path"
                                                            style:K93AlertButtonStyleDefault
                                                          handler:^{
            [UIPasteboard generalPasteboard].string = bundlePath;
        }];
        K93AlertButton *okBtn = [K93AlertButton buttonWithTitle:@"Close"
                                                          style:K93AlertButtonStyleCancel
                                                        handler:nil];
        [K93AlertSheetController presentAlertFrom:self
                                            title:@"Telemetry Bundle Exported"
                                          message:msg
                                          buttons:@[shareBtn, copyBtn, okBtn]
                                            theme:self.theme];
    } else {
        [K93AlertSheetController presentNoticeFrom:self
                                             title:@"Export Failed"
                                           message:err.localizedDescription ?: @"Unable to write telemetry bundle."
                                           okTitle:@"OK"
                                             theme:self.theme
                                        completion:nil];
    }
    return bundlePath;
}

- (void)exportButtonTapped:(id)sender {
    (void)sender;
    [self triggerExportBundle];
}

- (void)sessionsButtonTapped:(id)sender {
    (void)sender;
    NSArray<NSDictionary<NSString *, id> *> *sessions = [self.recorder persistedSessions];
    NSMutableArray<K93MenuAction *> *actions = [NSMutableArray array];

    [actions addObject:[K93MenuAction sectionHeaderWithTitle:@"Persisted Flight Recorder Sessions"]];
    __weak typeof(self) weakSelf = self;
    for (NSDictionary<NSString *, id> *s in sessions) {
        NSString *sid = s[@"id"] ?: @"";
        uint64_t bytes = [s[@"bytes"] unsignedLongLongValue];
        BOOL active = [s[@"active"] boolValue];
        NSString *sub = active
            ? [NSString stringWithFormat:@"Active session | %@", k93_tel_format_bytes(bytes)]
            : k93_tel_format_bytes(bytes);
        K93MenuAction *act = [K93MenuAction actionWithTitle:sid
                                                   subtitle:sub
                                                      style:K93MenuActionStyleDefault
                                                    checked:active
                                                    handler:^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            NSError *e = nil;
            NSData *data = [strongSelf.recorder exportSessionDataForId:sid error:&e];
            if (data) {
                NSString *txt = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] ?: @"";
                [UIPasteboard generalPasteboard].string = txt;
                [K93ToastView showInView:(strongSelf.view.window ?: strongSelf.view)
                                 message:[NSString stringWithFormat:@"Copied %@ (%@)", sid, k93_tel_format_bytes((uint64_t)data.length)]
                                iconName:@"copy"
                                   theme:strongSelf.theme
                                duration:1.8];
            }
        }];
        [actions addObject:act];
    }

    [actions addObject:[K93MenuAction sectionHeaderWithTitle:@"Session Controls"]];
    [actions addObject:[K93MenuAction actionWithTitle:@"Rotate to New Session"
                                                style:K93MenuActionStyleDefault
                                              handler:^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf.recorder rotateSessionWithReason:@"Manual rotation from Inspector"];
        [strongSelf refreshTelemetry];
    }]];
    [actions addObject:[K93MenuAction actionWithTitle:@"Clear All Sessions"
                                                style:K93MenuActionStyleDestructive
                                              handler:^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf.recorder clearPersistedSessionsAndStartFresh];
        [strongSelf refreshTelemetry];
    }]];
    [actions addObject:[K93MenuAction cancelActionWithTitle:@"Cancel" handler:nil]];

    [K93MenuSheetController presentMenuFrom:self
                                      title:@"Telemetry Sessions"
                                    message:@"Tap any session to copy its redacted JSONL log."
                                    actions:actions
                                 sourceView:self.sessionsButton
                                 sourceRect:self.sessionsButton.bounds
                                      theme:self.theme];
}

#pragma mark - UITableViewDataSource & UITableViewDelegate

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tableView {
    (void)tableView;
    return 1;
}

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    return (NSInteger)self.displayedEvents.count;
}

- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)indexPath {
    static NSString * const kCellId = @"K93TelemetryEventCell";
    K93TelemetryEventCell *cell = (K93TelemetryEventCell *)[tableView dequeueReusableCellWithIdentifier:kCellId];
    if (!cell) {
        cell = [[K93TelemetryEventCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kCellId];
    }
    if (indexPath.row >= 0 && (NSUInteger)indexPath.row < self.displayedEvents.count) {
        [cell configureWithRecord:self.displayedEvents[(NSUInteger)indexPath.row] theme:self.theme];
    }
    return cell;
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath {
    [tableView deselectRowAtIndexPath:indexPath animated:YES];
    if (indexPath.row < 0 || (NSUInteger)indexPath.row >= self.displayedEvents.count) return;

    K93TelemetryEventRecord *rec = self.displayedEvents[(NSUInteger)indexPath.row];
    NSMutableString *detail = [NSMutableString string];
    [detail appendFormat:@"Seq: #%llu | Time: %@ UTC\n", (unsigned long long)rec.seq, [rec formattedTimestamp]];
    [detail appendFormat:@"Level: %@ | Category: %@\n", [rec levelString], [rec categoryString]];
    [detail appendFormat:@"Subsystem: %@ | Event: %@\n", rec.subsystem, rec.eventName];
    if (rec.errorCode != 0 || rec.sysErrno != 0) {
        [detail appendFormat:@"Error Code: %d | errno: %d\n", (int)rec.errorCode, (int)rec.sysErrno];
    }
    if (rec.durationMs >= 0.0) {
        [detail appendFormat:@"Duration: %.2f ms\n", rec.durationMs];
    }
    if (rec.message.length > 0) {
        [detail appendFormat:@"\nMessage:\n%@\n", rec.message];
    }
    if (rec.fieldsJSON.length > 0) {
        [detail appendFormat:@"\nFields (redacted):\n%@", rec.fieldsJSON];
    }

    NSString *copyPayload = [detail copy];
    K93AlertButton *copyBtn = [K93AlertButton buttonWithTitle:@"Copy Event"
                                                        style:K93AlertButtonStylePrimary
                                                      handler:^{
        [UIPasteboard generalPasteboard].string = copyPayload;
    }];
    K93AlertButton *closeBtn = [K93AlertButton buttonWithTitle:@"Close"
                                                         style:K93AlertButtonStyleCancel
                                                       handler:nil];
    [K93AlertSheetController presentAlertFrom:self
                                        title:[NSString stringWithFormat:@"[%@] %@", rec.subsystem, rec.eventName]
                                      message:detail
                                      buttons:@[copyBtn, closeBtn]
                                        theme:self.theme];
}

@end
