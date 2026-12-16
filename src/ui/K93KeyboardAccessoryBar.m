#import "K93KeyboardAccessoryBar.h"
#import "K93GlassAssetFactory.h"
#import <math.h>

static const CGFloat kK93KeyboardBarHeight = 44.0f;

#pragma mark - K93AccessoryKeyItem

@implementation K93AccessoryKeyItem

+ (instancetype)keyWithTitle:(NSString *)title insertText:(NSString *)insertText {
    K93AccessoryKeyItem *k = [[K93AccessoryKeyItem alloc] init];
    k.title = title ?: @"";
    k.insertText = insertText ?: @"";
    k.specialKey = K93SpecialKeyNone;
    k.isModifier = NO;
    return k;
}

+ (instancetype)keyWithTitle:(NSString *)title specialKey:(K93SpecialKey)specialKey {
    K93AccessoryKeyItem *k = [[K93AccessoryKeyItem alloc] init];
    k.title = title ?: @"";
    k.specialKey = specialKey;
    k.isModifier = NO;
    return k;
}

+ (instancetype)modifierKeyWithTitle:(NSString *)title specialKey:(K93SpecialKey)specialKey {
    K93AccessoryKeyItem *k = [[K93AccessoryKeyItem alloc] init];
    k.title = title ?: @"";
    k.specialKey = specialKey;
    k.isModifier = YES;
    return k;
}

@end

#pragma mark - K93KeyboardAccessoryBar

@interface K93KeyboardAccessoryBar ()
@property (nonatomic, assign, readwrite) K93KeyboardBarPreset preset;
@property (nonatomic, copy, readwrite) NSArray<K93AccessoryKeyItem *> *items;
@property (nonatomic, assign, readwrite) K93KeyModifierFlags activeModifiers;

@property (nonatomic, strong) UIView *topHairline;
@property (nonatomic, strong) UIScrollView *scrollView;
@property (nonatomic, strong) NSMutableArray<UIButton *> *keyButtons;
@property (nonatomic, strong) UIImage *normalKeyBgImage;
@property (nonatomic, strong) UIImage *activeKeyBgImage;
@end

@implementation K93KeyboardAccessoryBar

static UIImage *k93_makeKeyPillImage(UIColor *fillColor, UIColor *borderColor) {
    const CGFloat w = 24.0f;
    const CGFloat h = 32.0f;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(w, h), NO, 1.0f);
    CGRect r = CGRectMake(0.5f, 0.5f, w - 1.0f, h - 1.0f);
    UIBezierPath *path = [UIBezierPath bezierPathWithRoundedRect:r cornerRadius:7.5f];
    [fillColor setFill];
    [path fill];
    if (borderColor) {
        [borderColor setStroke];
        path.lineWidth = 1.0f;
        [path stroke];
    }
    UIImage *raw = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return [raw resizableImageWithCapInsets:UIEdgeInsetsMake(8.0f, 8.0f, 8.0f, 8.0f)
                               resizingMode:UIImageResizingModeStretch];
}

