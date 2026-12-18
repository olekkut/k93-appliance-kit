#import "K93ShortcutHUDView.h"
#import "K93GlassAssetFactory.h"
#import <QuartzCore/QuartzCore.h>
#import <math.h>

static const NSInteger      kK93ShortcutHUDTag        = 930519;
static const NSTimeInterval kK93ShortcutHUDShowDur    = 0.16;
static const NSTimeInterval kK93ShortcutHUDHideDur    = 0.13;

static UIImage *k93_hudKeycapImage(UIColor *fillColor, UIColor *borderColor) {
    const CGFloat w = 18.0f;
    const CGFloat h = 22.0f;
    const CGFloat r = 5.0f;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(w, h), NO, 1.0f);
    CGRect rect = CGRectMake(0.5f, 0.5f, w - 1.0f, h - 1.0f);
    UIBezierPath *path = [UIBezierPath bezierPathWithRoundedRect:rect cornerRadius:r];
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
    return [raw resizableImageWithCapInsets:UIEdgeInsetsMake(6.0f, 6.0f, 6.0f, 6.0f)
                               resizingMode:UIImageResizingModeStretch];
}

static NSArray<NSString *> *k93_parseKeycapsFromString(NSString *keys) {
    if (keys.length == 0) return @[];
    NSString *trimmed = [keys stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (trimmed.length == 0) return @[];
    if ([trimmed isEqualToString:@"+"]) return @[@"+"];

    NSMutableArray<NSString *> *caps = [NSMutableArray array];
    NSMutableString *cur = [NSMutableString string];
    NSUInteger len = trimmed.length;

    for (NSUInteger i = 0; i < len; i++) {
        unichar ch = [trimmed characterAtIndex:i];
        if (ch == '+') {
            NSString *tok = [cur stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
            if (tok.length > 0) {
                [caps addObject:tok];
                [cur setString:@""];
            } else if (i + 1 == len || [trimmed characterAtIndex:(i + 1)] == ' ') {
                /* Literal '+' keycap (e.g. "Cmd++" or "Cmd + +") */
                [caps addObject:@"+"];
            }
        } else {
            [cur appendFormat:@"%C", ch];
        }
    }
    NSString *tail = [cur stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
    if (tail.length > 0) {
        [caps addObject:tail];
    }
    if (caps.count == 0) {
        [caps addObject:trimmed];
    }
    return [caps copy];
}

#pragma mark - K93ShortcutItem

@interface K93ShortcutItem ()
@property (nonatomic, copy, readwrite) NSArray<NSString *> *keycaps;
@property (nonatomic, copy, readwrite) NSString *keysDisplayString;
@property (nonatomic, copy, readwrite) NSString *summary;
@end

@implementation K93ShortcutItem

+ (instancetype)itemWithKeys:(NSString *)keys summary:(NSString *)summary {
    NSArray<NSString *> *caps = k93_parseKeycapsFromString(keys ?: @"");
    return [self itemWithKeycaps:caps summary:summary];
}

+ (instancetype)itemWithKeycaps:(NSArray<NSString *> *)keycaps summary:(NSString *)summary {
    K93ShortcutItem *item = [[K93ShortcutItem alloc] init];
    item.keycaps = keycaps ?: @[];
    item.keysDisplayString = [item.keycaps componentsJoinedByString:@"+"];
    item.summary = summary ?: @"";
    return item;
}

@end

#pragma mark - K93ShortcutGroup

@interface K93ShortcutGroup ()
@property (nonatomic, copy, readwrite) NSString *title;
@property (nonatomic, copy, readwrite) NSArray<K93ShortcutItem *> *items;
@end

@implementation K93ShortcutGroup

+ (instancetype)groupWithTitle:(NSString *)title items:(NSArray<K93ShortcutItem *> *)items {
    K93ShortcutGroup *g = [[K93ShortcutGroup alloc] init];
    g.title = title ?: @"";
    g.items = items ?: @[];
    return g;
}

@end

#pragma mark - Internal Group Layout Views

@interface K93ShortcutRowView : UIView
@property (nonatomic, strong) UILabel *summaryLabel;
@property (nonatomic, strong) NSMutableArray<UIImageView *> *keycapBgViews;
@property (nonatomic, strong) NSMutableArray<UILabel *> *keycapLabels;
@property (nonatomic, strong) K93ShortcutItem *item;
@end

@implementation K93ShortcutRowView

- (instancetype)initWithItem:(K93ShortcutItem *)item
                       theme:(K93Theme *)theme
                 keycapImage:(UIImage *)keycapImage {
    self = [super initWithFrame:CGRectZero];
    if (self) {
        _item = item;
        _keycapBgViews = [NSMutableArray arrayWithCapacity:item.keycaps.count];
        _keycapLabels = [NSMutableArray arrayWithCapacity:item.keycaps.count];
        self.backgroundColor = [UIColor clearColor];

        _summaryLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _summaryLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:13.5f] ?: [UIFont systemFontOfSize:13.5f];
        _summaryLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        _summaryLabel.text = item.summary;
        [self addSubview:_summaryLabel];

        UIFont *capFont = [UIFont fontWithName:@"Menlo-Bold" size:11.5f] ?: [UIFont boldSystemFontOfSize:11.5f];
        for (NSString *cap in item.keycaps) {
            UIImageView *bg = [[UIImageView alloc] initWithImage:keycapImage];
            bg.userInteractionEnabled = NO;
            [self addSubview:bg];
            [_keycapBgViews addObject:bg];

            UILabel *lbl = [[UILabel alloc] initWithFrame:CGRectZero];
            lbl.font = capFont;
            lbl.textAlignment = NSTextAlignmentCenter;
            lbl.text = cap;
            [self addSubview:lbl];
            [_keycapLabels addObject:lbl];
        }

        [self applyTheme:theme keycapImage:keycapImage];
    }
    return self;
}

- (void)applyTheme:(K93Theme *)theme keycapImage:(UIImage *)keycapImage {
    self.summaryLabel.textColor = theme.primaryOnGlassColor;
    for (UIImageView *bg in self.keycapBgViews) {
        bg.image = keycapImage;
    }
    for (UILabel *lbl in self.keycapLabels) {
        lbl.textColor = theme.codeTextColor;
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 60.0f || h < 20.0f) return;

    const CGFloat capH = 22.0f;
    const CGFloat capY = floorf((float)((h - capH) * 0.5f));
    const CGFloat capGap = 4.0f;

    /* Layout keycaps right-aligned from right edge */
    CGFloat rx = w;
    for (NSInteger i = (NSInteger)self.keycapLabels.count - 1; i >= 0; i--) {
        UILabel *lbl = self.keycapLabels[(NSUInteger)i];
        UIImageView *bg = self.keycapBgViews[(NSUInteger)i];
        CGSize tsz = [lbl sizeThatFits:CGSizeMake(120.0f, capH)];
        CGFloat cw = MAX(24.0f, ceilf((float)tsz.width) + 12.0f);
        rx -= cw;
        CGRect capFrame = CGRectMake(floorf((float)rx), capY, cw, capH);
        bg.frame = capFrame;
        lbl.frame = capFrame;
        if (i > 0) {
            rx -= capGap;
        }
    }

    CGFloat summaryW = MAX(0.0f, rx - 10.0f);
    self.summaryLabel.frame = CGRectMake(0.0f, floorf((float)((h - 20.0f) * 0.5f)), summaryW, 20.0f);
}

@end

@interface K93ShortcutGroupView : UIView
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UIView *underlineView;
@property (nonatomic, strong) NSMutableArray<K93ShortcutRowView *> *rowViews;
@property (nonatomic, strong) K93ShortcutGroup *group;
@end

@implementation K93ShortcutGroupView

- (instancetype)initWithGroup:(K93ShortcutGroup *)group
                        theme:(K93Theme *)theme
                  keycapImage:(UIImage *)keycapImage {
    self = [super initWithFrame:CGRectZero];
    if (self) {
        _group = group;
        _rowViews = [NSMutableArray arrayWithCapacity:group.items.count];
        self.backgroundColor = [UIColor clearColor];

        _titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:11.5f] ?: [UIFont boldSystemFontOfSize:11.5f];
        _titleLabel.text = [group.title uppercaseString];
        [self addSubview:_titleLabel];

        _underlineView = [[UIView alloc] initWithFrame:CGRectZero];
        [self addSubview:_underlineView];

        for (K93ShortcutItem *item in group.items) {
            K93ShortcutRowView *rv = [[K93ShortcutRowView alloc] initWithItem:item
                                                                        theme:theme
                                                                  keycapImage:keycapImage];
            [self addSubview:rv];
            [_rowViews addObject:rv];
        }

        [self applyTheme:theme keycapImage:keycapImage];
    }
    return self;
}

- (void)applyTheme:(K93Theme *)theme keycapImage:(UIImage *)keycapImage {
    self.titleLabel.textColor = theme.accentOnGlassColor;
    self.underlineView.backgroundColor = theme.hairlineColor;
    for (K93ShortcutRowView *rv in self.rowViews) {
        [rv applyTheme:theme keycapImage:keycapImage];
    }
}

+ (CGFloat)heightForGroup:(K93ShortcutGroup *)group {
    const CGFloat headerH = 24.0f;
    const CGFloat rowH = 30.0f;
    return headerH + (CGFloat)group.items.count * rowH + 6.0f;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    if (w < 60.0f) return;

    self.titleLabel.frame = CGRectMake(0.0f, 0.0f, w, 16.0f);
    self.underlineView.frame = CGRectMake(0.0f, 20.0f, w, 1.0f);

    CGFloat y = 24.0f;
    const CGFloat rowH = 30.0f;
    for (K93ShortcutRowView *rv in self.rowViews) {
        rv.frame = CGRectMake(0.0f, y, w, rowH);
        y += rowH;
    }
}

@end

#pragma mark - K93ShortcutHUDView

@interface K93ShortcutHUDView ()
@property (nonatomic, assign, readwrite, getter=isVisible) BOOL visible;
@property (nonatomic, assign) BOOL isHiding;
@property (nonatomic, assign) NSUInteger animationGeneration;
@property (nonatomic, strong, readwrite) UIControl *scrimControl;
@property (nonatomic, strong, readwrite) UIView *cardView;
@property (nonatomic, strong) UIImageView *cardBackgroundImageView;
@property (nonatomic, strong) UIImageView *headerIconView;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *subtitleLabel;
@property (nonatomic, strong) UIButton *closeButton;
@property (nonatomic, strong) UIView *headerDivider;
@property (nonatomic, strong) UIScrollView *scrollView;
@property (nonatomic, strong) UIView *footerDivider;
@property (nonatomic, strong) UILabel *footerLabel;
@property (nonatomic, strong) NSMutableArray<K93ShortcutGroupView *> *groupViews;
@property (nonatomic, strong, nullable) UIImage *cachedKeycapImage;
@property (nonatomic, copy) NSArray<UIKeyCommand *> *cachedDismissCommands;
@end

@implementation K93ShortcutHUDView

- (instancetype)initWithFrame:(CGRect)frame {
    self = [self initWithTitle:nil groups:@[] theme:nil];
    if (self && !CGRectIsEmpty(frame)) {
        self.frame = frame;
    }
    return self;
}

- (instancetype)initWithGroups:(NSArray<K93ShortcutGroup *> *)groups
                         theme:(nullable K93Theme *)theme {
    return [self initWithTitle:nil groups:groups theme:theme];
}

- (instancetype)initWithTitle:(nullable NSString *)title
                       groups:(NSArray<K93ShortcutGroup *> *)groups
                        theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:CGRectZero];
    if (self) {
        self.tag = kK93ShortcutHUDTag;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        self.backgroundColor = [UIColor clearColor];

        _theme = theme ?: [K93Theme currentTheme];
        _title = (title.length > 0) ? [title copy] : @"Keyboard Shortcuts";
        _subtitle = @"Press Cmd+/ or Esc to dismiss";
        _groups = [groups copy] ?: @[];
        _dismissesOnBackgroundTap = YES;
        _visible = NO;
        _isHiding = NO;
        _groupViews = [NSMutableArray array];

        _scrimControl = [[UIControl alloc] initWithFrame:CGRectZero];
        _scrimControl.accessibilityLabel = @"Dismiss keyboard shortcuts";
        [_scrimControl addTarget:self
                          action:@selector(handleScrimTap:)
                forControlEvents:UIControlEventTouchUpInside];
        [self addSubview:_scrimControl];

        _cardView = [[UIView alloc] initWithFrame:CGRectZero];
        _cardView.backgroundColor = [UIColor clearColor];
        _cardView.opaque = NO;
        _cardView.clipsToBounds = YES;
        [self addSubview:_cardView];

        _cardBackgroundImageView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _cardBackgroundImageView.userInteractionEnabled = NO;
        [_cardView addSubview:_cardBackgroundImageView];

        _headerIconView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _headerIconView.contentMode = UIViewContentModeCenter;
        _headerIconView.userInteractionEnabled = NO;
        [_cardView addSubview:_headerIconView];

        _titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:17.0f] ?: [UIFont boldSystemFontOfSize:17.0f];
        _titleLabel.text = _title;
        [_cardView addSubview:_titleLabel];

        _subtitleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _subtitleLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:12.5f] ?: [UIFont systemFontOfSize:12.5f];
        _subtitleLabel.text = _subtitle;
        [_cardView addSubview:_subtitleLabel];

        _closeButton = [UIButton buttonWithType:UIButtonTypeCustom];
        _closeButton.accessibilityLabel = @"Close";
        [_closeButton addTarget:self
                         action:@selector(handleCloseTap:)
               forControlEvents:UIControlEventTouchUpInside];
        [_cardView addSubview:_closeButton];

        _headerDivider = [[UIView alloc] initWithFrame:CGRectZero];
        [_cardView addSubview:_headerDivider];

        _scrollView = [[UIScrollView alloc] initWithFrame:CGRectZero];
        _scrollView.backgroundColor = [UIColor clearColor];
        _scrollView.showsHorizontalScrollIndicator = NO;
        _scrollView.alwaysBounceVertical = NO;
        [_cardView addSubview:_scrollView];

        _footerDivider = [[UIView alloc] initWithFrame:CGRectZero];
        [_cardView addSubview:_footerDivider];

        _footerLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _footerLabel.font = [UIFont fontWithName:@"Menlo" size:11.0f] ?: [UIFont systemFontOfSize:11.0f];
        _footerLabel.textAlignment = NSTextAlignmentCenter;
        _footerLabel.text = @"Hardware Keyboard Reference | Esc or Cmd+/ to close";
        [_cardView addSubview:_footerLabel];

        _cachedDismissCommands = [K93ShortcutHUDView hudKeyCommandsWithToggleAction:@selector(handleKeyDismissCommand:)
                                                                      dismissAction:@selector(handleKeyDismissCommand:)];

        [self applyTheme:_theme];
        [self rebuildGroupViews];

        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(handleThemeNotification:)
                                                     name:K93ThemeDidChangeNotification
                                                   object:nil];
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)didMoveToWindow {
    [super didMoveToWindow];
    if (self.window != nil && self.visible && !self.isHiding) {
        [self becomeFirstResponder];
    }
}

