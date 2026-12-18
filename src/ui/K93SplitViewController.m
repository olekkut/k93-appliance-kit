#import "K93SplitViewController.h"
#import <QuartzCore/QuartzCore.h>
#import <math.h>

static const NSTimeInterval kK93SplitDrawerOpenDuration  = 0.22;
static const NSTimeInterval kK93SplitDrawerCloseDuration = 0.18;
static const CGFloat        kK93SplitEdgeSwipeMargin     = 28.0f;
static const CGFloat        kK93SplitMinMasterWidth      = 200.0f;

@protocol K93SplitThemeable <NSObject>
- (void)applyTheme:(K93Theme *)theme;
@end

@interface K93SplitViewController () <UIGestureRecognizerDelegate>
@property (nonatomic, strong) UIView *detailContainerView;
@property (nonatomic, strong) UIView *masterContainerView;
@property (nonatomic, strong, readwrite) UIView *dividerView;
@property (nonatomic, strong, readwrite) UIControl *scrimControl;
@property (nonatomic, strong) UIPanGestureRecognizer *drawerPanGesture;

@property (nonatomic, assign, readwrite) BOOL isLandscapeSplit;
@property (nonatomic, assign, readwrite, getter=isCollapsedToDrawer) BOOL collapsedToDrawer;
@property (nonatomic, assign, readwrite, getter=isDrawerOpen) BOOL drawerOpen;
@property (nonatomic, assign) BOOL hasComputedInitialLayout;
@property (nonatomic, assign) BOOL isDraggingDrawer;
@property (nonatomic, assign) CGFloat dragStartProgress;
@property (nonatomic, assign) CGFloat currentDragProgress;
@end

@implementation K93SplitViewController

- (instancetype)init {
    return [self initWithMasterViewController:nil detailViewController:nil theme:nil];
}

- (instancetype)initWithMasterViewController:(nullable UIViewController *)master
                        detailViewController:(nullable UIViewController *)detail
                                       theme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _masterWidth = 300.0f;
        _splitBreakpointWidth = 820.0f;
        _topContentInset = 0.0f;
        _edgeSwipeEnabled = YES;
        _dismissesDrawerOnScrimTap = YES;
        _masterHiddenInLandscape = NO;
        _isLandscapeSplit = YES;
        _collapsedToDrawer = NO;
        _drawerOpen = NO;
        _hasComputedInitialLayout = NO;
        _masterViewController = master;
        _detailViewController = detail;
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _drawerPanGesture.delegate = nil;
}

- (UIStatusBarStyle)preferredStatusBarStyle {
    return self.theme.statusBarStyle;
}

#pragma mark - Lifecycle

- (void)viewDidLoad {
    [super viewDidLoad];
    self.automaticallyAdjustsScrollViewInsets = NO;

    self.detailContainerView = [[UIView alloc] initWithFrame:self.view.bounds];
    self.detailContainerView.clipsToBounds = YES;
    [self.view addSubview:self.detailContainerView];

    self.scrimControl = [[UIControl alloc] initWithFrame:self.view.bounds];
    self.scrimControl.alpha = 0.0f;
    self.scrimControl.hidden = YES;
    self.scrimControl.accessibilityLabel = @"Dismiss sidebar";
    [self.scrimControl addTarget:self
                          action:@selector(handleScrimTap:)
                forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:self.scrimControl];

    self.masterContainerView = [[UIView alloc] initWithFrame:CGRectZero];
    self.masterContainerView.clipsToBounds = YES;
    [self.view addSubview:self.masterContainerView];

    self.dividerView = [[UIView alloc] initWithFrame:CGRectZero];
    self.dividerView.userInteractionEnabled = NO;
    [self.view addSubview:self.dividerView];

    self.drawerPanGesture = [[UIPanGestureRecognizer alloc] initWithTarget:self
                                                                    action:@selector(handleDrawerPan:)];
    self.drawerPanGesture.delegate = self;
    self.drawerPanGesture.maximumNumberOfTouches = 1;
    [self.view addGestureRecognizer:self.drawerPanGesture];

    if (self.detailViewController) {
        [self attachChildViewController:self.detailViewController toContainer:self.detailContainerView];
    }
    if (self.masterViewController) {
        [self attachChildViewController:self.masterViewController toContainer:self.masterContainerView];
    }

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(handleThemeDidChange:)
                                                 name:K93ThemeDidChangeNotification
                                               object:nil];

    [self applyTheme:self.theme];
    [self layoutPanesForBounds:self.view.bounds];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    if (!self.isDraggingDrawer) {
        [self layoutPanesForBounds:self.view.bounds];
    }
}

