#import "K93Theme.h"

NSString * const K93ThemeDidChangeNotification = @"K93ThemeDidChangeNotification";
NSString * const K93ThemeModeUserDefaultsKey   = @"k93kit_theme_mode";

static UIColor *k93_hex(uint32_t rgb, CGFloat alpha) {
    CGFloat r = (CGFloat)((rgb >> 16) & 0xFFu) / 255.0f;
    CGFloat g = (CGFloat)((rgb >> 8) & 0xFFu) / 255.0f;
    CGFloat b = (CGFloat)(rgb & 0xFFu) / 255.0f;
    return [UIColor colorWithRed:r green:g blue:b alpha:alpha];
}

static UIColor *k93_rgba(K93RGBA c) {
    return k93_hex(c.rgb, (CGFloat)c.alpha);
}

@interface K93Theme ()
@property (nonatomic, assign, readwrite) K93ThemeMode mode;
@property (nonatomic, copy, readwrite) NSString *displayName;
@property (nonatomic, copy, readwrite) NSString *shortDisplayName;
@property (nonatomic, assign, readwrite) K93ThemeTokenSpec tokenSpec;

@property (nonatomic, strong, readwrite) UIColor *canvasColor;
@property (nonatomic, strong, readwrite) UIColor *elevatedColor;
@property (nonatomic, strong, readwrite) UIColor *elevatedSurface95Color;
@property (nonatomic, strong, readwrite) UIColor *hairlineColor;
@property (nonatomic, strong, readwrite) UIColor *inkColor;
@property (nonatomic, strong, readwrite) UIColor *mutedColor;
@property (nonatomic, strong, readwrite) UIColor *accentColor;
@property (nonatomic, copy, readwrite) NSArray<UIColor *> *highlightColors;
@property (nonatomic, copy, readwrite) NSArray<NSString *> *highlightColorHexes;

@property (nonatomic, strong, readwrite) UIColor *capsuleFillColor;
@property (nonatomic, strong, readwrite) UIColor *sheetFillColor;
@property (nonatomic, strong, readwrite) UIColor *reduceTransparencyFillColor;
@property (nonatomic, strong, readwrite) UIColor *specularTopColor;
@property (nonatomic, strong, readwrite) UIColor *specularBottomColor;
@property (nonatomic, strong, readwrite) UIColor *outerBorderColor;
@property (nonatomic, strong, readwrite) UIColor *primaryOnGlassColor;
@property (nonatomic, strong, readwrite) UIColor *secondaryOnGlassColor;
@property (nonatomic, strong, readwrite) UIColor *accentOnGlassColor;
@property (nonatomic, strong, readwrite) UIColor *onAccentButtonColor;
@property (nonatomic, strong, readwrite) UIColor *destructiveOnGlassColor;
@property (nonatomic, strong, readwrite) UIColor *activePillFillColor;
@property (nonatomic, strong, readwrite) UIColor *frostedBackdropTintColor;
@property (nonatomic, assign, readwrite) K93RGB8 lineGuideMaskRGB;

@property (nonatomic, strong, readwrite) UIColor *successColor;
@property (nonatomic, strong, readwrite) UIColor *warningColor;
@property (nonatomic, strong, readwrite) UIColor *dangerColor;
@property (nonatomic, strong, readwrite) UIColor *infoColor;
@property (nonatomic, strong, readwrite) UIColor *codeBackgroundColor;
@property (nonatomic, strong, readwrite) UIColor *codeTextColor;
@property (nonatomic, strong, readwrite) UIColor *gridLineColor;
@property (nonatomic, strong, readwrite) UIColor *chartLine1Color;
@property (nonatomic, strong, readwrite) UIColor *chartLine2Color;

@property (nonatomic, strong, readwrite) UIColor *backgroundColor;
@property (nonatomic, strong, readwrite) UIColor *surfaceColor;
@property (nonatomic, strong, readwrite) UIColor *cardColor;
@property (nonatomic, strong, readwrite) UIColor *textColor;
@property (nonatomic, strong, readwrite) UIColor *secondaryTextColor;
@property (nonatomic, strong, readwrite) UIColor *borderColor;
@property (nonatomic, strong, readwrite) UIColor *chromeBackgroundColor;
@property (nonatomic, strong, readwrite) UIColor *highlightColor;
@property (nonatomic, strong, readwrite) UIColor *chipBackgroundColor;
@property (nonatomic, strong, readwrite) UIColor *chipSelectedColor;
@property (nonatomic, strong, readwrite) UIColor *chipSelectedTextColor;
@property (nonatomic, strong, readwrite) UIColor *progressTrackColor;

@property (nonatomic, assign, readwrite) UIStatusBarStyle statusBarStyle;
@property (nonatomic, assign, readwrite) BOOL isDark;
@property (nonatomic, assign, readwrite) BOOL isLightTheme;
@property (nonatomic, assign, readwrite) BOOL isEInk;
@end

@implementation K93Theme