#pragma mark - First Responder & iOS 8 UIKeyCommand Support

- (BOOL)canBecomeFirstResponder {
    return self.visible && !self.isHiding;
}

- (NSArray<UIKeyCommand *> *)keyCommands {
    return self.cachedDismissCommands;
}

- (void)handleKeyDismissCommand:(UIKeyCommand *)command {
    (void)command;
    [self hideAnimated:YES];
}

+ (UIKeyCommand *)toggleKeyCommandWithAction:(SEL)action {
    return [UIKeyCommand keyCommandWithInput:@"/"
                               modifierFlags:UIKeyModifierCommand
                                      action:action];
}

+ (UIKeyCommand *)dismissKeyCommandWithAction:(SEL)action {
    return [UIKeyCommand keyCommandWithInput:UIKeyInputEscape
                               modifierFlags:(UIKeyModifierFlags)0
                                      action:action];
}

+ (NSArray<UIKeyCommand *> *)hudKeyCommandsWithToggleAction:(SEL)toggleAction
                                              dismissAction:(SEL)dismissAction {
    NSMutableArray<UIKeyCommand *> *cmds = [NSMutableArray arrayWithCapacity:4];
    if (toggleAction) {
        UIKeyCommand *slash = [UIKeyCommand keyCommandWithInput:@"/"
                                                  modifierFlags:UIKeyModifierCommand
                                                         action:toggleAction];
        UIKeyCommand *shiftSlash = [UIKeyCommand keyCommandWithInput:@"/"
                                                       modifierFlags:(UIKeyModifierCommand | UIKeyModifierShift)
                                                              action:toggleAction];
        UIKeyCommand *qmark = [UIKeyCommand keyCommandWithInput:@"?"
                                                  modifierFlags:(UIKeyModifierCommand | UIKeyModifierShift)
                                                         action:toggleAction];
        if (slash) [cmds addObject:slash];
        if (shiftSlash) [cmds addObject:shiftSlash];
        if (qmark) [cmds addObject:qmark];
    }
    if (dismissAction) {
        UIKeyCommand *esc = [UIKeyCommand keyCommandWithInput:UIKeyInputEscape
                                                modifierFlags:(UIKeyModifierFlags)0
                                                       action:dismissAction];
        if (esc) [cmds addObject:esc];
    }
    return [cmds copy];
}

