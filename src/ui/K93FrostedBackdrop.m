#import "K93FrostedBackdrop.h"
#import <Accelerate/Accelerate.h>
#import <QuartzCore/QuartzCore.h>
#import <math.h>
#import <stdlib.h>

@implementation K93FrostedBackdrop

+ (BOOL)isBypassedForTheme:(nullable K93Theme *)theme {
    K93Theme *resolved = theme ?: [K93Theme currentTheme];
    return UIAccessibilityIsReduceTransparencyEnabled() || resolved.isEInk;
}

+ (nullable UIImage *)captureFrostedBackdropFromView:(nullable UIView *)hostView
                                               theme:(nullable K93Theme *)theme {
    K93Theme *resolved = theme ?: [K93Theme currentTheme];
    if ([self isBypassedForTheme:resolved] || !hostView) {
        return nil;
    }
    return [self captureFrostedBackdropFromView:hostView tintColor:resolved.frostedBackdropTintColor];
}

+ (nullable UIImage *)captureFrostedBackdropFromView:(nullable UIView *)hostView
                                           tintColor:(nullable UIColor *)tintColor {
    if (UIAccessibilityIsReduceTransparencyEnabled() || !hostView) {
        return nil;
    }

    const CGSize boundsSize = hostView.bounds.size;
    if (boundsSize.width <= 0.0f || boundsSize.height <= 0.0f) {
        return nil;
    }

    const size_t w = (size_t)floorf((float)boundsSize.width * 0.25f);
    const size_t h = (size_t)floorf((float)boundsSize.height * 0.25f);
    if (w < 16 || h < 16 || w > 1024 || h > 1024) {
        return nil;
    }

    const size_t rowBytes = ((w * 4u + 15u) & ~((size_t)15u)); /* 16-byte NEON aligned */
    if (h > SIZE_MAX / rowBytes) {
        return nil;
    }
    const size_t bufBytes = rowBytes * h; /* 192.0 KB at 256x192 or 192x256 */
    void *bufA = calloc(1, bufBytes);
    void *bufB = calloc(1, bufBytes);
    if (!bufA || !bufB) {
        free(bufA);
        free(bufB);
        return nil;
    }

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo bi = (CGBitmapInfo)(kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
    CGContextRef ctx = CGBitmapContextCreate(bufA, w, h, 8, rowBytes, cs, bi);
    if (!ctx) {
        CGColorSpaceRelease(cs);
        free(bufA);
        free(bufB);
        return nil;
    }

    CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);

    /* Map CoreGraphics bottom-left CTM to UIKit top-left origin for drawViewHierarchyInRect: */
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, 0.0f, (CGFloat)h);
    CGContextScaleCTM(ctx, 1.0f, -1.0f);
    UIGraphicsPushContext(ctx);
    BOOL captured = [hostView drawViewHierarchyInRect:CGRectMake(0.0f, 0.0f, (CGFloat)w, (CGFloat)h)
                                   afterScreenUpdates:NO];
    if (!captured) {
        /* Fallback if view hierarchy snapshot is unavailable (headless or mid-transition) */
        CGContextScaleCTM(ctx, (CGFloat)w / boundsSize.width, (CGFloat)h / boundsSize.height);
        [hostView.layer renderInContext:ctx];
    }
    UIGraphicsPopContext();
    CGContextRestoreGState(ctx);

    /* 3-pass NEON 9x9 box blur approximates 16pt 1x Gaussian */
    const uint32_t kSize = 9;
    vImage_Buffer vA = { bufA, (vImagePixelCount)h, (vImagePixelCount)w, rowBytes };
    vImage_Buffer vB = { bufB, (vImagePixelCount)h, (vImagePixelCount)w, rowBytes };

    vImage_Error tempSize = vImageBoxConvolve_ARGB8888(
        &vA, &vB, NULL, 0, 0, kSize, kSize, NULL,
        kvImageEdgeExtend | kvImageGetTempBufferSize);
    void *tempBuf = (tempSize > 0) ? malloc((size_t)tempSize) : NULL;

    vImage_Error e1 = (tempSize >= 0)
        ? vImageBoxConvolve_ARGB8888(&vA, &vB, tempBuf, 0, 0, kSize, kSize, NULL, kvImageEdgeExtend)
        : tempSize;
    vImage_Error e2 = (e1 == kvImageNoError)
        ? vImageBoxConvolve_ARGB8888(&vB, &vA, tempBuf, 0, 0, kSize, kSize, NULL, kvImageEdgeExtend)
        : e1;
    vImage_Error e3 = (e2 == kvImageNoError)
        ? vImageBoxConvolve_ARGB8888(&vA, &vB, tempBuf, 0, 0, kSize, kSize, NULL, kvImageEdgeExtend)
        : e2;
    free(tempBuf);

    UIImage *frosted = nil;
    if (e3 == kvImageNoError) {
        /* Apply subtle theme luminosity veil directly into bufB before creating immutable CGImage */
        CGContextRef outCtx = CGBitmapContextCreate(bufB, w, h, 8, rowBytes, cs, bi);
        if (outCtx) {
            if (tintColor) {
                CGContextSetFillColorWithColor(outCtx, tintColor.CGColor);
                CGContextFillRect(outCtx, CGRectMake(0.0f, 0.0f, (CGFloat)w, (CGFloat)h));
            }
            CGImageRef cgImg = CGBitmapContextCreateImage(outCtx);
            if (cgImg) {
                frosted = [UIImage imageWithCGImage:cgImg scale:1.0f orientation:UIImageOrientationUp];
                CGImageRelease(cgImg);
            }
            CGContextRelease(outCtx);
        }
    }

    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    free(bufA);
    free(bufB);
    return frosted;
}

