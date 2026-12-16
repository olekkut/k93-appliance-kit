#import "K93ApplianceShellViewController.h"
#import "K93GlassAssetFactory.h"
#import "K93OverlayViewController.h"
#import <math.h>

static const CGFloat kK93ShellBarY      = 26.0f;
static const CGFloat kK93ShellBarHeight = 44.0f;
static const CGFloat kK93ShellEdgePad   = 16.0f;

#pragma mark - K93ShellTabItem

@implementation K93ShellTabItem

+ (instancetype)itemWithTitle:(NSString *)title
                     iconName:(nullable NSString *)iconName
               viewController:(UIViewController *)viewController {
    K93ShellTabItem *item = [[K93ShellTabItem alloc] init];
    item.title = title ?: @"";
    item.iconName = iconName;
    item.viewController = viewController;
    return item;
}

+ (instancetype)itemWithTitle:(NSString *)title
                     iconName:(nullable NSString *)iconName
                      factory:(UIViewController * (^)(void))factory {
    K93ShellTabItem *item = [[K93ShellTabItem alloc] init];
    item.title = title ?: @"";
    item.iconName = iconName;
    item.viewControllerFactory = factory;
    return item;
}

- (UIViewController *)resolvedViewController {
    if (!self.viewController && self.viewControllerFactory) {
        UIViewController * (^factory)(void) = self.viewControllerFactory;
        self.viewControllerFactory = nil;
        self.viewController = factory();
    }
    if (!self.viewController) {
        self.viewController = [[UIViewController alloc] init];
    }
    return self.viewController;
}

@end

#pragma mark - K93ShellActionItem

@implementation K93ShellActionItem

+ (instancetype)circleActionWithIconName:(NSString *)iconName
                      accessibilityLabel:(nullable NSString *)accessibilityLabel
                                 handler:(nullable void (^)(UIView *anchorView))handler {
    K93ShellActionItem *a = [[K93ShellActionItem alloc] init];
    a.iconName = iconName;
    a.accessibilityLabel = accessibilityLabel ?: iconName;
    a.circular = YES;
    a.handler = handler;
    return a;
}

+ (instancetype)pillActionWithTitle:(NSString *)title
                           iconName:(nullable NSString *)iconName
                            handler:(nullable void (^)(UIView *anchorView))handler {
    K93ShellActionItem *a = [[K93ShellActionItem alloc] init];
    a.title = title;
    a.iconName = iconName;
    a.accessibilityLabel = title ?: iconName;
    a.circular = NO;
    a.handler = handler;
    return a;
}

@end

#pragma mark - K93ApplianceShellViewController

@interface K93ApplianceShellViewController ()
@property (nonatomic, copy, readwrite) NSArray<K93ShellTabItem *> *tabItems;
@property (nonatomic, assign, readwrite) NSInteger selectedIndex;
@property (nonatomic, strong, readwrite, nullable) UIViewController *selectedViewController;
@property (nonatomic, strong, readwrite) K93Theme *currentTheme;

@property (nonatomic, strong) UIView *contentContainerView;
@property (nonatomic, strong) UIView *topChromeContainer;

/* Left status pill */
@property (nonatomic, strong) UIView *leftPillContainer;
@property (nonatomic, strong) UIImageView *leftPillBgView;
@property (nonatomic, strong) UIButton *leftPillButton;
@property (nonatomic, strong) UIView *leftPillAccentBar;

/* Center primary specular tab capsule */
@property (nonatomic, strong) UIView *centerCapsuleContainer;
@property (nonatomic, strong) UIImageView *centerCapsuleBgView;
@property (nonatomic, strong) UIImageView *activeTabPillBgView;
@property (nonatomic, strong) UIView *activeTabAccentBar;
@property (nonatomic, strong) NSMutableArray<UIButton *> *tabButtons;

/* Right action cluster */
@property (nonatomic, strong) NSMutableArray<UIView *> *rightActionContainers;
@property (nonatomic, strong) NSMutableArray<UIImageView *> *rightActionBgViews;
@property (nonatomic, strong) NSMutableArray<UIButton *> *rightActionButtons;