+ (nullable K93ShortcutHUDView *)activeHUDInView:(UIView *)parentView {
    if (!parentView) return nil;
    UIView *existing = [parentView viewWithTag:kK93ShortcutHUDTag];
    if ([existing isKindOfClass:[K93ShortcutHUDView class]]) {
        return (K93ShortcutHUDView *)existing;
    }
    return nil;
}

+ (nullable K93ShortcutHUDView *)toggleInView:(UIView *)parentView
                                        title:(nullable NSString *)title
                                       groups:(NSArray<K93ShortcutGroup *> *)groups
                                        theme:(nullable K93Theme *)theme {
    if (!parentView) return nil;
    K93ShortcutHUDView *active = [self activeHUDInView:parentView];
    if (active && active.visible && !active.isHiding) {
        [active hideAnimated:YES];
        return nil;
    }
    K93ShortcutHUDView *hud = [[K93ShortcutHUDView alloc] initWithTitle:title
                                                                 groups:groups
                                                                  theme:theme];
    [hud showInView:parentView animated:YES];
    return hud;
}

+ (NSArray<K93ShortcutGroup *> *)defaultApplianceShortcutGroups {
    K93ShortcutGroup *nav = [K93ShortcutGroup groupWithTitle:@"Navigation" items:@[
        [K93ShortcutItem itemWithKeys:@"Cmd+1..6" summary:@"Switch shell tabs"],
        [K93ShortcutItem itemWithKeys:@"Cmd+Shift+F" summary:@"Toggle fullscreen chrome"],
        [K93ShortcutItem itemWithKeys:@"Cmd+/" summary:@"Show or hide shortcuts"],
        [K93ShortcutItem itemWithKeys:@"Esc" summary:@"Dismiss active overlay"]
    ]];
    K93ShortcutGroup *controls = [K93ShortcutGroup groupWithTitle:@"Appliance Controls" items:@[
        [K93ShortcutItem itemWithKeys:@"Cmd+R" summary:@"Refresh active view"],
        [K93ShortcutItem itemWithKeys:@"Cmd+," summary:@"Open settings form"],
        [K93ShortcutItem itemWithKeys:@"Cmd+\\" summary:@"Toggle split sidebar"],
        [K93ShortcutItem itemWithKeys:@"Ctrl+C" summary:@"Interrupt terminal process"]
    ]];
    return @[nav, controls];
}