+ (NSArray<K93AccessoryKeyItem *> *)itemsForPreset:(K93KeyboardBarPreset)preset {
    switch (preset) {
        case K93KeyboardBarPresetTerminal:
            return @[
                [K93AccessoryKeyItem keyWithTitle:@"ESC" specialKey:K93SpecialKeyEscape],
                [K93AccessoryKeyItem keyWithTitle:@"TAB" specialKey:K93SpecialKeyTab],
                [K93AccessoryKeyItem modifierKeyWithTitle:@"CTRL" specialKey:K93SpecialKeyControl],
                [K93AccessoryKeyItem modifierKeyWithTitle:@"ALT" specialKey:K93SpecialKeyAlt],
                [K93AccessoryKeyItem keyWithTitle:@"UP" specialKey:K93SpecialKeyUp],
                [K93AccessoryKeyItem keyWithTitle:@"DN" specialKey:K93SpecialKeyDown],
                [K93AccessoryKeyItem keyWithTitle:@"LT" specialKey:K93SpecialKeyLeft],
                [K93AccessoryKeyItem keyWithTitle:@"RT" specialKey:K93SpecialKeyRight],
                [K93AccessoryKeyItem keyWithTitle:@"|" insertText:@"|"],
                [K93AccessoryKeyItem keyWithTitle:@"/" insertText:@"/"],
                [K93AccessoryKeyItem keyWithTitle:@"-" insertText:@"-"],
                [K93AccessoryKeyItem keyWithTitle:@"~" insertText:@"~"],
                [K93AccessoryKeyItem keyWithTitle:@"HOME" specialKey:K93SpecialKeyHome],
                [K93AccessoryKeyItem keyWithTitle:@"END" specialKey:K93SpecialKeyEnd],
                [K93AccessoryKeyItem keyWithTitle:@"PGUP" specialKey:K93SpecialKeyPageUp],
                [K93AccessoryKeyItem keyWithTitle:@"PGDN" specialKey:K93SpecialKeyPageDown],
                [K93AccessoryKeyItem keyWithTitle:@"HIDE" specialKey:K93SpecialKeyDismissKeyboard]
            ];

        case K93KeyboardBarPresetCode:
            return @[
                [K93AccessoryKeyItem keyWithTitle:@"TAB" specialKey:K93SpecialKeyTab],
                [K93AccessoryKeyItem keyWithTitle:@"{" insertText:@"{"],
                [K93AccessoryKeyItem keyWithTitle:@"}" insertText:@"}"],
                [K93AccessoryKeyItem keyWithTitle:@"(" insertText:@"("],
                [K93AccessoryKeyItem keyWithTitle:@")" insertText:@")"],
                [K93AccessoryKeyItem keyWithTitle:@"[" insertText:@"["],
                [K93AccessoryKeyItem keyWithTitle:@"]" insertText:@"]"],
                [K93AccessoryKeyItem keyWithTitle:@"<" insertText:@"<"],
                [K93AccessoryKeyItem keyWithTitle:@">" insertText:@">"],
                [K93AccessoryKeyItem keyWithTitle:@";" insertText:@";"],
                [K93AccessoryKeyItem keyWithTitle:@":" insertText:@":"],
                [K93AccessoryKeyItem keyWithTitle:@"=" insertText:@"="],
                [K93AccessoryKeyItem keyWithTitle:@"/" insertText:@"/"],
                [K93AccessoryKeyItem keyWithTitle:@"\"" insertText:@"\""],
                [K93AccessoryKeyItem keyWithTitle:@"'" insertText:@"'"],
                [K93AccessoryKeyItem keyWithTitle:@"\\" insertText:@"\\"],
                [K93AccessoryKeyItem keyWithTitle:@"LT" specialKey:K93SpecialKeyLeft],
                [K93AccessoryKeyItem keyWithTitle:@"RT" specialKey:K93SpecialKeyRight],
                [K93AccessoryKeyItem keyWithTitle:@"HIDE" specialKey:K93SpecialKeyDismissKeyboard]
            ];

        case K93KeyboardBarPresetPrompt:
            return @[
                [K93AccessoryKeyItem keyWithTitle:@"/" insertText:@"/"],
                [K93AccessoryKeyItem keyWithTitle:@"@" insertText:@"@"],
                [K93AccessoryKeyItem keyWithTitle:@"#" insertText:@"#"],
                [K93AccessoryKeyItem keyWithTitle:@"`" insertText:@"`"],
                [K93AccessoryKeyItem keyWithTitle:@"```" insertText:@"```\n"],
                [K93AccessoryKeyItem keyWithTitle:@"TAB" specialKey:K93SpecialKeyTab],
                [K93AccessoryKeyItem keyWithTitle:@"SEND" specialKey:K93SpecialKeyEnter],
                [K93AccessoryKeyItem keyWithTitle:@"HIDE" specialKey:K93SpecialKeyDismissKeyboard]
            ];

        case K93KeyboardBarPresetCustom:
        default:
            return @[];
    }
}

- (instancetype)initWithPreset:(K93KeyboardBarPreset)preset theme:(nullable K93Theme *)theme {
    NSArray<K93AccessoryKeyItem *> *presetItems = [[self class] itemsForPreset:preset];
    self = [self initWithItems:presetItems theme:theme];
    if (self) {
        _preset = preset;
    }
    return self;
}

