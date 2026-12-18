#import "K93OverlayViewController.h"
#import "K93GlassAssetFactory.h"
#import "K93FrostedBackdrop.h"
#import <QuartzCore/QuartzCore.h>
#import <dlfcn.h>
#import <math.h>
#import <string.h>

static const NSTimeInterval kK93OverlayPresentDuration = 0.18;
static const NSTimeInterval kK93OverlayDismissDuration = 0.14;

static UIImage *k93_checkmarkImageWithColor(UIColor *color) {
    const CGFloat w = 16.0f;
    const CGFloat h = 16.0f;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(w, h), NO, 1.0f);
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (ctx) {
        CGContextSetLineWidth(ctx, 2.0f);
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextSetLineJoin(ctx, kCGLineJoinRound);
        [color setStroke];
        CGContextMoveToPoint(ctx, 2.5f, 8.5f);
        CGContextAddLineToPoint(ctx, 6.5f, 12.5f);
        CGContextAddLineToPoint(ctx, 13.5f, 4.0f);
        CGContextStrokePath(ctx);
    }
    UIImage *img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

static UIImage *k93_solidButtonImage(UIColor *fillColor, UIColor * _Nullable borderColor, CGFloat radius) {
    const CGFloat w = 24.0f;
    const CGFloat h = 24.0f;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(w, h), NO, 1.0f);
    CGRect r = CGRectMake(0.5f, 0.5f, w - 1.0f, h - 1.0f);
    UIBezierPath *path = [UIBezierPath bezierPathWithRoundedRect:r cornerRadius:MAX(1.0f, radius - 0.5f)];
    if (fillColor) {
        [fillColor setFill];
        [path fill];
    }
    if (borderColor) {
        [borderColor setStroke];
        path.lineWidth = 1.0f;
        [path stroke];
    }
    UIImage *raw = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    CGFloat cap = MIN(radius, 10.0f);
    return [raw resizableImageWithCapInsets:UIEdgeInsetsMake(cap, cap, cap, cap)
                               resizingMode:UIImageResizingModeStretch];
}

/* One-shot 1/4-res rounded corner clip for frosted backdrop (avoids CoreAnimation offscreen FBO). */
static UIImage * _Nullable k93_roundedFrostedImage(UIImage * _Nullable cropped,
                                                   CGSize cardSize,
                                                   CGFloat cornerRadius) {
    if (!cropped || !cropped.CGImage || cardSize.width < 8.0f || cardSize.height < 8.0f) {
        return cropped;
    }
    CGFloat w = floorf((float)CGImageGetWidth(cropped.CGImage));
    CGFloat h = floorf((float)CGImageGetHeight(cropped.CGImage));
    if (w < 4.0f || h < 4.0f) return cropped;

    CGFloat scaleX = w / cardSize.width;
    CGFloat scaleY = h / cardSize.height;
    CGFloat r = MAX(1.0f, cornerRadius * MIN(scaleX, scaleY));

    UIGraphicsBeginImageContextWithOptions(CGSizeMake(w, h), NO, 1.0f);
    CGRect rect = CGRectMake(0.0f, 0.0f, w, h);
    [[UIBezierPath bezierPathWithRoundedRect:rect cornerRadius:r] addClip];
    [cropped drawInRect:rect];
    UIImage *rounded = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return rounded ?: cropped;
}

#pragma mark - K93OverlayViewController

@interface K93OverlayViewController ()
@property (nonatomic, strong, readwrite) UIImageView *frostedBackdropImageView;
@property (nonatomic, strong, readwrite) UIControl *scrimControl;
@property (nonatomic, strong, readwrite) UIView *cardContainerView;
@property (nonatomic, strong, readwrite) UIImageView *cardBackgroundImageView;
@property (nonatomic, strong, nullable) UIImage *pendingBackdropImage;
@property (nonatomic, strong, nullable) UIImage *capturedBackdropImage;
@property (nonatomic, assign) K93ThemeMode capturedBackdropThemeMode;
@property (nonatomic, assign) BOOL hasCapturedBackdrop;
@property (nonatomic, assign) CGRect lastCroppedCardFrame;
@property (nonatomic, assign) CGRect lastCroppedBounds;
@property (nonatomic, assign) BOOL didAnimateIn;
@property (nonatomic, assign) BOOL isDismissing;
@property (nonatomic, assign) CGFloat keyboardOverlap;
@end

@implementation K93OverlayViewController

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _usesFrostedBackdrop = YES;
        _clearScrim = NO;
        _dismissesOnBackgroundTap = YES;
        self.modalPresentationStyle = UIModalPresentationOverFullScreen;
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    }
    return self;
}

- (instancetype)init {
    return [self initWithTheme:nil];
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _frostedBackdropImageView.image = nil;
    _pendingBackdropImage = nil;
    _capturedBackdropImage = nil;
}

- (CGFloat)activeScrimAlpha {
    return self.clearScrim ? 0.0f : 0.14f;
}

- (void)setClearScrim:(BOOL)clearScrim {
    _clearScrim = clearScrim;
    if (self.isViewLoaded) {
        [self updateScrimColor];
    }
}

- (void)releaseFrostedBackdrop {
    self.pendingBackdropImage = nil;
    self.capturedBackdropImage = nil;
    self.hasCapturedBackdrop = NO;
    self.lastCroppedCardFrame = CGRectZero;
    self.lastCroppedBounds = CGRectZero;
    self.frostedBackdropImageView.image = nil;
    self.frostedBackdropImageView.hidden = YES;
}

- (UIStatusBarStyle)preferredStatusBarStyle {
    return self.theme.statusBarStyle;
}

- (BOOL)usesPopoverGlassStyle {
    return NO;
}

- (CGFloat)cardCornerRadius {
    return [self usesPopoverGlassStyle] ? 16.0f : 18.0f;
}

- (CGRect)targetCardFrameForContainerBounds:(CGRect)bounds keyboardOverlap:(CGFloat)keyboardOverlap {
    CGFloat w = floorf((float)MIN(360.0f, bounds.size.width - 32.0f));
    CGFloat h = floorf((float)MIN(240.0f, bounds.size.height - keyboardOverlap - 48.0f));
    CGFloat availH = MAX(h + 24.0f, bounds.size.height - keyboardOverlap);
    CGFloat x = floorf((float)((bounds.size.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(28.0f, (availH - h) * 0.5f));
    return CGRectMake(x, y, w, h);
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor clearColor];

    /* Background outside cardContainerView stays 100% sharp & unblurred. */
    self.scrimControl = [[UIControl alloc] initWithFrame:self.view.bounds];
    self.scrimControl.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.scrimControl.alpha = 0.0f;
    [self.scrimControl addTarget:self action:@selector(handleScrimTap:) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:self.scrimControl];

    self.cardContainerView = [[UIView alloc] initWithFrame:CGRectZero];
    self.cardContainerView.backgroundColor = [UIColor clearColor];
    self.cardContainerView.opaque = NO;
    self.cardContainerView.clipsToBounds = YES;
    self.cardContainerView.alpha = 0.0f;
    [self.view addSubview:self.cardContainerView];

    /* Clipped frosted backdrop lives STRICTLY inside cardContainerView. */
    self.frostedBackdropImageView = [[UIImageView alloc] initWithFrame:self.cardContainerView.bounds];
    self.frostedBackdropImageView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.frostedBackdropImageView.contentMode = UIViewContentModeScaleToFill;
    self.frostedBackdropImageView.userInteractionEnabled = NO;
    self.frostedBackdropImageView.hidden = YES;
    self.frostedBackdropImageView.alpha = 1.0f;
    [self.cardContainerView addSubview:self.frostedBackdropImageView];

    self.cardBackgroundImageView = [[UIImageView alloc] initWithFrame:self.cardContainerView.bounds];
    self.cardBackgroundImageView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.cardBackgroundImageView.userInteractionEnabled = NO;
    [self.cardContainerView addSubview:self.cardBackgroundImageView];

    [self applyTheme:self.theme];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];

    /* Reset presentation/dismissal state so re-presenting an overlay works cleanly. */
    self.didAnimateIn = NO;
    self.isDismissing = NO;
    self.cardContainerView.transform = CGAffineTransformIdentity;
    self.cardContainerView.alpha = 1.0f;
    self.scrimControl.alpha = 1.0f;

    if (self.pendingBackdropImage) {
        self.capturedBackdropImage = self.pendingBackdropImage;
        self.capturedBackdropThemeMode = self.theme.mode;
        self.hasCapturedBackdrop = YES;
        self.pendingBackdropImage = nil;
        self.lastCroppedCardFrame = CGRectZero;
        self.lastCroppedBounds = CGRectZero;
    } else if (!self.capturedBackdropImage) {
        self.frostedBackdropImageView.image = nil;
        self.frostedBackdropImageView.hidden = YES;
    }
    [self updateScrimColor];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc removeObserver:self name:UIKeyboardWillChangeFrameNotification object:nil];
    [nc removeObserver:self name:UIKeyboardWillHideNotification object:nil];
    [nc removeObserver:self name:K93ThemeDidChangeNotification object:nil];
    [nc removeObserver:self name:UIAccessibilityReduceTransparencyStatusDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(handleKeyboardNotification:) name:UIKeyboardWillChangeFrameNotification object:nil];
    [nc addObserver:self selector:@selector(handleKeyboardNotification:) name:UIKeyboardWillHideNotification object:nil];
    [nc addObserver:self selector:@selector(handleThemeDidChange:) name:K93ThemeDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(handleThemeDidChange:) name:UIAccessibilityReduceTransparencyStatusDidChangeNotification object:nil];
}

- (void)didReceiveMemoryWarning {
    [super didReceiveMemoryWarning];
    [self releaseFrostedBackdrop];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (self.didAnimateIn) return;
    self.didAnimateIn = YES;

    [self layoutCardContainer];
    self.cardContainerView.transform = CGAffineTransformMakeScale(0.96f, 0.96f);
    self.cardContainerView.alpha = 0.0f;
    self.scrimControl.alpha = 0.0f;

    [UIView animateWithDuration:kK93OverlayPresentDuration
                          delay:0.0
                        options:UIViewAnimationOptionCurveEaseOut | UIViewAnimationOptionAllowUserInteraction
                     animations:^{
        self.scrimControl.alpha = 1.0f;
        self.cardContainerView.alpha = 1.0f;
        self.cardContainerView.transform = CGAffineTransformIdentity;
    } completion:nil];
}

- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    [[NSNotificationCenter defaultCenter] removeObserver:self name:UIKeyboardWillChangeFrameNotification object:nil];
    [[NSNotificationCenter defaultCenter] removeObserver:self name:UIKeyboardWillHideNotification object:nil];
}

- (void)viewDidDisappear:(BOOL)animated {
    [super viewDidDisappear:animated];
    [self releaseFrostedBackdrop];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    self.scrimControl.frame = self.view.bounds;
    [self layoutCardContainer];
}

- (void)viewWillTransitionToSize:(CGSize)size withTransitionCoordinator:(id<UIViewControllerTransitionCoordinator>)coordinator {
    [super viewWillTransitionToSize:size withTransitionCoordinator:coordinator];
    [self releaseFrostedBackdrop];
    [self updateScrimColor];

    [coordinator animateAlongsideTransition:^(id<UIViewControllerTransitionCoordinatorContext> ctx) {
        (void)ctx;
        [self layoutCardContainer];
    } completion:nil];
}

- (void)updateCardFrostedBackdropForTargetFrame:(CGRect)target {
    if (!self.capturedBackdropImage ||
        [K93FrostedBackdrop isBypassedForTheme:self.theme] ||
        CGRectIsEmpty(target) ||
        CGRectIsEmpty(self.view.bounds)) {
        self.frostedBackdropImageView.image = nil;
        self.frostedBackdropImageView.hidden = YES;
        return;
    }
    if (self.frostedBackdropImageView.image != nil &&
        CGRectEqualToRect(target, self.lastCroppedCardFrame) &&
        CGRectEqualToRect(self.view.bounds, self.lastCroppedBounds)) {
        return;
    }
    UIImage *cropped = [K93FrostedBackdrop croppedBackdropImage:self.capturedBackdropImage
                                                   forCardFrame:target
                                              inContainerBounds:self.view.bounds];
    UIImage *rounded = k93_roundedFrostedImage(cropped, target.size, [self cardCornerRadius]);
    self.frostedBackdropImageView.image = rounded;
    self.frostedBackdropImageView.hidden = (rounded == nil);
    self.frostedBackdropImageView.alpha = 1.0f;
    self.lastCroppedCardFrame = target;
    self.lastCroppedBounds = self.view.bounds;
}

- (void)layoutCardContents {
    /* Overridden by subclasses so keyboard-resize animations re-layout card contents cleanly. */
}

- (void)layoutCardContainer {
    CGAffineTransform saved = self.cardContainerView.transform;
    BOOL hasTransform = !CGAffineTransformIsIdentity(saved);
    if (hasTransform) {
        self.cardContainerView.transform = CGAffineTransformIdentity;
    }
    CGRect target = [self targetCardFrameForContainerBounds:self.view.bounds keyboardOverlap:self.keyboardOverlap];
    target.origin.x = floorf((float)target.origin.x);
    target.origin.y = floorf((float)target.origin.y);
    target.size.width = floorf((float)target.size.width);
    target.size.height = floorf((float)target.size.height);
    self.cardContainerView.frame = target;
    self.cardContainerView.clipsToBounds = YES;
    self.frostedBackdropImageView.frame = self.cardContainerView.bounds;
    self.cardBackgroundImageView.frame = self.cardContainerView.bounds;
    [self updateCardFrostedBackdropForTargetFrame:target];
    [self layoutCardContents];
    if (hasTransform) {
        self.cardContainerView.transform = saved;
    }
}

- (void)updateScrimColor {
    self.scrimControl.backgroundColor = [UIColor colorWithWhite:0.0f alpha:self.activeScrimAlpha];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    if (!self.isViewLoaded) return;

    if (self.hasCapturedBackdrop &&
        (self.capturedBackdropThemeMode != self.theme.mode || [K93FrostedBackdrop isBypassedForTheme:self.theme])) {
        [self releaseFrostedBackdrop];
    }

    if ([self usesPopoverGlassStyle]) {
        self.cardBackgroundImageView.image = [K93GlassAssetFactory popoverCardImageForTheme:self.theme];
    } else {
        self.cardBackgroundImageView.image = [K93GlassAssetFactory sheetCardImageForTheme:self.theme];
    }
    [self updateScrimColor];
    [self setNeedsStatusBarAppearanceUpdate];
}

- (void)handleThemeDidChange:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (void)handleBackgroundTapDismiss {
    [self dismissOverlayWithCompletion:nil];
}

- (void)handleScrimTap:(id)sender {
    (void)sender;
    if (!self.dismissesOnBackgroundTap) return;
    [self handleBackgroundTapDismiss];
}

- (void)handleKeyboardNotification:(NSNotification *)note {
    if (!self.isViewLoaded || !self.view.window) return;
    CGRect endFrame = [note.userInfo[UIKeyboardFrameEndUserInfoKey] CGRectValue];
    NSTimeInterval duration = [note.userInfo[UIKeyboardAnimationDurationUserInfoKey] doubleValue];
    if (duration <= 0.0) duration = 0.22;

    CGFloat overlap = 0.0f;
    if (![note.name isEqualToString:UIKeyboardWillHideNotification]) {
        CGRect localEnd = [self.view convertRect:endFrame fromView:nil];
        overlap = MAX(0.0f, CGRectGetMaxY(self.view.bounds) - CGRectGetMinY(localEnd));
    }
    if (fabs((double)(overlap - self.keyboardOverlap)) < 0.5) return;
    self.keyboardOverlap = overlap;

    [UIView animateWithDuration:duration
                          delay:0.0
                        options:UIViewAnimationOptionCurveEaseOut | UIViewAnimationOptionBeginFromCurrentState
                     animations:^{
        [self layoutCardContainer];
    } completion:nil];
}

- (void)captureBackdropFromView:(nullable UIView *)sourceView {
    if (!self.usesFrostedBackdrop || !sourceView || [K93FrostedBackdrop isBypassedForTheme:self.theme]) {
        [self releaseFrostedBackdrop];
        return;
    }
    UIImage *captured = [K93FrostedBackdrop captureFrostedBackdropFromView:sourceView theme:self.theme];
    if (!captured) {
        [self releaseFrostedBackdrop];
        return;
    }
    if (self.isViewLoaded) {
        self.pendingBackdropImage = nil;
        self.capturedBackdropImage = captured;
        self.capturedBackdropThemeMode = self.theme.mode;
        self.hasCapturedBackdrop = YES;
        self.lastCroppedCardFrame = CGRectZero;
        self.lastCroppedBounds = CGRectZero;
        [self layoutCardContainer];
    } else {
        self.pendingBackdropImage = captured;
    }
}

- (void)presentFromViewController:(UIViewController *)presenter {
    [self presentFromViewController:presenter completion:nil];
}

- (void)presentFromViewController:(UIViewController *)presenter
                       completion:(nullable void (^)(void))completion {
    if (!presenter) return;

    self.modalPresentationStyle = UIModalPresentationOverFullScreen;
    UIView *srcView = self.backdropSourceView ?: presenter.view.window ?: presenter.view;
    [self captureBackdropFromView:srcView];

    [presenter presentViewController:self animated:NO completion:completion];
}

- (void)dismissOverlayWithCompletion:(nullable void (^)(void))completion {
    if (self.isDismissing) return;
    self.isDismissing = YES;
    if (self.isViewLoaded) {
        [self.view endEditing:YES];
    }

    void (^onDismissCopy)(void) = [self.onDismiss copy];
    self.onDismiss = nil;

    void (^finishBlock)(void) = ^{
        [self releaseFrostedBackdrop];
        if (self.presentingViewController) {
            [self dismissViewControllerAnimated:NO completion:^{
                if (onDismissCopy) onDismissCopy();
                if (completion) completion();
            }];
        } else {
            if (onDismissCopy) onDismissCopy();
            if (completion) completion();
        }
    };

    if (!self.isViewLoaded || !self.view.window) {
        finishBlock();
        return;
    }

    [UIView animateWithDuration:kK93OverlayDismissDuration
                          delay:0.0
                        options:UIViewAnimationOptionCurveEaseIn
                     animations:^{
        self.scrimControl.alpha = 0.0f;
        self.cardContainerView.alpha = 0.0f;
        self.cardContainerView.transform = CGAffineTransformMakeScale(0.97f, 0.97f);
    } completion:^(BOOL finished) {
        (void)finished;
        finishBlock();
    }];
}

@end

#pragma mark - K93MenuAction

@implementation K93MenuAction

- (instancetype)init {
    self = [super init];
    if (self) {
        _title = @"";
        _style = K93MenuActionStyleDefault;
        _enabled = YES;
    }
    return self;
}

+ (instancetype)actionWithTitle:(NSString *)title
                          style:(K93MenuActionStyle)style
                        handler:(nullable void (^)(void))handler {
    return [self actionWithTitle:title subtitle:nil detailText:nil iconName:nil style:style checked:NO handler:handler];
}

+ (instancetype)actionWithTitle:(NSString *)title
                       iconName:(nullable NSString *)iconName
                          style:(K93MenuActionStyle)style
                        handler:(nullable void (^)(void))handler {
    return [self actionWithTitle:title subtitle:nil detailText:nil iconName:iconName style:style checked:NO handler:handler];
}

+ (instancetype)actionWithTitle:(NSString *)title
                       subtitle:(nullable NSString *)subtitle
                          style:(K93MenuActionStyle)style
                        checked:(BOOL)checked
                        handler:(nullable void (^)(void))handler {
    return [self actionWithTitle:title subtitle:subtitle detailText:nil iconName:nil style:style checked:checked handler:handler];
}