#pragma mark - Properties & Content

- (void)setTitle:(NSString *)title {
    _title = (title.length > 0) ? [title copy] : @"Keyboard Shortcuts";
    self.titleLabel.text = _title;
    [self setNeedsLayout];
}

- (void)setSubtitle:(nullable NSString *)subtitle {
    _subtitle = [subtitle copy];
    self.subtitleLabel.text = _subtitle;
    self.subtitleLabel.hidden = (_subtitle.length == 0);
    [self setNeedsLayout];
}

- (void)setGroups:(NSArray<K93ShortcutGroup *> *)groups {
    _groups = [groups copy] ?: @[];
    [self rebuildGroupViews];
    [self setNeedsLayout];
}

- (void)rebuildGroupViews {
    for (K93ShortcutGroupView *gv in self.groupViews) {
        [gv removeFromSuperview];
    }
    [self.groupViews removeAllObjects];

    UIImage *capImg = self.cachedKeycapImage ?: k93_hudKeycapImage(self.theme.codeBackgroundColor,
                                                                   self.theme.outerBorderColor);
    self.cachedKeycapImage = capImg;

    for (K93ShortcutGroup *g in self.groups) {
        K93ShortcutGroupView *gv = [[K93ShortcutGroupView alloc] initWithGroup:g
                                                                         theme:self.theme
                                                                   keycapImage:capImg];
        [self.scrollView addSubview:gv];
        [self.groupViews addObject:gv];
    }
}