- (void)viewWillTransitionToSize:(CGSize)size
       withTransitionCoordinator:(id<UIViewControllerTransitionCoordinator>)coordinator {
    [super viewWillTransitionToSize:size withTransitionCoordinator:coordinator];
    if (self.isDraggingDrawer) {
        self.isDraggingDrawer = NO;
        if (self.drawerPanGesture.enabled) {
            self.drawerPanGesture.enabled = NO;
            self.drawerPanGesture.enabled = YES;
        }
    }
    CGRect targetBounds = CGRectMake(0.0f, 0.0f, size.width, size.height);
    if (coordinator) {
        __weak typeof(self) weakSelf = self;
        [coordinator animateAlongsideTransition:^(id<UIViewControllerTransitionCoordinatorContext> ctx) {
            (void)ctx;
            [weakSelf layoutPanesForBounds:targetBounds];
        } completion:nil];
    } else {
        [self layoutPanesForBounds:targetBounds];
    }
}

#pragma mark - Child Containment Helpers

- (void)detachChildViewController:(nullable UIViewController *)child
                    fromContainer:(nullable UIView *)container {
    if (!child) return;
    if (child.parentViewController == self) {
        [child willMoveToParentViewController:nil];
    }
    if (child.isViewLoaded && (!container || child.view.superview == container)) {
        [child.view removeFromSuperview];
    }
    if (child.parentViewController == self) {
        [child removeFromParentViewController];
    }
}

- (void)attachChildViewController:(nullable UIViewController *)child
                      toContainer:(nullable UIView *)container {
    if (!child || !container) return;
    BOOL needsAdd = (child.parentViewController != self);
    if (needsAdd && child.parentViewController != nil) {
        [child willMoveToParentViewController:nil];
        if (child.isViewLoaded) {
            [child.view removeFromSuperview];
        }
        [child removeFromParentViewController];
    }
    if (needsAdd) {
        [self addChildViewController:child];
    }
    child.view.frame = container.bounds;
    child.view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    if (child.view.superview != container) {
        [container addSubview:child.view];
    }
    if (needsAdd) {
        [child didMoveToParentViewController:self];
    }
    if ([child respondsToSelector:@selector(applyTheme:)]) {
        [(id<K93SplitThemeable>)child applyTheme:self.theme];
    }
}

#pragma mark - Properties

- (void)setMasterViewController:(nullable UIViewController *)masterViewController {
    if (_masterViewController == masterViewController) return;
    UIViewController *oldMaster = _masterViewController;
    _masterViewController = masterViewController;
    BOOL closedDrawer = NO;
    if (!_masterViewController && self.drawerOpen) {
        self.drawerOpen = NO;
        closedDrawer = YES;
    }
    if (self.isViewLoaded) {
        [self detachChildViewController:oldMaster fromContainer:self.masterContainerView];
        [self attachChildViewController:_masterViewController toContainer:self.masterContainerView];
        [self layoutPanesForBounds:self.view.bounds];
    }
    if (closedDrawer) {
        [self notifyDrawerStateChanged:NO];
    }
}

- (void)setDetailViewController:(nullable UIViewController *)detailViewController {
    [self setDetailViewController:detailViewController dismissDrawerAnimated:NO];
}

- (void)setDetailViewController:(nullable UIViewController *)detailViewController
          dismissDrawerAnimated:(BOOL)animated {
    if (_detailViewController != detailViewController) {
        UIViewController *oldDetail = _detailViewController;
        _detailViewController = detailViewController;
        if (self.isViewLoaded) {
            [self detachChildViewController:oldDetail fromContainer:self.detailContainerView];
            [self attachChildViewController:_detailViewController toContainer:self.detailContainerView];
            [self layoutPanesForBounds:self.view.bounds];
        }
    }
    if (self.collapsedToDrawer && self.drawerOpen) {
        [self setDrawerOpen:NO animated:animated];
    }
}