- (instancetype)initWithItems:(NSArray<K93AccessoryKeyItem *> *)items theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:CGRectMake(0.0f, 0.0f, 768.0f, kK93KeyboardBarHeight)];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _preset = K93KeyboardBarPresetCustom;
        _items = [items copy] ?: @[];
        _stickyModifiers = YES;
        _activeModifiers = K93KeyModifierNone;
        _keyButtons = [NSMutableArray array];

        self.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        self.opaque = YES;

        _topHairline = [[UIView alloc] initWithFrame:CGRectZero];
        [self addSubview:_topHairline];

        _scrollView = [[UIScrollView alloc] initWithFrame:self.bounds];
        _scrollView.showsHorizontalScrollIndicator = NO;
        _scrollView.showsVerticalScrollIndicator = NO;
        _scrollView.alwaysBounceHorizontal = YES;
        _scrollView.delaysContentTouches = NO;
        [self addSubview:_scrollView];

        [self rebuildKeyButtons];
        [self applyTheme:_theme];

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

- (void)handleThemeNotification:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (void)applyItems:(NSArray<K93AccessoryKeyItem *> *)items preset:(K93KeyboardBarPreset)preset {
    _preset = preset;
    _items = [items copy] ?: @[];
    [self rebuildKeyButtons];
    [self styleKeyButtons];
    [self setNeedsLayout];
}

- (void)setPreset:(K93KeyboardBarPreset)preset {
    [self applyItems:[[self class] itemsForPreset:preset] preset:preset];
}

- (void)setItems:(NSArray<K93AccessoryKeyItem *> *)items {
    [self applyItems:items preset:K93KeyboardBarPresetCustom];
}

- (void)rebuildKeyButtons {
    for (UIButton *b in self.keyButtons) {
        [b removeFromSuperview];
    }
    [self.keyButtons removeAllObjects];

    UIFont *font = [UIFont fontWithName:@"Menlo-Bold" size:12.5f] ?: [UIFont boldSystemFontOfSize:12.5f];
    for (NSUInteger i = 0; i < self.items.count; i++) {
        K93AccessoryKeyItem *item = self.items[i];
        UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
        btn.tag = (NSInteger)i;
        btn.titleLabel.font = font;
        btn.titleLabel.lineBreakMode = NSLineBreakByClipping;
        [btn setTitle:item.title forState:UIControlStateNormal];
        [btn addTarget:self action:@selector(handleKeyButtonTapped:) forControlEvents:UIControlEventTouchUpInside];
        [self.scrollView addSubview:btn];
        [self.keyButtons addObject:btn];
    }
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    self.backgroundColor = self.theme.elevatedColor;
    self.topHairline.backgroundColor = self.theme.hairlineColor;

    UIColor *pillFill = self.theme.isEInk
        ? [UIColor whiteColor]
        : (self.theme.isDark ? [UIColor colorWithWhite:1.0f alpha:0.11f] : [UIColor colorWithWhite:1.0f alpha:0.92f]);
    UIColor *pillBorder = self.theme.outerBorderColor;
    self.normalKeyBgImage = k93_makeKeyPillImage(pillFill, pillBorder);
    self.activeKeyBgImage = k93_makeKeyPillImage(self.theme.accentOnGlassColor, self.theme.accentOnGlassColor);

    [self styleKeyButtons];
}

- (BOOL)isModifierActiveForItem:(K93AccessoryKeyItem *)item {
    if (!item.isModifier) return NO;
    if (item.specialKey == K93SpecialKeyControl) {
        return (self.activeModifiers & K93KeyModifierControl) != 0;
    }
    if (item.specialKey == K93SpecialKeyAlt) {
        return (self.activeModifiers & K93KeyModifierAlt) != 0;
    }
    return NO;
}