#pragma mark - Theme

- (void)handleThemeNotification:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    CGFloat scrimAlpha = self.theme.isEInk ? 0.24f : 0.38f;
    self.scrimControl.backgroundColor = [UIColor colorWithWhite:0.0f alpha:scrimAlpha];

    self.cardBackgroundImageView.image = [K93GlassAssetFactory sheetCardImageForTheme:self.theme];
    self.headerIconView.image = [K93GlassAssetFactory vectorIconNamed:@"keyboard"
                                                                size:18.0f
                                                               color:self.theme.accentOnGlassColor];
    self.titleLabel.textColor = self.theme.primaryOnGlassColor;
    self.subtitleLabel.textColor = self.theme.secondaryOnGlassColor;

    UIImage *closeImg = [K93GlassAssetFactory circularCloseIconWithColor:self.theme.primaryOnGlassColor
                                                        backgroundColor:self.theme.activePillFillColor
                                                                   size:28.0f];
    [self.closeButton setImage:closeImg forState:UIControlStateNormal];

    self.headerDivider.backgroundColor = self.theme.hairlineColor;
    self.footerDivider.backgroundColor = self.theme.hairlineColor;
    self.footerLabel.textColor = self.theme.secondaryOnGlassColor;
    self.scrollView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;

    UIColor *capBorder = self.theme.isEInk ? [UIColor blackColor] : self.theme.outerBorderColor;
    self.cachedKeycapImage = k93_hudKeycapImage(self.theme.codeBackgroundColor, capBorder);
    for (K93ShortcutGroupView *gv in self.groupViews) {
        [gv applyTheme:self.theme keycapImage:self.cachedKeycapImage];
    }
}