- (void)setMasterWidth:(CGFloat)masterWidth {
    CGFloat clamped = MAX(kK93SplitMinMasterWidth, floorf((float)masterWidth));
    if (fabs((double)(_masterWidth - clamped)) < 0.5) return;
    _masterWidth = clamped;
    if (self.isViewLoaded) {
        [self layoutPanesForBounds:self.view.bounds];
    }
}

- (void)setSplitBreakpointWidth:(CGFloat)splitBreakpointWidth {
    CGFloat clamped = MAX(320.0f, floorf((float)splitBreakpointWidth));
    if (fabs((double)(_splitBreakpointWidth - clamped)) < 0.5) return;
    _splitBreakpointWidth = clamped;
    if (self.isViewLoaded) {
        [self layoutPanesForBounds:self.view.bounds];
    }
}

- (void)setTopContentInset:(CGFloat)topContentInset {
    CGFloat clamped = MAX(0.0f, floorf((float)topContentInset));
    if (fabs((double)(_topContentInset - clamped)) < 0.5) return;
    _topContentInset = clamped;
    if (self.isViewLoaded) {
        [self layoutPanesForBounds:self.view.bounds];
    }
}

- (void)setMasterHiddenInLandscape:(BOOL)masterHiddenInLandscape {
    [self setMasterHiddenInLandscape:masterHiddenInLandscape animated:NO];
}

- (void)setMasterHiddenInLandscape:(BOOL)hidden animated:(BOOL)animated {
    if (_masterHiddenInLandscape == hidden) return;
    _masterHiddenInLandscape = hidden;
    if (!self.isViewLoaded || !self.isLandscapeSplit) return;

    if (animated && self.view.window != nil) {
        CGRect bounds = self.view.bounds;
        CGFloat w = floorf((float)CGRectGetWidth(bounds));
        CGFloat h = floorf((float)CGRectGetHeight(bounds));
        CGFloat topY = MIN(MAX(0.0f, floorf((float)self.topContentInset)), MAX(0.0f, h - 60.0f));
        CGFloat contentH = MAX(1.0f, h - topY);
        CGFloat masterW = [self effectiveMasterWidthForContainerWidth:w isLandscape:YES];
        BOOL showMaster = (self.masterViewController != nil && !hidden);

        if (showMaster) {
            self.masterContainerView.hidden = NO;
            self.dividerView.hidden = NO;
        }
        __weak typeof(self) weakSelf = self;
        [UIView animateWithDuration:kK93SplitDrawerOpenDuration
                              delay:0.0
                            options:(UIViewAnimationOptionCurveEaseOut | UIViewAnimationOptionBeginFromCurrentState)
                         animations:^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            if (showMaster) {
                strongSelf.masterContainerView.frame = CGRectMake(0.0f, topY, masterW, contentH);
                strongSelf.dividerView.frame = CGRectMake(masterW, topY, 1.0f, contentH);
                strongSelf.detailContainerView.frame = CGRectMake(masterW + 1.0f, topY, MAX(1.0f, w - masterW - 1.0f), contentH);
            } else {
                strongSelf.masterContainerView.frame = CGRectMake(-masterW, topY, masterW, contentH);
                strongSelf.dividerView.frame = CGRectMake(-1.0f, topY, 1.0f, contentH);
                strongSelf.detailContainerView.frame = CGRectMake(0.0f, topY, w, contentH);
            }
        } completion:^(BOOL finished) {
            (void)finished;
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (strongSelf && strongSelf.isLandscapeSplit && strongSelf.masterHiddenInLandscape) {
                strongSelf.masterContainerView.hidden = YES;
                strongSelf.dividerView.hidden = YES;
            }
        }];
    } else {
        [self layoutPanesForBounds:self.view.bounds];
    }
}

#pragma mark - Theme