+ (instancetype)actionWithTitle:(NSString *)title
                       subtitle:(nullable NSString *)subtitle
                     detailText:(nullable NSString *)detailText
                          style:(K93MenuActionStyle)style
                        checked:(BOOL)checked
                        handler:(nullable void (^)(void))handler {
    return [self actionWithTitle:title subtitle:subtitle detailText:detailText iconName:nil style:style checked:checked handler:handler];
}

+ (instancetype)actionWithTitle:(NSString *)title
                       subtitle:(nullable NSString *)subtitle
                     detailText:(nullable NSString *)detailText
                       iconName:(nullable NSString *)iconName
                          style:(K93MenuActionStyle)style
                        checked:(BOOL)checked
                        handler:(nullable void (^)(void))handler {
    K93MenuAction *a = [[K93MenuAction alloc] init];
    a.title = title ?: @"";
    a.subtitle = subtitle;
    a.detailText = detailText;
    a.iconName = iconName;
    a.style = style;
    a.checked = checked;
    a.enabled = YES;
    a.handler = handler;
    return a;
}

+ (instancetype)cancelActionWithTitle:(nullable NSString *)title
                              handler:(nullable void (^)(void))handler {
    K93MenuAction *a = [[K93MenuAction alloc] init];
    a.title = (title.length > 0) ? title : @"Cancel";
    a.style = K93MenuActionStyleCancel;
    a.enabled = YES;
    a.handler = handler;
    return a;
}

+ (instancetype)sectionHeaderWithTitle:(NSString *)title {
    K93MenuAction *a = [[K93MenuAction alloc] init];
    a.title = title ?: @"";
    a.sectionHeader = YES;
    a.enabled = NO;
    return a;
}

@end

#pragma mark - K93MenuRowCell

@interface K93MenuRowCell : UITableViewCell
@property (nonatomic, strong) UIImageView *leadingIconView;
@property (nonatomic, assign) BOOL hasLeadingIconColumn;
@property (nonatomic, assign) BOOL isSectionHeaderRow;
@property (nonatomic, assign) BOOL hasSubtitleStyle;
@end

@implementation K93MenuRowCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.contentView.backgroundColor = [UIColor clearColor];
        self.selectedBackgroundView = [[UIView alloc] initWithFrame:CGRectZero];

        _leadingIconView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _leadingIconView.contentMode = UIViewContentModeCenter;
        _leadingIconView.userInteractionEnabled = NO;
        _leadingIconView.hidden = YES;
        [self.contentView addSubview:_leadingIconView];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];

    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    if (w < 40.0f || h < 16.0f) return;

    if (self.isSectionHeaderRow) {
        self.leadingIconView.hidden = YES;
        self.textLabel.frame = CGRectMake(16.0f, floorf((float)((h - 16.0f) * 0.5f)), MAX(40.0f, w - 32.0f), 16.0f);
        self.detailTextLabel.frame = CGRectZero;
        return;
    }

    const CGFloat textX = self.hasLeadingIconColumn ? 36.0f : 16.0f;
    if (self.leadingIconView.image != nil) {
        self.leadingIconView.hidden = NO;
        self.leadingIconView.frame = CGRectMake(14.0f, floorf((float)((h - 16.0f) * 0.5f)), 16.0f, 16.0f);
    } else {
        self.leadingIconView.hidden = YES;
    }

    CGFloat rightPad = (self.accessoryView != nil) ? 8.0f : 16.0f;
    CGFloat availW = MAX(40.0f, w - textX - rightPad);

    if (self.hasSubtitleStyle) {
        self.textLabel.frame = CGRectMake(textX, 9.0f, availW, 20.0f);
        self.detailTextLabel.frame = CGRectMake(textX, 31.0f, availW, 16.0f);
    } else if (self.detailTextLabel.text.length > 0) {
        CGSize dsz = [self.detailTextLabel sizeThatFits:CGSizeMake(availW * 0.50f, 20.0f)];
        CGFloat detailW = ceilf((float)MIN(availW * 0.48f, dsz.width));
        CGFloat titleW = MAX(40.0f, availW - detailW - 8.0f);
        self.textLabel.frame = CGRectMake(textX, floorf((float)((h - 20.0f) * 0.5f)), titleW, 20.0f);
        self.detailTextLabel.frame = CGRectMake(w - rightPad - detailW, floorf((float)((h - 18.0f) * 0.5f)), detailW, 18.0f);
    } else {
        self.textLabel.frame = CGRectMake(textX, floorf((float)((h - 20.0f) * 0.5f)), availW, 20.0f);
        self.detailTextLabel.frame = CGRectZero;
    }
}

@end

#pragma mark - K93MenuSheetController

@interface K93MenuSheetController () <UITableViewDataSource, UITableViewDelegate>
@property (nonatomic, strong) NSMutableArray<K93MenuAction *> *mutableActions;
@property (nonatomic, strong) NSMutableArray<K93MenuAction *> *bodyActions;
@property (nonatomic, strong, nullable) K93MenuAction *cancelAction;
@property (nonatomic, weak, nullable) UIView *anchorView;
@property (nonatomic, assign) CGRect anchorRect;
@property (nonatomic, assign) BOOL hasAnchor;

@property (nonatomic, strong) UIView *headerView;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *messageLabel;
@property (nonatomic, strong) UIView *headerDivider;
@property (nonatomic, strong, readwrite) UITableView *tableView;
@property (nonatomic, strong) UIView *cancelDivider;
@property (nonatomic, strong) UIButton *cancelButton;
@property (nonatomic, strong, nullable) UIImage *checkmarkImage;
@end

@implementation K93MenuSheetController

- (instancetype)initWithTitle:(nullable NSString *)title
                      message:(nullable NSString *)message
                        theme:(nullable K93Theme *)theme {
    self = [super initWithTheme:theme];
    if (self) {
        _menuTitle = [title copy];
        _menuMessage = [message copy];
        _mutableActions = [NSMutableArray array];
        _bodyActions = [NSMutableArray array];
        _preferredWidth = 320.0f;
        _maxHeight = 640.0f;
    }
    return self;
}

- (BOOL)hasAnyActionIcon {
    for (K93MenuAction *a in self.bodyActions) {
        if (!a.isSectionHeader && a.iconName.length > 0) {
            return YES;
        }
    }
    return NO;
}

- (NSArray<K93MenuAction *> *)actions {
    return [self.mutableActions copy];
}

- (void)addAction:(K93MenuAction *)action {
    if (!action) return;
    [self.mutableActions addObject:action];
    if (action.style == K93MenuActionStyleCancel && !self.cancelAction) {
        self.cancelAction = action;
    } else {
        [self.bodyActions addObject:action];
    }
    if (self.isViewLoaded) {
        [self.tableView reloadData];
        [self layoutCardContainer];
        [self layoutMenuContents];
    }
}

- (void)setAnchorView:(nullable UIView *)sourceView rect:(CGRect)sourceRect {
    self.anchorView = sourceView;
    self.anchorRect = sourceRect;
    self.hasAnchor = (sourceView != nil);
}

- (void)setAnchorBarButtonItem:(nullable UIBarButtonItem *)barButtonItem {
    if (!barButtonItem) {
        self.anchorView = nil;
        self.anchorRect = CGRectZero;
        self.hasAnchor = NO;
        return;
    }
    UIView *itemView = barButtonItem.customView;
    if (!itemView) {
        @try {
            id candidate = [barButtonItem valueForKey:@"view"];
            if ([candidate isKindOfClass:[UIView class]]) {
                itemView = (UIView *)candidate;
            }
        } @catch (NSException *ex) {
            (void)ex;
            itemView = nil;
        }
    }
    if (itemView) {
        [self setAnchorView:itemView rect:itemView.bounds];
    } else {
        self.anchorView = nil;
        self.anchorRect = CGRectZero;
        self.hasAnchor = NO;
    }
}

- (BOOL)usesPopoverGlassStyle {
    return self.hasAnchor;
}

+ (instancetype)presentMenuFrom:(UIViewController *)presenter
                          title:(nullable NSString *)title
                        message:(nullable NSString *)message
                        actions:(NSArray<K93MenuAction *> *)actions
                     sourceView:(nullable UIView *)sourceView
                     sourceRect:(CGRect)sourceRect
                          theme:(nullable K93Theme *)theme {
    K93MenuSheetController *menu = [[K93MenuSheetController alloc] initWithTitle:title message:message theme:theme];
    for (K93MenuAction *a in actions) {
        [menu addAction:a];
    }
    if (sourceView) {
        CGRect rect = CGRectIsEmpty(sourceRect) ? sourceView.bounds : sourceRect;
        [menu setAnchorView:sourceView rect:rect];
    }
    [menu presentFromViewController:presenter];
    return menu;
}

+ (instancetype)presentMenuFrom:(UIViewController *)presenter
                          title:(nullable NSString *)title
                        message:(nullable NSString *)message
                        actions:(NSArray<K93MenuAction *> *)actions
                  barButtonItem:(nullable UIBarButtonItem *)barButtonItem
                          theme:(nullable K93Theme *)theme {
    K93MenuSheetController *menu = [[K93MenuSheetController alloc] initWithTitle:title message:message theme:theme];
    for (K93MenuAction *a in actions) {
        [menu addAction:a];
    }
    [menu setAnchorBarButtonItem:barButtonItem];
    [menu presentFromViewController:presenter];
    return menu;
}

- (void)dealloc {
    _tableView.dataSource = nil;
    _tableView.delegate = nil;
}

- (void)viewDidLoad {
    [super viewDidLoad];

    self.headerView = [[UIView alloc] initWithFrame:CGRectZero];
    self.headerView.backgroundColor = [UIColor clearColor];
    [self.cardContainerView addSubview:self.headerView];

    self.titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:16.0f] ?: [UIFont boldSystemFontOfSize:16.0f];
    self.titleLabel.textAlignment = NSTextAlignmentCenter;
    self.titleLabel.numberOfLines = 2;
    self.titleLabel.text = self.menuTitle;
    [self.headerView addSubview:self.titleLabel];

    self.messageLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.messageLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
    self.messageLabel.textAlignment = NSTextAlignmentCenter;
    self.messageLabel.numberOfLines = 3;
    self.messageLabel.text = self.menuMessage;
    [self.headerView addSubview:self.messageLabel];

    self.headerDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [self.cardContainerView addSubview:self.headerDivider];

    self.tableView = [[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStylePlain];
    self.tableView.backgroundColor = [UIColor clearColor];
    self.tableView.opaque = NO;
    self.tableView.dataSource = self;
    self.tableView.delegate = self;
    self.tableView.separatorStyle = UITableViewCellSeparatorStyleSingleLine;
    self.tableView.separatorInset = UIEdgeInsetsMake(0.0f, [self hasAnyActionIcon] ? 36.0f : 16.0f, 0.0f, 16.0f);
    self.tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectZero];
    self.tableView.showsHorizontalScrollIndicator = NO;
    self.tableView.showsVerticalScrollIndicator = YES;
    [self.cardContainerView addSubview:self.tableView];

    self.cancelDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [self.cardContainerView addSubview:self.cancelDivider];

    self.cancelButton = [UIButton buttonWithType:UIButtonTypeCustom];
    self.cancelButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    [self.cancelButton addTarget:self action:@selector(handleCancelTap:) forControlEvents:UIControlEventTouchUpInside];
    [self.cardContainerView addSubview:self.cancelButton];

    [self applyTheme:self.theme];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    [self layoutMenuContents];
    if (self.tableView.scrollEnabled) {
        self.tableView.showsVerticalScrollIndicator = YES;
        [self.tableView flashScrollIndicators];
        __weak typeof(self) weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(220 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            if (weakSelf && weakSelf.tableView.scrollEnabled) {
                [weakSelf.tableView flashScrollIndicators];
            }
        });
    }
}

- (void)applyTheme:(K93Theme *)theme {
    [super applyTheme:theme];
    if (!self.isViewLoaded || !self.tableView) return;

    self.titleLabel.textColor = self.theme.primaryOnGlassColor;
    self.messageLabel.textColor = self.theme.secondaryOnGlassColor;
    self.headerDivider.backgroundColor = self.theme.hairlineColor;
    self.tableView.separatorColor = self.theme.hairlineColor;
    self.tableView.separatorInset = UIEdgeInsetsMake(0.0f, [self hasAnyActionIcon] ? 36.0f : 16.0f, 0.0f, 16.0f);
    self.tableView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;
    self.cancelDivider.backgroundColor = self.theme.hairlineColor;
    [self.cancelButton setTitleColor:self.theme.secondaryOnGlassColor forState:UIControlStateNormal];
    [self.cancelButton setTitleColor:self.theme.primaryOnGlassColor forState:UIControlStateHighlighted];
    self.checkmarkImage = [K93GlassAssetFactory vectorIconNamed:@"check" color:self.theme.accentOnGlassColor]
        ?: k93_checkmarkImageWithColor(self.theme.accentOnGlassColor);
    [self.tableView reloadData];
}

- (CGFloat)rowHeightForAction:(K93MenuAction *)action {
    if (action.isSectionHeader) return 30.0f;
    if (action.subtitle.length > 0) return 56.0f;
    return 46.0f;
}

- (CGFloat)computedHeaderHeightForWidth:(CGFloat)width {
    if (self.menuTitle.length == 0 && self.menuMessage.length == 0) {
        return 0.0f;
    }
    CGFloat innerW = MAX(80.0f, width - 32.0f);
    CGFloat h = 12.0f;
    if (self.menuTitle.length > 0) {
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        h += ceilf((float)sz.height);
    }
    if (self.menuMessage.length > 0) {
        if (self.menuTitle.length > 0) h += 4.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 80.0f)];
        h += ceilf((float)sz.height);
    }
    h += 12.0f;
    return h;
}

- (CGRect)targetCardFrameForContainerBounds:(CGRect)bounds keyboardOverlap:(CGFloat)keyboardOverlap {
    CGFloat w = floorf((float)MIN(self.preferredWidth, bounds.size.width - 32.0f));
    CGFloat headerH = [self computedHeaderHeightForWidth:w];
    CGFloat rowsH = 0.0f;
    for (K93MenuAction *a in self.bodyActions) {
        rowsH += [self rowHeightForAction:a];
    }
    CGFloat cancelH = self.cancelAction ? 47.0f : 0.0f;
    CGFloat padBottom = self.cancelAction ? 4.0f : 8.0f;
    CGFloat padTop = (headerH > 0.0f) ? 2.0f : 6.0f;
    CGFloat naturalH = padTop + headerH + (headerH > 0.0f ? 1.0f : 0.0f) + rowsH + cancelH + padBottom;
    CGFloat maxAllowedH = floorf((float)MIN(self.maxHeight, bounds.size.height - keyboardOverlap - 44.0f));
    CGFloat h = floorf((float)MAX(88.0f, MIN(naturalH, maxAllowedH)));

    if (self.hasAnchor && self.anchorView &&
        (self.anchorView.window || self.anchorView == self.view.superview)) {
        CGRect anchorInSelf = [self.view convertRect:self.anchorRect fromView:self.anchorView];
        CGFloat x = floorf((float)(CGRectGetMidX(anchorInSelf) - w * 0.5f));
        x = MAX(16.0f, MIN(x, bounds.size.width - w - 16.0f));

        CGFloat yBelow = floorf((float)(CGRectGetMaxY(anchorInSelf) + 8.0f));
        CGFloat yAbove = floorf((float)(CGRectGetMinY(anchorInSelf) - h - 8.0f));
        CGFloat maxY = bounds.size.height - keyboardOverlap - h - 16.0f;
        CGFloat y;
        if (yBelow <= maxY) {
            y = yBelow;
        } else if (yAbove >= 28.0f) {
            y = yAbove;
        } else {
            y = MAX(28.0f, MIN(yBelow, maxY));
        }
        return CGRectMake(floorf((float)x), floorf((float)y), w, h);
    }

    CGFloat availH = MAX(h + 32.0f, bounds.size.height - keyboardOverlap);
    CGFloat x = floorf((float)((bounds.size.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(28.0f, (availH - h) * 0.5f));
    return CGRectMake(x, y, w, h);
}

- (void)layoutCardContents {
    [self layoutMenuContents];
}

- (void)layoutMenuContents {
    if (!self.isViewLoaded) return;
    CGRect b = self.cardContainerView.bounds;
    CGFloat w = b.size.width;
    CGFloat h = b.size.height;
    CGFloat y = 0.0f;

    CGFloat headerH = [self computedHeaderHeightForWidth:w];
    if (headerH > 0.0f) {
        y = 2.0f;
        self.headerView.hidden = NO;
        self.headerDivider.hidden = NO;
        self.headerView.frame = CGRectMake(0.0f, y, w, headerH);

        CGFloat innerW = MAX(80.0f, w - 32.0f);
        CGFloat hy = 12.0f;
        if (self.menuTitle.length > 0) {
            self.titleLabel.hidden = NO;
            CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
            self.titleLabel.frame = CGRectMake(16.0f, hy, innerW, ceilf((float)sz.height));
            hy += ceilf((float)sz.height);
        } else {
            self.titleLabel.hidden = YES;
        }
        if (self.menuMessage.length > 0) {
            self.messageLabel.hidden = NO;
            if (self.menuTitle.length > 0) hy += 4.0f;
            CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 80.0f)];
            self.messageLabel.frame = CGRectMake(16.0f, hy, innerW, ceilf((float)sz.height));
        } else {
            self.messageLabel.hidden = YES;
        }
        y += headerH;
        self.headerDivider.frame = CGRectMake(1.0f, y, w - 2.0f, 1.0f);
        y += 1.0f;
    } else {
        self.headerView.hidden = YES;
        self.headerDivider.hidden = YES;
        y = 6.0f;
    }

    CGFloat cancelH = self.cancelAction ? 47.0f : 0.0f;
    CGFloat bottomPad = self.cancelAction ? 4.0f : 8.0f;
    CGFloat tableH = MAX(0.0f, h - y - cancelH - bottomPad);
    self.tableView.frame = CGRectMake(1.0f, y, w - 2.0f, tableH);

    CGFloat totalRowsH = 0.0f;
    for (K93MenuAction *a in self.bodyActions) {
        totalRowsH += [self rowHeightForAction:a];
    }
    BOOL needsScroll = (totalRowsH > tableH + 1.0f);
    self.tableView.scrollEnabled = needsScroll;
    self.tableView.showsVerticalScrollIndicator = needsScroll;
    self.tableView.separatorInset = UIEdgeInsetsMake(0.0f, [self hasAnyActionIcon] ? 36.0f : 16.0f, 0.0f, 16.0f);

    if (self.cancelAction) {
        self.cancelDivider.hidden = NO;
        self.cancelButton.hidden = NO;
        CGFloat cy = h - cancelH - bottomPad;
        self.cancelDivider.frame = CGRectMake(1.0f, cy, w - 2.0f, 1.0f);
        self.cancelButton.frame = CGRectMake(1.0f, cy + 1.0f, w - 2.0f, 46.0f);
        [self.cancelButton setTitle:self.cancelAction.title forState:UIControlStateNormal];
    } else {
        self.cancelDivider.hidden = YES;
        self.cancelButton.hidden = YES;
    }
}

- (void)handleBackgroundTapDismiss {
    [self handleCancelTap:nil];
}

- (void)handleCancelTap:(id)sender {
    (void)sender;
    void (^handler)(void) = [self.cancelAction.handler copy];
    [self dismissOverlayWithCompletion:^{
        if (handler) handler();
    }];
}

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    return (NSInteger)self.bodyActions.count;
}

- (CGFloat)tableView:(UITableView *)tableView heightForRowAtIndexPath:(NSIndexPath *)indexPath {
    (void)tableView;
    if (indexPath.row < 0 || indexPath.row >= (NSInteger)self.bodyActions.count) return 46.0f;
    return [self rowHeightForAction:self.bodyActions[(NSUInteger)indexPath.row]];
}

- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)indexPath {
    K93MenuAction *action = self.bodyActions[(NSUInteger)indexPath.row];
    NSString *reuseId = action.isSectionHeader ? @"K93MenuSectionCell"
                                               : (action.subtitle.length > 0 ? @"K93MenuSubCell" : @"K93MenuRowCell");
    K93MenuRowCell *cell = (K93MenuRowCell *)[tableView dequeueReusableCellWithIdentifier:reuseId];
    if (!cell) {
        UITableViewCellStyle cellStyle = action.subtitle.length > 0 ? UITableViewCellStyleSubtitle
                                                                    : UITableViewCellStyleValue1;
        cell = [[K93MenuRowCell alloc] initWithStyle:cellStyle reuseIdentifier:reuseId];
    }

    cell.selectedBackgroundView.backgroundColor = self.theme.activePillFillColor;
    cell.hasLeadingIconColumn = [self hasAnyActionIcon];
    cell.isSectionHeaderRow = action.isSectionHeader;
    cell.hasSubtitleStyle = (action.subtitle.length > 0);

    if (action.isSectionHeader) {
        cell.leadingIconView.image = nil;
        cell.leadingIconView.hidden = YES;
        cell.textLabel.text = action.title;
        cell.textLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:12.0f] ?: [UIFont boldSystemFontOfSize:12.0f];
        cell.textLabel.textColor = self.theme.secondaryOnGlassColor;
        cell.detailTextLabel.text = nil;
        cell.accessoryView = nil;
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
        cell.userInteractionEnabled = NO;
        [cell setNeedsLayout];
        return cell;
    }

    cell.userInteractionEnabled = action.enabled;
    cell.selectionStyle = action.enabled ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;

    cell.textLabel.text = action.title;
    cell.textLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    UIColor *titleColor = (action.style == K93MenuActionStyleDestructive)
                              ? self.theme.destructiveOnGlassColor
                              : self.theme.primaryOnGlassColor;
    if (!action.enabled) {
        titleColor = [titleColor colorWithAlphaComponent:0.45f];
    }
    cell.textLabel.textColor = titleColor;

    if (action.iconName.length > 0) {
        UIColor *iconColor = (action.style == K93MenuActionStyleDestructive)
            ? self.theme.destructiveOnGlassColor
            : (action.checked ? self.theme.accentOnGlassColor : self.theme.secondaryOnGlassColor);
        if (!action.enabled) {
            iconColor = [iconColor colorWithAlphaComponent:0.45f];
        }
        cell.leadingIconView.image = [K93GlassAssetFactory vectorIconNamed:action.iconName size:16.0f color:iconColor];
        cell.leadingIconView.hidden = (cell.leadingIconView.image == nil);
    } else {
        cell.leadingIconView.image = nil;
        cell.leadingIconView.hidden = YES;
    }

    if (action.subtitle.length > 0) {
        cell.detailTextLabel.text = action.subtitle;
        cell.detailTextLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
        cell.detailTextLabel.textColor = self.theme.secondaryOnGlassColor;
    } else {
        cell.detailTextLabel.text = action.detailText;
        cell.detailTextLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
        cell.detailTextLabel.textColor = self.theme.secondaryOnGlassColor;
    }

    if (action.checked) {
        UIImageView *iv = [[UIImageView alloc] initWithImage:self.checkmarkImage];
        iv.frame = CGRectMake(0.0f, 0.0f, 16.0f, 16.0f);
        cell.accessoryView = iv;
    } else {
        cell.accessoryView = nil;
    }
    [cell setNeedsLayout];
    return cell;
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath {
    [tableView deselectRowAtIndexPath:indexPath animated:YES];
    if (indexPath.row < 0 || indexPath.row >= (NSInteger)self.bodyActions.count) return;
    K93MenuAction *action = self.bodyActions[(NSUInteger)indexPath.row];
    if (action.isSectionHeader || !action.enabled) return;

    void (^handler)(void) = [action.handler copy];
    [self dismissOverlayWithCompletion:^{
        if (handler) handler();
    }];
}

@end

#pragma mark - K93AlertButton

@implementation K93AlertButton

+ (instancetype)buttonWithTitle:(NSString *)title
                          style:(K93AlertButtonStyle)style
                        handler:(nullable void (^)(void))handler {
    K93AlertButton *b = [[K93AlertButton alloc] init];
    b.title = title ?: @"OK";
    b.style = style;
    b.handler = handler;
    return b;
}

@end

#pragma mark - K93AlertSheetController

@interface K93AlertSheetController ()
@property (nonatomic, strong) NSMutableArray<K93AlertButton *> *mutableButtons;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UIScrollView *messageScrollView;
@property (nonatomic, strong) UILabel *messageLabel;
@property (nonatomic, strong) UIView *buttonDivider;
@property (nonatomic, strong) NSMutableArray<UIButton *> *buttonViews;
@property (nonatomic, strong) NSMutableArray<UIView *> *buttonSeparators;
@end

@implementation K93AlertSheetController

- (instancetype)initWithTitle:(nullable NSString *)title
                      message:(nullable NSString *)message
                        theme:(nullable K93Theme *)theme {
    self = [super initWithTheme:theme];
    if (self) {
        _alertTitle = [title copy];
        _alertMessage = [message copy];
        _mutableButtons = [NSMutableArray array];
        _buttonViews = [NSMutableArray array];
        _buttonSeparators = [NSMutableArray array];
        _preferredWidth = 360.0f;
    }
    return self;
}

- (NSArray<K93AlertButton *> *)buttons {
    return [self.mutableButtons copy];
}

- (void)addButton:(K93AlertButton *)button {
    if (!button || self.mutableButtons.count >= 4) return;
    [self.mutableButtons addObject:button];
    if (self.isViewLoaded) {
        [self rebuildButtons];
        [self layoutCardContainer];
        [self layoutAlertContents];
    }
}

+ (instancetype)presentAlertFrom:(UIViewController *)presenter
                           title:(nullable NSString *)title
                         message:(nullable NSString *)message
                         buttons:(NSArray<K93AlertButton *> *)buttons
                           theme:(nullable K93Theme *)theme {
    K93AlertSheetController *alert = [[K93AlertSheetController alloc] initWithTitle:title message:message theme:theme];
    for (K93AlertButton *b in buttons) {
        [alert addButton:b];
    }
    if (alert.buttons.count == 0) {
        [alert addButton:[K93AlertButton buttonWithTitle:@"OK" style:K93AlertButtonStylePrimary handler:nil]];
    }
    [alert presentFromViewController:presenter];
    return alert;
}

+ (instancetype)presentNoticeFrom:(UIViewController *)presenter
                            title:(nullable NSString *)title
                          message:(nullable NSString *)message
                          okTitle:(nullable NSString *)okTitle
                            theme:(nullable K93Theme *)theme
                       completion:(nullable void (^)(void))completion {
    NSString *ok = (okTitle.length > 0) ? okTitle : @"OK";
    K93AlertButton *btn = [K93AlertButton buttonWithTitle:ok style:K93AlertButtonStylePrimary handler:completion];
    return [self presentAlertFrom:presenter title:title message:message buttons:@[btn] theme:theme];
}

+ (instancetype)presentConfirmFrom:(UIViewController *)presenter
                             title:(nullable NSString *)title
                           message:(nullable NSString *)message
                      confirmTitle:(NSString *)confirmTitle
                       destructive:(BOOL)destructive
                       cancelTitle:(nullable NSString *)cancelTitle
                             theme:(nullable K93Theme *)theme
                         onConfirm:(nullable void (^)(void))onConfirm {
    NSString *cancelStr = (cancelTitle.length > 0) ? cancelTitle : @"Cancel";
    K93AlertButton *cancelBtn = [K93AlertButton buttonWithTitle:cancelStr style:K93AlertButtonStyleCancel handler:nil];
    K93AlertButton *confirmBtn = [K93AlertButton buttonWithTitle:(confirmTitle.length > 0 ? confirmTitle : @"Confirm")
                                                           style:(destructive ? K93AlertButtonStyleDestructive : K93AlertButtonStylePrimary)
                                                         handler:onConfirm];
    return [self presentAlertFrom:presenter title:title message:message buttons:@[cancelBtn, confirmBtn] theme:theme];
}

- (void)viewDidLoad {
    [super viewDidLoad];

    self.titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:17.0f] ?: [UIFont boldSystemFontOfSize:17.0f];
    self.titleLabel.textAlignment = NSTextAlignmentCenter;
    self.titleLabel.numberOfLines = 0;
    self.titleLabel.text = self.alertTitle;
    [self.cardContainerView addSubview:self.titleLabel];

    self.messageScrollView = [[UIScrollView alloc] initWithFrame:CGRectZero];
    self.messageScrollView.backgroundColor = [UIColor clearColor];
    self.messageScrollView.showsHorizontalScrollIndicator = NO;
    [self.cardContainerView addSubview:self.messageScrollView];

    self.messageLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.messageLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
    self.messageLabel.textAlignment = NSTextAlignmentCenter;
    self.messageLabel.numberOfLines = 0;
    self.messageLabel.text = self.alertMessage;
    [self.messageScrollView addSubview:self.messageLabel];

    self.buttonDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [self.cardContainerView addSubview:self.buttonDivider];

    [self rebuildButtons];
    [self applyTheme:self.theme];
}

- (BOOL)usesHorizontalButtonRow {
    if (self.mutableButtons.count != 2) return NO;
    K93AlertButton *b0 = self.mutableButtons[0];
    K93AlertButton *b1 = self.mutableButtons[1];
    return (b0.title.length <= 16 && b1.title.length <= 16);
}

- (void)rebuildButtons {
    for (UIButton *b in self.buttonViews) {
        [b removeFromSuperview];
    }
    [self.buttonViews removeAllObjects];
    for (UIView *s in self.buttonSeparators) {
        [s removeFromSuperview];
    }
    [self.buttonSeparators removeAllObjects];

    NSUInteger count = self.mutableButtons.count;
    for (NSUInteger i = 0; i < count; i++) {
        K93AlertButton *model = self.mutableButtons[i];
        UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
        btn.tag = (NSInteger)i;
        [btn setTitle:model.title forState:UIControlStateNormal];
        BOOL bold = (model.style == K93AlertButtonStylePrimary || model.style == K93AlertButtonStyleDestructive);
        btn.titleLabel.font = bold
            ? ([UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f])
            : ([UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f]);
        [btn addTarget:self action:@selector(handleAlertButtonTap:) forControlEvents:UIControlEventTouchUpInside];
        [self.cardContainerView addSubview:btn];
        [self.buttonViews addObject:btn];

        if (i + 1 < count) {
            UIView *sep = [[UIView alloc] initWithFrame:CGRectZero];
            [self.cardContainerView addSubview:sep];
            [self.buttonSeparators addObject:sep];
        }
    }
    [self applyButtonStyles];
}

- (void)applyButtonStyles {
    UIImage *primaryBg = k93_solidButtonImage(self.theme.accentOnGlassColor, nil, 10.0f);
    UIImage *primaryHl = k93_solidButtonImage([self.theme.accentOnGlassColor colorWithAlphaComponent:0.80f], nil, 10.0f);
    UIImage *subtleHl = k93_solidButtonImage(self.theme.activePillFillColor, nil, 10.0f);

    NSUInteger count = MIN(self.mutableButtons.count, self.buttonViews.count);
    for (NSUInteger i = 0; i < count; i++) {
        K93AlertButton *model = self.mutableButtons[i];
        UIButton *btn = self.buttonViews[i];
        if (model.style == K93AlertButtonStylePrimary) {
            [btn setBackgroundImage:primaryBg forState:UIControlStateNormal];
            [btn setBackgroundImage:primaryHl forState:UIControlStateHighlighted];
            [btn setTitleColor:self.theme.onAccentButtonColor forState:UIControlStateNormal];
        } else if (model.style == K93AlertButtonStyleDestructive) {
            [btn setBackgroundImage:nil forState:UIControlStateNormal];
            [btn setBackgroundImage:subtleHl forState:UIControlStateHighlighted];
            [btn setTitleColor:self.theme.destructiveOnGlassColor forState:UIControlStateNormal];
        } else if (model.style == K93AlertButtonStyleCancel) {
            [btn setBackgroundImage:nil forState:UIControlStateNormal];
            [btn setBackgroundImage:subtleHl forState:UIControlStateHighlighted];
            [btn setTitleColor:self.theme.secondaryOnGlassColor forState:UIControlStateNormal];
        } else {
            [btn setBackgroundImage:nil forState:UIControlStateNormal];
            [btn setBackgroundImage:subtleHl forState:UIControlStateHighlighted];
            [btn setTitleColor:self.theme.primaryOnGlassColor forState:UIControlStateNormal];
        }
    }
    for (UIView *sep in self.buttonSeparators) {
        sep.backgroundColor = self.theme.hairlineColor;
    }
}

- (void)applyTheme:(K93Theme *)theme {
    [super applyTheme:theme];
    if (!self.isViewLoaded || !self.titleLabel) return;
    self.titleLabel.textColor = self.theme.primaryOnGlassColor;
    self.messageLabel.textColor = self.theme.secondaryOnGlassColor;
    self.buttonDivider.backgroundColor = self.theme.hairlineColor;
    self.messageScrollView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;
    [self applyButtonStyles];
}

- (CGRect)targetCardFrameForContainerBounds:(CGRect)bounds keyboardOverlap:(CGFloat)keyboardOverlap {
    CGFloat w = floorf((float)MIN(self.preferredWidth, bounds.size.width - 32.0f));
    CGFloat innerW = MAX(100.0f, w - 40.0f);

    CGFloat topH = 20.0f;
    if (self.alertTitle.length > 0) {
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 120.0f)];
        topH += ceilf((float)sz.height);
    }
    if (self.alertMessage.length > 0) {
        if (self.alertTitle.length > 0) topH += 8.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 1200.0f)];
        topH += MIN(ceilf((float)sz.height), 260.0f);
    }
    topH += 20.0f;

    BOOL horiz = [self usesHorizontalButtonRow];
    NSUInteger count = MAX((NSUInteger)1, self.mutableButtons.count);
    CGFloat btnAreaH = horiz ? 68.0f : (10.0f + (CGFloat)count * 46.0f + (CGFloat)(count - 1) * 8.0f + 12.0f);
    CGFloat maxH = floorf((float)(bounds.size.height - keyboardOverlap - 56.0f));
    CGFloat h = floorf((float)MIN(topH + 1.0f + btnAreaH, maxH));
    CGFloat availH = MAX(h + 24.0f, bounds.size.height - keyboardOverlap);
    CGFloat x = floorf((float)((bounds.size.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(28.0f, (availH - h) * 0.5f));
    return CGRectMake(x, y, w, h);
}

- (void)layoutCardContents {
    [self layoutAlertContents];
}

- (void)layoutAlertContents {
    if (!self.isViewLoaded) return;
    CGRect b = self.cardContainerView.bounds;
    CGFloat w = b.size.width;
    CGFloat h = b.size.height;
    CGFloat innerW = MAX(100.0f, w - 40.0f);

    BOOL horiz = [self usesHorizontalButtonRow];
    NSUInteger count = self.buttonViews.count;
    CGFloat btnAreaH = (count == 0) ? 0.0f
                                    : (horiz ? 68.0f : (10.0f + (CGFloat)count * 46.0f + (CGFloat)(count - 1) * 8.0f + 12.0f));

    CGFloat y = 20.0f;
    if (self.alertTitle.length > 0) {
        self.titleLabel.hidden = NO;
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 120.0f)];
        self.titleLabel.frame = CGRectMake(20.0f, y, innerW, ceilf((float)sz.height));
        y += ceilf((float)sz.height);
    } else {
        self.titleLabel.hidden = YES;
    }

    CGFloat dividerY = h - btnAreaH - 1.0f;
    if (self.alertMessage.length > 0) {
        self.messageScrollView.hidden = NO;
        if (self.alertTitle.length > 0) y += 8.0f;
        CGFloat availMsgH = MAX(20.0f, dividerY - y - 16.0f);
        CGSize fullSz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 2000.0f)];
        CGFloat fullH = ceilf((float)fullSz.height);
        self.messageScrollView.frame = CGRectMake(20.0f, y, innerW, MIN(availMsgH, fullH));
        self.messageLabel.frame = CGRectMake(0.0f, 0.0f, innerW, fullH);
        self.messageScrollView.contentSize = CGSizeMake(innerW, fullH);
        self.messageScrollView.scrollEnabled = (fullH > availMsgH + 1.0f);
    } else {
        self.messageScrollView.hidden = YES;
    }

    self.buttonDivider.frame = CGRectMake(1.0f, dividerY, w - 2.0f, 1.0f);

    CGFloat by = dividerY + 1.0f;
    if (horiz && count == 2) {
        CGFloat pad = 16.0f;
        CGFloat gap = 12.0f;
        CGFloat bw = floorf((float)((w - pad * 2.0f - gap) * 0.5f));
        self.buttonViews[0].frame = CGRectMake(pad, by + 12.0f, bw, 44.0f);
        self.buttonViews[1].frame = CGRectMake(pad + bw + gap, by + 12.0f, w - pad * 2.0f - bw - gap, 44.0f);
        for (UIView *sep in self.buttonSeparators) {
            sep.hidden = YES;
        }
    } else {
        CGFloat pad = 16.0f;
        CGFloat curY = by + 10.0f;
        for (NSUInteger i = 0; i < count; i++) {
            self.buttonViews[i].frame = CGRectMake(pad, curY, w - pad * 2.0f, 46.0f);
            curY += 46.0f;
            if (i < self.buttonSeparators.count) {
                UIView *sep = self.buttonSeparators[i];
                sep.hidden = NO;
                sep.frame = CGRectMake(pad, curY + 3.0f, w - pad * 2.0f, 1.0f);
            }
            curY += 8.0f;
        }
    }
}

- (void)handleAlertButtonTap:(UIButton *)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || idx >= (NSInteger)self.mutableButtons.count) return;
    K93AlertButton *model = self.mutableButtons[(NSUInteger)idx];
    void (^handler)(void) = [model.handler copy];
    [self dismissOverlayWithCompletion:^{
        if (handler) handler();
    }];
}

@end

#pragma mark - K93PromptFieldConfig

@implementation K93PromptFieldConfig

- (instancetype)init {
    self = [super init];
    if (self) {
        _keyboardType = UIKeyboardTypeDefault;
        _autocapitalizationType = UITextAutocapitalizationTypeSentences;
        _autocorrectionType = UITextAutocorrectionTypeDefault;
        _secureTextEntry = NO;
        _multiline = NO;
        _clearButtonMode = UITextFieldViewModeWhileEditing;
    }
    return self;
}

+ (instancetype)fieldWithPlaceholder:(nullable NSString *)placeholder
                         initialText:(nullable NSString *)initialText
                        keyboardType:(UIKeyboardType)keyboardType {
    K93PromptFieldConfig *cfg = [[K93PromptFieldConfig alloc] init];
    cfg.placeholder = placeholder;
    cfg.initialText = initialText;
    cfg.keyboardType = keyboardType;
    if (keyboardType == UIKeyboardTypeURL || keyboardType == UIKeyboardTypeEmailAddress ||
        keyboardType == UIKeyboardTypeNumberPad || keyboardType == UIKeyboardTypeDecimalPad) {
        cfg.autocapitalizationType = UITextAutocapitalizationTypeNone;
        cfg.autocorrectionType = UITextAutocorrectionTypeNo;
    }
    return cfg;
}

+ (instancetype)secureFieldWithLabel:(nullable NSString *)label
                         placeholder:(nullable NSString *)placeholder {
    K93PromptFieldConfig *cfg = [[K93PromptFieldConfig alloc] init];
    cfg.label = label;
    cfg.placeholder = placeholder;
    cfg.secureTextEntry = YES;
    cfg.autocapitalizationType = UITextAutocapitalizationTypeNone;
    cfg.autocorrectionType = UITextAutocorrectionTypeNo;
    return cfg;
}