- (void)styleKeyButtons {
    for (NSUInteger i = 0; i < self.keyButtons.count && i < self.items.count; i++) {
        UIButton *btn = self.keyButtons[i];
        K93AccessoryKeyItem *item = self.items[i];
        BOOL active = [self isModifierActiveForItem:item];
        [btn setBackgroundImage:(active ? self.activeKeyBgImage : self.normalKeyBgImage)
                       forState:UIControlStateNormal];
        [btn setBackgroundImage:self.activeKeyBgImage forState:UIControlStateHighlighted];
        [btn setTitleColor:(active ? self.theme.onAccentButtonColor : self.theme.primaryOnGlassColor)
                  forState:UIControlStateNormal];
        [btn setTitleColor:self.theme.onAccentButtonColor forState:UIControlStateHighlighted];
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    self.topHairline.frame = CGRectMake(0.0f, 0.0f, w, 1.0f);
    self.scrollView.frame = CGRectMake(0.0f, 1.0f, w, MAX(0.0f, h - 1.0f));

    UIFont *font = [UIFont fontWithName:@"Menlo-Bold" size:12.5f] ?: [UIFont boldSystemFontOfSize:12.5f];
    CGFloat x = 8.0f;
    CGFloat keyH = 32.0f;
    CGFloat keyY = floorf((float)((h - 1.0f - keyH) * 0.5f));
    CGFloat gap = 6.0f;

    for (NSUInteger i = 0; i < self.keyButtons.count && i < self.items.count; i++) {
        K93AccessoryKeyItem *item = self.items[i];
        UIButton *btn = self.keyButtons[i];
        CGFloat kw = item.width;
        if (kw <= 0.0f) {
            CGSize tsz = [item.title sizeWithAttributes:@{ NSFontAttributeName: font }];
            kw = MAX(38.0f, ceilf((float)tsz.width) + 18.0f);
        }
        btn.frame = CGRectMake(x, keyY, kw, keyH);
        x += kw + gap;
    }
    self.scrollView.contentSize = CGSizeMake(MAX(w, x + 2.0f), MAX(0.0f, h - 1.0f));
}

- (void)clearModifiers {
    if (self.activeModifiers == K93KeyModifierNone) return;
    self.activeModifiers = K93KeyModifierNone;
    [self styleKeyButtons];
    if ([self.delegate respondsToSelector:@selector(keyboardAccessoryBar:didChangeModifiers:)]) {
        [self.delegate keyboardAccessoryBar:self didChangeModifiers:self.activeModifiers];
    }
    if (self.onModifiersChanged) {
        self.onModifiersChanged(self.activeModifiers);
    }
}

- (K93KeyModifierFlags)consumeActiveModifiers {
    K93KeyModifierFlags mods = self.activeModifiers;
    if (mods != K93KeyModifierNone && self.stickyModifiers) {
        [self clearModifiers];
    }
    return mods;
}

- (void)handleKeyButtonTapped:(UIButton *)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || idx >= (NSInteger)self.items.count) return;
    K93AccessoryKeyItem *item = self.items[(NSUInteger)idx];

    if (item.isModifier) {
        K93KeyModifierFlags bit = K93KeyModifierNone;
        if (item.specialKey == K93SpecialKeyControl) bit = K93KeyModifierControl;
        else if (item.specialKey == K93SpecialKeyAlt) bit = K93KeyModifierAlt;
        if (bit != K93KeyModifierNone) {
            self.activeModifiers ^= bit;
            [self styleKeyButtons];
            if ([self.delegate respondsToSelector:@selector(keyboardAccessoryBar:didChangeModifiers:)]) {
                [self.delegate keyboardAccessoryBar:self didChangeModifiers:self.activeModifiers];
            }
            if (self.onModifiersChanged) {
                self.onModifiersChanged(self.activeModifiers);
            }
        }
        return;
    }

    K93KeyModifierFlags mods = [self consumeActiveModifiers];
    if (item.specialKey != K93SpecialKeyNone) {
        if ([self.delegate respondsToSelector:@selector(keyboardAccessoryBar:didTapSpecialKey:modifiers:)]) {
            [self.delegate keyboardAccessoryBar:self didTapSpecialKey:item.specialKey modifiers:mods];
        }
        if (self.onSpecialKey) {
            self.onSpecialKey(item.specialKey, mods);
        }
    } else if (item.insertText.length > 0) {
        if ([self.delegate respondsToSelector:@selector(keyboardAccessoryBar:didTapText:modifiers:)]) {
            [self.delegate keyboardAccessoryBar:self didTapText:item.insertText modifiers:mods];
        }
        if (self.onKeyText) {
            self.onKeyText(item.insertText, mods);
        }
    }
}