- (void)handleThemeDidChange:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (CGFloat)targetScrimAlpha {
    return self.theme.isEInk ? 0.22f : 0.36f;
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    if (!self.isViewLoaded) return;

    self.view.backgroundColor = self.theme.canvasColor;
    self.masterContainerView.backgroundColor = self.theme.canvasColor;
    self.detailContainerView.backgroundColor = self.theme.canvasColor;
    self.dividerView.backgroundColor = self.theme.hairlineColor;
    self.scrimControl.backgroundColor = [UIColor colorWithWhite:0.0f alpha:[self targetScrimAlpha]];

    if ([self.masterViewController respondsToSelector:@selector(applyTheme:)]) {
        [(id<K93SplitThemeable>)self.masterViewController applyTheme:self.theme];
    }
    if ([self.detailViewController respondsToSelector:@selector(applyTheme:)]) {
        [(id<K93SplitThemeable>)self.detailViewController applyTheme:self.theme];
    }
    [self setNeedsStatusBarAppearanceUpdate];
}

#pragma mark - Layout & Drawer Transitions

- (CGFloat)effectiveMasterWidthForContainerWidth:(CGFloat)w isLandscape:(BOOL)landscape {
    CGFloat maxW = landscape ? floorf((float)(w * 0.50f)) : floorf((float)(w * 0.84f));
    CGFloat minW = MIN(kK93SplitMinMasterWidth, maxW);
    return floorf((float)MAX(minW, MIN(maxW, self.masterWidth)));
}

- (void)applyDrawerProgress:(CGFloat)progress forBounds:(CGRect)bounds {
    CGFloat w = floorf((float)CGRectGetWidth(bounds));
    CGFloat h = floorf((float)CGRectGetHeight(bounds));
    if (w < 60.0f || h < 60.0f) return;

    CGFloat p = MAX(0.0f, MIN(1.0f, progress));
    CGFloat topY = MIN(MAX(0.0f, floorf((float)self.topContentInset)), MAX(0.0f, h - 60.0f));
    CGFloat contentH = MAX(1.0f, h - topY);
    CGFloat drawerW = [self effectiveMasterWidthForContainerWidth:w isLandscape:NO];
    CGFloat masterX = floorf((float)(-drawerW + drawerW * p));

    self.detailContainerView.frame = CGRectMake(0.0f, topY, w, contentH);
    self.scrimControl.frame = CGRectMake(0.0f, topY, w, contentH);
    self.scrimControl.hidden = (p <= 0.001f);
    self.scrimControl.alpha = p;

    self.masterContainerView.frame = CGRectMake(masterX, topY, drawerW, contentH);
    self.masterContainerView.hidden = (p <= 0.001f);

    self.dividerView.frame = CGRectMake(masterX + drawerW, topY, 1.0f, contentH);
    self.dividerView.hidden = (p <= 0.001f);
}

- (void)layoutPanesForBounds:(CGRect)bounds {
    if (!self.isViewLoaded) return;
    CGFloat w = floorf((float)CGRectGetWidth(bounds));
    CGFloat h = floorf((float)CGRectGetHeight(bounds));
    if (w < 60.0f || h < 60.0f) return;

    BOOL landscape = (w >= self.splitBreakpointWidth);
    BOOL modeTransition = (self.hasComputedInitialLayout && landscape != self.isLandscapeSplit);
    BOOL modeChanged = (!self.hasComputedInitialLayout || landscape != self.isLandscapeSplit);
    BOOL wasDrawerOpen = self.drawerOpen;

    self.hasComputedInitialLayout = YES;
    self.isLandscapeSplit = landscape;
    self.collapsedToDrawer = !landscape;

    CGFloat topY = MIN(MAX(0.0f, floorf((float)self.topContentInset)), MAX(0.0f, h - 60.0f));
    CGFloat contentH = MAX(1.0f, h - topY);

    if (landscape) {
        self.drawerOpen = NO;
        self.scrimControl.hidden = YES;
        self.scrimControl.alpha = 0.0f;

        BOOL showMaster = (self.masterViewController != nil && !self.masterHiddenInLandscape);
        if (showMaster) {
            CGFloat masterW = [self effectiveMasterWidthForContainerWidth:w isLandscape:YES];
            self.masterContainerView.hidden = NO;
            self.masterContainerView.frame = CGRectMake(0.0f, topY, masterW, contentH);

            self.dividerView.hidden = NO;
            self.dividerView.frame = CGRectMake(masterW, topY, 1.0f, contentH);

            CGFloat detailX = masterW + 1.0f;
            self.detailContainerView.frame = CGRectMake(detailX, topY, MAX(1.0f, w - detailX), contentH);
        } else {
            CGFloat masterW = [self effectiveMasterWidthForContainerWidth:w isLandscape:YES];
            self.masterContainerView.frame = CGRectMake(-masterW, topY, masterW, contentH);
            self.masterContainerView.hidden = YES;
            self.dividerView.frame = CGRectMake(-1.0f, topY, 1.0f, contentH);
            self.dividerView.hidden = YES;
            self.detailContainerView.frame = CGRectMake(0.0f, topY, w, contentH);
        }
    } else {
        if ((modeTransition && wasDrawerOpen) || !self.masterViewController) {
            self.drawerOpen = NO;
        }
        [self applyDrawerProgress:(self.drawerOpen ? 1.0f : 0.0f) forBounds:bounds];
    }

    if (modeChanged) {
        if (wasDrawerOpen && !self.drawerOpen) {
            [self notifyDrawerStateChanged:NO];
        }
        if ([self.delegate respondsToSelector:@selector(splitViewController:didChangeLayoutMode:)]) {
            [self.delegate splitViewController:self didChangeLayoutMode:landscape];
        }
        if (self.onLayoutModeChanged) {
            self.onLayoutModeChanged(landscape);
        }
    }
}