@property (nonatomic, copy) NSArray<UIKeyCommand *> *cachedTabKeyCommands;
@end

@implementation K93ApplianceShellViewController

- (instancetype)initWithItems:(NSArray<K93ShellTabItem *> *)items {
    return [self initWithItems:items theme:nil];
}

- (instancetype)initWithItems:(NSArray<K93ShellTabItem *> *)items theme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSArray<K93ShellTabItem *> *clamped = items ?: @[];
        if (clamped.count > 6) {
            clamped = [clamped subarrayWithRange:NSMakeRange(0, 6)];
        }
        _tabItems = [clamped copy];
        _selectedIndex = 0;
        _currentTheme = theme ?: [K93Theme currentTheme];
        _tabButtons = [NSMutableArray array];
        _rightActionContainers = [NSMutableArray array];
        _rightActionBgViews = [NSMutableArray array];
        _rightActionButtons = [NSMutableArray array];
        [self buildTabKeyCommands];
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)buildTabKeyCommands {
    NSMutableArray<UIKeyCommand *> *cmds = [NSMutableArray arrayWithCapacity:self.tabItems.count + 1];
    for (NSUInteger i = 0; i < self.tabItems.count && i < 6; i++) {
        NSString *digit = [NSString stringWithFormat:@"%lu", (unsigned long)(i + 1)];
        UIKeyCommand *cmd = [UIKeyCommand keyCommandWithInput:digit
                                                modifierFlags:UIKeyModifierCommand
                                                       action:@selector(handleTabShortcutKeyCommand:)];
        [cmds addObject:cmd];
    }
    UIKeyCommand *fsCmd = [UIKeyCommand keyCommandWithInput:@"f"
                                              modifierFlags:(UIKeyModifierCommand | UIKeyModifierShift)
                                                     action:@selector(handleFullscreenShortcutKeyCommand:)];
    [cmds addObject:fsCmd];
    self.cachedTabKeyCommands = cmds;
}

- (BOOL)canBecomeFirstResponder {
    return YES;
}

- (NSArray<UIKeyCommand *> *)keyCommands {
    return self.cachedTabKeyCommands;
}

- (void)handleTabShortcutKeyCommand:(UIKeyCommand *)command {
    NSInteger digit = [command.input integerValue];
    if (digit >= 1 && digit <= (NSInteger)self.tabItems.count) {
        [self selectTabAtIndex:(digit - 1)];
    }
}

- (void)handleFullscreenShortcutKeyCommand:(UIKeyCommand *)command {
    (void)command;
    [self toggleChromeHiddenAnimated:YES];
}

- (UIStatusBarStyle)preferredStatusBarStyle {
    return self.currentTheme.statusBarStyle;
}

- (BOOL)prefersStatusBarHidden {
    return self.chromeHidden;
}

- (CGFloat)topContentInset {
    return self.chromeHidden ? 0.0f : (kK93ShellBarY + kK93ShellBarHeight + 6.0f);
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.automaticallyAdjustsScrollViewInsets = NO;

    [K93GlassAssetFactory prebakeAssetsForTheme:self.currentTheme];

    self.contentContainerView = [[UIView alloc] initWithFrame:self.view.bounds];
    self.contentContainerView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:self.contentContainerView];

    self.topChromeContainer = [[UIView alloc] initWithFrame:CGRectZero];
    self.topChromeContainer.backgroundColor = [UIColor clearColor];
    [self.view addSubview:self.topChromeContainer];

    [self buildFloatingTopBar];
    [self rebuildRightActionButtons];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(handleThemeNotification:) name:K93ThemeDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(handleThemeNotification:) name:UIAccessibilityReduceTransparencyStatusDidChangeNotification object:nil];

    [self applyTheme:self.currentTheme];
    if (self.tabItems.count > 0) {
        [self selectTabAtIndex:self.selectedIndex];
    }
    self.topChromeContainer.hidden = self.chromeHidden;
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (self.view.window && ![self isFirstResponder]) {
        [self becomeFirstResponder];
    }
}