+ (CGRect)contentsRectForCardFrame:(CGRect)cardFrame
                 inContainerBounds:(CGRect)containerBounds {
    CGFloat cw = containerBounds.size.width;
    CGFloat ch = containerBounds.size.height;
    if (cw <= 0.5f || ch <= 0.5f || CGRectIsEmpty(cardFrame)) {
        return CGRectMake(0.0f, 0.0f, 1.0f, 1.0f);
    }

    CGFloat nx0 = (cardFrame.origin.x - containerBounds.origin.x) / cw;
    CGFloat ny0 = (cardFrame.origin.y - containerBounds.origin.y) / ch;
    CGFloat nx1 = (CGRectGetMaxX(cardFrame) - containerBounds.origin.x) / cw;
    CGFloat ny1 = (CGRectGetMaxY(cardFrame) - containerBounds.origin.y) / ch;

    nx0 = fmaxf(0.0f, fminf(1.0f, (float)nx0));
    ny0 = fmaxf(0.0f, fminf(1.0f, (float)ny0));
    nx1 = fmaxf(0.0f, fminf(1.0f, (float)nx1));
    ny1 = fmaxf(0.0f, fminf(1.0f, (float)ny1));

    CGFloat nw = nx1 - nx0;
    CGFloat nh = ny1 - ny0;
    if (nw <= 0.001f || nh <= 0.001f) {
        return CGRectMake(0.0f, 0.0f, 1.0f, 1.0f);
    }
    return CGRectMake(nx0, ny0, nw, nh);
}

+ (nullable UIImage *)croppedBackdropImage:(nullable UIImage *)backdropImage
                              forCardFrame:(CGRect)cardFrame
                         inContainerBounds:(CGRect)containerBounds {
    if (!backdropImage || !backdropImage.CGImage) return nil;
    CGImageRef src = backdropImage.CGImage;
    const size_t imgW = CGImageGetWidth(src);
    const size_t imgH = CGImageGetHeight(src);
    if (imgW < 2 || imgH < 2) return nil;

    CGRect norm = [self contentsRectForCardFrame:cardFrame inContainerBounds:containerBounds];
    CGFloat px = floorf((float)(norm.origin.x * (CGFloat)imgW));
    CGFloat py = floorf((float)(norm.origin.y * (CGFloat)imgH));
    CGFloat pw = ceilf((float)(norm.size.width * (CGFloat)imgW));
    CGFloat ph = ceilf((float)(norm.size.height * (CGFloat)imgH));

    if (px < 0.0f) px = 0.0f;
    if (py < 0.0f) py = 0.0f;
    if (px >= (CGFloat)imgW) px = (CGFloat)(imgW - 1);
    if (py >= (CGFloat)imgH) py = (CGFloat)(imgH - 1);
    if (pw < 1.0f) pw = 1.0f;
    if (ph < 1.0f) ph = 1.0f;
    if (px + pw > (CGFloat)imgW) pw = (CGFloat)imgW - px;
    if (py + ph > (CGFloat)imgH) ph = (CGFloat)imgH - py;
    if (pw < 1.0f || ph < 1.0f) return nil;

    CGImageRef croppedCG = CGImageCreateWithImageInRect(src, CGRectMake(px, py, pw, ph));
    if (!croppedCG) return nil;
    UIImage *cropped = [UIImage imageWithCGImage:croppedCG scale:1.0f orientation:UIImageOrientationUp];
    CGImageRelease(croppedCG);
    return cropped;
}

+ (NSUInteger)estimatedBytesForImage:(nullable UIImage *)image {
    if (!image || !image.CGImage) return 0;
    CGImageRef cg = image.CGImage;
    return CGImageGetBytesPerRow(cg) * CGImageGetHeight(cg);
}

@end