- (void)notifyDrawerStateChanged:(BOOL)open {
    if ([self.delegate respondsToSelector:@selector(splitViewController:didChangeDrawerOpen:)]) {
        [self.delegate splitViewController:self didChangeDrawerOpen:open];
    }
    if (self.onDrawerStateChanged) {
        self.onDrawerStateChanged(open);
    }
}

- (void)setDrawerOpen:(BOOL)open animated:(BOOL)animated {
    if (!self.isViewLoaded) {
        self.drawerOpen = open;
        return;
    }
    if (!self.collapsedToDrawer) {
        /* In landscape split mode, drawer state stays closed. */
        if (self.drawerOpen) {
            self.drawerOpen = NO;
            [self notifyDrawerStateChanged:NO];
        }
        return;
    }
    if (open && !self.masterViewController) {
        open = NO;
    }

    BOOL changed = (self.drawerOpen != open);
    self.drawerOpen = open;

    if (open) {
        [self.view endEditing:YES];
        self.scrimControl.hidden = NO;
        self.masterContainerView.hidden = NO;
        self.dividerView.hidden = NO;
        [self.view bringSubviewToFront:self.scrimControl];
        [self.view bringSubviewToFront:self.masterContainerView];
        [self.view bringSubviewToFront:self.dividerView];
    }

    CGRect bounds = self.view.bounds;
    CGFloat targetP = open ? 1.0f : 0.0f;

    if (animated && self.view.window != nil) {
        NSTimeInterval dur = open ? kK93SplitDrawerOpenDuration : kK93SplitDrawerCloseDuration;
        UIViewAnimationOptions opts = (open ? UIViewAnimationOptionCurveEaseOut : UIViewAnimationOptionCurveEaseIn)
            | UIViewAnimationOptionBeginFromCurrentState;
        __weak typeof(self) weakSelf = self;
        [UIView animateWithDuration:dur
                              delay:0.0
                            options:opts
                         animations:^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            CGFloat w = floorf((float)CGRectGetWidth(bounds));
            CGFloat h = floorf((float)CGRectGetHeight(bounds));
            CGFloat topY = MIN(MAX(0.0f, floorf((float)strongSelf.topContentInset)), MAX(0.0f, h - 60.0f));
            CGFloat contentH = MAX(1.0f, h - topY);
            CGFloat drawerW = [strongSelf effectiveMasterWidthForContainerWidth:w isLandscape:NO];
            CGFloat masterX = open ? 0.0f : -drawerW;
            strongSelf.masterContainerView.frame = CGRectMake(masterX, topY, drawerW, contentH);
            strongSelf.dividerView.frame = CGRectMake(masterX + drawerW, topY, 1.0f, contentH);
            strongSelf.scrimControl.alpha = targetP;
        } completion:^(BOOL finished) {
            (void)finished;
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            if (!strongSelf.drawerOpen && strongSelf.collapsedToDrawer && !strongSelf.isDraggingDrawer) {
                strongSelf.scrimControl.hidden = YES;
                strongSelf.masterContainerView.hidden = YES;
                strongSelf.dividerView.hidden = YES;
            }
        }];
    } else {
        [self applyDrawerProgress:targetP forBounds:bounds];
    }

    if (changed) {
        [self notifyDrawerStateChanged:open];
    }
}