- (void)buildFloatingTopBar {
    /* Left status pill */
    self.leftPillContainer = [[UIView alloc] initWithFrame:CGRectZero];
    [self.topChromeContainer addSubview:self.leftPillContainer];

    self.leftPillBgView = [[UIImageView alloc] initWithFrame:CGRectZero];
    self.leftPillBgView.userInteractionEnabled = NO;
    [self.leftPillContainer addSubview:self.leftPillBgView];

    self.leftPillButton = [UIButton buttonWithType:UIButtonTypeCustom];
    self.leftPillButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:13.5f] ?: [UIFont systemFontOfSize:13.5f];
    self.leftPillButton.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    self.leftPillButton.contentEdgeInsets = UIEdgeInsetsMake(0.0f, 12.0f, 0.0f, 12.0f);
    [self.leftPillButton addTarget:self action:@selector(handleLeftPillTapped:) forControlEvents:UIControlEventTouchUpInside];
    [self.leftPillContainer addSubview:self.leftPillButton];

    self.leftPillAccentBar = [[UIView alloc] initWithFrame:CGRectZero];
    self.leftPillAccentBar.userInteractionEnabled = NO;
    self.leftPillAccentBar.hidden = YES;
    [self.leftPillContainer addSubview:self.leftPillAccentBar];

    /* Center specular capsule */
    self.centerCapsuleContainer = [[UIView alloc] initWithFrame:CGRectZero];
    [self.topChromeContainer addSubview:self.centerCapsuleContainer];

    self.centerCapsuleBgView = [[UIImageView alloc] initWithFrame:CGRectZero];
    self.centerCapsuleBgView.userInteractionEnabled = NO;
    [self.centerCapsuleContainer addSubview:self.centerCapsuleBgView];

    self.activeTabPillBgView = [[UIImageView alloc] initWithFrame:CGRectZero];
    self.activeTabPillBgView.userInteractionEnabled = NO;
    [self.centerCapsuleContainer addSubview:self.activeTabPillBgView];

    self.activeTabAccentBar = [[UIView alloc] initWithFrame:CGRectZero];
    self.activeTabAccentBar.userInteractionEnabled = NO;
    [self.centerCapsuleContainer addSubview:self.activeTabAccentBar];

    [self.tabButtons removeAllObjects];
    for (NSUInteger i = 0; i < self.tabItems.count; i++) {
        K93ShellTabItem *item = self.tabItems[i];
        UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
        btn.tag = (NSInteger)i;
        [btn setTitle:[self displayTitleForTabItem:item] forState:UIControlStateNormal];
        btn.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
        btn.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        btn.titleLabel.adjustsFontSizeToFitWidth = YES;
        btn.titleLabel.minimumScaleFactor = 0.78f;
        btn.titleLabel.numberOfLines = 1;
        btn.contentHorizontalAlignment = UIControlContentHorizontalAlignmentCenter;
        btn.imageEdgeInsets = UIEdgeInsetsMake(0.0f, 0.0f, 0.0f, 6.0f);
        btn.titleEdgeInsets = UIEdgeInsetsMake(0.0f, 4.0f, 0.0f, 0.0f);
        [btn addTarget:self action:@selector(handleTabButtonTapped:) forControlEvents:UIControlEventTouchUpInside];
        [self.centerCapsuleContainer addSubview:btn];
        [self.tabButtons addObject:btn];
    }
}

- (void)rebuildRightActionButtons {
    for (UIView *v in self.rightActionContainers) {
        [v removeFromSuperview];
    }
    [self.rightActionContainers removeAllObjects];
    [self.rightActionBgViews removeAllObjects];
    [self.rightActionButtons removeAllObjects];

    if (!self.isViewLoaded) return;

    for (NSUInteger i = 0; i < self.rightActionItems.count; i++) {
        K93ShellActionItem *item = self.rightActionItems[i];
        UIView *container = [[UIView alloc] initWithFrame:CGRectZero];
        [self.topChromeContainer addSubview:container];

        UIImageView *bg = [[UIImageView alloc] initWithFrame:CGRectZero];
        bg.userInteractionEnabled = NO;
        [container addSubview:bg];

        UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
        btn.tag = (NSInteger)i;
        btn.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:13.5f] ?: [UIFont systemFontOfSize:13.5f];
        btn.titleLabel.lineBreakMode = NSLineBreakByClipping;
        btn.accessibilityLabel = item.accessibilityLabel ?: item.title ?: item.iconName;
        if (item.title.length > 0) {
            [btn setTitle:item.title forState:UIControlStateNormal];
            if (item.iconName.length > 0) {
                btn.imageEdgeInsets = UIEdgeInsetsMake(0.0f, 0.0f, 0.0f, 6.0f);
                btn.titleEdgeInsets = UIEdgeInsetsMake(0.0f, 4.0f, 0.0f, 0.0f);
            }
        }
        [btn addTarget:self action:@selector(handleRightActionTapped:) forControlEvents:UIControlEventTouchUpInside];
        [container addSubview:btn];

        [self.rightActionContainers addObject:container];
        [self.rightActionBgViews addObject:bg];
        [self.rightActionButtons addObject:btn];
    }
    [self styleChromeForCurrentTheme];
    [self.view setNeedsLayout];
}

