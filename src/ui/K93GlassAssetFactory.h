#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

/*
 * K93GlassAssetFactory
 * Pre-baked 1x (132 PPI) 9-slice specular glass texture factory for iPad 2 (SGX543MP2).
 *
 * Bakes 5 minimal templates per active theme (totaling 32,320 B / 31.56 KB at scale=1.0f):
 *   - 48x44 capsule pill     (r=22) -> 8,448 B
 *   - 44x44 circle button    (r=22) -> 7,744 B
 *   - 40x36 active tab pill  (r=18) -> 5,760 B
 *   - 36x36 sheet card       (r=18) -> 5,184 B
 *   - 36x36 popover / card   (r=16) -> 5,184 B
 *
 * Automatically switches to opaque reduceTransparencyFillColor when
 * UIAccessibilityIsReduceTransparencyEnabled() is active or in E-Ink mode.
 * Hooked into K93MemoryCoordinator to purge immediately under memory pressure.
 */
@interface K93GlassAssetFactory : NSObject

+ (UIImage *)capsulePillImageForTheme:(nullable K93Theme *)theme;
+ (UIImage *)circleButtonImageForTheme:(nullable K93Theme *)theme;
+ (UIImage *)activeTabPillImageForTheme:(nullable K93Theme *)theme;
+ (UIImage *)pillImageForTheme:(nullable K93Theme *)theme;
+ (UIImage *)sheetCardImageForTheme:(nullable K93Theme *)theme;
+ (UIImage *)cardImageForTheme:(nullable K93Theme *)theme;
+ (UIImage *)popoverCardImageForTheme:(nullable K93Theme *)theme;

/* Low-level 9-slice baker (strict scale=1.0f, x+0.5f integer-pixel snapping). */
+ (UIImage *)bakedGlassImageWithTheme:(nullable K93Theme *)theme
                                 size:(CGSize)size
                         cornerRadius:(CGFloat)radius
                              isSheet:(BOOL)isSheet;

/* Explicit forceOpaque variant for deterministic Reduce Transparency testing. */
+ (UIImage *)bakedGlassImageWithTheme:(nullable K93Theme *)theme
                                 size:(CGSize)size
                         cornerRadius:(CGFloat)radius
                              isSheet:(BOOL)isSheet
                          forceOpaque:(BOOL)forceOpaque;

/* Pre-bakes all 5 templates for the given theme (replacing any previously cached theme). */
+ (void)prebakeAssetsForTheme:(nullable K93Theme *)theme;

/* Immediately clears all cached 9-slice templates and vector icons. */
+ (void)clearCache;

/* Total RGBA pixel bytes currently retained in the 9-slice template cache (0 or <= 32,320 B). */
+ (NSUInteger)totalCachedBytes;

/* YES when opaque fallback is active (Reduce Transparency enabled or theme.isEInk). */
+ (BOOL)isUsingOpaqueFallbackForTheme:(nullable K93Theme *)theme;

/*
 * Crisp 1x integer-snapped CoreGraphics vector icons (default 16x16 px).
 * Supports 46+ universal appliance icons (home, grid, list, dashboard, terminal,
 * code, markdown, camera, video, audio, midi, radio, router, server, network,
 * wifi, lock, cert, spark, cpu, battery, memory, storage, diagnostics, settings,
 * theme, modules, search, refresh, copy, paste, plus, minus, trash, check, close,
 * play, pause, stop, sliders, keyboard, fullscreen, info, warning, error, sync)
 * plus K93Reader icons (sort, select, density, toc, highlights, lineguide, draw,
 * dictionary, clock, moon, book, notes, chapters, web).
 * Pass color == nil for UIImageRenderingModeAlwaysTemplate.
 */
+ (nullable UIImage *)vectorIconNamed:(NSString *)iconName color:(nullable UIColor *)color;
+ (nullable UIImage *)vectorIconNamed:(NSString *)iconName size:(CGFloat)size color:(nullable UIColor *)color;
+ (NSArray<NSString *> *)supportedVectorIconNames;

/* Crisp 1x CoreGraphics circular dismiss 'x' badge. */
+ (UIImage *)circularCloseIconWithColor:(UIColor *)color
                        backgroundColor:(nullable UIColor *)backgroundColor
                                   size:(CGFloat)size;

@end

NS_ASSUME_NONNULL_END