#pragma mark - Show / Hide / Toggle

- (void)showInView:(UIView *)parentView animated:(BOOL)animated {
    if (!parentView) return;

    /* Dismiss any other active HUD in the same container cleanly */
    K93ShortcutHUDView *existing = [K93ShortcutHUDView activeHUDInView:parentView];
    if (existing && existing != self) {
        existing.visible = NO;
        existing.isHiding = NO;
        if ([existing isFirstResponder]) {
            [existing resignFirstResponder];
        }
        [existing removeFromSuperview];
    }

    self.animationGeneration++;
    self.isHiding = NO;
    self.visible = YES;
    self.frame = parentView.bounds;
    if (self.superview != parentView) {
        [parentView addSubview:self];
    } else {
        [parentView bringSubviewToFront:self];
    }
    [self setNeedsLayout];
    [self layoutIfNeeded];

    if (animated && self.window != nil) {
        self.scrimControl.alpha = 0.0f;
        self.cardView.alpha = 0.0f;
        self.cardView.transform = CGAffineTransformMakeScale(0.96f, 0.96f);
        [UIView animateWithDuration:kK93ShortcutHUDShowDur
                              delay:0.0
                            options:(UIViewAnimationOptionCurveEaseOut | UIViewAnimationOptionAllowUserInteraction)
                         animations:^{
            self.scrimControl.alpha = 1.0f;
            self.cardView.alpha = 1.0f;
            self.cardView.transform = CGAffineTransformIdentity;
        } completion:nil];
    } else {
        self.scrimControl.alpha = 1.0f;
        self.cardView.alpha = 1.0f;
        self.cardView.transform = CGAffineTransformIdentity;
    }

    if (self.window != nil) {
        [self becomeFirstResponder];
    }
}