#pragma mark - Properties

- (void)setLeftStatusText:(nullable NSString *)leftStatusText {
    _leftStatusText = [leftStatusText copy];
    if (self.isViewLoaded) {
        [self.leftPillButton setTitle:_leftStatusText forState:UIControlStateNormal];
        [self styleChromeForCurrentTheme];
        [self.view setNeedsLayout];
    }
}

- (void)setLeftStatusIconName:(nullable NSString *)leftStatusIconName {
    _leftStatusIconName = [leftStatusIconName copy];
    if (self.isViewLoaded) {
        [self styleChromeForCurrentTheme];
        [self.view setNeedsLayout];
    }
}

- (void)setLeftStatusAccentBarVisible:(BOOL)leftStatusAccentBarVisible {
    _leftStatusAccentBarVisible = leftStatusAccentBarVisible;
    if (self.isViewLoaded) {
        self.leftPillAccentBar.hidden = !leftStatusAccentBarVisible;
    }
}

- (void)setRightActionItems:(nullable NSArray<K93ShellActionItem *> *)rightActionItems {
    _rightActionItems = [rightActionItems copy];
    [self rebuildRightActionButtons];
}

- (void)setChromeHidden:(BOOL)chromeHidden {
    [self setChromeHidden:chromeHidden animated:NO];
}

- (void)setChromeHidden:(BOOL)hidden animated:(BOOL)animated {
    _chromeHidden = hidden;
    if (!self.isViewLoaded) return;

    if (!hidden) {
        self.topChromeContainer.hidden = NO;
    }
    [self.view setNeedsLayout];
    void (^apply)(void) = ^{
        self.topChromeContainer.alpha = hidden ? 0.0f : 1.0f;
        self.topChromeContainer.transform = hidden ? CGAffineTransformMakeTranslation(0.0f, -16.0f) : CGAffineTransformIdentity;
    };
    __weak typeof(self) weakSelf = self;
    void (^finish)(BOOL) = ^(BOOL done) {
        (void)done;
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        strongSelf.topChromeContainer.hidden = strongSelf.chromeHidden;
        [strongSelf setNeedsStatusBarAppearanceUpdate];
    };
    if (animated) {
        [UIView animateWithDuration:0.18
                              delay:0.0
                            options:(UIViewAnimationOptionCurveEaseOut | UIViewAnimationOptionBeginFromCurrentState)
                         animations:apply
                         completion:finish];
    } else {
        apply();
        finish(YES);
    }
}

- (void)toggleChromeHiddenAnimated:(BOOL)animated {
    [self setChromeHidden:!self.chromeHidden animated:animated];
}

#pragma mark - Tab Switching