+ (instancetype)multilineFieldWithLabel:(nullable NSString *)label
                            placeholder:(nullable NSString *)placeholder
                            initialText:(nullable NSString *)initialText {
    K93PromptFieldConfig *cfg = [[K93PromptFieldConfig alloc] init];
    cfg.label = label;
    cfg.placeholder = placeholder;
    cfg.initialText = initialText;
    cfg.multiline = YES;
    return cfg;
}

@end

#pragma mark - K93TextInputSheetController

@interface K93TextInputSheetController () <UITextFieldDelegate, UITextViewDelegate>
@property (nonatomic, copy) NSArray<K93PromptFieldConfig *> *fieldConfigs;
@property (nonatomic, strong) NSMutableArray<UILabel *> *fieldLabels;
@property (nonatomic, strong) NSMutableArray<UITextField *> *mutableTextFields;
@property (nonatomic, strong, readwrite, nullable) UITextView *multilineTextView;
@property (nonatomic, strong, nullable) UILabel *multilinePlaceholderLabel;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *messageLabel;
@property (nonatomic, strong) UIView *buttonDivider;
@property (nonatomic, strong) UIButton *cancelButton;
@property (nonatomic, strong) UIButton *confirmButton;
@property (nonatomic, assign) BOOL didFocusFirstField;
@property (nonatomic, assign) BOOL isMultilineMode;
@end

@implementation K93TextInputSheetController

- (instancetype)initWithTitle:(nullable NSString *)title
                      message:(nullable NSString *)message
                       fields:(NSArray<K93PromptFieldConfig *> *)fields
                 confirmTitle:(nullable NSString *)confirmTitle
                  cancelTitle:(nullable NSString *)cancelTitle
                        theme:(nullable K93Theme *)theme {
    self = [super initWithTheme:theme];
    if (self) {
        _promptTitle = [title copy];
        _promptMessage = [message copy];
        if (fields.count > 2) {
            _fieldConfigs = [[fields subarrayWithRange:NSMakeRange(0, 2)] copy];
        } else if (fields.count == 0) {
            _fieldConfigs = @[[K93PromptFieldConfig fieldWithPlaceholder:nil initialText:nil keyboardType:UIKeyboardTypeDefault]];
        } else {
            _fieldConfigs = [fields copy];
        }
        _isMultilineMode = (_fieldConfigs.count == 1 && _fieldConfigs[0].multiline);
        _confirmTitle = (confirmTitle.length > 0) ? [confirmTitle copy] : @"OK";
        _cancelTitle = (cancelTitle.length > 0) ? [cancelTitle copy] : @"Cancel";
        _preferredWidth = _isMultilineMode ? 440.0f : 380.0f;
        _fieldLabels = [NSMutableArray array];
        _mutableTextFields = [NSMutableArray array];
    }
    return self;
}

- (void)dealloc {
    for (UITextField *tf in _mutableTextFields) {
        tf.delegate = nil;
    }
    _multilineTextView.delegate = nil;
}

- (NSArray<UITextField *> *)textFields {
    return [self.mutableTextFields copy];
}

+ (instancetype)presentPromptFrom:(UIViewController *)presenter
                            title:(nullable NSString *)title
                          message:(nullable NSString *)message
                      placeholder:(nullable NSString *)placeholder
                      initialText:(nullable NSString *)initialText
                     keyboardType:(UIKeyboardType)keyboardType
                     confirmTitle:(nullable NSString *)confirmTitle
                            theme:(nullable K93Theme *)theme
                         onSubmit:(void (^)(NSString *value))onSubmit {
    K93PromptFieldConfig *cfg = [K93PromptFieldConfig fieldWithPlaceholder:placeholder
                                                               initialText:initialText
                                                              keyboardType:keyboardType];
    K93TextInputSheetController *prompt = [[K93TextInputSheetController alloc] initWithTitle:title
                                                                                     message:message
                                                                                      fields:@[cfg]
                                                                                confirmTitle:confirmTitle
                                                                                 cancelTitle:@"Cancel"
                                                                                       theme:theme];
    prompt.onSubmit = ^(NSArray<NSString *> *values) {
        if (onSubmit) {
            onSubmit(values.count > 0 ? values[0] : @"");
        }
    };
    [prompt presentFromViewController:presenter];
    return prompt;
}

+ (instancetype)presentSecurePromptFrom:(UIViewController *)presenter
                                  title:(nullable NSString *)title
                                message:(nullable NSString *)message
                            placeholder:(nullable NSString *)placeholder
                           confirmTitle:(nullable NSString *)confirmTitle
                                  theme:(nullable K93Theme *)theme
                               onSubmit:(void (^)(NSString *value))onSubmit {
    K93PromptFieldConfig *cfg = [K93PromptFieldConfig secureFieldWithLabel:nil placeholder:placeholder];
    K93TextInputSheetController *prompt = [[K93TextInputSheetController alloc] initWithTitle:title
                                                                                     message:message
                                                                                      fields:@[cfg]
                                                                                confirmTitle:confirmTitle
                                                                                 cancelTitle:@"Cancel"
                                                                                       theme:theme];
    prompt.onSubmit = ^(NSArray<NSString *> *values) {
        if (onSubmit) {
            onSubmit(values.count > 0 ? values[0] : @"");
        }
    };
    [prompt presentFromViewController:presenter];
    return prompt;
}

+ (instancetype)presentMultilinePromptFrom:(UIViewController *)presenter
                                     title:(nullable NSString *)title
                                   message:(nullable NSString *)message
                               placeholder:(nullable NSString *)placeholder
                               initialText:(nullable NSString *)initialText
                              confirmTitle:(nullable NSString *)confirmTitle
                                     theme:(nullable K93Theme *)theme
                                  onSubmit:(void (^)(NSString *value))onSubmit {
    K93PromptFieldConfig *cfg = [K93PromptFieldConfig multilineFieldWithLabel:nil
                                                                  placeholder:placeholder
                                                                  initialText:initialText];
    K93TextInputSheetController *prompt = [[K93TextInputSheetController alloc] initWithTitle:title
                                                                                     message:message
                                                                                      fields:@[cfg]
                                                                                confirmTitle:confirmTitle
                                                                                 cancelTitle:@"Cancel"
                                                                                       theme:theme];
    prompt.onSubmit = ^(NSArray<NSString *> *values) {
        if (onSubmit) {
            onSubmit(values.count > 0 ? values[0] : @"");
        }
    };
    [prompt presentFromViewController:presenter];
    return prompt;
}

+ (instancetype)presentTwoFieldPromptFrom:(UIViewController *)presenter
                                    title:(nullable NSString *)title
                                  message:(nullable NSString *)message
                               firstField:(K93PromptFieldConfig *)firstField
                              secondField:(K93PromptFieldConfig *)secondField
                             confirmTitle:(nullable NSString *)confirmTitle
                                    theme:(nullable K93Theme *)theme
                                 onSubmit:(void (^)(NSString *firstValue, NSString *secondValue))onSubmit {
    K93PromptFieldConfig *f1 = firstField ?: [K93PromptFieldConfig fieldWithPlaceholder:nil initialText:nil keyboardType:UIKeyboardTypeDefault];
    K93PromptFieldConfig *f2 = secondField ?: [K93PromptFieldConfig fieldWithPlaceholder:nil initialText:nil keyboardType:UIKeyboardTypeDefault];
    K93TextInputSheetController *prompt = [[K93TextInputSheetController alloc] initWithTitle:title
                                                                                     message:message
                                                                                      fields:@[f1, f2]
                                                                                confirmTitle:confirmTitle
                                                                                 cancelTitle:@"Cancel"
                                                                                       theme:theme];
    prompt.onSubmit = ^(NSArray<NSString *> *values) {
        if (onSubmit) {
            NSString *v1 = values.count > 0 ? values[0] : @"";
            NSString *v2 = values.count > 1 ? values[1] : @"";
            onSubmit(v1, v2);
        }
    };
    [prompt presentFromViewController:presenter];
    return prompt;
}

- (void)viewDidLoad {
    [super viewDidLoad];

    self.titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:17.0f] ?: [UIFont boldSystemFontOfSize:17.0f];
    self.titleLabel.textAlignment = NSTextAlignmentCenter;
    self.titleLabel.numberOfLines = 0;
    self.titleLabel.text = self.promptTitle;
    [self.cardContainerView addSubview:self.titleLabel];

    self.messageLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.messageLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
    self.messageLabel.textAlignment = NSTextAlignmentCenter;
    self.messageLabel.numberOfLines = 0;
    self.messageLabel.text = self.promptMessage;
    [self.cardContainerView addSubview:self.messageLabel];

    if (self.isMultilineMode) {
        K93PromptFieldConfig *cfg = self.fieldConfigs[0];
        UILabel *lbl = [[UILabel alloc] initWithFrame:CGRectZero];
        lbl.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
        lbl.text = cfg.label;
        lbl.hidden = (cfg.label.length == 0);
        [self.cardContainerView addSubview:lbl];
        [self.fieldLabels addObject:lbl];

        UITextView *tv = [[UITextView alloc] initWithFrame:CGRectZero];
        tv.delegate = self;
        tv.font = [UIFont fontWithName:@"HelveticaNeue" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
        /* Avoid layer.cornerRadius on scrolling UITextView (implicit clipsToBounds=YES triggers SGX543 offscreen FBO). */
        tv.layer.cornerRadius = 0.0f;
        tv.layer.borderWidth = 1.0f;
        tv.textContainerInset = UIEdgeInsetsMake(10.0f, 8.0f, 10.0f, 8.0f);
        tv.text = cfg.initialText ?: @"";
        tv.keyboardType = cfg.keyboardType;
        tv.autocapitalizationType = cfg.autocapitalizationType;
        tv.autocorrectionType = cfg.autocorrectionType;
        tv.keyboardAppearance = self.theme.isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceDefault;
        [self.cardContainerView addSubview:tv];
        self.multilineTextView = tv;

        UILabel *ph = [[UILabel alloc] initWithFrame:CGRectZero];
        ph.font = tv.font;
        ph.text = cfg.placeholder;
        ph.numberOfLines = 2;
        ph.userInteractionEnabled = NO;
        ph.hidden = (tv.text.length > 0 || cfg.placeholder.length == 0);
        [self.cardContainerView addSubview:ph];
        self.multilinePlaceholderLabel = ph;
    } else {
        NSUInteger count = self.fieldConfigs.count;
        for (NSUInteger i = 0; i < count; i++) {
            K93PromptFieldConfig *cfg = self.fieldConfigs[i];

            UILabel *lbl = [[UILabel alloc] initWithFrame:CGRectZero];
            lbl.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
            lbl.text = cfg.label;
            lbl.hidden = (cfg.label.length == 0);
            [self.cardContainerView addSubview:lbl];
            [self.fieldLabels addObject:lbl];

            UITextField *tf = [[UITextField alloc] initWithFrame:CGRectZero];
            tf.tag = (NSInteger)i;
            tf.delegate = self;
            tf.font = [UIFont fontWithName:@"HelveticaNeue" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
            tf.borderStyle = UITextBorderStyleNone;
            tf.layer.cornerRadius = 8.0f;
            tf.layer.borderWidth = 1.0f;
            tf.leftView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 10.0f, 44.0f)];
            tf.leftViewMode = UITextFieldViewModeAlways;
            tf.rightView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 8.0f, 44.0f)];
            tf.rightViewMode = UITextFieldViewModeUnlessEditing;
            tf.text = cfg.initialText;
            tf.keyboardType = cfg.keyboardType;
            tf.autocapitalizationType = cfg.autocapitalizationType;
            tf.autocorrectionType = cfg.autocorrectionType;
            tf.secureTextEntry = cfg.secureTextEntry;
            tf.clearButtonMode = cfg.clearButtonMode;
            tf.returnKeyType = (i + 1 < count) ? UIReturnKeyNext : UIReturnKeyDone;
            tf.keyboardAppearance = self.theme.isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceDefault;
            [self.cardContainerView addSubview:tf];
            [self.mutableTextFields addObject:tf];
        }
    }

    self.buttonDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [self.cardContainerView addSubview:self.buttonDivider];

    self.cancelButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.cancelButton setTitle:self.cancelTitle forState:UIControlStateNormal];
    self.cancelButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    [self.cancelButton addTarget:self action:@selector(handleCancelTap:) forControlEvents:UIControlEventTouchUpInside];
    [self.cardContainerView addSubview:self.cancelButton];

    self.confirmButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.confirmButton setTitle:self.confirmTitle forState:UIControlStateNormal];
    self.confirmButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f];
    [self.confirmButton addTarget:self action:@selector(handleConfirmTap:) forControlEvents:UIControlEventTouchUpInside];
    [self.cardContainerView addSubview:self.confirmButton];

    [self applyTheme:self.theme];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (!self.didFocusFirstField && self.view.window != nil) {
        self.didFocusFirstField = YES;
        if (self.isMultilineMode) {
            [self.multilineTextView becomeFirstResponder];
        } else if (self.mutableTextFields.count > 0) {
            [self.mutableTextFields[0] becomeFirstResponder];
        }
    }
}

- (void)applyTheme:(K93Theme *)theme {
    [super applyTheme:theme];
    if (!self.isViewLoaded || !self.titleLabel) return;

    self.titleLabel.textColor = self.theme.primaryOnGlassColor;
    self.messageLabel.textColor = self.theme.secondaryOnGlassColor;
    self.buttonDivider.backgroundColor = self.theme.hairlineColor;

    UIKeyboardAppearance kbApp = self.theme.isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceDefault;
    UIColor *fieldBg = self.theme.isEInk
        ? [UIColor whiteColor]
        : (self.theme.isDark ? [UIColor colorWithWhite:1.0f alpha:0.08f] : [UIColor colorWithWhite:0.0f alpha:0.05f]);
    UIColor *fieldBorder = self.theme.isEInk ? [UIColor blackColor] : self.theme.hairlineColor;

    for (UILabel *lbl in self.fieldLabels) {
        lbl.textColor = self.theme.secondaryOnGlassColor;
    }

    if (self.isMultilineMode && self.multilineTextView) {
        self.multilineTextView.keyboardAppearance = kbApp;
        self.multilineTextView.textColor = self.theme.primaryOnGlassColor;
        self.multilineTextView.tintColor = self.theme.accentOnGlassColor;
        self.multilineTextView.backgroundColor = fieldBg;
        self.multilineTextView.layer.borderColor = fieldBorder.CGColor;
        self.multilinePlaceholderLabel.textColor = self.theme.secondaryOnGlassColor;
    } else {
        for (NSUInteger i = 0; i < self.mutableTextFields.count; i++) {
            UITextField *tf = self.mutableTextFields[i];
            K93PromptFieldConfig *cfg = self.fieldConfigs[i];
            tf.keyboardAppearance = kbApp;
            tf.textColor = self.theme.primaryOnGlassColor;
            tf.tintColor = self.theme.accentOnGlassColor;
            tf.backgroundColor = fieldBg;
            tf.layer.borderColor = fieldBorder.CGColor;
            if (cfg.placeholder.length > 0) {
                tf.attributedPlaceholder = [[NSAttributedString alloc] initWithString:cfg.placeholder
                                                                           attributes:@{
                    NSForegroundColorAttributeName: self.theme.secondaryOnGlassColor
                }];
            } else {
                tf.attributedPlaceholder = nil;
            }
        }
    }

    UIImage *subtleHl = k93_solidButtonImage(self.theme.activePillFillColor, nil, 10.0f);
    [self.cancelButton setTitleColor:self.theme.secondaryOnGlassColor forState:UIControlStateNormal];
    [self.cancelButton setBackgroundImage:subtleHl forState:UIControlStateHighlighted];

    if (self.destructiveConfirm) {
        [self.confirmButton setBackgroundImage:nil forState:UIControlStateNormal];
        [self.confirmButton setBackgroundImage:subtleHl forState:UIControlStateHighlighted];
        [self.confirmButton setTitleColor:self.theme.destructiveOnGlassColor forState:UIControlStateNormal];
    } else {
        UIImage *primaryBg = k93_solidButtonImage(self.theme.accentOnGlassColor, nil, 10.0f);
        UIImage *primaryHl = k93_solidButtonImage([self.theme.accentOnGlassColor colorWithAlphaComponent:0.80f], nil, 10.0f);
        [self.confirmButton setBackgroundImage:primaryBg forState:UIControlStateNormal];
        [self.confirmButton setBackgroundImage:primaryHl forState:UIControlStateHighlighted];
        [self.confirmButton setTitleColor:self.theme.onAccentButtonColor forState:UIControlStateNormal];
    }
}

- (CGRect)targetCardFrameForContainerBounds:(CGRect)bounds keyboardOverlap:(CGFloat)keyboardOverlap {
    CGFloat w = floorf((float)MIN(self.preferredWidth, bounds.size.width - 32.0f));
    CGFloat innerW = MAX(120.0f, w - 40.0f);
    CGFloat h = 20.0f;
    if (self.promptTitle.length > 0) {
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 80.0f)];
        h += ceilf((float)sz.height);
    }
    if (self.promptMessage.length > 0) {
        if (self.promptTitle.length > 0) h += 6.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 120.0f)];
        h += ceilf((float)sz.height);
    }
    h += 14.0f;

    if (self.isMultilineMode) {
        if (self.fieldConfigs.count > 0 && self.fieldConfigs[0].label.length > 0) {
            h += 18.0f;
        }
        h += 120.0f;
    } else {
        for (NSUInteger i = 0; i < self.fieldConfigs.count; i++) {
            if (i > 0) h += 10.0f;
            if (self.fieldConfigs[i].label.length > 0) h += 18.0f;
            h += 44.0f;
        }
    }
    h += 18.0f + 1.0f + 68.0f;

    CGFloat maxH = floorf((float)(bounds.size.height - keyboardOverlap - 48.0f));
    h = floorf((float)MIN(h, maxH));
    CGFloat availH = MAX(h + 24.0f, bounds.size.height - keyboardOverlap);
    CGFloat x = floorf((float)((bounds.size.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(28.0f, (availH - h) * 0.5f));
    return CGRectMake(x, y, w, h);
}

- (void)layoutCardContents {
    [self layoutPromptContents];
}

- (void)layoutPromptContents {
    if (!self.isViewLoaded) return;
    CGRect b = self.cardContainerView.bounds;
    CGFloat w = b.size.width;
    CGFloat h = b.size.height;
    CGFloat innerW = MAX(100.0f, w - 40.0f);
    CGFloat dividerY = MAX(80.0f, h - 69.0f);
    CGFloat y = 18.0f;

    if (self.promptTitle.length > 0) {
        self.titleLabel.hidden = NO;
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 64.0f)];
        self.titleLabel.frame = CGRectMake(20.0f, y, innerW, ceilf((float)sz.height));
        y += ceilf((float)sz.height);
    } else {
        self.titleLabel.hidden = YES;
    }

    if (self.promptMessage.length > 0) {
        self.messageLabel.hidden = NO;
        if (self.promptTitle.length > 0) y += 4.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 88.0f)];
        self.messageLabel.frame = CGRectMake(20.0f, y, innerW, ceilf((float)sz.height));
        y += ceilf((float)sz.height);
    } else {
        self.messageLabel.hidden = YES;
    }
    y += 12.0f;

    if (self.isMultilineMode && self.multilineTextView) {
        UILabel *lbl = self.fieldLabels.count > 0 ? self.fieldLabels[0] : nil;
        if (lbl && !lbl.hidden) {
            lbl.frame = CGRectMake(20.0f, y, innerW, 16.0f);
            y += 18.0f;
        }
        CGFloat tvH = MAX(44.0f, dividerY - y - 12.0f);
        self.multilineTextView.frame = CGRectMake(20.0f, y, innerW, tvH);
        self.multilinePlaceholderLabel.frame = CGRectMake(32.0f, y + 10.0f, MAX(40.0f, innerW - 24.0f), MIN(38.0f, MAX(18.0f, tvH - 12.0f)));
    } else if (self.mutableTextFields.count > 0) {
        NSUInteger n = self.mutableTextFields.count;
        CGFloat totalLabelH = 0.0f;
        for (NSUInteger i = 0; i < n; i++) {
            if (!self.fieldLabels[i].hidden) totalLabelH += 18.0f;
        }
        CGFloat availForFields = MAX(32.0f, dividerY - y - 10.0f);
        CGFloat gap = (n > 1) ? 10.0f : 0.0f;
        CGFloat tfH = 44.0f;
        if (totalLabelH + (CGFloat)n * tfH + (CGFloat)(n > 1 ? n - 1 : 0) * gap > availForFields) {
            gap = (n > 1) ? 4.0f : 0.0f;
            CGFloat rem = MAX(28.0f * (CGFloat)n, availForFields - totalLabelH - (CGFloat)(n > 1 ? n - 1 : 0) * gap);
            tfH = MAX(28.0f, MIN(44.0f, floorf((float)(rem / (CGFloat)n))));
        }
        for (NSUInteger i = 0; i < n; i++) {
            if (i > 0) y += gap;
            UILabel *lbl = self.fieldLabels[i];
            if (!lbl.hidden) {
                lbl.frame = CGRectMake(20.0f, y, innerW, 16.0f);
                y += 18.0f;
            }
            UITextField *tf = self.mutableTextFields[i];
            CGFloat maxH = MAX(24.0f, dividerY - y - 6.0f);
            CGFloat hUsed = MIN(tfH, maxH);
            tf.frame = CGRectMake(20.0f, y, innerW, hUsed);
            y += hUsed;
        }
    }

    self.buttonDivider.frame = CGRectMake(1.0f, dividerY, w - 2.0f, 1.0f);

    CGFloat pad = 16.0f;
    CGFloat gap = 12.0f;
    CGFloat bw = floorf((float)((w - pad * 2.0f - gap) * 0.5f));
    self.cancelButton.frame = CGRectMake(pad, dividerY + 13.0f, bw, 44.0f);
    self.confirmButton.frame = CGRectMake(pad + bw + gap, dividerY + 13.0f, w - pad * 2.0f - bw - gap, 44.0f);
}