static K93Theme *k93_makeTheme(K93ThemeMode mode,
                               const K93ThemeTokenSpec *spec,
                               NSString *displayName,
                               NSString *shortName,
                               uint32_t chipBgHex,
                               CGFloat frostTintAlpha,
                               const uint32_t hlHex[4],
                               NSArray<NSString *> *hlHexStrings) {
    K93Theme *t = [[K93Theme alloc] init];
    t.mode = mode;
    t.displayName = displayName;
    t.shortDisplayName = shortName;
    t.tokenSpec = *spec;

    t.canvasColor = k93_hex(spec->canvas_rgb, 1.0f);
    t.elevatedColor = k93_hex(spec->elevated_rgb, 1.0f);
    t.elevatedSurface95Color = k93_hex(spec->elevated_rgb, 0.95f);
    t.hairlineColor = k93_hex(spec->hairline_rgb, 1.0f);
    t.inkColor = k93_hex(spec->page_text_rgb, 1.0f);
    t.mutedColor = k93_hex(spec->secondary_on_glass_rgb, 1.0f);
    t.accentColor = k93_hex(spec->accent_on_glass_rgb, 1.0f);

    /* Specular glass & overlay tokens */
    t.capsuleFillColor = k93_rgba(spec->capsule_fill);
    t.sheetFillColor = k93_rgba(spec->sheet_fill);
    t.reduceTransparencyFillColor = k93_hex(spec->reduce_transparency_rgb, 1.0f);
    t.specularTopColor = k93_rgba(spec->specular_top);
    t.specularBottomColor = k93_rgba(spec->specular_bottom);
    t.outerBorderColor = k93_rgba(spec->outer_border);
    t.primaryOnGlassColor = k93_hex(spec->primary_on_glass_rgb, 1.0f);
    t.secondaryOnGlassColor = k93_hex(spec->secondary_on_glass_rgb, 1.0f);
    t.accentOnGlassColor = k93_hex(spec->accent_on_glass_rgb, 1.0f);
    t.onAccentButtonColor = k93_hex(spec->on_accent_button_rgb, 1.0f);
    t.destructiveOnGlassColor = k93_hex(spec->destructive_on_glass_rgb, 1.0f);
    t.activePillFillColor = k93_rgba(spec->active_pill_fill);
    t.frostedBackdropTintColor = k93_hex(spec->canvas_rgb, frostTintAlpha);
    t.lineGuideMaskRGB = spec->line_guide_mask_rgb;

    /* Universal semantic tokens */
    t.successColor = k93_hex(spec->successRGB, 1.0f);
    t.warningColor = k93_hex(spec->warningRGB, 1.0f);
    t.dangerColor = k93_hex(spec->dangerRGB, 1.0f);
    t.infoColor = k93_hex(spec->infoRGB, 1.0f);
    t.codeBackgroundColor = k93_hex(spec->codeBgRGB, 1.0f);
    t.codeTextColor = k93_hex(spec->codeTextRGB, 1.0f);
    t.gridLineColor = k93_hex(spec->gridLineRGB, 1.0f);
    t.chartLine1Color = k93_hex(spec->chartLine1RGB, 1.0f);
    t.chartLine2Color = k93_hex(spec->chartLine2RGB, 1.0f);

    NSArray<UIColor *> *hls = @[
        k93_hex(hlHex[0], 1.0f),
        k93_hex(hlHex[1], 1.0f),
        k93_hex(hlHex[2], 1.0f),
        k93_hex(hlHex[3], 1.0f)
    ];
    t.highlightColors = hls;
    t.highlightColorHexes = hlHexStrings;

    /* Convenience & backward-compatible aliases */
    t.backgroundColor = t.canvasColor;
    t.surfaceColor = t.elevatedColor;
    t.cardColor = t.elevatedColor;
    t.textColor = t.inkColor;
    t.secondaryTextColor = t.mutedColor;
    t.borderColor = t.hairlineColor;
    t.chromeBackgroundColor = t.elevatedSurface95Color;
    t.highlightColor = hls[0];
    t.chipBackgroundColor = k93_hex(chipBgHex, 1.0f);
    t.chipSelectedColor = t.accentOnGlassColor;
    t.chipSelectedTextColor = t.onAccentButtonColor;
    t.progressTrackColor = t.hairlineColor;

    t.isDark = (spec->is_dark != 0);
    t.isLightTheme = !t.isDark;
    t.isEInk = (spec->is_eink != 0);
    t.statusBarStyle = t.isLightTheme ? UIStatusBarStyleDefault : UIStatusBarStyleLightContent;
    return t;
}