- (void)selectTabAtIndex:(NSInteger)index {
    if (self.tabItems.count == 0) return;
    if (index < 0) index = 0;
    if (index >= (NSInteger)self.tabItems.count) index = (NSInteger)self.tabItems.count - 1;

    self.selectedIndex = index;
    if (!self.isViewLoaded) {
        return;
    }

    K93ShellTabItem *item = self.tabItems[(NSUInteger)index];
    UIViewController *nextVC = [item resolvedViewController];

    if (self.selectedViewController != nextVC || nextVC.view.superview != self.contentContainerView) {
        if (self.selectedViewController && self.selectedViewController != nextVC) {
            [self.selectedViewController willMoveToParentViewController:nil];
            [self.selectedViewController.view removeFromSuperview];
            [self.selectedViewController removeFromParentViewController];
        }
        if (nextVC.parentViewController != self) {
            [self addChildViewController:nextVC];
        }
        nextVC.view.frame = self.contentContainerView.bounds;
        nextVC.view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        if (nextVC.view.superview != self.contentContainerView) {
            [self.contentContainerView addSubview:nextVC.view];
        }
        [nextVC didMoveToParentViewController:self];
        self.selectedViewController = nextVC;
    }

    [self styleChromeForCurrentTheme];
    [self.view setNeedsLayout];

    if (self.onSelectedIndexChanged && nextVC) {
        self.onSelectedIndexChanged(index, nextVC);
    }
}

#pragma mark - Theme

- (void)handleThemeNotification:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (void)applyTheme:(K93Theme *)theme {
    self.currentTheme = theme ?: [K93Theme currentTheme];
    [K93GlassAssetFactory prebakeAssetsForTheme:self.currentTheme];
    if (!self.isViewLoaded) return;

    self.view.backgroundColor = self.currentTheme.canvasColor;
    self.contentContainerView.backgroundColor = self.currentTheme.canvasColor;
    [self styleChromeForCurrentTheme];
    [self setNeedsStatusBarAppearanceUpdate];
}

- (NSString *)displayTitleForTabItem:(K93ShellTabItem *)item {
    NSString *base = item.title ?: @"";
    if (item.badgeText.length > 0) {
        return [NSString stringWithFormat:@"%@ (%@)", base, item.badgeText];
    }
    return base;
}

- (BOOL)shouldShowTabIconsForWidth:(CGFloat)w {
    if (w < 100.0f) return YES;
    return !(w < 820.0f && self.tabItems.count >= 5);
}

- (void)styleChromeForCurrentTheme {
    UIImage *capsuleImg = [K93GlassAssetFactory capsulePillImageForTheme:self.currentTheme];
    UIImage *circleImg  = [K93GlassAssetFactory circleButtonImageForTheme:self.currentTheme];
    UIImage *activeImg  = [K93GlassAssetFactory activeTabPillImageForTheme:self.currentTheme];

    self.leftPillBgView.image = capsuleImg;
    [self.leftPillButton setTitle:self.leftStatusText forState:UIControlStateNormal];
    [self.leftPillButton setTitleColor:self.currentTheme.primaryOnGlassColor forState:UIControlStateNormal];
    if (self.leftStatusIconName.length > 0) {
        UIImage *ic = [K93GlassAssetFactory vectorIconNamed:self.leftStatusIconName
                                                      size:15.0f
                                                     color:self.currentTheme.accentOnGlassColor];
        [self.leftPillButton setImage:ic forState:UIControlStateNormal];
        self.leftPillButton.imageEdgeInsets = UIEdgeInsetsMake(0.0f, 0.0f, 0.0f, 6.0f);
    } else {
        [self.leftPillButton setImage:nil forState:UIControlStateNormal];
        self.leftPillButton.imageEdgeInsets = UIEdgeInsetsZero;
    }
    self.leftPillAccentBar.backgroundColor = self.currentTheme.accentOnGlassColor;
    self.leftPillAccentBar.hidden = !self.leftStatusAccentBarVisible;

    self.centerCapsuleBgView.image = capsuleImg;
    self.activeTabPillBgView.image = activeImg;
    self.activeTabAccentBar.backgroundColor = self.currentTheme.accentOnGlassColor;

    BOOL showIcons = [self shouldShowTabIconsForWidth:CGRectGetWidth(self.view.bounds)];
    for (NSUInteger i = 0; i < self.tabButtons.count && i < self.tabItems.count; i++) {
        UIButton *btn = self.tabButtons[i];
        K93ShellTabItem *item = self.tabItems[i];
        BOOL active = ((NSInteger)i == self.selectedIndex);
        UIColor *fg = active ? self.currentTheme.primaryOnGlassColor : self.currentTheme.secondaryOnGlassColor;
        [btn setTitle:[self displayTitleForTabItem:item] forState:UIControlStateNormal];
        [btn setTitleColor:fg forState:UIControlStateNormal];
        if (showIcons && item.iconName.length > 0) {
            UIImage *ic = [K93GlassAssetFactory vectorIconNamed:item.iconName
                                                          size:15.0f
                                                         color:(active ? self.currentTheme.accentOnGlassColor : self.currentTheme.secondaryOnGlassColor)];
            [btn setImage:ic forState:UIControlStateNormal];
            btn.imageEdgeInsets = UIEdgeInsetsMake(0.0f, 0.0f, 0.0f, 6.0f);
            btn.titleEdgeInsets = UIEdgeInsetsMake(0.0f, 4.0f, 0.0f, 0.0f);
        } else {
            [btn setImage:nil forState:UIControlStateNormal];
            btn.imageEdgeInsets = UIEdgeInsetsZero;
            btn.titleEdgeInsets = UIEdgeInsetsZero;
        }
    }

    for (NSUInteger i = 0; i < self.rightActionButtons.count && i < self.rightActionItems.count; i++) {
        K93ShellActionItem *item = self.rightActionItems[i];
        UIImageView *bg = self.rightActionBgViews[i];
        UIButton *btn = self.rightActionButtons[i];
        bg.image = item.circular ? circleImg : capsuleImg;
        UIColor *fg = item.accentTinted ? self.currentTheme.accentOnGlassColor : self.currentTheme.primaryOnGlassColor;
        [btn setTitleColor:fg forState:UIControlStateNormal];
        if (item.iconName.length > 0) {
            UIImage *ic = [K93GlassAssetFactory vectorIconNamed:item.iconName size:16.0f color:fg];
            [btn setImage:ic forState:UIControlStateNormal];
        } else {
            [btn setImage:nil forState:UIControlStateNormal];
        }
    }
}