- (void)toggleDrawerAnimated:(BOOL)animated {
    [self setDrawerOpen:!self.drawerOpen animated:animated];
}

- (void)toggleMasterAnimated:(BOOL)animated {
    if (self.collapsedToDrawer) {
        [self toggleDrawerAnimated:animated];
    } else {
        [self setMasterHiddenInLandscape:!self.masterHiddenInLandscape animated:animated];
    }
}

#pragma mark - Actions & Edge-Swipe Pan Gesture

- (void)handleScrimTap:(id)sender {
    (void)sender;
    if (self.dismissesDrawerOnScrimTap && self.drawerOpen) {
        [self setDrawerOpen:NO animated:YES];
    }
}

- (BOOL)gestureRecognizerShouldBegin:(UIGestureRecognizer *)gestureRecognizer {
    if (gestureRecognizer != self.drawerPanGesture) return YES;
    if (!self.edgeSwipeEnabled || !self.collapsedToDrawer || !self.masterViewController) return NO;

    CGPoint vel = [self.drawerPanGesture velocityInView:self.view];
    if (fabs((double)vel.x) <= fabs((double)vel.y) * 1.15) {
        return NO;
    }

    CGPoint loc = [self.drawerPanGesture locationInView:self.view];
    if (loc.y < self.topContentInset) {
        return NO;
    }

    if (self.drawerOpen) {
        return (vel.x < 0.0f);
    }
    return (loc.x <= kK93SplitEdgeSwipeMargin && vel.x > 0.0f);
}

- (void)handleDrawerPan:(UIPanGestureRecognizer *)pan {
    if (!self.collapsedToDrawer || !self.masterViewController) return;
    CGRect bounds = self.view.bounds;
    CGFloat w = floorf((float)CGRectGetWidth(bounds));
    CGFloat drawerW = MAX(1.0f, [self effectiveMasterWidthForContainerWidth:w isLandscape:NO]);

    switch (pan.state) {
        case UIGestureRecognizerStateBegan: {
            [self.view endEditing:YES];
            self.isDraggingDrawer = YES;
            self.dragStartProgress = self.drawerOpen ? 1.0f : 0.0f;
            self.currentDragProgress = self.dragStartProgress;
            self.scrimControl.hidden = NO;
            self.masterContainerView.hidden = NO;
            self.dividerView.hidden = NO;
            [self.view bringSubviewToFront:self.scrimControl];
            [self.view bringSubviewToFront:self.masterContainerView];
            [self.view bringSubviewToFront:self.dividerView];
            break;
        }
        case UIGestureRecognizerStateChanged: {
            if (!self.isDraggingDrawer) break;
            CGFloat tx = [pan translationInView:self.view].x;
            CGFloat p = MAX(0.0f, MIN(1.0f, self.dragStartProgress + tx / drawerW));
            self.currentDragProgress = p;
            [self applyDrawerProgress:p forBounds:bounds];
            break;
        }
        case UIGestureRecognizerStateEnded:
        case UIGestureRecognizerStateCancelled:
        case UIGestureRecognizerStateFailed: {
            if (!self.isDraggingDrawer) break;
            self.isDraggingDrawer = NO;
            CGFloat vx = [pan velocityInView:self.view].x;
            BOOL shouldOpen = NO;
            if (vx > 320.0f) {
                shouldOpen = YES;
            } else if (vx < -320.0f) {
                shouldOpen = NO;
            } else {
                shouldOpen = (self.currentDragProgress >= 0.42f);
            }
            [self setDrawerOpen:shouldOpen animated:YES];
            break;
        }
        default:
            break;
    }
}

@end

#pragma mark - UIViewController (K93SplitViewController)

@implementation UIViewController (K93SplitViewController)

- (nullable K93SplitViewController *)k93_splitViewController {
    UIViewController *cur = self.parentViewController;
    NSInteger hops = 0;
    while (cur && hops < 8) {
        if ([cur isKindOfClass:[K93SplitViewController class]]) {
            return (K93SplitViewController *)cur;
        }
        cur = cur.parentViewController;
        hops++;
    }
    return nil;
}

@end