- (void)handleBackgroundTapDismiss {
    [self handleCancelTap:nil];
}

- (void)textViewDidChange:(UITextView *)textView {
    if (self.multilinePlaceholderLabel) {
        self.multilinePlaceholderLabel.hidden = (textView.text.length > 0);
    }
}

- (void)handleCancelTap:(id)sender {
    (void)sender;
    void (^cancelBlock)(void) = [self.onCancel copy];
    [self dismissOverlayWithCompletion:^{
        if (cancelBlock) cancelBlock();
    }];
}

- (void)handleConfirmTap:(id)sender {
    (void)sender;
    NSMutableArray<NSString *> *values = [NSMutableArray array];
    if (self.isMultilineMode && self.multilineTextView) {
        [values addObject:self.multilineTextView.text ?: @""];
    } else {
        for (UITextField *tf in self.mutableTextFields) {
            [values addObject:tf.text ?: @""];
        }
    }
    void (^submitBlock)(NSArray<NSString *> *) = [self.onSubmit copy];
    [self dismissOverlayWithCompletion:^{
        if (submitBlock) submitBlock(values);
    }];
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField {
    NSUInteger idx = (NSUInteger)textField.tag;
    if (idx + 1 < self.mutableTextFields.count) {
        [self.mutableTextFields[idx + 1] becomeFirstResponder];
    } else {
        [self handleConfirmTap:textField];
    }
    return YES;
}

@end

#pragma mark - K93CredentialsPromptSheet

@interface K93CredentialsPromptSheet () <UITextFieldDelegate>
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UIView *errorBannerView;
@property (nonatomic, strong) UILabel *errorBannerLabel;
@property (nonatomic, strong) UILabel *usernameFieldLabel;
@property (nonatomic, strong, readwrite, nullable) UITextField *usernameTextField;
@property (nonatomic, strong) UILabel *passwordFieldLabel;
@property (nonatomic, strong, readwrite) UITextField *passwordTextField;
@property (nonatomic, strong) UILabel *rememberLabel;
@property (nonatomic, strong, readwrite) UISwitch *rememberSwitch;
@property (nonatomic, strong) UIView *buttonDivider;
@property (nonatomic, strong) UIButton *cancelButton;
@property (nonatomic, strong) UIButton *confirmButton;
@property (nonatomic, assign) BOOL didFocusInitialField;
@end

@implementation K93CredentialsPromptSheet

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    self = [super initWithTheme:theme];
    if (self) {
        _showUsernameField = YES;
        _usernamePlaceholder = @"Username";
        _passwordPlaceholder = @"Password";
        _rememberCredentials = YES;
        _showRememberToggle = YES;
        _confirmTitle = @"Connect";
        _cancelTitle = @"Cancel";
        _passwordKeyboardType = UIKeyboardTypeDefault;
        _securePasswordEntry = YES;
        _preferredWidth = 400.0f;
    }
    return self;
}

- (void)dealloc {
    _usernameTextField.delegate = nil;
    _passwordTextField.delegate = nil;
    _passwordTextField.text = @"";
}

+ (instancetype)presentFrom:(UIViewController *)presenter
                      title:(nullable NSString *)title
                errorBanner:(nullable NSString *)errorBanner
          showUsernameField:(BOOL)showUsernameField
            initialUsername:(nullable NSString *)initialUsername
        passwordPlaceholder:(nullable NSString *)passwordPlaceholder
         showRememberToggle:(BOOL)showRememberToggle
          rememberDefaultOn:(BOOL)rememberDefaultOn
               confirmTitle:(nullable NSString *)confirmTitle
                      theme:(nullable K93Theme *)theme
                   onSubmit:(void (^)(NSString *username, NSString *password, BOOL remember))onSubmit
                   onCancel:(nullable void (^)(void))onCancel {
    K93CredentialsPromptSheet *sheet = [[K93CredentialsPromptSheet alloc] initWithTheme:theme];
    sheet.promptTitle = title;
    sheet.errorBannerText = errorBanner;
    sheet.showUsernameField = showUsernameField;
    sheet.initialUsername = initialUsername;
    if (passwordPlaceholder.length > 0) {
        sheet.passwordPlaceholder = passwordPlaceholder;
    }
    sheet.showRememberToggle = showRememberToggle;
    sheet.rememberCredentials = rememberDefaultOn;
    if (confirmTitle.length > 0) {
        sheet.confirmTitle = confirmTitle;
    }
    sheet.onSubmit = onSubmit;
    sheet.onCancel = onCancel;
    [sheet presentFromViewController:presenter];
    return sheet;
}

- (NSString *)resolvedPasswordLabelText {
    if (!self.securePasswordEntry && self.passwordPlaceholder.length > 0) {
        return self.passwordPlaceholder;
    }
    return @"Password";
}

- (void)setPromptTitle:(nullable NSString *)promptTitle {
    _promptTitle = [promptTitle copy];
    if (self.isViewLoaded) {
        self.titleLabel.text = _promptTitle;
        [self layoutCardContainer];
    }
}

- (void)setErrorBannerText:(nullable NSString *)errorBannerText {
    _errorBannerText = [errorBannerText copy];
    if (self.isViewLoaded) {
        self.errorBannerLabel.text = _errorBannerText;
        [self layoutCardContainer];
    }
}

- (void)setShowUsernameField:(BOOL)showUsernameField {
    _showUsernameField = showUsernameField;
    if (self.isViewLoaded) {
        self.usernameFieldLabel.hidden = !showUsernameField;
        self.usernameTextField.hidden = !showUsernameField;
        [self layoutCardContainer];
    }
}

- (void)setUsernamePlaceholder:(nullable NSString *)usernamePlaceholder {
    _usernamePlaceholder = [usernamePlaceholder copy];
    if (self.isViewLoaded) {
        [self applyFieldPlaceholders];
    }
}

- (void)setPasswordPlaceholder:(nullable NSString *)passwordPlaceholder {
    _passwordPlaceholder = [passwordPlaceholder copy];
    if (self.isViewLoaded) {
        self.passwordFieldLabel.text = [self resolvedPasswordLabelText];
        [self applyFieldPlaceholders];
    }
}

- (void)setInitialUsername:(nullable NSString *)initialUsername {
    _initialUsername = [initialUsername copy];
    if (self.isViewLoaded && self.usernameTextField) {
        self.usernameTextField.text = _initialUsername ?: @"";
    }
}

- (void)setRememberCredentials:(BOOL)rememberCredentials {
    _rememberCredentials = rememberCredentials;
    if (self.isViewLoaded && self.rememberSwitch) {
        [self.rememberSwitch setOn:rememberCredentials animated:NO];
    }
}

- (void)setShowRememberToggle:(BOOL)showRememberToggle {
    _showRememberToggle = showRememberToggle;
    if (self.isViewLoaded) {
        self.rememberLabel.hidden = !showRememberToggle;
        self.rememberSwitch.hidden = !showRememberToggle;
        [self layoutCardContainer];
    }
}

- (void)setConfirmTitle:(NSString *)confirmTitle {
    _confirmTitle = (confirmTitle.length > 0) ? [confirmTitle copy] : @"Connect";
    if (self.isViewLoaded) {
        [self.confirmButton setTitle:_confirmTitle forState:UIControlStateNormal];
    }
}

- (void)setCancelTitle:(NSString *)cancelTitle {
    _cancelTitle = (cancelTitle.length > 0) ? [cancelTitle copy] : @"Cancel";
    if (self.isViewLoaded) {
        [self.cancelButton setTitle:_cancelTitle forState:UIControlStateNormal];
    }
}

- (void)setPasswordKeyboardType:(UIKeyboardType)passwordKeyboardType {
    _passwordKeyboardType = passwordKeyboardType;
    if (self.isViewLoaded && self.passwordTextField) {
        self.passwordTextField.keyboardType = passwordKeyboardType;
        if (self.passwordTextField.isFirstResponder) {
            [self.passwordTextField reloadInputViews];
        }
    }
}

- (void)setSecurePasswordEntry:(BOOL)securePasswordEntry {
    _securePasswordEntry = securePasswordEntry;
    if (self.isViewLoaded && self.passwordTextField) {
        self.passwordTextField.secureTextEntry = securePasswordEntry;
        self.passwordFieldLabel.text = [self resolvedPasswordLabelText];
        if (self.passwordTextField.isFirstResponder) {
            [self.passwordTextField reloadInputViews];
        }
    }
}

- (void)viewDidLoad {
    [super viewDidLoad];
    UIView *card = self.cardContainerView;

    self.titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:17.0f] ?: [UIFont boldSystemFontOfSize:17.0f];
    self.titleLabel.textAlignment = NSTextAlignmentCenter;
    self.titleLabel.numberOfLines = 2;
    self.titleLabel.text = self.promptTitle;
    [card addSubview:self.titleLabel];

    self.errorBannerView = [[UIView alloc] initWithFrame:CGRectZero];
    self.errorBannerView.layer.cornerRadius = 8.0f;
    self.errorBannerView.layer.borderWidth = 1.0f;
    [card addSubview:self.errorBannerView];

    self.errorBannerLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.errorBannerLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
    self.errorBannerLabel.textAlignment = NSTextAlignmentLeft;
    self.errorBannerLabel.numberOfLines = 4;
    self.errorBannerLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    self.errorBannerLabel.text = self.errorBannerText;
    [self.errorBannerView addSubview:self.errorBannerLabel];

    self.usernameFieldLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.usernameFieldLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
    self.usernameFieldLabel.text = @"Username";
    [card addSubview:self.usernameFieldLabel];

    UITextField *userTF = [[UITextField alloc] initWithFrame:CGRectZero];
    userTF.tag = 0;
    userTF.delegate = self;
    userTF.font = [UIFont fontWithName:@"HelveticaNeue" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    userTF.borderStyle = UITextBorderStyleNone;
    userTF.layer.cornerRadius = 8.0f;
    userTF.layer.borderWidth = 1.0f;
    userTF.leftView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 10.0f, 44.0f)];
    userTF.leftViewMode = UITextFieldViewModeAlways;
    userTF.rightView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 8.0f, 44.0f)];
    userTF.rightViewMode = UITextFieldViewModeUnlessEditing;
    userTF.text = self.initialUsername ?: @"";
    userTF.keyboardType = UIKeyboardTypeASCIICapable;
    userTF.autocapitalizationType = UITextAutocapitalizationTypeNone;
    userTF.autocorrectionType = UITextAutocorrectionTypeNo;
    userTF.clearButtonMode = UITextFieldViewModeWhileEditing;
    userTF.returnKeyType = UIReturnKeyNext;
    [card addSubview:userTF];
    self.usernameTextField = userTF;

    self.passwordFieldLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.passwordFieldLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
    self.passwordFieldLabel.text = [self resolvedPasswordLabelText];
    [card addSubview:self.passwordFieldLabel];

    UITextField *passTF = [[UITextField alloc] initWithFrame:CGRectZero];
    passTF.tag = 1;
    passTF.delegate = self;
    passTF.font = [UIFont fontWithName:@"HelveticaNeue" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    passTF.borderStyle = UITextBorderStyleNone;
    passTF.layer.cornerRadius = 8.0f;
    passTF.layer.borderWidth = 1.0f;
    passTF.leftView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 10.0f, 44.0f)];
    passTF.leftViewMode = UITextFieldViewModeAlways;
    passTF.rightView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 8.0f, 44.0f)];
    passTF.rightViewMode = UITextFieldViewModeUnlessEditing;
    passTF.keyboardType = self.passwordKeyboardType;
    passTF.autocapitalizationType = UITextAutocapitalizationTypeNone;
    passTF.autocorrectionType = UITextAutocorrectionTypeNo;
    passTF.secureTextEntry = self.securePasswordEntry;
    passTF.clearButtonMode = UITextFieldViewModeWhileEditing;
    passTF.returnKeyType = UIReturnKeyGo;
    [card addSubview:passTF];
    self.passwordTextField = passTF;

    self.rememberLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.rememberLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
    self.rememberLabel.text = @"Remember credentials";
    [card addSubview:self.rememberLabel];

    UISwitch *sw = [[UISwitch alloc] initWithFrame:CGRectZero];
    sw.on = self.rememberCredentials;
    [sw addTarget:self action:@selector(handleRememberSwitchChanged:) forControlEvents:UIControlEventValueChanged];
    [card addSubview:sw];
    self.rememberSwitch = sw;

    self.buttonDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [card addSubview:self.buttonDivider];

    self.cancelButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.cancelButton setTitle:self.cancelTitle forState:UIControlStateNormal];
    self.cancelButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    [self.cancelButton addTarget:self action:@selector(handleCancelTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.cancelButton];

    self.confirmButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.confirmButton setTitle:self.confirmTitle forState:UIControlStateNormal];
    self.confirmButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f];
    [self.confirmButton addTarget:self action:@selector(handleConfirmTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.confirmButton];

    [self applyTheme:self.theme];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (!self.didFocusInitialField && self.view.window != nil) {
        self.didFocusInitialField = YES;
        if (self.showUsernameField && self.usernameTextField.text.length == 0) {
            [self.usernameTextField becomeFirstResponder];
        } else {
            [self.passwordTextField becomeFirstResponder];
        }
    }
}

- (void)applyFieldPlaceholders {
    if (!self.usernameTextField && !self.passwordTextField) return;
    UIColor *phColor = self.theme.secondaryOnGlassColor ?: [UIColor grayColor];
    if (self.usernameTextField) {
        NSString *uPh = (self.usernamePlaceholder.length > 0) ? self.usernamePlaceholder : @"Username";
        self.usernameTextField.attributedPlaceholder = [[NSAttributedString alloc] initWithString:uPh
                                                                                       attributes:@{
            NSForegroundColorAttributeName: phColor
        }];
    }
    if (self.passwordTextField) {
        NSString *pPh = (self.passwordPlaceholder.length > 0) ? self.passwordPlaceholder : @"Password";
        self.passwordTextField.attributedPlaceholder = [[NSAttributedString alloc] initWithString:pPh
                                                                                       attributes:@{
            NSForegroundColorAttributeName: phColor
        }];
    }
}

- (void)applyTheme:(K93Theme *)theme {
    [super applyTheme:theme];
    if (!self.isViewLoaded || !self.usernameTextField || !self.passwordTextField) return;

    self.titleLabel.textColor = self.theme.primaryOnGlassColor;
    self.usernameFieldLabel.textColor = self.theme.secondaryOnGlassColor;
    self.passwordFieldLabel.textColor = self.theme.secondaryOnGlassColor;
    self.rememberLabel.textColor = self.theme.primaryOnGlassColor;
    self.buttonDivider.backgroundColor = self.theme.hairlineColor;

    if (self.theme.isEInk) {
        self.errorBannerView.backgroundColor = [UIColor whiteColor];
        self.errorBannerView.layer.borderWidth = 1.5f;
        self.errorBannerView.layer.borderColor = [UIColor blackColor].CGColor;
        self.errorBannerLabel.textColor = self.theme.destructiveOnGlassColor;
    } else if (self.theme.isDark) {
        self.errorBannerView.backgroundColor = [self.theme.destructiveOnGlassColor colorWithAlphaComponent:0.12f];
        self.errorBannerView.layer.borderWidth = 1.0f;
        self.errorBannerView.layer.borderColor = [self.theme.destructiveOnGlassColor colorWithAlphaComponent:0.50f].CGColor;
        self.errorBannerLabel.textColor = self.theme.destructiveOnGlassColor;
    } else {
        self.errorBannerView.backgroundColor = [self.theme.destructiveOnGlassColor colorWithAlphaComponent:0.09f];
        self.errorBannerView.layer.borderWidth = 1.0f;
        self.errorBannerView.layer.borderColor = [self.theme.destructiveOnGlassColor colorWithAlphaComponent:0.38f].CGColor;
        self.errorBannerLabel.textColor = self.theme.destructiveOnGlassColor;
    }

    UIKeyboardAppearance kbApp = self.theme.isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceDefault;
    UIColor *fieldBg = self.theme.isEInk
        ? [UIColor whiteColor]
        : (self.theme.isDark ? [UIColor colorWithWhite:1.0f alpha:0.08f] : [UIColor colorWithWhite:0.0f alpha:0.05f]);
    UIColor *fieldBorder = self.theme.isEInk ? [UIColor blackColor] : self.theme.hairlineColor;

    UITextField *fields[2] = { self.usernameTextField, self.passwordTextField };
    for (NSUInteger i = 0; i < 2; i++) {
        UITextField *tf = fields[i];
        if (!tf) continue;
        tf.keyboardAppearance = kbApp;
        tf.textColor = self.theme.primaryOnGlassColor;
        tf.tintColor = self.theme.accentOnGlassColor;
        tf.backgroundColor = fieldBg;
        tf.layer.borderColor = fieldBorder.CGColor;
    }
    [self applyFieldPlaceholders];

    self.rememberSwitch.onTintColor = self.theme.isEInk ? [UIColor blackColor] : self.theme.accentOnGlassColor;

    UIImage *subtleHl = k93_solidButtonImage(self.theme.activePillFillColor, nil, 10.0f);
    [self.cancelButton setTitleColor:self.theme.secondaryOnGlassColor forState:UIControlStateNormal];
    [self.cancelButton setBackgroundImage:subtleHl forState:UIControlStateHighlighted];

    UIImage *primaryBg = k93_solidButtonImage(self.theme.accentOnGlassColor, nil, 10.0f);
    UIImage *primaryHl = k93_solidButtonImage([self.theme.accentOnGlassColor colorWithAlphaComponent:0.80f], nil, 10.0f);
    [self.confirmButton setBackgroundImage:primaryBg forState:UIControlStateNormal];
    [self.confirmButton setBackgroundImage:primaryHl forState:UIControlStateHighlighted];
    [self.confirmButton setTitleColor:self.theme.onAccentButtonColor forState:UIControlStateNormal];
}

