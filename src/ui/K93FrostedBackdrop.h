#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

/*
 * K93FrostedBackdrop
 * One-shot stationary 1/4-resolution NEON vImageBoxConvolve_ARGB8888 frosted backdrop.
 *
 * Captures hostView at 1/4 resolution (256x192 Landscape / 192x256 Portrait = 192.0 KB)
 * using native little-endian premultiplied BGRA (16-byte NEON aligned), runs 3-pass
 * 9x9 box convolve with kvImageGetTempBufferSize, and composites an optional subtle
 * theme tint veil.
 *
 * Lifecycle rules:
 *   - NEVER invoke inside scrollViewDidScroll:, layoutSubviews, or animations.
 *   - Automatically returns nil when UIAccessibilityIsReduceTransparencyEnabled()
 *     is enabled or when theme.isEInk is YES.
 *   - Display the frosted backdrop ONLY clipped strictly to cardContainerView.frame
 *     (never full-screen!) using croppedBackdropImage:forCardFrame:inContainerBounds:
 *     or contentsRectForCardFrame:inContainerBounds:.
 *   - Caller MUST clear imageView.image = nil on modal dismiss and on rotation.
 */
@interface K93FrostedBackdrop : NSObject

+ (nullable UIImage *)captureFrostedBackdropFromView:(nullable UIView *)hostView
                                           tintColor:(nullable UIColor *)tintColor;

+ (nullable UIImage *)captureFrostedBackdropFromView:(nullable UIView *)hostView
                                               theme:(nullable K93Theme *)theme;

/* Computes clamped normalized [0,1] layer.contentsRect matching cardFrame inside containerBounds. */
+ (CGRect)contentsRectForCardFrame:(CGRect)cardFrame
                 inContainerBounds:(CGRect)containerBounds;

/* Crops a 1/4-res frosted backdrop image strictly to cardFrame inside containerBounds. */
+ (nullable UIImage *)croppedBackdropImage:(nullable UIImage *)backdropImage
                              forCardFrame:(CGRect)cardFrame
                         inContainerBounds:(CGRect)containerBounds;

+ (BOOL)isBypassedForTheme:(nullable K93Theme *)theme;

+ (NSUInteger)estimatedBytesForImage:(nullable UIImage *)image;

@end

NS_ASSUME_NONNULL_END