+ (instancetype)themeForMode:(K93ThemeMode)mode {
    static NSArray<K93Theme *> *cached = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        const uint32_t dayHL[4] = { 0xF5E18Cu, 0xBFE3C0u, 0xBDD7EEu, 0xF2C4C4u };
        K93Theme *day = k93_makeTheme(
            K93ThemeModeDay, &kK93ThemeTokenSpecs[0],
            @"Day Paper", @"Day", 0xEAE6DDu, 0.28f,
            dayHL, @[@"#F5E18C", @"#BFE3C0", @"#BDD7EE", @"#F2C4C4"]);

        const uint32_t sepiaHL[4] = { 0xEAD278u, 0xB9D8B4u, 0xB3CCE0u, 0xE5B5B2u };
        K93Theme *sepia = k93_makeTheme(
            K93ThemeModeSepia, &kK93ThemeTokenSpecs[1],
            @"Warm Sepia", @"Sepia", 0xE4D7BEu, 0.30f,
            sepiaHL, @[@"#EAD278", @"#B9D8B4", @"#B3CCE0", @"#E5B5B2"]);

        const uint32_t einkHL[4] = { 0xD4D2CAu, 0xC2C8BEu, 0xBEC6CEu, 0xD2C0BEu };
        K93Theme *eink = k93_makeTheme(
            K93ThemeModeEInk, &kK93ThemeTokenSpecs[2],
            @"E-Ink", @"E-Ink", 0xE5E5E5u, 0.0f,
            einkHL, @[@"#D4D2CA", @"#C2C8BE", @"#BEC6CE", @"#D2C0BE"]);

        const uint32_t nightHL[4] = { 0x4D4524u, 0x26422Cu, 0x243B4Fu, 0x4D2A2Eu };
        K93Theme *night = k93_makeTheme(
            K93ThemeModeNight, &kK93ThemeTokenSpecs[3],
            @"Night IPS", @"Night", 0x252B35u, 0.44f,
            nightHL, @[@"#4D4524", @"#26422C", @"#243B4F", @"#4D2A2E"]);

        const uint32_t warmNightHL[4] = { 0x4D4322u, 0x294028u, 0x26394Au, 0x4B292Bu };
        K93Theme *warmNight = k93_makeTheme(
            K93ThemeModeWarmNight, &kK93ThemeTokenSpecs[4],
            @"Warm Night", @"Warm", 0x2A221Cu, 0.44f,
            warmNightHL, @[@"#4D4322", @"#294028", @"#26394A", @"#4B292B"]);

        cached = @[day, sepia, eink, night, warmNight];
    });

    NSInteger idx = (NSInteger)mode;
    if (idx < 0 || idx >= (NSInteger)cached.count) {
        idx = 0;
    }
    return cached[(NSUInteger)idx];
}

+ (NSArray<K93Theme *> *)allThemes {
    return @[
        [self themeForMode:K93ThemeModeDay],
        [self themeForMode:K93ThemeModeSepia],
        [self themeForMode:K93ThemeModeEInk],
        [self themeForMode:K93ThemeModeNight],
        [self themeForMode:K93ThemeModeWarmNight]
    ];
}

+ (K93ThemeMode)savedThemeMode {
    NSInteger raw = [[NSUserDefaults standardUserDefaults] integerForKey:K93ThemeModeUserDefaultsKey];
    if (raw < K93ThemeModeDay || raw > K93ThemeModeWarmNight) {
        return K93ThemeModeDay;
    }
    return (K93ThemeMode)raw;
}

+ (void)setSavedThemeMode:(K93ThemeMode)mode {
    NSInteger clamped = (NSInteger)mode;
    if (clamped < K93ThemeModeDay || clamped > K93ThemeModeWarmNight) {
        clamped = K93ThemeModeDay;
    }
    [[NSUserDefaults standardUserDefaults] setInteger:clamped forKey:K93ThemeModeUserDefaultsKey];
    [[NSNotificationCenter defaultCenter] postNotificationName:K93ThemeDidChangeNotification object:nil];
}

+ (instancetype)currentTheme {
    return [self themeForMode:[self savedThemeMode]];
}

+ (K93ThemeMode)savedGlobalThemeMode {
    return [self savedThemeMode];
}

+ (void)setSavedGlobalThemeMode:(K93ThemeMode)mode {
    [self setSavedThemeMode:mode];
}

+ (instancetype)currentGlobalTheme {
    return [self currentTheme];
}

- (BOOL)prefersOpaqueChrome {
    return self.isEInk || UIAccessibilityIsReduceTransparencyEnabled();
}

- (UIColor *)elevatedColorWithAlpha:(CGFloat)alpha {
    CGFloat clamped = MAX(0.0f, MIN(1.0f, alpha));
    return [self.elevatedColor colorWithAlphaComponent:clamped];
}

- (UIColor *)lineGuideMaskColorWithAlpha:(CGFloat)alpha {
    CGFloat clamped = MAX(0.0f, MIN(1.0f, alpha));
    return [UIColor colorWithRed:(CGFloat)self.lineGuideMaskRGB.r / 255.0f
                           green:(CGFloat)self.lineGuideMaskRGB.g / 255.0f
                            blue:(CGFloat)self.lineGuideMaskRGB.b / 255.0f
                           alpha:clamped];
}

@end