- (CGFloat)errorBannerHeightForInnerWidth:(CGFloat)innerW {
    if (self.errorBannerText.length == 0) {
        return 0.0f;
    }
    CGSize sz = [self.errorBannerLabel sizeThatFits:CGSizeMake(MAX(60.0f, innerW - 20.0f), 72.0f)];
    return MAX(32.0f, ceilf((float)sz.height) + 14.0f);
}

- (CGRect)targetCardFrameForContainerBounds:(CGRect)bounds keyboardOverlap:(CGFloat)keyboardOverlap {
    CGFloat w = floorf((float)MIN(self.preferredWidth, bounds.size.width - 32.0f));
    CGFloat innerW = MAX(120.0f, w - 40.0f);
    CGFloat h = 18.0f;

    if (self.promptTitle.length > 0) {
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 56.0f)];
        h += ceilf((float)sz.height);
    }
    if (self.errorBannerText.length > 0) {
        if (self.promptTitle.length > 0) h += 8.0f;
        h += [self errorBannerHeightForInnerWidth:innerW];
    }
    h += 12.0f;

    if (self.showUsernameField) {
        h += 18.0f + 44.0f + 10.0f;
    }
    h += 18.0f + 44.0f;
    if (self.showRememberToggle) {
        h += 10.0f + 38.0f;
    }
    h += 14.0f + 1.0f + 68.0f;

    CGFloat maxH = floorf((float)MAX(220.0f, bounds.size.height - keyboardOverlap - 32.0f));
    h = floorf((float)MIN(h, maxH));
    CGFloat availH = MAX(h + 16.0f, bounds.size.height - keyboardOverlap);
    CGFloat x = floorf((float)((bounds.size.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(20.0f, (availH - h) * 0.5f));
    return CGRectMake(x, y, w, h);
}

- (void)layoutCardContents {
    [self layoutCredentialsContents];
}

- (void)layoutCredentialsContents {
    if (!self.isViewLoaded) return;
    CGRect b = self.cardContainerView.bounds;
    CGFloat w = floorf((float)b.size.width);
    CGFloat h = floorf((float)b.size.height);
    if (w < 120.0f || h < 120.0f) return;

    CGFloat innerW = MAX(100.0f, w - 40.0f);
    CGFloat dividerY = MAX(80.0f, h - 69.0f);
    CGFloat y = 16.0f;

    if (self.promptTitle.length > 0) {
        self.titleLabel.hidden = NO;
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 52.0f)];
        CGFloat th = ceilf((float)sz.height);
        self.titleLabel.frame = CGRectMake(20.0f, y, innerW, th);
        y += th;
    } else {
        self.titleLabel.hidden = YES;
    }

    if (self.errorBannerText.length > 0) {
        self.errorBannerView.hidden = NO;
        if (self.promptTitle.length > 0) y += 8.0f;
        CGFloat bh = [self errorBannerHeightForInnerWidth:innerW];
        self.errorBannerView.frame = CGRectMake(20.0f, y, innerW, bh);
        self.errorBannerLabel.frame = CGRectMake(10.0f, 6.0f, MAX(40.0f, innerW - 20.0f), MAX(18.0f, bh - 12.0f));
        y += bh;
    } else {
        self.errorBannerView.hidden = YES;
        self.errorBannerView.frame = CGRectZero;
    }

    CGFloat fieldCount = self.showUsernameField ? 2.0f : 1.0f;
    CGFloat rememberH = self.showRememberToggle ? 38.0f : 0.0f;
    CGFloat fixedLabels = fieldCount * 16.0f;
    CGFloat idealFieldH = 44.0f;
    CGFloat topGap = 12.0f;
    CGFloat midGap = self.showUsernameField ? 10.0f : 0.0f;
    CGFloat remGap = self.showRememberToggle ? 10.0f : 0.0f;
    CGFloat bottomPad = 12.0f;

    CGFloat neededBody = topGap + fixedLabels + fieldCount * idealFieldH + midGap + remGap + rememberH + bottomPad;
    CGFloat availBody = MAX(60.0f, dividerY - y);

    CGFloat fieldH = idealFieldH;
    if (neededBody > availBody) {
        topGap = 8.0f;
        midGap = self.showUsernameField ? 6.0f : 0.0f;
        remGap = self.showRememberToggle ? 6.0f : 0.0f;
        bottomPad = 8.0f;
        if (self.showRememberToggle) rememberH = 34.0f;
        CGFloat remForFields = availBody - (topGap + fixedLabels + midGap + remGap + rememberH + bottomPad);
        fieldH = MAX(32.0f, MIN(44.0f, floorf((float)(remForFields / fieldCount))));
    }

    y += topGap;

    if (self.showUsernameField) {
        self.usernameFieldLabel.hidden = NO;
        self.usernameTextField.hidden = NO;
        self.usernameFieldLabel.frame = CGRectMake(20.0f, y, innerW, 16.0f);
        y += 16.0f;
        self.usernameTextField.frame = CGRectMake(20.0f, y, innerW, fieldH);
        y += fieldH + midGap;
    } else {
        self.usernameFieldLabel.hidden = YES;
        self.usernameTextField.hidden = YES;
    }

    self.passwordFieldLabel.frame = CGRectMake(20.0f, y, innerW, 16.0f);
    y += 16.0f;
    CGFloat passH = MIN(fieldH, MAX(28.0f, dividerY - y - (self.showRememberToggle ? (remGap + rememberH + bottomPad) : bottomPad)));
    self.passwordTextField.frame = CGRectMake(20.0f, y, innerW, passH);
    y += passH;

    if (self.showRememberToggle) {
        self.rememberLabel.hidden = NO;
        self.rememberSwitch.hidden = NO;
        y += remGap;
        CGSize swSz = [self.rememberSwitch sizeThatFits:CGSizeZero];
        if (swSz.width < 40.0f) swSz = CGSizeMake(51.0f, 31.0f);
        CGFloat rowH = MAX(rememberH, swSz.height);
        CGFloat swX = floorf((float)(w - 20.0f - swSz.width));
        CGFloat swY = floorf((float)(y + (rowH - swSz.height) * 0.5f));
        self.rememberSwitch.frame = CGRectMake(swX, swY, swSz.width, swSz.height);
        self.rememberLabel.frame = CGRectMake(20.0f, y, MAX(80.0f, swX - 28.0f), rowH);
    } else {
        self.rememberLabel.hidden = YES;
        self.rememberSwitch.hidden = YES;
    }

    self.buttonDivider.frame = CGRectMake(1.0f, dividerY, w - 2.0f, 1.0f);

    CGFloat pad = 16.0f;
    CGFloat gap = 12.0f;
    CGFloat bw = floorf((float)((w - pad * 2.0f - gap) * 0.5f));
    self.cancelButton.frame = CGRectMake(pad, dividerY + 13.0f, bw, 44.0f);
    self.confirmButton.frame = CGRectMake(pad + bw + gap, dividerY + 13.0f, w - pad * 2.0f - bw - gap, 44.0f);
}

- (void)handleRememberSwitchChanged:(UISwitch *)sender {
    _rememberCredentials = sender.isOn;
}

- (void)handleBackgroundTapDismiss {
    [self handleCancelTap:nil];
}

- (void)handleCancelTap:(id)sender {
    (void)sender;
    self.passwordTextField.text = @"";
    void (^cancelBlock)(void) = [self.onCancel copy];
    self.onCancel = nil;
    self.onSubmit = nil;
    [self dismissOverlayWithCompletion:^{
        if (cancelBlock) cancelBlock();
    }];
}

- (void)handleConfirmTap:(id)sender {
    (void)sender;
    NSString *username = self.showUsernameField
        ? (self.usernameTextField.text ?: @"")
        : (self.initialUsername ?: @"");
    NSString *password = self.passwordTextField.text ?: @"";
    self.passwordTextField.text = @"";
    BOOL remember = self.showRememberToggle ? self.rememberSwitch.isOn : self.rememberCredentials;

    void (^submitBlock)(NSString *, NSString *, BOOL) = [self.onSubmit copy];
    self.onSubmit = nil;
    self.onCancel = nil;
    [self dismissOverlayWithCompletion:^{
        if (submitBlock) submitBlock(username, password, remember);
    }];
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField {
    if (textField == self.usernameTextField) {
        [self.passwordTextField becomeFirstResponder];
    } else {
        [self handleConfirmTap:textField];
    }
    return YES;
}

@end

#pragma mark - K93WheelRollerView (Pure-UIKit 60-FPS Snapping Wheel)

typedef void (*K93AudioPlaySystemSoundFn)(uint32_t soundID);

static void k93_playWheelTickSound(void) {
    static K93AudioPlaySystemSoundFn sPlayFn = NULL;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        void *sym = dlsym(RTLD_DEFAULT, "AudioServicesPlaySystemSound");
        if (sym != NULL) {
            memcpy(&sPlayFn, &sym, sizeof(sPlayFn));
        }
    });
    if (sPlayFn != NULL) {
        sPlayFn(1104u);
    }
}

static NSString *const kK93WheelRollerCellID = @"K93WheelRollerCell";

@interface K93WheelRollerCell : UITableViewCell
@property (nonatomic, strong) UILabel *valueLabel;
@end

@implementation K93WheelRollerCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentView.backgroundColor = [UIColor clearColor];
        self.contentView.opaque = NO;
        self.selectionStyle = UITableViewCellSelectionStyleNone;

        _valueLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _valueLabel.textAlignment = NSTextAlignmentCenter;
        _valueLabel.backgroundColor = [UIColor clearColor];
        _valueLabel.opaque = NO;
        _valueLabel.adjustsFontSizeToFitWidth = YES;
        _valueLabel.minimumScaleFactor = 0.80f;
        [self.contentView addSubview:_valueLabel];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    self.valueLabel.frame = CGRectMake(12.0f, 0.0f, MAX(40.0f, w - 24.0f), MAX(16.0f, h));
}

@end

@interface K93WheelRollerView () <UITableViewDataSource, UITableViewDelegate>
@property (nonatomic, strong, readwrite) UITableView *tableView;
@property (nonatomic, strong, readwrite) UIView *pickerSelectionHighlightView;
@property (nonatomic, assign, readwrite) NSInteger selectedRow;
@property (nonatomic, strong) UIFont *fontCenter;
@property (nonatomic, strong) UIFont *fontNear;
@property (nonatomic, strong) UIFont *fontFar;
@property (nonatomic, assign) CGSize lastLaidOutSize;
@property (nonatomic, assign) BOOL isApplyingLayout;
@property (nonatomic, assign) BOOL isSyncingProgrammatically;
@property (nonatomic, assign) NSInteger lastTickedRow;
@property (nonatomic, assign) CFTimeInterval lastTickTime;
@end

@implementation K93WheelRollerView

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithFrame:frame theme:nil];
}

- (instancetype)initWithFrame:(CGRect)frame theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.clipsToBounds = YES;

        _theme = theme ?: [K93Theme currentTheme];
        _rowHeight = 36.0f;
        _soundFeedbackEnabled = YES;
        _selectedRow = 0;
        _lastTickedRow = -1;
        _lastTickTime = 0.0;
        _lastLaidOutSize = CGSizeZero;

        _fontCenter = [UIFont fontWithName:@"HelveticaNeue-Bold" size:19.0f] ?: [UIFont boldSystemFontOfSize:19.0f];
        _fontNear   = [UIFont fontWithName:@"HelveticaNeue" size:16.0f] ?: [UIFont systemFontOfSize:16.0f];
        _fontFar    = [UIFont fontWithName:@"HelveticaNeue" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];

        _pickerSelectionHighlightView = [[UIView alloc] initWithFrame:CGRectZero];
        _pickerSelectionHighlightView.userInteractionEnabled = NO;
        _pickerSelectionHighlightView.layer.cornerRadius = 9.0f;
        _pickerSelectionHighlightView.layer.borderWidth = 1.0f;
        [self addSubview:_pickerSelectionHighlightView];

        _tableView = [[UITableView alloc] initWithFrame:self.bounds style:UITableViewStylePlain];
        _tableView.backgroundColor = [UIColor clearColor];
        _tableView.backgroundView = nil;
        _tableView.opaque = NO;
        _tableView.showsVerticalScrollIndicator = NO;
        _tableView.showsHorizontalScrollIndicator = NO;
        _tableView.separatorStyle = UITableViewCellSeparatorStyleNone;
        _tableView.decelerationRate = UIScrollViewDecelerationRateFast;
        _tableView.bounces = YES;
        _tableView.scrollsToTop = NO;
        _tableView.rowHeight = _rowHeight;
        _tableView.estimatedRowHeight = 0.0f;
        _tableView.tableHeaderView = [[UIView alloc] initWithFrame:CGRectZero];
        _tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectZero];
        _tableView.dataSource = self;
        _tableView.delegate = self;
        [self addSubview:_tableView];

        [self applyTheme:_theme];
    }
    return self;
}

- (void)dealloc {
    _tableView.dataSource = nil;
    _tableView.delegate = nil;
}

- (CGFloat)effectiveRowHeight {
    CGFloat rh = floorf((float)self.rowHeight);
    return (rh >= 24.0f) ? rh : 36.0f;
}

- (NSInteger)clampedRow:(NSInteger)row {
    if (self.numberOfRows <= 0) return 0;
    if (row < 0) return 0;
    if (row >= self.numberOfRows) return self.numberOfRows - 1;
    return row;
}

- (CGFloat)topInsetForHeight:(CGFloat)height {
    CGFloat rh = [self effectiveRowHeight];
    CGFloat ins = floorf((float)((height - rh) * 0.5f));
    return (ins > 0.0f) ? ins : 0.0f;
}

- (CGFloat)contentOffsetYForRow:(NSInteger)row {
    CGFloat rh = [self effectiveRowHeight];
    CGFloat topInset = self.tableView.contentInset.top;
    NSInteger r = [self clampedRow:row];
    return floorf((float)((CGFloat)r * rh - topInset));
}

- (NSInteger)nearestRowForContentOffsetY:(CGFloat)offsetY {
    if (self.numberOfRows <= 0) return 0;
    CGFloat rh = [self effectiveRowHeight];
    CGFloat topInset = self.tableView.contentInset.top;
    CGFloat rawRow = roundf((float)((offsetY + topInset) / rh));
    return [self clampedRow:(NSInteger)llroundf((float)rawRow)];
}

- (void)setRowHeight:(CGFloat)rowHeight {
    CGFloat snapped = floorf((float)MAX(24.0f, rowHeight));
    if (fabs((double)(_rowHeight - snapped)) < 0.5) return;
    _rowHeight = snapped;
    self.tableView.rowHeight = snapped;
    self.lastLaidOutSize = CGSizeZero;
    [self setNeedsLayout];
}

- (void)setNumberOfRows:(NSInteger)numberOfRows {
    NSInteger clampedCount = MAX(0, numberOfRows);
    if (_numberOfRows == clampedCount) return;
    _numberOfRows = clampedCount;
    self.selectedRow = [self clampedRow:self.selectedRow];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    self.pickerSelectionHighlightView.backgroundColor = self.theme.activePillFillColor;
    self.pickerSelectionHighlightView.layer.borderColor =
        (self.theme.isEInk ? [UIColor blackColor] : [self.theme.primaryOnGlassColor colorWithAlphaComponent:0.18f]).CGColor;
    [self updateVisibleCellStyles];
}

- (void)updateTableInsetsForCurrentBounds {
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 40.0f || h < 24.0f) return;

    CGFloat rh = [self effectiveRowHeight];
    CGFloat topInset = [self topInsetForHeight:h];
    CGFloat bottomInset = MAX(0.0f, h - rh - topInset);
    UIEdgeInsets targetInsets = UIEdgeInsetsMake(topInset, 0.0f, bottomInset, 0.0f);

    self.pickerSelectionHighlightView.frame = CGRectMake(4.0f, topInset, MAX(40.0f, w - 8.0f), rh);
    if (!CGRectEqualToRect(self.tableView.frame, CGRectMake(0.0f, 0.0f, w, h))) {
        self.tableView.frame = CGRectMake(0.0f, 0.0f, w, h);
    }
    if (!UIEdgeInsetsEqualToEdgeInsets(self.tableView.contentInset, targetInsets)) {
        self.tableView.contentInset = targetInsets;
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 40.0f || h < 24.0f) return;

    CGSize curSize = CGSizeMake(w, h);
    BOOL sizeChanged = !CGSizeEqualToSize(curSize, self.lastLaidOutSize);

    self.isApplyingLayout = YES;
    [self updateTableInsetsForCurrentBounds];
    if (sizeChanged) {
        self.lastLaidOutSize = curSize;
        if (!self.tableView.isDragging && !self.tableView.isDecelerating && self.numberOfRows > 0) {
            self.isSyncingProgrammatically = NO;
            CGFloat targetY = [self contentOffsetYForRow:self.selectedRow];
            self.tableView.contentOffset = CGPointMake(0.0f, targetY);
        }
    }
    self.isApplyingLayout = NO;

    [self.tableView layoutIfNeeded];
    [self updateVisibleCellStyles];
}

- (void)reloadData {
    self.selectedRow = [self clampedRow:self.selectedRow];
    self.isApplyingLayout = YES;
    [self.tableView reloadData];
    if (CGRectGetHeight(self.bounds) >= 24.0f) {
        [self updateTableInsetsForCurrentBounds];
        if (!self.tableView.isDragging && !self.tableView.isDecelerating && self.numberOfRows > 0) {
            self.isSyncingProgrammatically = NO;
            CGFloat targetY = [self contentOffsetYForRow:self.selectedRow];
            self.tableView.contentOffset = CGPointMake(0.0f, targetY);
        }
    }
    self.isApplyingLayout = NO;
    [self.tableView layoutIfNeeded];
    [self updateVisibleCellStyles];
}

- (void)selectRow:(NSInteger)row animated:(BOOL)animated {
    if (self.numberOfRows <= 0) {
        self.selectedRow = 0;
        return;
    }
    NSInteger target = [self clampedRow:row];
    self.selectedRow = target;
    self.lastTickedRow = target;

    if (CGRectGetHeight(self.bounds) >= 24.0f) {
        self.isApplyingLayout = YES;
        [self updateTableInsetsForCurrentBounds];
        self.isApplyingLayout = NO;

        CGFloat targetY = [self contentOffsetYForRow:target];
        BOOL alreadyAtTarget = (fabs((double)(self.tableView.contentOffset.y - targetY)) < 0.5);
        BOOL canAnimate = animated && !alreadyAtTarget && (self.window != nil);

        if (canAnimate) {
            self.isSyncingProgrammatically = YES;
            [self.tableView setContentOffset:CGPointMake(0.0f, targetY) animated:YES];
        } else {
            self.isSyncingProgrammatically = YES;
            [self.tableView setContentOffset:CGPointMake(0.0f, targetY) animated:NO];
            self.isSyncingProgrammatically = NO;
            [self.tableView layoutIfNeeded];
            [self updateVisibleCellStyles];
        }
    }
}

- (NSInteger)numberOfComponents {
    return 1;
}

- (void)reloadAllComponents {
    [self reloadData];
}

- (void)selectRow:(NSInteger)row inComponent:(NSInteger)component animated:(BOOL)animated {
    (void)component;
    [self selectRow:row animated:animated];
}