@end

#pragma mark - K93HardwareKeyRouter

@interface K93HardwareKeyBinding : NSObject
@property (nonatomic, copy) NSString *input;
@property (nonatomic, assign) UIKeyModifierFlags modifierFlags;
@property (nonatomic, copy) void (^handler)(void);
@end

@implementation K93HardwareKeyBinding
@end

@interface K93HardwareKeyRouter ()
@property (nonatomic, strong) NSMutableArray<K93HardwareKeyBinding *> *bindings;
@end

@implementation K93HardwareKeyRouter

- (instancetype)init {
    self = [super init];
    if (self) {
        _bindings = [NSMutableArray array];
    }
    return self;
}

- (void)bindInput:(NSString *)input
    modifierFlags:(UIKeyModifierFlags)modifierFlags
          handler:(void (^)(void))handler {
    if (input.length == 0 || !handler) return;
    /* Replace existing binding with same input + modifierFlags */
    for (NSUInteger i = 0; i < self.bindings.count; i++) {
        K93HardwareKeyBinding *b = self.bindings[i];
        if ([b.input isEqualToString:input] && b.modifierFlags == modifierFlags) {
            b.handler = handler;
            return;
        }
    }
    K93HardwareKeyBinding *b = [[K93HardwareKeyBinding alloc] init];
    b.input = input;
    b.modifierFlags = modifierFlags;
    b.handler = handler;
    [self.bindings addObject:b];
}

- (void)bindCtrlLetter:(NSString *)letter handler:(void (^)(void))handler {
    if (letter.length == 0 || !handler) return;
    [self bindInput:[letter lowercaseString] modifierFlags:UIKeyModifierControl handler:handler];
}

- (void)bindArrowKeysWithHandler:(void (^)(K93SpecialKey arrowKey, UIKeyModifierFlags flags))handler {
    if (!handler) return;
    UIKeyModifierFlags modList[3] = { (UIKeyModifierFlags)0, UIKeyModifierControl, UIKeyModifierAlternate };
    for (int m = 0; m < 3; m++) {
        UIKeyModifierFlags fl = modList[m];
        [self bindInput:UIKeyInputUpArrow modifierFlags:fl handler:^{ handler(K93SpecialKeyUp, fl); }];
        [self bindInput:UIKeyInputDownArrow modifierFlags:fl handler:^{ handler(K93SpecialKeyDown, fl); }];
        [self bindInput:UIKeyInputLeftArrow modifierFlags:fl handler:^{ handler(K93SpecialKeyLeft, fl); }];
        [self bindInput:UIKeyInputRightArrow modifierFlags:fl handler:^{ handler(K93SpecialKeyRight, fl); }];
    }
}

- (void)removeAllBindings {
    [self.bindings removeAllObjects];
}

- (NSArray<UIKeyCommand *> *)keyCommandsForAction:(SEL)action {
    NSMutableArray<UIKeyCommand *> *cmds = [NSMutableArray arrayWithCapacity:self.bindings.count];
    for (K93HardwareKeyBinding *b in self.bindings) {
        UIKeyCommand *cmd = [UIKeyCommand keyCommandWithInput:b.input
                                                modifierFlags:b.modifierFlags
                                                       action:action];
        if (cmd) {
            [cmds addObject:cmd];
        }
    }
    return cmds;
}

- (BOOL)handleKeyCommand:(UIKeyCommand *)command {
    if (!command) return NO;
    for (K93HardwareKeyBinding *b in self.bindings) {
        if ([b.input isEqualToString:command.input] && b.modifierFlags == command.modifierFlags) {
            if (b.handler) {
                b.handler();
            }
            return YES;
        }
    }
    return NO;
}

@end