- (void)hideAnimated:(BOOL)animated {
    [self hideAnimated:animated completion:nil];
}

- (void)hideAnimated:(BOOL)animated completion:(nullable void (^)(void))completion {
    if (!self.visible || self.isHiding) {
        if (completion) completion();
        return;
    }
    self.animationGeneration++;
    NSUInteger hideGen = self.animationGeneration;
    self.isHiding = YES;
    if ([self isFirstResponder]) {
        [self resignFirstResponder];
    }

    void (^onDismissCopy)(void) = [self.onDismiss copy];
    __weak typeof(self) weakSelf = self;
    void (^finish)(void) = ^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf || !strongSelf.isHiding || strongSelf.animationGeneration != hideGen) {
            if (completion) completion();
            return;
        }
        strongSelf.visible = NO;
        strongSelf.isHiding = NO;
        strongSelf.cardView.transform = CGAffineTransformIdentity;
        [strongSelf removeFromSuperview];
        if (onDismissCopy) onDismissCopy();
        if (completion) completion();
    };

    if (animated && self.window != nil) {
        [UIView animateWithDuration:kK93ShortcutHUDHideDur
                              delay:0.0
                            options:UIViewAnimationOptionCurveEaseIn
                         animations:^{
            self.scrimControl.alpha = 0.0f;
            self.cardView.alpha = 0.0f;
            self.cardView.transform = CGAffineTransformMakeScale(0.97f, 0.97f);
        } completion:^(BOOL finished) {
            (void)finished;
            finish();
        }];
    } else {
        finish();
    }
}

- (void)toggleInView:(UIView *)parentView animated:(BOOL)animated {
    if (self.visible && !self.isHiding && self.superview != nil) {
        [self hideAnimated:animated];
    } else {
        [self showInView:parentView animated:animated];
    }
}

- (void)handleScrimTap:(id)sender {
    (void)sender;
    if (self.dismissesOnBackgroundTap) {
        [self hideAnimated:YES];
    }
}

- (void)handleCloseTap:(id)sender {
    (void)sender;
    [self hideAnimated:YES];
}