- (void)styleCell:(K93WheelRollerCell *)cell forRow:(NSInteger)row centerRowFloat:(CGFloat)centerRowF {
    CGFloat dist = fabsf((float)((CGFloat)row - centerRowF));
    UIFont *targetFont = nil;
    UIColor *targetColor = nil;
    CGFloat targetAlpha = 1.0f;

    if (dist < 0.5f) {
        targetFont = self.fontCenter;
        targetColor = self.theme ? self.theme.primaryOnGlassColor : [UIColor blackColor];
        targetAlpha = 1.0f;
    } else if (dist < 1.5f) {
        targetFont = self.fontNear;
        targetColor = self.theme ? self.theme.secondaryOnGlassColor : [UIColor darkGrayColor];
        targetAlpha = 0.65f;
    } else {
        targetFont = self.fontFar;
        targetColor = self.theme ? self.theme.secondaryOnGlassColor : [UIColor darkGrayColor];
        targetAlpha = 0.32f;
    }

    UILabel *lbl = cell.valueLabel;
    if (lbl.font != targetFont) {
        lbl.font = targetFont;
    }
    lbl.textColor = targetColor;
    if (fabs((double)(lbl.alpha - targetAlpha)) > 0.005) {
        lbl.alpha = targetAlpha;
    }
}

- (void)updateVisibleCellStyles {
    CGFloat rh = [self effectiveRowHeight];
    CGFloat topInset = self.tableView.contentInset.top;
    CGFloat centerRowF = (CGRectGetHeight(self.bounds) >= 24.0f)
        ? ((self.tableView.contentOffset.y + topInset) / rh)
        : (CGFloat)self.selectedRow;

    NSArray<UITableViewCell *> *visible = self.tableView.visibleCells;
    for (UITableViewCell *cell in visible) {
        if (![cell isKindOfClass:[K93WheelRollerCell class]]) continue;
        NSIndexPath *ip = [self.tableView indexPathForCell:cell];
        if (!ip) continue;
        [self styleCell:(K93WheelRollerCell *)cell forRow:ip.row centerRowFloat:centerRowF];
    }
}

- (void)commitSelectedRow:(NSInteger)row notify:(BOOL)notify playSound:(BOOL)playSound {
    NSInteger clamped = [self clampedRow:row];
    BOOL changed = (clamped != self.selectedRow);
    self.selectedRow = clamped;

    if (playSound && self.soundFeedbackEnabled && self.window != nil && clamped != self.lastTickedRow) {
        CFTimeInterval now = CACurrentMediaTime();
        if (now - self.lastTickTime >= 0.035) {
            self.lastTickTime = now;
            self.lastTickedRow = clamped;
            k93_playWheelTickSound();
        }
    }

    if (changed && notify && self.onSelectedRowChanged) {
        self.onSelectedRowChanged(clamped);
    }
}

- (void)snapToNearestRowAnimated:(BOOL)animated {
    if (self.numberOfRows <= 0) return;
    NSInteger row = [self nearestRowForContentOffsetY:self.tableView.contentOffset.y];
    CGFloat targetY = [self contentOffsetYForRow:row];
    [self commitSelectedRow:row notify:YES playSound:NO];
    if (fabs((double)(self.tableView.contentOffset.y - targetY)) > 0.5) {
        [self.tableView setContentOffset:CGPointMake(0.0f, targetY) animated:(animated && self.window != nil)];
    }
    [self updateVisibleCellStyles];
}

#pragma mark - UITableViewDataSource / UITableViewDelegate / UIScrollViewDelegate

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    return self.numberOfRows;
}

- (CGFloat)tableView:(UITableView *)tableView heightForRowAtIndexPath:(NSIndexPath *)indexPath {
    (void)tableView;
    (void)indexPath;
    return [self effectiveRowHeight];
}

- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)indexPath {
    K93WheelRollerCell *cell = [tableView dequeueReusableCellWithIdentifier:kK93WheelRollerCellID];
    if (!cell) {
        cell = [[K93WheelRollerCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kK93WheelRollerCellID];
    }
    NSString *title = self.titleForRow ? self.titleForRow(indexPath.row) : [NSString stringWithFormat:@"%ld", (long)indexPath.row];
    cell.valueLabel.text = title ?: @"";

    CGFloat rh = [self effectiveRowHeight];
    CGFloat topInset = tableView.contentInset.top;
    CGFloat centerRowF = (CGRectGetHeight(self.bounds) >= 24.0f)
        ? ((tableView.contentOffset.y + topInset) / rh)
        : (CGFloat)self.selectedRow;
    [self styleCell:cell forRow:indexPath.row centerRowFloat:centerRowF];
    return cell;
}

- (void)tableView:(UITableView *)tableView willDisplayCell:(UITableViewCell *)cell forRowAtIndexPath:(NSIndexPath *)indexPath {
    (void)tableView;
    (void)indexPath;
    cell.backgroundColor = [UIColor clearColor];
    cell.opaque = NO;
    cell.contentView.backgroundColor = [UIColor clearColor];
    cell.contentView.opaque = NO;
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath {
    [tableView deselectRowAtIndexPath:indexPath animated:NO];
    if (self.numberOfRows <= 0) return;
    NSInteger row = [self clampedRow:indexPath.row];
    [self commitSelectedRow:row notify:YES playSound:(self.window != nil)];

    CGFloat targetY = [self contentOffsetYForRow:row];
    BOOL alreadyThere = (fabs((double)(self.tableView.contentOffset.y - targetY)) < 0.5);

    if (!alreadyThere && self.window != nil) {
        self.isSyncingProgrammatically = YES;
        [self.tableView setContentOffset:CGPointMake(0.0f, targetY) animated:YES];
    } else {
        self.isSyncingProgrammatically = NO;
        self.isApplyingLayout = YES;
        [self.tableView setContentOffset:CGPointMake(0.0f, targetY) animated:NO];
        self.isApplyingLayout = NO;
        [self.tableView layoutIfNeeded];
        [self updateVisibleCellStyles];
    }
}

- (void)scrollViewWillBeginDragging:(UIScrollView *)scrollView {
    (void)scrollView;
    self.isSyncingProgrammatically = NO;
}

- (void)scrollViewDidScroll:(UIScrollView *)scrollView {
    if (self.isApplyingLayout) return;
    [self updateVisibleCellStyles];
    if (self.isSyncingProgrammatically || self.numberOfRows <= 0) return;

    NSInteger row = [self nearestRowForContentOffsetY:scrollView.contentOffset.y];
    BOOL userActive = (scrollView.isDragging || scrollView.isDecelerating);
    [self commitSelectedRow:row notify:YES playSound:userActive];
}

- (void)scrollViewWillEndDragging:(UIScrollView *)scrollView
                     withVelocity:(CGPoint)velocity
              targetContentOffset:(inout CGPoint *)targetContentOffset {
    (void)velocity;
    if (!targetContentOffset || self.numberOfRows <= 0) return;
    CGFloat rh = [self effectiveRowHeight];
    CGFloat topInset = scrollView.contentInset.top;
    CGFloat snappedRaw = roundf((float)((targetContentOffset->y + topInset) / rh)) * rh - topInset;
    NSInteger targetRow = [self nearestRowForContentOffsetY:snappedRaw];
    targetContentOffset->y = [self contentOffsetYForRow:targetRow];
}

- (void)scrollViewDidEndDragging:(UIScrollView *)scrollView willDecelerate:(BOOL)decelerate {
    (void)scrollView;
    if (!decelerate) {
        [self snapToNearestRowAnimated:YES];
    }
}

- (void)scrollViewDidEndDecelerating:(UIScrollView *)scrollView {
    (void)scrollView;
    [self snapToNearestRowAnimated:YES];
}

- (void)scrollViewDidEndScrollingAnimation:(UIScrollView *)scrollView {
    if (self.isSyncingProgrammatically) {
        CGFloat expectedY = [self contentOffsetYForRow:self.selectedRow];
        if (fabs((double)(scrollView.contentOffset.y - expectedY)) < 1.0) {
            self.isSyncingProgrammatically = NO;
        }
    } else if (self.numberOfRows > 0) {
        NSInteger row = [self nearestRowForContentOffsetY:scrollView.contentOffset.y];
        [self commitSelectedRow:row notify:YES playSound:NO];
    }
    [self updateVisibleCellStyles];
}

@end

#pragma mark - K93NumberPickerSheetController

@interface K93NumberPickerSheetController () <UITextFieldDelegate>
@property (nonatomic, assign, readwrite) BOOL isKeyboardMode;
@property (nonatomic, strong, readwrite) K93WheelRollerView *pickerView;
@property (nonatomic, strong, readwrite) UIButton *decrementButton;
@property (nonatomic, strong, readwrite) UIButton *incrementButton;
@property (nonatomic, strong, readwrite) UIButton *keyboardToggleButton;
@property (nonatomic, strong, readwrite) UITextField *numericTextField;
@property (nonatomic, strong, readwrite) UILabel *valueReadoutLabel;

@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *messageLabel;
@property (nonatomic, strong) UIView *headerDivider;
@property (nonatomic, strong) UIView *buttonDivider;
@property (nonatomic, strong) UIButton *cancelButton;
@property (nonatomic, strong) UIButton *confirmButton;
@end

@implementation K93NumberPickerSheetController

- (instancetype)initWithTitle:(nullable NSString *)title
                      message:(nullable NSString *)message
                 minimumValue:(NSInteger)minimumValue
                 maximumValue:(NSInteger)maximumValue
                 initialValue:(NSInteger)initialValue
                  stepperStep:(NSInteger)stepperStep
                    unitLabel:(nullable NSString *)unitLabel
                 confirmTitle:(nullable NSString *)confirmTitle
                        theme:(nullable K93Theme *)theme {
    self = [super initWithTheme:theme];
    if (self) {
        _pickerTitle = [title copy];
        _pickerMessage = [message copy];
        if (minimumValue > maximumValue) {
            NSInteger tmp = minimumValue;
            minimumValue = maximumValue;
            maximumValue = tmp;
        }
        _minimumValue = minimumValue;
        _maximumValue = maximumValue;
        _stepperStep = MAX(1, stepperStep);
        _wheelStep = 1;
        _currentValue = MAX(_minimumValue, MIN(_maximumValue, initialValue));
        _unitLabel = [unitLabel copy];
        if (_unitLabel.length > 1 && [_unitLabel hasSuffix:@"s"]) {
            _singularUnitLabel = [_unitLabel substringToIndex:_unitLabel.length - 1];
        } else {
            _singularUnitLabel = [_unitLabel copy];
        }
        _confirmTitle = (confirmTitle.length > 0) ? [confirmTitle copy] : @"Set";
        _cancelTitle = @"Cancel";
        _preferredWidth = 360.0f;
        _isKeyboardMode = NO;
        self.automaticallyAdjustsScrollViewInsets = NO;
    }
    return self;
}

- (void)dealloc {
    _pickerView.titleForRow = nil;
    _pickerView.onSelectedRowChanged = nil;
    _numericTextField.delegate = nil;
}

+ (instancetype)presentNumberPickerFrom:(UIViewController *)presenter
                                  title:(nullable NSString *)title
                                message:(nullable NSString *)message
                           minimumValue:(NSInteger)minimumValue
                           maximumValue:(NSInteger)maximumValue
                           initialValue:(NSInteger)initialValue
                            stepperStep:(NSInteger)stepperStep
                              unitLabel:(nullable NSString *)unitLabel
                           confirmTitle:(nullable NSString *)confirmTitle
                                  theme:(nullable K93Theme *)theme
                              onConfirm:(void (^)(NSInteger value))onConfirm {
    K93NumberPickerSheetController *picker =
        [[K93NumberPickerSheetController alloc] initWithTitle:title
                                                      message:message
                                                 minimumValue:minimumValue
                                                 maximumValue:maximumValue
                                                 initialValue:initialValue
                                                  stepperStep:stepperStep
                                                    unitLabel:unitLabel
                                                 confirmTitle:confirmTitle
                                                        theme:theme];
    picker.onConfirm = onConfirm;
    [picker presentFromViewController:presenter];
    return picker;
}

- (NSInteger)clampedValue:(NSInteger)value {
    NSInteger lo = MIN(self.minimumValue, self.maximumValue);
    NSInteger hi = MAX(self.minimumValue, self.maximumValue);
    return MAX(lo, MIN(hi, value));
}

- (NSInteger)wheelRowCount {
    int64_t lo = (int64_t)MIN(self.minimumValue, self.maximumValue);
    int64_t hi = (int64_t)MAX(self.minimumValue, self.maximumValue);
    int64_t step = (int64_t)MAX(1, self.wheelStep);
    int64_t span = hi - lo;
    int64_t count = (span / step) + 1;
    if ((span % step) != 0) {
        count += 1; /* Include exact maximumValue as the final row */
    }
    if (count > (int64_t)NSIntegerMax) count = (int64_t)NSIntegerMax;
    return (NSInteger)count;
}

- (NSInteger)valueForWheelRow:(NSInteger)row {
    int64_t lo = (int64_t)MIN(self.minimumValue, self.maximumValue);
    int64_t hi = (int64_t)MAX(self.minimumValue, self.maximumValue);
    int64_t step = (int64_t)MAX(1, self.wheelStep);
    int64_t r = (row < 0) ? 0 : (int64_t)row;
    int64_t val = lo + r * step;
    if (val > hi) val = hi;
    if (val < lo) val = lo;
    return [self clampedValue:(NSInteger)val];
}

- (NSInteger)wheelRowForValue:(NSInteger)value {
    int64_t clamped = (int64_t)[self clampedValue:value];
    int64_t lo = (int64_t)MIN(self.minimumValue, self.maximumValue);
    int64_t hi = (int64_t)MAX(self.minimumValue, self.maximumValue);
    int64_t step = (int64_t)MAX(1, self.wheelStep);
    NSInteger count = [self wheelRowCount];
    if (clamped >= hi) return MAX(0, count - 1);
    int64_t row = (clamped - lo) / step;
    if (row < 0) row = 0;
    if (row >= (int64_t)count) row = (int64_t)count - 1;
    return (NSInteger)row;
}

- (NSString *)formattedValueText:(NSInteger)value {
    NSString *unit = (value == 1 && self.singularUnitLabel.length > 0)
        ? self.singularUnitLabel
        : self.unitLabel;
    if (unit.length > 0) {
        return [NSString stringWithFormat:@"%ld %@", (long)value, unit];
    }
    return [NSString stringWithFormat:@"%ld", (long)value];
}

- (void)viewDidLoad {
    [super viewDidLoad];
    UIView *card = self.cardContainerView;

    self.titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:17.0f] ?: [UIFont boldSystemFontOfSize:17.0f];
    self.titleLabel.textAlignment = NSTextAlignmentCenter;
    self.titleLabel.numberOfLines = 2;
    self.titleLabel.text = self.pickerTitle;
    [card addSubview:self.titleLabel];

    self.messageLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.messageLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
    self.messageLabel.textAlignment = NSTextAlignmentCenter;
    self.messageLabel.numberOfLines = 2;
    self.messageLabel.text = self.pickerMessage;
    [card addSubview:self.messageLabel];

    self.headerDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [card addSubview:self.headerDivider];

    NSString *decTitle = (self.stepperStep > 1) ? [NSString stringWithFormat:@"-%ld", (long)self.stepperStep] : @"-";
    NSString *incTitle = (self.stepperStep > 1) ? [NSString stringWithFormat:@"+%ld", (long)self.stepperStep] : @"+";

    self.decrementButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.decrementButton setTitle:decTitle forState:UIControlStateNormal];
    self.decrementButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:(self.stepperStep > 1 ? 15.0f : 22.0f)]
        ?: [UIFont boldSystemFontOfSize:18.0f];
    self.decrementButton.layer.cornerRadius = 10.0f;
    self.decrementButton.layer.borderWidth = 1.0f;
    self.decrementButton.accessibilityLabel = [NSString stringWithFormat:@"Decrease by %ld", (long)self.stepperStep];
    [self.decrementButton addTarget:self action:@selector(handleDecrementTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.decrementButton];

    self.valueReadoutLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.valueReadoutLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:21.0f] ?: [UIFont boldSystemFontOfSize:21.0f];
    self.valueReadoutLabel.textAlignment = NSTextAlignmentCenter;
    self.valueReadoutLabel.adjustsFontSizeToFitWidth = YES;
    self.valueReadoutLabel.minimumScaleFactor = 0.75f;
    [card addSubview:self.valueReadoutLabel];

    self.incrementButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.incrementButton setTitle:incTitle forState:UIControlStateNormal];
    self.incrementButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:(self.stepperStep > 1 ? 15.0f : 22.0f)]
        ?: [UIFont boldSystemFontOfSize:18.0f];
    self.incrementButton.layer.cornerRadius = 10.0f;
    self.incrementButton.layer.borderWidth = 1.0f;
    self.incrementButton.accessibilityLabel = [NSString stringWithFormat:@"Increase by %ld", (long)self.stepperStep];
    [self.incrementButton addTarget:self action:@selector(handleIncrementTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.incrementButton];

    self.pickerView = [[K93WheelRollerView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 320.0f, 162.0f) theme:self.theme];
    self.pickerView.rowHeight = 36.0f;
    self.pickerView.numberOfRows = [self wheelRowCount];
    __weak typeof(self) weakSelf = self;
    self.pickerView.titleForRow = ^NSString *(NSInteger row) {
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return @"";
        return [strongSelf formattedValueText:[strongSelf valueForWheelRow:row]];
    };
    self.pickerView.onSelectedRowChanged = ^(NSInteger row) {
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf handleWheelSelectedRow:row];
    };
    [card addSubview:self.pickerView];

    self.numericTextField = [[UITextField alloc] initWithFrame:CGRectZero];
    self.numericTextField.delegate = self;
    self.numericTextField.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:20.0f] ?: [UIFont boldSystemFontOfSize:20.0f];
    self.numericTextField.textAlignment = NSTextAlignmentCenter;
    self.numericTextField.borderStyle = UITextBorderStyleNone;
    self.numericTextField.layer.cornerRadius = 10.0f;
    self.numericTextField.layer.borderWidth = 1.0f;
    self.numericTextField.keyboardType = (self.minimumValue < 0)
        ? UIKeyboardTypeNumbersAndPunctuation
        : UIKeyboardTypeNumberPad;
    self.numericTextField.autocapitalizationType = UITextAutocapitalizationTypeNone;
    self.numericTextField.autocorrectionType = UITextAutocorrectionTypeNo;
    self.numericTextField.clearButtonMode = UITextFieldViewModeWhileEditing;
    self.numericTextField.returnKeyType = UIReturnKeyDone;
    self.numericTextField.hidden = YES;
    [self.numericTextField addTarget:self action:@selector(handleNumericFieldChanged:) forControlEvents:UIControlEventEditingChanged];
    [card addSubview:self.numericTextField];

    self.keyboardToggleButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.keyboardToggleButton setTitle:@"Keyboard" forState:UIControlStateNormal];
    self.keyboardToggleButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:13.5f] ?: [UIFont systemFontOfSize:13.5f];
    self.keyboardToggleButton.layer.cornerRadius = 8.0f;
    self.keyboardToggleButton.layer.borderWidth = 1.0f;
    self.keyboardToggleButton.contentEdgeInsets = UIEdgeInsetsMake(0.0f, 14.0f, 0.0f, 14.0f);
    [self.keyboardToggleButton addTarget:self action:@selector(handleToggleKeyboardMode:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.keyboardToggleButton];

    self.buttonDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [card addSubview:self.buttonDivider];

    self.cancelButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.cancelButton setTitle:self.cancelTitle forState:UIControlStateNormal];
    self.cancelButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    [self.cancelButton addTarget:self action:@selector(handleCancelTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.cancelButton];

    self.confirmButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.confirmButton setTitle:self.confirmTitle forState:UIControlStateNormal];
    self.confirmButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f];
    [self.confirmButton addTarget:self action:@selector(handleConfirmTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.confirmButton];

    [self applyTheme:self.theme];
    [self syncControlsToCurrentValueAnimated:NO];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self syncControlsToCurrentValueAnimated:NO];
}