#pragma mark - Layout (Zero Truncation on 768 Portrait & 1024 Landscape)

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.view.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.view.bounds));
    if (w < 100.0f || h < 100.0f) return;

    self.contentContainerView.frame = CGRectMake(0.0f, 0.0f, w, h);
    CGAffineTransform savedTransform = self.topChromeContainer.transform;
    self.topChromeContainer.transform = CGAffineTransformIdentity;
    self.topChromeContainer.frame = CGRectMake(0.0f, 0.0f, w, kK93ShellBarY + kK93ShellBarHeight + 8.0f);
    self.topChromeContainer.transform = savedTransform;

    BOOL compactWidth = (w < 820.0f);
    CGFloat tabFontSize = compactWidth && self.tabItems.count >= 5 ? 12.5f : 13.5f;
    UIFont *tabFont = [UIFont fontWithName:@"HelveticaNeue-Medium" size:tabFontSize] ?: [UIFont systemFontOfSize:tabFontSize];

    /* Right cluster total width */
    CGFloat rightTotalW = 0.0f;
    NSMutableArray<NSNumber *> *rightWidths = [NSMutableArray arrayWithCapacity:self.rightActionItems.count];
    for (NSUInteger i = 0; i < self.rightActionItems.count; i++) {
        K93ShellActionItem *item = self.rightActionItems[i];
        CGFloat aw = kK93ShellBarHeight;
        if (!item.circular && item.title.length > 0) {
            CGSize tsz = [item.title sizeWithAttributes:@{ NSFontAttributeName: tabFont }];
            aw = ceilf((float)tsz.width) + (item.iconName.length > 0 ? 44.0f : 26.0f);
            aw = MAX(72.0f, MIN(140.0f, aw));
        }
        [rightWidths addObject:@(aw)];
        if (i > 0) rightTotalW += 8.0f;
        rightTotalW += aw;
    }

    /* Left status pill width */
    BOOL hasLeft = (self.leftStatusText.length > 0 || self.leftStatusIconName.length > 0);
    CGFloat leftW = 0.0f;
    if (hasLeft) {
        CGSize lsz = self.leftStatusText.length > 0
            ? [self.leftStatusText sizeWithAttributes:@{ NSFontAttributeName: tabFont }]
            : CGSizeZero;
        leftW = ceilf((float)lsz.width) + (self.leftStatusIconName.length > 0 ? 46.0f : 28.0f);
        leftW = MAX(88.0f, MIN(156.0f, leftW));
    }

    /* Compute natural zero-truncation width for every tab */
    NSUInteger tabCount = self.tabButtons.count;
    BOOL showIcons = [self shouldShowTabIconsForWidth:w];
    CGFloat horizPad = compactWidth ? 18.0f : 24.0f;
    CGFloat sumTabW = 0.0f;
    NSMutableArray<NSNumber *> *tabWidths = [NSMutableArray arrayWithCapacity:tabCount];
    for (NSUInteger i = 0; i < tabCount; i++) {
        K93ShellTabItem *item = self.tabItems[i];
        UIButton *btn = self.tabButtons[i];
        NSString *dispTitle = [self displayTitleForTabItem:item];
        [btn setTitle:dispTitle forState:UIControlStateNormal];
        btn.titleLabel.font = tabFont;
        CGSize tsz = [dispTitle sizeWithAttributes:@{ NSFontAttributeName: tabFont }];
        BOOL hasIcon = (showIcons && item.iconName.length > 0);
        if (!showIcons) {
            [btn setImage:nil forState:UIControlStateNormal];
            btn.imageEdgeInsets = UIEdgeInsetsZero;
            btn.titleEdgeInsets = UIEdgeInsetsZero;
        } else if (item.iconName.length > 0 && btn.currentImage == nil) {
            BOOL active = ((NSInteger)i == self.selectedIndex);
            UIImage *ic = [K93GlassAssetFactory vectorIconNamed:item.iconName
                                                          size:15.0f
                                                         color:(active ? self.currentTheme.accentOnGlassColor : self.currentTheme.secondaryOnGlassColor)];
            [btn setImage:ic forState:UIControlStateNormal];
            btn.imageEdgeInsets = UIEdgeInsetsMake(0.0f, 0.0f, 0.0f, 6.0f);
            btn.titleEdgeInsets = UIEdgeInsetsMake(0.0f, 4.0f, 0.0f, 0.0f);
        }
        CGFloat tw = ceilf((float)tsz.width) + horizPad + (hasIcon ? 22.0f : 0.0f);
        tw = MAX(72.0f, tw);
        [tabWidths addObject:@(tw)];
        sumTabW += tw;
    }

    CGFloat capsuleW = (tabCount > 0) ? (sumTabW + 8.0f) : 0.0f;
    CGFloat maxRowW = w - kK93ShellEdgePad * 2.0f;

    /* If left pill + center capsule + right actions collide on narrow width, drop icons first, then hide left pill */
    if (hasLeft && (leftW + 12.0f + capsuleW + (rightTotalW > 0.0f ? (12.0f + rightTotalW) : 0.0f) > maxRowW)) {
        hasLeft = NO;
        leftW = 0.0f;
    }
    CGFloat availCenterW = MAX(0.0f, maxRowW - (rightTotalW > 0.0f ? (rightTotalW + 12.0f) : 0.0f));
    if (capsuleW > availCenterW && tabCount > 0 && availCenterW > 16.0f) {
        /* Scale gently while keeping capsule strictly inside availCenterW */
        CGFloat innerAvail = MAX(1.0f, availCenterW - 8.0f);
        CGFloat scale = innerAvail / MAX(1.0f, sumTabW);
        CGFloat minTabW = MIN(48.0f, floorf((float)(innerAvail / (CGFloat)tabCount)));
        sumTabW = 0.0f;
        for (NSUInteger i = 0; i < tabCount; i++) {
            CGFloat scaled = floorf((float)([tabWidths[i] doubleValue] * (double)scale));
            CGFloat clampedW = MAX(minTabW, scaled);
            tabWidths[i] = @(clampedW);
            sumTabW += clampedW;
        }
        if (sumTabW > innerAvail) {
            CGFloat evenW = floorf((float)(innerAvail / (CGFloat)tabCount));
            sumTabW = 0.0f;
            for (NSUInteger i = 0; i < tabCount; i++) {
                tabWidths[i] = @(evenW);
                sumTabW += evenW;
            }
        }
        capsuleW = sumTabW + 8.0f;
    }

    /* Position left pill */
    if (hasLeft) {
        self.leftPillContainer.hidden = NO;
        self.leftPillContainer.frame = CGRectMake(kK93ShellEdgePad, kK93ShellBarY, leftW, kK93ShellBarHeight);
        self.leftPillBgView.frame = self.leftPillContainer.bounds;
        self.leftPillButton.frame = self.leftPillContainer.bounds;
        self.leftPillAccentBar.frame = CGRectMake(floorf((float)((leftW - 28.0f) * 0.5f)), kK93ShellBarHeight - 4.0f, 28.0f, 2.0f);
    } else {
        self.leftPillContainer.hidden = YES;
    }

    /* Position right cluster */
    CGFloat rx = w - kK93ShellEdgePad;
    for (NSInteger i = (NSInteger)self.rightActionContainers.count - 1; i >= 0; i--) {
        CGFloat aw = (CGFloat)[rightWidths[(NSUInteger)i] doubleValue];
        rx -= aw;
        UIView *c = self.rightActionContainers[(NSUInteger)i];
        c.frame = CGRectMake(floorf((float)rx), kK93ShellBarY, aw, kK93ShellBarHeight);
        self.rightActionBgViews[(NSUInteger)i].frame = c.bounds;
        self.rightActionButtons[(NSUInteger)i].frame = c.bounds;
        rx -= 8.0f;
    }

    /* Position center capsule centered in viewport unless nudged by left/right zones */
    if (tabCount > 0) {
        self.centerCapsuleContainer.hidden = NO;
        CGFloat minX = hasLeft ? (kK93ShellEdgePad + leftW + 12.0f) : kK93ShellEdgePad;
        CGFloat maxX = (rightTotalW > 0.0f) ? (w - kK93ShellEdgePad - rightTotalW - 12.0f) : (w - kK93ShellEdgePad);
        CGFloat cx = floorf((float)((w - capsuleW) * 0.5f));
        if (cx < minX) cx = minX;
        if (cx + capsuleW > maxX) cx = MAX(minX, floorf((float)(maxX - capsuleW)));

        self.centerCapsuleContainer.frame = CGRectMake(cx, kK93ShellBarY, capsuleW, kK93ShellBarHeight);
        self.centerCapsuleBgView.frame = self.centerCapsuleContainer.bounds;

        CGFloat tx = 4.0f;
        for (NSUInteger i = 0; i < tabCount; i++) {
            CGFloat tw = (CGFloat)[tabWidths[i] doubleValue];
            UIButton *btn = self.tabButtons[i];
            btn.frame = CGRectMake(tx, 0.0f, tw, kK93ShellBarHeight);
            if ((NSInteger)i == self.selectedIndex) {
                self.activeTabPillBgView.frame = CGRectMake(tx, 4.0f, tw, kK93ShellBarHeight - 8.0f);
                CGFloat barW = MAX(18.0f, MIN(34.0f, tw - 24.0f));
                self.activeTabAccentBar.frame = CGRectMake(tx + floorf((float)((tw - barW) * 0.5f)),
                                                           kK93ShellBarHeight - 6.0f,
                                                           barW,
                                                           2.0f);
            }
            tx += tw;
        }
    } else {
        self.centerCapsuleContainer.hidden = YES;
    }
}

#pragma mark - Actions

- (void)handleTabButtonTapped:(UIButton *)sender {
    [self selectTabAtIndex:sender.tag];
}

- (void)handleLeftPillTapped:(UIButton *)sender {
    if (self.onLeftStatusTapped) {
        self.onLeftStatusTapped(sender);
    }
}

- (void)handleRightActionTapped:(UIButton *)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || idx >= (NSInteger)self.rightActionItems.count) return;
    K93ShellActionItem *item = self.rightActionItems[(NSUInteger)idx];
    if (item.handler) {
        item.handler(sender);
    }
}

- (void)showToast:(NSString *)message iconName:(nullable NSString *)iconName {
    [K93ToastView showInView:self.view
                     message:message
                    iconName:iconName
                       theme:self.currentTheme
                    duration:2.0];
}

@end