#pragma mark - Layout

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 120.0f || h < 120.0f) return;

    self.scrimControl.frame = self.bounds;

    CGAffineTransform saved = self.cardView.transform;
    BOOL hasTransform = !CGAffineTransformIsIdentity(saved);
    if (hasTransform) {
        self.cardView.transform = CGAffineTransformIdentity;
    }

    CGFloat maxCardW = (w >= 860.0f) ? 800.0f : 680.0f;
    CGFloat cardW = floorf((float)MIN(maxCardW, MAX(280.0f, w - 48.0f)));
    CGFloat maxCardH = floorf((float)MAX(220.0f, h - 72.0f));

    const CGFloat headerH = (self.subtitle.length > 0) ? 62.0f : 52.0f;
    const CGFloat footerH = 34.0f;
    const CGFloat bodyPadX = 22.0f;
    const CGFloat bodyPadY = 16.0f;
    const CGFloat colGap = 28.0f;
    const CGFloat groupGap = 16.0f;

    NSUInteger numCols = (cardW >= 540.0f && self.groupViews.count >= 2) ? 2 : 1;
    CGFloat bodyW = MAX(180.0f, cardW - bodyPadX * 2.0f);
    CGFloat colW = floorf((float)((bodyW - colGap * (CGFloat)(numCols - 1)) / (CGFloat)numCols));

    /* Greedy column balancing so grouped columns have even height */
    CGFloat colY[2] = { bodyPadY, bodyPadY };
    for (K93ShortcutGroupView *gv in self.groupViews) {
        NSUInteger targetCol = 0;
        if (numCols == 2 && colY[1] < colY[0]) {
            targetCol = 1;
        }
        CGFloat gh = [K93ShortcutGroupView heightForGroup:gv.group];
        CGFloat gx = bodyPadX + (CGFloat)targetCol * (colW + colGap);
        gv.frame = CGRectMake(floorf((float)gx), floorf((float)colY[targetCol]), colW, gh);
        colY[targetCol] += gh + groupGap;
    }

    CGFloat maxColBottom = MAX(colY[0], (numCols == 2 ? colY[1] : 0.0f));
    if (self.groupViews.count > 0) {
        maxColBottom -= groupGap;
    }
    CGFloat contentH = MAX(48.0f, maxColBottom + bodyPadY);
    CGFloat idealCardH = headerH + 1.0f + contentH + 1.0f + footerH;
    CGFloat cardH = floorf((float)MIN(maxCardH, MAX(180.0f, idealCardH)));

    CGFloat cardX = floorf((float)((w - cardW) * 0.5f));
    CGFloat cardY = floorf((float)((h - cardH) * 0.5f));
    self.cardView.frame = CGRectMake(cardX, cardY, cardW, cardH);
    self.cardBackgroundImageView.frame = self.cardView.bounds;

    /* Header */
    self.headerIconView.frame = CGRectMake(20.0f, floorf((float)((headerH - 22.0f) * 0.5f)), 22.0f, 22.0f);
    self.closeButton.frame = CGRectMake(cardW - 14.0f - 36.0f, floorf((float)((headerH - 36.0f) * 0.5f)), 36.0f, 36.0f);
    CGFloat titleX = 50.0f;
    CGFloat titleW = MAX(80.0f, CGRectGetMinX(self.closeButton.frame) - titleX - 8.0f);
    if (self.subtitle.length > 0) {
        self.titleLabel.frame = CGRectMake(titleX, 12.0f, titleW, 22.0f);
        self.subtitleLabel.hidden = NO;
        self.subtitleLabel.frame = CGRectMake(titleX, 36.0f, titleW, 16.0f);
    } else {
        self.titleLabel.frame = CGRectMake(titleX, floorf((float)((headerH - 22.0f) * 0.5f)), titleW, 22.0f);
        self.subtitleLabel.hidden = YES;
    }
    self.headerDivider.frame = CGRectMake(1.0f, headerH, cardW - 2.0f, 1.0f);

    /* Scrollable body */
    CGFloat scrollY = headerH + 1.0f;
    CGFloat scrollH = MAX(40.0f, cardH - scrollY - 1.0f - footerH);
    self.scrollView.frame = CGRectMake(0.0f, scrollY, cardW, scrollH);
    self.scrollView.contentSize = CGSizeMake(cardW, contentH);
    self.scrollView.scrollEnabled = (contentH > scrollH + 2.0f);

    /* Footer */
    CGFloat footerDivY = cardH - footerH - 1.0f;
    self.footerDivider.frame = CGRectMake(1.0f, footerDivY, cardW - 2.0f, 1.0f);
    self.footerLabel.frame = CGRectMake(16.0f, footerDivY + 1.0f, cardW - 32.0f, footerH);

    if (hasTransform) {
        self.cardView.transform = saved;
    }
}

@end