- (void)applyTheme:(K93Theme *)theme {
    [super applyTheme:theme];
    if (!self.isViewLoaded || !self.pickerView) return;

    self.titleLabel.textColor = self.theme.primaryOnGlassColor;
    self.messageLabel.textColor = self.theme.secondaryOnGlassColor;
    self.headerDivider.backgroundColor = self.theme.hairlineColor;
    self.buttonDivider.backgroundColor = self.theme.hairlineColor;
    self.valueReadoutLabel.textColor = self.theme.primaryOnGlassColor;

    UIColor *pillBg = self.theme.activePillFillColor;
    UIColor *borderCol = self.theme.outerBorderColor;
    self.decrementButton.backgroundColor = pillBg;
    self.decrementButton.layer.borderColor = borderCol.CGColor;
    [self.decrementButton setTitleColor:self.theme.primaryOnGlassColor forState:UIControlStateNormal];

    self.incrementButton.backgroundColor = pillBg;
    self.incrementButton.layer.borderColor = borderCol.CGColor;
    [self.incrementButton setTitleColor:self.theme.primaryOnGlassColor forState:UIControlStateNormal];

    self.keyboardToggleButton.backgroundColor = [UIColor clearColor];
    self.keyboardToggleButton.layer.borderColor = self.theme.hairlineColor.CGColor;
    [self.keyboardToggleButton setTitleColor:self.theme.accentOnGlassColor forState:UIControlStateNormal];

    UIKeyboardAppearance kbApp = self.theme.isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceDefault;
    UIColor *fieldBg = self.theme.isEInk
        ? [UIColor whiteColor]
        : (self.theme.isDark ? [UIColor colorWithWhite:1.0f alpha:0.08f] : [UIColor colorWithWhite:0.0f alpha:0.05f]);
    UIColor *fieldBorder = self.theme.isEInk ? [UIColor blackColor] : self.theme.hairlineColor;
    self.numericTextField.keyboardAppearance = kbApp;
    self.numericTextField.textColor = self.theme.primaryOnGlassColor;
    self.numericTextField.tintColor = self.theme.accentOnGlassColor;
    self.numericTextField.backgroundColor = fieldBg;
    self.numericTextField.layer.borderColor = fieldBorder.CGColor;
    NSString *rangePh = [NSString stringWithFormat:@"%ld to %ld", (long)self.minimumValue, (long)self.maximumValue];
    self.numericTextField.attributedPlaceholder = [[NSAttributedString alloc] initWithString:rangePh
                                                                                  attributes:@{
        NSForegroundColorAttributeName: self.theme.secondaryOnGlassColor
    }];

    UIImage *subtleHl = k93_solidButtonImage(self.theme.activePillFillColor, nil, 10.0f);
    [self.cancelButton setTitleColor:self.theme.secondaryOnGlassColor forState:UIControlStateNormal];
    [self.cancelButton setBackgroundImage:subtleHl forState:UIControlStateHighlighted];

    UIImage *primaryBg = k93_solidButtonImage(self.theme.accentOnGlassColor, nil, 10.0f);
    UIImage *primaryHl = k93_solidButtonImage([self.theme.accentOnGlassColor colorWithAlphaComponent:0.80f], nil, 10.0f);
    [self.confirmButton setBackgroundImage:primaryBg forState:UIControlStateNormal];
    [self.confirmButton setBackgroundImage:primaryHl forState:UIControlStateHighlighted];
    [self.confirmButton setTitleColor:self.theme.onAccentButtonColor forState:UIControlStateNormal];

    self.pickerView.numberOfRows = [self wheelRowCount];
    [self.pickerView applyTheme:self.theme];
    [self.pickerView reloadData];
    [self syncControlsToCurrentValueAnimated:NO];
}

- (void)updateStepperStatesForValue:(NSInteger)value {
    BOOL canDec = (value > self.minimumValue);
    BOOL canInc = (value < self.maximumValue);
    self.decrementButton.enabled = canDec;
    self.decrementButton.alpha = canDec ? 1.0f : 0.35f;
    self.incrementButton.enabled = canInc;
    self.incrementButton.alpha = canInc ? 1.0f : 0.35f;
}

- (void)syncControlsToCurrentValueAnimated:(BOOL)animated {
    self.currentValue = [self clampedValue:self.currentValue];
    self.valueReadoutLabel.text = [self formattedValueText:self.currentValue];
    [self updateStepperStatesForValue:self.currentValue];

    NSInteger count = [self wheelRowCount];
    if (self.pickerView.numberOfRows != count) {
        self.pickerView.numberOfRows = count;
        [self.pickerView reloadData];
    }
    NSInteger row = [self wheelRowForValue:self.currentValue];
    if (row >= 0 && row < count) {
        [self.pickerView selectRow:row animated:animated];
    }
    if (!self.numericTextField.isFirstResponder) {
        self.numericTextField.text = [NSString stringWithFormat:@"%ld", (long)self.currentValue];
    }
}

- (void)handleWheelSelectedRow:(NSInteger)row {
    self.currentValue = [self valueForWheelRow:row];
    self.valueReadoutLabel.text = [self formattedValueText:self.currentValue];
    if (!self.numericTextField.isFirstResponder) {
        self.numericTextField.text = [NSString stringWithFormat:@"%ld", (long)self.currentValue];
    }
    [self updateStepperStatesForValue:self.currentValue];
}

- (void)setKeyboardModeEnabled:(BOOL)enabled animated:(BOOL)animated {
    if (self.isKeyboardMode == enabled) return;
    if (!enabled) {
        NSString *raw = [self.numericTextField.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        if (raw.length > 0) {
            self.currentValue = [self clampedValue:[raw integerValue]];
        }
        [self.numericTextField resignFirstResponder];
    }

    self.isKeyboardMode = enabled;
    self.pickerView.hidden = enabled;
    self.numericTextField.hidden = !enabled;
    [self.keyboardToggleButton setTitle:(enabled ? @"Scroll Wheel" : @"Keyboard")
                               forState:UIControlStateNormal];

    if (enabled) {
        self.numericTextField.text = [NSString stringWithFormat:@"%ld", (long)self.currentValue];
    } else {
        [self syncControlsToCurrentValueAnimated:NO];
    }

    void (^applyLayout)(void) = ^{
        [self layoutCardContainer];
        [self layoutPickerContents];
    };
    if (animated) {
        [UIView animateWithDuration:0.20 animations:applyLayout];
    } else {
        applyLayout();
    }

    if (enabled && self.view.window != nil) {
        [self.numericTextField becomeFirstResponder];
    }
}

- (CGFloat)computedHeaderHeightForWidth:(CGFloat)width {
    CGFloat innerW = MAX(120.0f, width - 40.0f);
    CGFloat h = 16.0f;
    if (self.pickerTitle.length > 0) {
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        h += ceilf((float)sz.height);
    }
    if (self.pickerMessage.length > 0) {
        if (self.pickerTitle.length > 0) h += 4.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        h += ceilf((float)sz.height);
    }
    h += 14.0f;
    return h;
}

- (CGRect)targetCardFrameForContainerBounds:(CGRect)bounds keyboardOverlap:(CGFloat)keyboardOverlap {
    CGFloat w = floorf((float)MIN(self.preferredWidth, bounds.size.width - 32.0f));
    CGFloat headerH = [self computedHeaderHeightForWidth:w];
    CGFloat stepperAreaH = 60.0f;
    CGFloat middleH = self.isKeyboardMode ? 64.0f : 162.0f;
    CGFloat toggleRowH = 48.0f;
    CGFloat buttonAreaH = 68.0f;
    CGFloat totalH = headerH + 1.0f + stepperAreaH + middleH + toggleRowH + 1.0f + buttonAreaH;
    CGFloat maxH = floorf((float)(bounds.size.height - keyboardOverlap - 44.0f));
    CGFloat h = floorf((float)MIN(totalH, maxH));
    CGFloat availH = MAX(h + 24.0f, bounds.size.height - keyboardOverlap);
    CGFloat x = floorf((float)((bounds.size.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(28.0f, (availH - h) * 0.5f));
    return CGRectMake(x, y, w, h);
}

- (void)layoutCardContents {
    [self layoutPickerContents];
}

- (void)layoutPickerContents {
    if (!self.isViewLoaded) return;
    CGRect b = self.cardContainerView.bounds;
    CGFloat w = floorf((float)b.size.width);
    CGFloat h = floorf((float)b.size.height);
    if (w < 120.0f || h < 120.0f) return;

    CGFloat innerW = MAX(100.0f, w - 40.0f);
    CGFloat y = 16.0f;

    if (self.pickerTitle.length > 0) {
        self.titleLabel.hidden = NO;
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        self.titleLabel.frame = CGRectMake(20.0f, y, innerW, ceilf((float)sz.height));
        y += ceilf((float)sz.height);
    } else {
        self.titleLabel.hidden = YES;
    }

    if (self.pickerMessage.length > 0) {
        self.messageLabel.hidden = NO;
        if (self.pickerTitle.length > 0) y += 4.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        self.messageLabel.frame = CGRectMake(20.0f, y, innerW, ceilf((float)sz.height));
        y += ceilf((float)sz.height);
    } else {
        self.messageLabel.hidden = YES;
    }

    y += 14.0f;
    self.headerDivider.frame = CGRectMake(1.0f, y, w - 2.0f, 1.0f);
    y += 1.0f;

    CGFloat stepBtnW = 56.0f;
    CGFloat stepBtnH = 44.0f;
    CGFloat stepY = y + 10.0f;
    self.decrementButton.frame = CGRectMake(20.0f, stepY, stepBtnW, stepBtnH);
    self.incrementButton.frame = CGRectMake(w - 20.0f - stepBtnW, stepY, stepBtnW, stepBtnH);
    self.valueReadoutLabel.frame = CGRectMake(20.0f + stepBtnW + 8.0f, stepY,
                                              MAX(60.0f, w - 40.0f - stepBtnW * 2.0f - 16.0f), stepBtnH);
    y += 60.0f;

    CGFloat dividerY = h - 69.0f;
    CGFloat toggleH = 36.0f;
    CGFloat toggleY = dividerY - toggleH - 6.0f;
    CGFloat middleAvailH = MAX(48.0f, toggleY - y);

    if (self.isKeyboardMode) {
        CGFloat tfH = 46.0f;
        CGFloat tfY = y + floorf((float)((middleAvailH - tfH) * 0.5f));
        self.numericTextField.frame = CGRectMake(32.0f, tfY, MAX(80.0f, w - 64.0f), tfH);
        self.pickerView.frame = CGRectMake(16.0f, y, w - 32.0f, 162.0f);
    } else {
        CGFloat pH = MIN(162.0f, middleAvailH);
        CGFloat pY = y + floorf((float)((middleAvailH - pH) * 0.5f));
        self.pickerView.frame = CGRectMake(16.0f, pY, w - 32.0f, pH);
        self.numericTextField.frame = CGRectMake(32.0f, y + 8.0f, MAX(80.0f, w - 64.0f), 46.0f);
    }

    CGFloat toggleW = 132.0f;
    self.keyboardToggleButton.frame = CGRectMake(floorf((float)((w - toggleW) * 0.5f)), toggleY, toggleW, toggleH);

    self.buttonDivider.frame = CGRectMake(1.0f, dividerY, w - 2.0f, 1.0f);
    CGFloat pad = 16.0f;
    CGFloat gap = 12.0f;
    CGFloat bw = floorf((float)((w - pad * 2.0f - gap) * 0.5f));
    self.cancelButton.frame = CGRectMake(pad, dividerY + 13.0f, bw, 44.0f);
    self.confirmButton.frame = CGRectMake(pad + bw + gap, dividerY + 13.0f, w - pad * 2.0f - bw - gap, 44.0f);
}

- (void)decrementValue {
    NSInteger next = [self clampedValue:(self.currentValue - MAX(1, self.stepperStep))];
    self.currentValue = next;
    [self syncControlsToCurrentValueAnimated:(self.view.window != nil)];
    if (self.isKeyboardMode) {
        self.numericTextField.text = [NSString stringWithFormat:@"%ld", (long)next];
    }
}

- (void)incrementValue {
    NSInteger next = [self clampedValue:(self.currentValue + MAX(1, self.stepperStep))];
    self.currentValue = next;
    [self syncControlsToCurrentValueAnimated:(self.view.window != nil)];
    if (self.isKeyboardMode) {
        self.numericTextField.text = [NSString stringWithFormat:@"%ld", (long)next];
    }
}

- (void)handleDecrementTap:(id)sender { (void)sender; [self decrementValue]; }
- (void)handleIncrementTap:(id)sender { (void)sender; [self incrementValue]; }
- (void)handleToggleKeyboardMode:(id)sender { (void)sender; [self setKeyboardModeEnabled:!self.isKeyboardMode animated:YES]; }

- (void)handleNumericFieldChanged:(UITextField *)textField {
    NSString *raw = [textField.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (raw.length == 0) return;
    NSInteger parsed = [self clampedValue:[raw integerValue]];
    self.currentValue = parsed;
    self.valueReadoutLabel.text = [self formattedValueText:parsed];
    [self updateStepperStatesForValue:parsed];
}

- (void)handleBackgroundTapDismiss {
    [self handleCancelTap:nil];
}

- (void)handleCancelTap:(id)sender {
    (void)sender;
    void (^cancelBlock)(void) = [self.onCancel copy];
    [self dismissOverlayWithCompletion:^{
        if (cancelBlock) cancelBlock();
    }];
}

- (void)handleConfirmTap:(id)sender {
    (void)sender;
    if (self.isKeyboardMode) {
        NSString *raw = [self.numericTextField.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        if (raw.length > 0) {
            self.currentValue = [self clampedValue:[raw integerValue]];
        }
    }
    NSInteger finalValue = [self clampedValue:self.currentValue];
    void (^confirmBlock)(NSInteger) = [self.onConfirm copy];
    [self dismissOverlayWithCompletion:^{
        if (confirmBlock) confirmBlock(finalValue);
    }];
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField {
    [self handleConfirmTap:textField];
    return YES;
}

@end

#pragma mark - K93ToastView

static const NSInteger kK93ToastTag = 930417;

@interface K93ToastView ()
@property (nonatomic, copy, readwrite) NSString *message;
@property (nonatomic, copy, readwrite, nullable) NSString *iconName;
@property (nonatomic, strong) UIImageView *bgImageView;
@property (nonatomic, strong) UIImageView *iconImageView;
@property (nonatomic, strong) UILabel *messageLabel;
@property (nonatomic, assign) BOOL dismissed;
@end

@implementation K93ToastView

+ (K93ToastView *)showInView:(UIView *)parentView
                     message:(NSString *)message
                       theme:(nullable K93Theme *)theme {
    return [self showInView:parentView message:message iconName:@"check" theme:theme duration:2.0];
}

+ (K93ToastView *)showInView:(UIView *)parentView
                     message:(NSString *)message
                    iconName:(nullable NSString *)iconName
                       theme:(nullable K93Theme *)theme
                    duration:(NSTimeInterval)duration {
    K93Theme *resolved = theme ?: [K93Theme currentTheme];
    K93ToastView *toast = [[K93ToastView alloc] initWithMessage:message iconName:iconName theme:resolved];
    if (!parentView) return toast;

    /* Dismiss any prior toast in parentView so pills never stack awkwardly */
    UIView *existing = [parentView viewWithTag:kK93ToastTag];
    if ([existing isKindOfClass:[K93ToastView class]]) {
        [(K93ToastView *)existing dismissAnimated:NO];
    }

    toast.tag = kK93ToastTag;
    CGSize bounds = parentView.bounds.size;
    CGFloat maxW = MAX(180.0f, bounds.width - 48.0f);
    CGSize fit = [toast sizeThatFits:CGSizeMake(maxW, 44.0f)];
    CGFloat w = floorf((float)MIN(maxW, MAX(120.0f, fit.width)));
    CGFloat h = 44.0f;
    CGFloat x = floorf((float)((bounds.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(24.0f, bounds.height - h - 28.0f));
    toast.frame = CGRectMake(x, y, w, h);
    toast.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin |
                             UIViewAutoresizingFlexibleRightMargin |
                             UIViewAutoresizingFlexibleTopMargin;

    toast.alpha = 0.0f;
    toast.transform = CGAffineTransformMakeTranslation(0.0f, 10.0f);
    [parentView addSubview:toast];

    [UIView animateWithDuration:0.18
                          delay:0.0
                        options:UIViewAnimationOptionCurveEaseOut
                     animations:^{
        toast.alpha = 1.0f;
        toast.transform = CGAffineTransformIdentity;
    } completion:nil];

    NSTimeInterval stay = (duration > 0.2) ? duration : 2.0;
    __weak typeof(toast) weakToast = toast;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(stay * (double)NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
        [weakToast dismissAnimated:YES];
    });
    return toast;
}

- (instancetype)initWithMessage:(NSString *)message
                       iconName:(nullable NSString *)iconName
                          theme:(K93Theme *)theme {
    self = [super initWithFrame:CGRectMake(0.0f, 0.0f, 220.0f, 44.0f)];
    if (self) {
        _message = [message copy] ?: @"";
        _iconName = [iconName copy];
        self.userInteractionEnabled = NO;
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;

        _bgImageView = [[UIImageView alloc] initWithImage:[K93GlassAssetFactory capsulePillImageForTheme:theme]];
        _bgImageView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _bgImageView.frame = self.bounds;
        [self addSubview:_bgImageView];

        _iconImageView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _iconImageView.contentMode = UIViewContentModeCenter;
        if (_iconName.length > 0) {
            _iconImageView.image = [K93GlassAssetFactory vectorIconNamed:_iconName
                                                                   size:16.0f
                                                                  color:theme.accentOnGlassColor];
        }
        _iconImageView.hidden = (_iconImageView.image == nil);
        [self addSubview:_iconImageView];

        _messageLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _messageLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
        _messageLabel.textColor = theme.primaryOnGlassColor;
        _messageLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        _messageLabel.text = _message;
        [self addSubview:_messageLabel];
    }
    return self;
}

- (CGSize)sizeThatFits:(CGSize)size {
    BOOL hasIcon = (self.iconImageView.image != nil);
    CGFloat padLeft = hasIcon ? 40.0f : 18.0f;
    CGFloat padRight = 18.0f;
    CGFloat maxTextW = MAX(60.0f, size.width - padLeft - padRight);
    CGSize tsz = [self.messageLabel sizeThatFits:CGSizeMake(maxTextW, 24.0f)];
    return CGSizeMake(ceilf((float)tsz.width) + padLeft + padRight, 44.0f);
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    self.bgImageView.frame = CGRectMake(0.0f, 0.0f, w, h);

    BOOL hasIcon = (self.iconImageView.image != nil);
    CGFloat textX = 18.0f;
    if (hasIcon) {
        self.iconImageView.hidden = NO;
        self.iconImageView.frame = CGRectMake(16.0f, floorf((float)((h - 16.0f) * 0.5f)), 16.0f, 16.0f);
        textX = 40.0f;
    } else {
        self.iconImageView.hidden = YES;
    }
    self.messageLabel.frame = CGRectMake(textX, floorf((float)((h - 20.0f) * 0.5f)), MAX(40.0f, w - textX - 18.0f), 20.0f);
}

- (void)dismissAnimated:(BOOL)animated {
    if (self.dismissed) return;
    self.dismissed = YES;
    if (!animated) {
        [self removeFromSuperview];
        return;
    }
    [UIView animateWithDuration:0.18
                          delay:0.0
                        options:UIViewAnimationOptionCurveEaseIn
                     animations:^{
        self.alpha = 0.0f;
        self.transform = CGAffineTransformMakeTranslation(0.0f, 6.0f);
    } completion:^(BOOL finished) {
        (void)finished;
        [self removeFromSuperview];
    }];
}

@end
