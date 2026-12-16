#import "K93GlassAssetFactory.h"
#import "runtime/K93MemoryCoordinator.h"
#import <CoreGraphics/CoreGraphics.h>
#import <math.h>

typedef NS_ENUM(NSInteger, K93GlassTemplateKind) {
    K93GlassTemplateCapsule   = 0,
    K93GlassTemplateCircle    = 1,
    K93GlassTemplateActiveTab = 2,
    K93GlassTemplateSheet     = 3,
    K93GlassTemplatePopover   = 4,
    K93GlassTemplateCount     = 5
};

static NSLock *gK93GlassCacheLock = nil;
static BOOL gK93GlassHasCachedTheme = NO;
static K93ThemeMode gK93GlassCachedMode = K93ThemeModeDay;
static BOOL gK93GlassCachedSolidMode = NO;
static UIImage *gK93GlassCache[K93GlassTemplateCount];
static NSCache *gK93VectorIconCache = nil;

static void k93_glassInstallObserversOnce(void) {
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        gK93GlassCacheLock = [[NSLock alloc] init];
        gK93VectorIconCache = [[NSCache alloc] init];
        gK93VectorIconCache.totalCostLimit = 96 * 1024;
        gK93VectorIconCache.countLimit = 128;

        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserverForName:K93ThemeDidChangeNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification *note) {
            (void)note;
            [K93GlassAssetFactory clearCache];
        }];
        [nc addObserverForName:UIAccessibilityReduceTransparencyStatusDidChangeNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification *note) {
            (void)note;
            [K93GlassAssetFactory clearCache];
        }];
        [nc addObserverForName:UIApplicationDidReceiveMemoryWarningNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification *note) {
            (void)note;
            [K93GlassAssetFactory clearCache];
        }];

        [[K93MemoryCoordinator sharedCoordinator] registerHandler:^(K93MemoryTier tier) {
            if (tier >= K93MemoryTier2) {
                [K93GlassAssetFactory clearCache];
            }
        }
                                                       forMinTier:K93MemoryTier2
                                                         priority:K93MemoryHandlerPriorityNormal
                                                              key:@"K93GlassAssetFactory"];
    });
}

static NSUInteger k93_imagePixelBytes(UIImage *image) {
    if (!image || !image.CGImage) return 0;
    CGImageRef cg = image.CGImage;
    return CGImageGetBytesPerRow(cg) * CGImageGetHeight(cg);
}

static UIImage *k93_bakeActiveTabPill(K93Theme *theme, BOOL solidMode) {
    const size_t w = 40;
    const size_t h = 36;
    const CGFloat wf = (CGFloat)w;
    const CGFloat hf = (CGFloat)h;
    const CGFloat r = 18.0f;
    const size_t rowBytes = w * 4;

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo bi = (CGBitmapInfo)(kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
    CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, rowBytes, cs, bi);
    if (!ctx) {
        CGColorSpaceRelease(cs);
        return [[UIImage alloc] init];
    }

    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldAntialias(ctx, true);
    CGContextTranslateCTM(ctx, 0.0f, hf);
    CGContextScaleCTM(ctx, 1.0f, -1.0f);

    UIGraphicsPushContext(ctx);
    CGRect outerRect = CGRectMake(0.5f, 0.5f, wf - 1.0f, hf - 1.0f);
    UIBezierPath *outerPath = [UIBezierPath bezierPathWithRoundedRect:outerRect cornerRadius:r - 0.5f];
    [theme.activePillFillColor setFill];
    [outerPath fill];

    if (solidMode || theme.isEInk) {
        [[theme.outerBorderColor colorWithAlphaComponent:theme.isEInk ? 0.50f : 0.25f] setStroke];
        outerPath.lineWidth = 1.0f;
        [outerPath stroke];
    }
    UIGraphicsPopContext();

    CGImageRef cgImg = CGBitmapContextCreateImage(ctx);
    UIImage *raw = cgImg ? [UIImage imageWithCGImage:cgImg scale:1.0f orientation:UIImageOrientationUp] : [[UIImage alloc] init];
    if (cgImg) CGImageRelease(cgImg);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);

    const CGFloat capX = MIN(r, floorf(((float)wf - 2.0f) * 0.5f));
    const CGFloat capY = MIN(r, floorf(((float)hf - 2.0f) * 0.5f));
    UIEdgeInsets caps = UIEdgeInsetsMake(capY, capX, capY, capX);
    return [raw resizableImageWithCapInsets:caps resizingMode:UIImageResizingModeStretch];
}

@implementation K93GlassAssetFactory

+ (BOOL)isUsingOpaqueFallbackForTheme:(nullable K93Theme *)theme {
    K93Theme *resolved = theme ?: [K93Theme currentTheme];
    return UIAccessibilityIsReduceTransparencyEnabled() || resolved.isEInk;
}

+ (UIImage *)bakedGlassImageWithTheme:(nullable K93Theme *)theme
                                 size:(CGSize)size
                         cornerRadius:(CGFloat)radius
                              isSheet:(BOOL)isSheet {
    return [self bakedGlassImageWithTheme:theme
                                     size:size
                             cornerRadius:radius
                                  isSheet:isSheet
                              forceOpaque:NO];
}

+ (UIImage *)bakedGlassImageWithTheme:(nullable K93Theme *)theme
                                 size:(CGSize)size
                         cornerRadius:(CGFloat)radius
                              isSheet:(BOOL)isSheet
                          forceOpaque:(BOOL)forceOpaque {
    K93Theme *resolved = theme ?: [K93Theme currentTheme];
    const BOOL solidMode = forceOpaque || resolved.isEInk || UIAccessibilityIsReduceTransparencyEnabled();
    CGFloat rawW = isfinite((double)size.width) ? size.width : 8.0f;
    CGFloat rawH = isfinite((double)size.height) ? size.height : 8.0f;
    CGFloat rawR = isfinite((double)radius) ? radius : 2.0f;
    const CGFloat w = MIN(2048.0f, MAX(8.0f, floorf((float)rawW)));
    const CGFloat h = MIN(2048.0f, MAX(8.0f, floorf((float)rawH)));
    const CGFloat r = MIN(1024.0f, MAX(2.0f, floorf((float)rawR)));
    const size_t wi = (size_t)w;
    const size_t hi = (size_t)h;
    const size_t rowBytes = wi * 4u;

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo bi = (CGBitmapInfo)(kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
    CGContextRef ctx = CGBitmapContextCreate(NULL, wi, hi, 8, rowBytes, cs, bi);
    if (!ctx) {
        CGColorSpaceRelease(cs);
        return [[UIImage alloc] init];
    }

    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldAntialias(ctx, true);

    /* Map CoreGraphics bottom-left CTM to UIKit top-left origin so specular top sits at y=0. */
    CGContextTranslateCTM(ctx, 0.0f, h);
    CGContextScaleCTM(ctx, 1.0f, -1.0f);
    UIGraphicsPushContext(ctx);

    CGRect outerRect = CGRectMake(0.5f, 0.5f, w - 1.0f, h - 1.0f);
    UIBezierPath *outerPath = [UIBezierPath bezierPathWithRoundedRect:outerRect cornerRadius:MAX(1.0f, r - 0.5f)];

    /* 1. Base translucent fill (or opaque Reduce Transparency / E-Ink surface) */
    UIColor *fillColor = solidMode ? resolved.reduceTransparencyFillColor
                                   : (isSheet ? resolved.sheetFillColor : resolved.capsuleFillColor);
    [fillColor setFill];
    [outerPath fill];

    if (!solidMode) {
        /* 2. Subtle vertical glass luminosity gradient */
        CGContextSaveGState(ctx);
        [outerPath addClip];

        UIColor *topGradColor = [resolved.specularTopColor colorWithAlphaComponent:resolved.isDark ? 0.08f : 0.22f];
        UIColor *midGradColor = [UIColor clearColor];
        UIColor *botGradColor = [resolved.outerBorderColor colorWithAlphaComponent:resolved.isDark ? 0.14f : 0.04f];
        NSArray *colors = @[
            (__bridge id)topGradColor.CGColor,
            (__bridge id)midGradColor.CGColor,
            (__bridge id)botGradColor.CGColor
        ];
        const CGFloat locs[3] = { 0.0f, 0.45f, 1.0f };
        CGGradientRef grad = CGGradientCreateWithColors(cs, (__bridge CFArrayRef)colors, locs);
        if (grad) {
            CGContextDrawLinearGradient(ctx, grad, CGPointMake(0.0f, 0.0f), CGPointMake(0.0f, h), 0);
            CGGradientRelease(grad);
        }

        /* 3. Uneven 1px directional specular bevel */
        CGRect innerRect = CGRectMake(1.5f, 1.5f, w - 3.0f, h - 3.0f);
        UIBezierPath *innerPath = [UIBezierPath bezierPathWithRoundedRect:innerRect
                                                             cornerRadius:MAX(1.0f, r - 1.5f)];
        innerPath.lineWidth = 1.0f;

        CGContextSaveGState(ctx);
        CGContextClipToRect(ctx, CGRectMake(0.0f, 0.0f, w, ceilf((float)h * 0.42f)));
        [resolved.specularTopColor setStroke];
        [innerPath stroke];
        CGContextRestoreGState(ctx);

        CGContextSaveGState(ctx);
        CGContextClipToRect(ctx, CGRectMake(0.0f, floorf((float)h * 0.68f), w, h));
        [resolved.specularBottomColor setStroke];
        [innerPath stroke];
        CGContextRestoreGState(ctx);

        CGContextRestoreGState(ctx);
    }

    /* 4. Crisp 1px perimeter separation border */
    [resolved.outerBorderColor setStroke];
    outerPath.lineWidth = 1.0f;
    [outerPath stroke];

    UIGraphicsPopContext();

    CGImageRef cgImg = CGBitmapContextCreateImage(ctx);
    UIImage *raw = cgImg ? [UIImage imageWithCGImage:cgImg scale:1.0f orientation:UIImageOrientationUp] : [[UIImage alloc] init];
    if (cgImg) CGImageRelease(cgImg);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);

    const CGFloat capX = MIN(r, floorf(((float)w - 2.0f) * 0.5f));
    const CGFloat capY = MIN(r, floorf(((float)h - 2.0f) * 0.5f));
    UIEdgeInsets caps = UIEdgeInsetsMake(capY, capX, capY, capX);
    return [raw resizableImageWithCapInsets:caps resizingMode:UIImageResizingModeStretch];
}

+ (UIImage *)cachedTemplate:(K93GlassTemplateKind)kind forTheme:(nullable K93Theme *)theme {
    k93_glassInstallObserversOnce();
    K93Theme *resolved = theme ?: [K93Theme currentTheme];
    BOOL solidMode = [self isUsingOpaqueFallbackForTheme:resolved];

    [gK93GlassCacheLock lock];
    if (!gK93GlassHasCachedTheme ||
        gK93GlassCachedMode != resolved.mode ||
        gK93GlassCachedSolidMode != solidMode) {
        for (NSInteger i = 0; i < K93GlassTemplateCount; i++) {
            gK93GlassCache[i] = nil;
        }
        gK93GlassHasCachedTheme = YES;
        gK93GlassCachedMode = resolved.mode;
        gK93GlassCachedSolidMode = solidMode;
    }
    UIImage *hit = gK93GlassCache[kind];
    [gK93GlassCacheLock unlock];

    if (hit) return hit;

    UIImage *baked = nil;
    switch (kind) {
        case K93GlassTemplateCapsule:
            baked = [self bakedGlassImageWithTheme:resolved size:CGSizeMake(48.0f, 44.0f) cornerRadius:22.0f isSheet:NO forceOpaque:solidMode];
            break;
        case K93GlassTemplateCircle:
            baked = [self bakedGlassImageWithTheme:resolved size:CGSizeMake(44.0f, 44.0f) cornerRadius:22.0f isSheet:NO forceOpaque:solidMode];
            break;
        case K93GlassTemplateActiveTab:
            baked = k93_bakeActiveTabPill(resolved, solidMode);
            break;
        case K93GlassTemplateSheet:
            baked = [self bakedGlassImageWithTheme:resolved size:CGSizeMake(36.0f, 36.0f) cornerRadius:18.0f isSheet:YES forceOpaque:solidMode];
            break;
        case K93GlassTemplatePopover:
            baked = [self bakedGlassImageWithTheme:resolved size:CGSizeMake(36.0f, 36.0f) cornerRadius:16.0f isSheet:YES forceOpaque:solidMode];
            break;
        default:
            baked = [[UIImage alloc] init];
            break;
    }

    if (baked && baked.CGImage != NULL) {
        [gK93GlassCacheLock lock];
        if (gK93GlassHasCachedTheme &&
            gK93GlassCachedMode == resolved.mode &&
            gK93GlassCachedSolidMode == solidMode) {
            gK93GlassCache[kind] = baked;
        }
        [gK93GlassCacheLock unlock];
    }

    return baked;
}

+ (UIImage *)capsulePillImageForTheme:(nullable K93Theme *)theme {
    return [self cachedTemplate:K93GlassTemplateCapsule forTheme:theme];
}

+ (UIImage *)circleButtonImageForTheme:(nullable K93Theme *)theme {
    return [self cachedTemplate:K93GlassTemplateCircle forTheme:theme];
}

+ (UIImage *)activeTabPillImageForTheme:(nullable K93Theme *)theme {
    return [self cachedTemplate:K93GlassTemplateActiveTab forTheme:theme];
}

+ (UIImage *)pillImageForTheme:(nullable K93Theme *)theme {
    return [self activeTabPillImageForTheme:theme];
}

+ (UIImage *)sheetCardImageForTheme:(nullable K93Theme *)theme {
    return [self cachedTemplate:K93GlassTemplateSheet forTheme:theme];
}

+ (UIImage *)cardImageForTheme:(nullable K93Theme *)theme {
    return [self popoverCardImageForTheme:theme];
}

+ (UIImage *)popoverCardImageForTheme:(nullable K93Theme *)theme {
    return [self cachedTemplate:K93GlassTemplatePopover forTheme:theme];
}

+ (void)prebakeAssetsForTheme:(nullable K93Theme *)theme {
    K93Theme *resolved = theme ?: [K93Theme currentTheme];
    (void)[self capsulePillImageForTheme:resolved];
    (void)[self circleButtonImageForTheme:resolved];
    (void)[self activeTabPillImageForTheme:resolved];
    (void)[self sheetCardImageForTheme:resolved];
    (void)[self popoverCardImageForTheme:resolved];
}

+ (void)clearCache {
    k93_glassInstallObserversOnce();
    [gK93GlassCacheLock lock];
    for (NSInteger i = 0; i < K93GlassTemplateCount; i++) {
        gK93GlassCache[i] = nil;
    }
    gK93GlassHasCachedTheme = NO;
    [gK93GlassCacheLock unlock];
    [gK93VectorIconCache removeAllObjects];
}

+ (NSUInteger)totalCachedBytes {
    k93_glassInstallObserversOnce();
    NSUInteger total = 0;
    [gK93GlassCacheLock lock];
    for (NSInteger i = 0; i < K93GlassTemplateCount; i++) {
        total += k93_imagePixelBytes(gK93GlassCache[i]);
    }
    [gK93GlassCacheLock unlock];
    return total;
}

#pragma mark - Crisp 1x CoreGraphics Vector Icons (16x16 canonical grid)

+ (NSArray<NSString *> *)supportedVectorIconNames {
    static NSArray<NSString *> *names = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        names = @[
            /* 46 Universal Appliance Icons */
            @"home", @"grid", @"list", @"dashboard", @"terminal", @"code",
            @"markdown", @"camera", @"video", @"audio", @"midi", @"radio",
            @"router", @"server", @"network", @"wifi", @"lock", @"cert",
            @"spark", @"cpu", @"battery", @"memory", @"storage", @"diagnostics",
            @"settings", @"theme", @"modules", @"search", @"refresh", @"copy",
            @"paste", @"plus", @"minus", @"trash", @"check", @"close",
            @"play", @"pause", @"stop", @"sliders", @"keyboard", @"fullscreen",
            @"info", @"warning", @"error", @"sync",
            /* K93Reader-compatible Icons */
            @"sort", @"select", @"density", @"toc", @"highlights", @"lineguide",
            @"draw", @"dictionary", @"clock", @"moon", @"book", @"notes",
            @"chapters", @"web"
        ];
    });
    return names;
}

static BOOL k93_drawVectorIconInContext(CGContextRef ctx, NSString *name, UIColor *strokeColor) {
    CGContextSetStrokeColorWithColor(ctx, strokeColor.CGColor);
    CGContextSetFillColorWithColor(ctx, strokeColor.CGColor);
    CGContextSetLineCap(ctx, kCGLineCapRound);
    CGContextSetLineJoin(ctx, kCGLineJoinRound);
    CGContextSetLineWidth(ctx, 1.5f);

    if ([name isEqualToString:@"home"]) {
        CGContextMoveToPoint(ctx, 2.0f, 7.6f);
        CGContextAddLineToPoint(ctx, 8.0f, 2.2f);
        CGContextAddLineToPoint(ctx, 14.0f, 7.6f);
        CGContextMoveToPoint(ctx, 3.8f, 6.8f);
        CGContextAddLineToPoint(ctx, 3.8f, 13.8f);
        CGContextAddLineToPoint(ctx, 12.2f, 13.8f);
        CGContextAddLineToPoint(ctx, 12.2f, 6.8f);
        CGContextMoveToPoint(ctx, 6.6f, 13.8f);
        CGContextAddLineToPoint(ctx, 6.6f, 9.6f);
        CGContextAddLineToPoint(ctx, 9.4f, 9.6f);
        CGContextAddLineToPoint(ctx, 9.4f, 13.8f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"grid"]) {
        const CGRect rects[4] = {
            CGRectMake(2.0f, 2.0f, 4.8f, 4.8f),
            CGRectMake(9.2f, 2.0f, 4.8f, 4.8f),
            CGRectMake(2.0f, 9.2f, 4.8f, 4.8f),
            CGRectMake(9.2f, 9.2f, 4.8f, 4.8f)
        };
        for (int i = 0; i < 4; i++) {
            UIBezierPath *p = [UIBezierPath bezierPathWithRoundedRect:rects[i] cornerRadius:1.0f];
            p.lineWidth = 1.4f;
            [p stroke];
        }
        return YES;
    }

    if ([name isEqualToString:@"list"]) {
        const CGFloat ys[3] = { 3.5f, 8.0f, 12.5f };
        for (int i = 0; i < 3; i++) {
            CGContextFillEllipseInRect(ctx, CGRectMake(1.5f, ys[i] - 1.0f, 2.0f, 2.0f));
            CGContextMoveToPoint(ctx, 5.5f, ys[i]);
            CGContextAddLineToPoint(ctx, 14.5f, ys[i]);
        }
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"dashboard"]) {
        UIBezierPath *p1 = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.8f, 2.0f, 5.4f, 7.2f) cornerRadius:1.0f];
        UIBezierPath *p2 = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(8.8f, 2.0f, 5.4f, 4.4f) cornerRadius:1.0f];
        UIBezierPath *p3 = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.8f, 10.8f, 5.4f, 3.2f) cornerRadius:1.0f];
        UIBezierPath *p4 = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(8.8f, 8.0f, 5.4f, 6.0f) cornerRadius:1.0f];
        p1.lineWidth = 1.4f; p2.lineWidth = 1.4f; p3.lineWidth = 1.4f; p4.lineWidth = 1.4f;
        [p1 stroke]; [p2 stroke]; [p3 stroke]; [p4 stroke];
        return YES;
    }

    if ([name isEqualToString:@"terminal"]) {
        UIBezierPath *box = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 2.5f, 13.0f, 11.0f) cornerRadius:2.0f];
        box.lineWidth = 1.4f;
        [box stroke];
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 4.0f, 6.2f);
        CGContextAddLineToPoint(ctx, 6.6f, 8.2f);
        CGContextAddLineToPoint(ctx, 4.0f, 10.2f);
        CGContextMoveToPoint(ctx, 8.2f, 10.5f);
        CGContextAddLineToPoint(ctx, 12.0f, 10.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"code"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 5.2f, 4.2f);
        CGContextAddLineToPoint(ctx, 1.8f, 8.0f);
        CGContextAddLineToPoint(ctx, 5.2f, 11.8f);
        CGContextMoveToPoint(ctx, 10.8f, 4.2f);
        CGContextAddLineToPoint(ctx, 14.2f, 8.0f);
        CGContextAddLineToPoint(ctx, 10.8f, 11.8f);
        CGContextMoveToPoint(ctx, 9.2f, 3.2f);
        CGContextAddLineToPoint(ctx, 6.8f, 12.8f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"markdown"]) {
        UIBezierPath *box = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 3.0f, 13.0f, 10.0f) cornerRadius:1.8f];
        box.lineWidth = 1.4f;
        [box stroke];
        CGContextSetLineWidth(ctx, 1.4f);
        /* M */
        CGContextMoveToPoint(ctx, 3.5f, 10.5f);
        CGContextAddLineToPoint(ctx, 3.5f, 5.5f);
        CGContextAddLineToPoint(ctx, 5.6f, 8.2f);
        CGContextAddLineToPoint(ctx, 7.7f, 5.5f);
        CGContextAddLineToPoint(ctx, 7.7f, 10.5f);
        /* Down arrow */
        CGContextMoveToPoint(ctx, 11.4f, 5.5f);
        CGContextAddLineToPoint(ctx, 11.4f, 10.5f);
        CGContextMoveToPoint(ctx, 9.8f, 8.8f);
        CGContextAddLineToPoint(ctx, 11.4f, 10.5f);
        CGContextAddLineToPoint(ctx, 13.0f, 8.8f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"camera"]) {
        UIBezierPath *body = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 4.5f, 13.0f, 9.0f) cornerRadius:2.0f];
        body.lineWidth = 1.4f;
        [body stroke];
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 5.0f, 4.5f);
        CGContextAddLineToPoint(ctx, 6.2f, 2.5f);
        CGContextAddLineToPoint(ctx, 9.8f, 2.5f);
        CGContextAddLineToPoint(ctx, 11.0f, 4.5f);
        CGContextStrokePath(ctx);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(5.5f, 6.5f, 5.0f, 5.0f));
        return YES;
    }

    if ([name isEqualToString:@"video"]) {
        UIBezierPath *body = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 4.0f, 9.2f, 8.0f) cornerRadius:1.8f];
        body.lineWidth = 1.4f;
        [body stroke];
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 10.7f, 6.5f);
        CGContextAddLineToPoint(ctx, 14.5f, 4.5f);
        CGContextAddLineToPoint(ctx, 14.5f, 11.5f);
        CGContextAddLineToPoint(ctx, 10.7f, 9.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"audio"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 2.0f, 6.2f);
        CGContextAddLineToPoint(ctx, 4.8f, 6.2f);
        CGContextAddLineToPoint(ctx, 8.2f, 3.2f);
        CGContextAddLineToPoint(ctx, 8.2f, 12.8f);
        CGContextAddLineToPoint(ctx, 4.8f, 9.8f);
        CGContextAddLineToPoint(ctx, 2.0f, 9.8f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        CGContextAddArc(ctx, 8.8f, 8.0f, 2.6f, (CGFloat)(-M_PI * 0.30), (CGFloat)(M_PI * 0.30), 0);
        CGContextStrokePath(ctx);
        CGContextAddArc(ctx, 8.8f, 8.0f, 5.0f, (CGFloat)(-M_PI * 0.35), (CGFloat)(M_PI * 0.35), 0);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"midi"]) {
        UIBezierPath *frame = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 3.0f, 13.0f, 10.0f) cornerRadius:1.5f];
        frame.lineWidth = 1.4f;
        [frame stroke];
        CGContextSetLineWidth(ctx, 1.2f);
        CGContextMoveToPoint(ctx, 5.8f, 3.0f);
        CGContextAddLineToPoint(ctx, 5.8f, 13.0f);
        CGContextMoveToPoint(ctx, 10.2f, 3.0f);
        CGContextAddLineToPoint(ctx, 10.2f, 13.0f);
        CGContextStrokePath(ctx);
        CGContextFillRect(ctx, CGRectMake(4.4f, 3.0f, 2.4f, 5.5f));
        CGContextFillRect(ctx, CGRectMake(8.8f, 3.0f, 2.4f, 5.5f));
        return YES;
    }

    if ([name isEqualToString:@"radio"]) {
        CGContextFillEllipseInRect(ctx, CGRectMake(6.6f, 6.6f, 2.8f, 2.8f));
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextAddArc(ctx, 8.0f, 8.0f, 3.6f, (CGFloat)(-M_PI * 0.78), (CGFloat)(-M_PI * 0.22), 0);
        CGContextStrokePath(ctx);
        CGContextAddArc(ctx, 8.0f, 8.0f, 6.0f, (CGFloat)(-M_PI * 0.78), (CGFloat)(-M_PI * 0.22), 0);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 8.0f, 9.4f);
        CGContextAddLineToPoint(ctx, 8.0f, 14.2f);
        CGContextMoveToPoint(ctx, 5.2f, 14.2f);
        CGContextAddLineToPoint(ctx, 10.8f, 14.2f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"router"]) {
        UIBezierPath *box = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 8.5f, 13.0f, 5.0f) cornerRadius:1.4f];
        box.lineWidth = 1.4f;
        [box stroke];
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 4.5f, 8.5f);
        CGContextAddLineToPoint(ctx, 3.2f, 2.5f);
        CGContextMoveToPoint(ctx, 11.5f, 8.5f);
        CGContextAddLineToPoint(ctx, 12.8f, 2.5f);
        CGContextStrokePath(ctx);
        CGContextFillEllipseInRect(ctx, CGRectMake(3.6f, 10.2f, 1.6f, 1.6f));
        CGContextFillEllipseInRect(ctx, CGRectMake(6.4f, 10.2f, 1.6f, 1.6f));
        CGContextFillEllipseInRect(ctx, CGRectMake(9.2f, 10.2f, 1.6f, 1.6f));
        return YES;
    }

    if ([name isEqualToString:@"server"]) {
        UIBezierPath *top = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(2.0f, 2.0f, 12.0f, 5.0f) cornerRadius:1.2f];
        UIBezierPath *bot = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(2.0f, 9.0f, 12.0f, 5.0f) cornerRadius:1.2f];
        top.lineWidth = 1.4f; bot.lineWidth = 1.4f;
        [top stroke]; [bot stroke];
        CGContextFillEllipseInRect(ctx, CGRectMake(4.0f, 3.7f, 1.6f, 1.6f));
        CGContextFillEllipseInRect(ctx, CGRectMake(4.0f, 10.7f, 1.6f, 1.6f));
        CGContextSetLineWidth(ctx, 1.3f);
        CGContextMoveToPoint(ctx, 7.6f, 4.5f);
        CGContextAddLineToPoint(ctx, 12.0f, 4.5f);
        CGContextMoveToPoint(ctx, 7.6f, 11.5f);
        CGContextAddLineToPoint(ctx, 12.0f, 11.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"network"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(6.0f, 1.8f, 4.0f, 4.0f));
        CGContextStrokeEllipseInRect(ctx, CGRectMake(1.8f, 10.2f, 4.0f, 4.0f));
        CGContextStrokeEllipseInRect(ctx, CGRectMake(10.2f, 10.2f, 4.0f, 4.0f));
        CGContextMoveToPoint(ctx, 8.0f, 5.8f);
        CGContextAddLineToPoint(ctx, 8.0f, 8.2f);
        CGContextMoveToPoint(ctx, 3.8f, 10.2f);
        CGContextAddLineToPoint(ctx, 3.8f, 8.2f);
        CGContextAddLineToPoint(ctx, 12.2f, 8.2f);
        CGContextAddLineToPoint(ctx, 12.2f, 10.2f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"wifi"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextAddArc(ctx, 8.0f, 12.5f, 8.2f, (CGFloat)(-M_PI * 0.78), (CGFloat)(-M_PI * 0.22), 0);
        CGContextStrokePath(ctx);
        CGContextAddArc(ctx, 8.0f, 12.5f, 5.2f, (CGFloat)(-M_PI * 0.78), (CGFloat)(-M_PI * 0.22), 0);
        CGContextStrokePath(ctx);
        CGContextAddArc(ctx, 8.0f, 12.5f, 2.4f, (CGFloat)(-M_PI * 0.78), (CGFloat)(-M_PI * 0.22), 0);
        CGContextStrokePath(ctx);
        CGContextFillEllipseInRect(ctx, CGRectMake(6.8f, 11.6f, 2.4f, 2.4f));
        return YES;
    }

    if ([name isEqualToString:@"lock"]) {
        UIBezierPath *body = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(3.0f, 7.2f, 10.0f, 7.0f) cornerRadius:1.6f];
        body.lineWidth = 1.4f;
        [body stroke];
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 5.2f, 7.2f);
        CGContextAddLineToPoint(ctx, 5.2f, 4.8f);
        CGContextAddArc(ctx, 8.0f, 4.8f, 2.8f, (CGFloat)M_PI, 0.0f, 0);
        CGContextAddLineToPoint(ctx, 10.8f, 7.2f);
        CGContextStrokePath(ctx);
        CGContextFillEllipseInRect(ctx, CGRectMake(7.0f, 9.6f, 2.0f, 2.0f));
        return YES;
    }

    if ([name isEqualToString:@"cert"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 8.0f, 1.6f);
        CGContextAddLineToPoint(ctx, 13.4f, 3.6f);
        CGContextAddLineToPoint(ctx, 13.4f, 7.8f);
        CGContextAddQuadCurveToPoint(ctx, 13.4f, 12.0f, 8.0f, 14.4f);
        CGContextAddQuadCurveToPoint(ctx, 2.6f, 12.0f, 2.6f, 7.8f);
        CGContextAddLineToPoint(ctx, 2.6f, 3.6f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 5.4f, 8.0f);
        CGContextAddLineToPoint(ctx, 7.3f, 9.9f);
        CGContextAddLineToPoint(ctx, 10.8f, 6.0f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"spark"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 9.2f, 1.6f);
        CGContextAddLineToPoint(ctx, 3.8f, 8.6f);
        CGContextAddLineToPoint(ctx, 8.0f, 8.6f);
        CGContextAddLineToPoint(ctx, 6.8f, 14.4f);
        CGContextAddLineToPoint(ctx, 12.2f, 7.4f);
        CGContextAddLineToPoint(ctx, 8.0f, 7.4f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"cpu"]) {
        UIBezierPath *chip = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(4.0f, 4.0f, 8.0f, 8.0f) cornerRadius:1.4f];
        chip.lineWidth = 1.4f;
        [chip stroke];
        CGContextFillRect(ctx, CGRectMake(6.2f, 6.2f, 3.6f, 3.6f));
        CGContextSetLineWidth(ctx, 1.3f);
        const CGFloat p[2] = { 6.0f, 10.0f };
        for (int i = 0; i < 2; i++) {
            CGContextMoveToPoint(ctx, p[i], 1.6f); CGContextAddLineToPoint(ctx, p[i], 4.0f);
            CGContextMoveToPoint(ctx, p[i], 12.0f); CGContextAddLineToPoint(ctx, p[i], 14.4f);
            CGContextMoveToPoint(ctx, 1.6f, p[i]); CGContextAddLineToPoint(ctx, 4.0f, p[i]);
            CGContextMoveToPoint(ctx, 12.0f, p[i]); CGContextAddLineToPoint(ctx, 14.4f, p[i]);
        }
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"battery"]) {
        UIBezierPath *body = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 4.5f, 11.4f, 7.0f) cornerRadius:1.4f];
        body.lineWidth = 1.4f;
        [body stroke];
        CGContextFillRect(ctx, CGRectMake(13.2f, 6.4f, 1.6f, 3.2f));
        CGContextFillRect(ctx, CGRectMake(3.4f, 6.4f, 6.2f, 3.2f));
        return YES;
    }

    if ([name isEqualToString:@"memory"]) {
        UIBezierPath *stick = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 4.0f, 13.0f, 7.0f) cornerRadius:1.2f];
        stick.lineWidth = 1.4f;
        [stick stroke];
        CGContextFillRect(ctx, CGRectMake(3.5f, 6.0f, 2.2f, 3.0f));
        CGContextFillRect(ctx, CGRectMake(6.9f, 6.0f, 2.2f, 3.0f));
        CGContextFillRect(ctx, CGRectMake(10.3f, 6.0f, 2.2f, 3.0f));
        CGContextSetLineWidth(ctx, 1.3f);
        for (int i = 0; i < 4; i++) {
            CGFloat x = 3.5f + (CGFloat)i * 3.0f;
            CGContextMoveToPoint(ctx, x, 11.0f);
            CGContextAddLineToPoint(ctx, x, 13.6f);
        }
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"storage"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(2.5f, 2.0f, 11.0f, 3.8f));
        CGContextMoveToPoint(ctx, 2.5f, 3.9f);
        CGContextAddLineToPoint(ctx, 2.5f, 12.1f);
        CGContextMoveToPoint(ctx, 13.5f, 3.9f);
        CGContextAddLineToPoint(ctx, 13.5f, 12.1f);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 2.5f, 8.0f);
        CGContextAddQuadCurveToPoint(ctx, 8.0f, 10.6f, 13.5f, 8.0f);
        CGContextMoveToPoint(ctx, 2.5f, 12.1f);
        CGContextAddQuadCurveToPoint(ctx, 8.0f, 14.7f, 13.5f, 12.1f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"diagnostics"]) {
        UIBezierPath *frame = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 2.5f, 13.0f, 11.0f) cornerRadius:2.0f];
        frame.lineWidth = 1.4f;
        [frame stroke];
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 3.2f, 8.5f);
        CGContextAddLineToPoint(ctx, 5.4f, 8.5f);
        CGContextAddLineToPoint(ctx, 6.8f, 5.2f);
        CGContextAddLineToPoint(ctx, 9.0f, 11.2f);
        CGContextAddLineToPoint(ctx, 10.6f, 8.5f);
        CGContextAddLineToPoint(ctx, 12.8f, 8.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"settings"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(5.5f, 5.5f, 5.0f, 5.0f));
        for (int i = 0; i < 8; i++) {
            double ang = (double)i * (M_PI * 0.25);
            CGFloat x1 = 8.0f + (CGFloat)(cos(ang) * 4.2);
            CGFloat y1 = 8.0f + (CGFloat)(sin(ang) * 4.2);
            CGFloat x2 = 8.0f + (CGFloat)(cos(ang) * 6.2);
            CGFloat y2 = 8.0f + (CGFloat)(sin(ang) * 6.2);
            CGContextMoveToPoint(ctx, x1, y1);
            CGContextAddLineToPoint(ctx, x2, y2);
        }
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"theme"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(2.0f, 2.0f, 12.0f, 12.0f));
        CGContextSaveGState(ctx);
        CGContextMoveToPoint(ctx, 8.0f, 2.0f);
        CGContextAddArc(ctx, 8.0f, 8.0f, 6.0f, (CGFloat)(-M_PI * 0.5), (CGFloat)(M_PI * 0.5), 0);
        CGContextClosePath(ctx);
        CGContextFillPath(ctx);
        CGContextRestoreGState(ctx);
        return YES;
    }

    if ([name isEqualToString:@"modules"]) {
        const CGRect blocks[3] = {
            CGRectMake(2.0f, 3.5f, 4.8f, 4.8f),
            CGRectMake(2.0f, 9.7f, 4.8f, 4.8f),
            CGRectMake(8.2f, 9.7f, 4.8f, 4.8f)
        };
        for (int i = 0; i < 3; i++) {
            UIBezierPath *p = [UIBezierPath bezierPathWithRoundedRect:blocks[i] cornerRadius:1.0f];
            p.lineWidth = 1.4f;
            [p stroke];
        }
        UIBezierPath *topR = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(9.5f, 1.5f, 4.8f, 4.8f) cornerRadius:1.0f];
        [topR fill];
        return YES;
    }

    if ([name isEqualToString:@"search"]) {
        CGContextSetLineWidth(ctx, 1.6f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(2.0f, 2.0f, 8.8f, 8.8f));
        CGContextSetLineWidth(ctx, 1.8f);
        CGContextMoveToPoint(ctx, 9.6f, 9.6f);
        CGContextAddLineToPoint(ctx, 13.8f, 13.8f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"refresh"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextAddArc(ctx, 8.0f, 8.0f, 5.4f, (CGFloat)(-M_PI * 0.15), (CGFloat)(M_PI * 1.45), 0);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 10.6f, 2.4f);
        CGContextAddLineToPoint(ctx, 13.6f, 5.2f);
        CGContextAddLineToPoint(ctx, 9.8f, 6.2f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"copy"]) {
        UIBezierPath *front = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(5.5f, 5.5f, 8.5f, 8.5f) cornerRadius:1.4f];
        front.lineWidth = 1.4f;
        [front stroke];
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 10.5f, 5.5f);
        CGContextAddLineToPoint(ctx, 10.5f, 2.5f);
        CGContextAddLineToPoint(ctx, 2.5f, 2.5f);
        CGContextAddLineToPoint(ctx, 2.5f, 10.5f);
        CGContextAddLineToPoint(ctx, 5.5f, 10.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"paste"]) {
        UIBezierPath *board = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(2.5f, 3.5f, 11.0f, 10.8f) cornerRadius:1.6f];
        board.lineWidth = 1.4f;
        [board stroke];
        UIBezierPath *clip = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(5.5f, 1.8f, 5.0f, 2.8f) cornerRadius:0.8f];
        clip.lineWidth = 1.4f;
        [clip stroke];
        CGContextSetLineWidth(ctx, 1.3f);
        CGContextMoveToPoint(ctx, 5.2f, 8.2f); CGContextAddLineToPoint(ctx, 10.8f, 8.2f);
        CGContextMoveToPoint(ctx, 5.2f, 11.0f); CGContextAddLineToPoint(ctx, 9.2f, 11.0f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"plus"]) {
        CGContextSetLineWidth(ctx, 1.8f);
        CGContextMoveToPoint(ctx, 8.0f, 2.5f);
        CGContextAddLineToPoint(ctx, 8.0f, 13.5f);
        CGContextMoveToPoint(ctx, 2.5f, 8.0f);
        CGContextAddLineToPoint(ctx, 13.5f, 8.0f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"minus"]) {
        CGContextSetLineWidth(ctx, 1.8f);
        CGContextMoveToPoint(ctx, 2.5f, 8.0f);
        CGContextAddLineToPoint(ctx, 13.5f, 8.0f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"trash"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 2.5f, 4.2f);
        CGContextAddLineToPoint(ctx, 13.5f, 4.2f);
        CGContextMoveToPoint(ctx, 6.0f, 4.2f);
        CGContextAddLineToPoint(ctx, 6.0f, 2.4f);
        CGContextAddLineToPoint(ctx, 10.0f, 2.4f);
        CGContextAddLineToPoint(ctx, 10.0f, 4.2f);
        CGContextMoveToPoint(ctx, 3.8f, 4.2f);
        CGContextAddLineToPoint(ctx, 4.6f, 13.8f);
        CGContextAddLineToPoint(ctx, 11.4f, 13.8f);
        CGContextAddLineToPoint(ctx, 12.2f, 4.2f);
        CGContextMoveToPoint(ctx, 6.6f, 6.8f);
        CGContextAddLineToPoint(ctx, 6.9f, 11.4f);
        CGContextMoveToPoint(ctx, 9.4f, 6.8f);
        CGContextAddLineToPoint(ctx, 9.1f, 11.4f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"check"]) {
        CGContextSetLineWidth(ctx, 1.9f);
        CGContextMoveToPoint(ctx, 2.5f, 8.5f);
        CGContextAddLineToPoint(ctx, 6.4f, 12.4f);
        CGContextAddLineToPoint(ctx, 13.5f, 4.0f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"close"]) {
        CGContextSetLineWidth(ctx, 1.8f);
        CGContextMoveToPoint(ctx, 3.5f, 3.5f);
        CGContextAddLineToPoint(ctx, 12.5f, 12.5f);
        CGContextMoveToPoint(ctx, 12.5f, 3.5f);
        CGContextAddLineToPoint(ctx, 3.5f, 12.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"play"]) {
        CGContextMoveToPoint(ctx, 4.0f, 2.5f);
        CGContextAddLineToPoint(ctx, 13.5f, 8.0f);
        CGContextAddLineToPoint(ctx, 4.0f, 13.5f);
        CGContextClosePath(ctx);
        CGContextFillPath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"pause"]) {
        [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(3.4f, 2.6f, 3.2f, 10.8f) cornerRadius:0.8f] fill];
        [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(9.4f, 2.6f, 3.2f, 10.8f) cornerRadius:0.8f] fill];
        return YES;
    }

    if ([name isEqualToString:@"stop"]) {
        [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(3.2f, 3.2f, 9.6f, 9.6f) cornerRadius:1.4f] fill];
        return YES;
    }

    if ([name isEqualToString:@"sliders"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        const CGFloat ys[3] = { 3.8f, 8.0f, 12.2f };
        const CGFloat ks[3] = { 5.2f, 10.8f, 6.8f };
        for (int i = 0; i < 3; i++) {
            CGContextMoveToPoint(ctx, 2.0f, ys[i]);
            CGContextAddLineToPoint(ctx, 14.0f, ys[i]);
            CGContextStrokePath(ctx);
            CGContextFillEllipseInRect(ctx, CGRectMake(ks[i] - 1.7f, ys[i] - 1.7f, 3.4f, 3.4f));
        }
        return YES;
    }

    if ([name isEqualToString:@"keyboard"]) {
        UIBezierPath *frame = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 3.5f, 13.0f, 9.0f) cornerRadius:1.6f];
        frame.lineWidth = 1.4f;
        [frame stroke];
        for (int c = 0; c < 4; c++) {
            CGFloat x = 3.2f + (CGFloat)c * 2.6f;
            CGContextFillRect(ctx, CGRectMake(x, 5.5f, 1.6f, 1.6f));
            CGContextFillRect(ctx, CGRectMake(x, 8.0f, 1.6f, 1.6f));
        }
        CGContextFillRect(ctx, CGRectMake(4.8f, 10.4f, 6.4f, 1.2f));
        return YES;
    }

    if ([name isEqualToString:@"fullscreen"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        /* Top-left */
        CGContextMoveToPoint(ctx, 2.0f, 5.8f); CGContextAddLineToPoint(ctx, 2.0f, 2.0f); CGContextAddLineToPoint(ctx, 5.8f, 2.0f);
        /* Top-right */
        CGContextMoveToPoint(ctx, 10.2f, 2.0f); CGContextAddLineToPoint(ctx, 14.0f, 2.0f); CGContextAddLineToPoint(ctx, 14.0f, 5.8f);
        /* Bottom-right */
        CGContextMoveToPoint(ctx, 14.0f, 10.2f); CGContextAddLineToPoint(ctx, 14.0f, 14.0f); CGContextAddLineToPoint(ctx, 10.2f, 14.0f);
        /* Bottom-left */
        CGContextMoveToPoint(ctx, 5.8f, 14.0f); CGContextAddLineToPoint(ctx, 2.0f, 14.0f); CGContextAddLineToPoint(ctx, 2.0f, 10.2f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"info"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(1.5f, 1.5f, 13.0f, 13.0f));
        CGContextFillEllipseInRect(ctx, CGRectMake(7.0f, 4.2f, 2.0f, 2.0f));
        CGContextSetLineWidth(ctx, 1.6f);
        CGContextMoveToPoint(ctx, 8.0f, 7.6f);
        CGContextAddLineToPoint(ctx, 8.0f, 11.6f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"warning"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 8.0f, 2.0f);
        CGContextAddLineToPoint(ctx, 14.2f, 13.5f);
        CGContextAddLineToPoint(ctx, 1.8f, 13.5f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 8.0f, 6.0f);
        CGContextAddLineToPoint(ctx, 8.0f, 9.5f);
        CGContextStrokePath(ctx);
        CGContextFillEllipseInRect(ctx, CGRectMake(7.1f, 10.8f, 1.8f, 1.8f));
        return YES;
    }

    if ([name isEqualToString:@"error"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(1.5f, 1.5f, 13.0f, 13.0f));
        CGContextSetLineWidth(ctx, 1.6f);
        CGContextMoveToPoint(ctx, 5.5f, 5.5f);
        CGContextAddLineToPoint(ctx, 10.5f, 10.5f);
        CGContextMoveToPoint(ctx, 10.5f, 5.5f);
        CGContextAddLineToPoint(ctx, 5.5f, 10.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"sync"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextAddArc(ctx, 8.0f, 8.0f, 5.4f, (CGFloat)(-M_PI * 0.85), (CGFloat)(-M_PI * 0.12), 0);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 10.6f, 3.5f);
        CGContextAddLineToPoint(ctx, 13.4f, 5.8f);
        CGContextAddLineToPoint(ctx, 13.6f, 2.5f);
        CGContextStrokePath(ctx);
        CGContextAddArc(ctx, 8.0f, 8.0f, 5.4f, (CGFloat)(M_PI * 0.15), (CGFloat)(M_PI * 0.88), 0);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 5.4f, 12.5f);
        CGContextAddLineToPoint(ctx, 2.6f, 10.2f);
        CGContextAddLineToPoint(ctx, 2.4f, 13.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    /* K93Reader-compatible icons */
    if ([name isEqualToString:@"sort"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 4.5f, 13.0f); CGContextAddLineToPoint(ctx, 4.5f, 3.0f);
        CGContextMoveToPoint(ctx, 2.2f, 5.5f);  CGContextAddLineToPoint(ctx, 4.5f, 3.0f); CGContextAddLineToPoint(ctx, 6.8f, 5.5f);
        CGContextMoveToPoint(ctx, 11.5f, 3.0f); CGContextAddLineToPoint(ctx, 11.5f, 13.0f);
        CGContextMoveToPoint(ctx, 9.2f, 10.5f); CGContextAddLineToPoint(ctx, 11.5f, 13.0f); CGContextAddLineToPoint(ctx, 13.8f, 10.5f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"select"]) {
        UIBezierPath *box = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(2.0f, 2.0f, 12.0f, 12.0f) cornerRadius:2.5f];
        box.lineWidth = 1.4f;
        [box stroke];
        CGContextSetLineWidth(ctx, 1.6f);
        CGContextMoveToPoint(ctx, 4.8f, 8.2f);
        CGContextAddLineToPoint(ctx, 7.2f, 10.6f);
        CGContextAddLineToPoint(ctx, 11.4f, 5.6f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"density"]) {
        const CGFloat coords[3] = { 1.5f, 6.5f, 11.5f };
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) {
                UIBezierPath *dot = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(coords[c], coords[r], 3.0f, 3.0f) cornerRadius:0.6f];
                [dot fill];
            }
        }
        return YES;
    }

    if ([name isEqualToString:@"toc"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 2.0f, 3.5f); CGContextAddLineToPoint(ctx, 14.0f, 3.5f);
        CGContextMoveToPoint(ctx, 5.0f, 8.0f); CGContextAddLineToPoint(ctx, 14.0f, 8.0f);
        CGContextMoveToPoint(ctx, 5.0f, 12.5f); CGContextAddLineToPoint(ctx, 12.0f, 12.5f);
        CGContextStrokePath(ctx);
        CGContextFillEllipseInRect(ctx, CGRectMake(1.8f, 7.0f, 2.0f, 2.0f));
        CGContextFillEllipseInRect(ctx, CGRectMake(1.8f, 11.5f, 2.0f, 2.0f));
        return YES;
    }

    if ([name isEqualToString:@"highlights"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 9.8f, 2.0f);
        CGContextAddLineToPoint(ctx, 13.5f, 5.7f);
        CGContextAddLineToPoint(ctx, 7.2f, 12.0f);
        CGContextAddLineToPoint(ctx, 3.5f, 8.3f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 3.5f, 8.3f);
        CGContextAddLineToPoint(ctx, 2.2f, 11.5f);
        CGContextAddLineToPoint(ctx, 5.4f, 11.8f);
        CGContextStrokePath(ctx);
        CGContextSetLineWidth(ctx, 1.8f);
        CGContextMoveToPoint(ctx, 2.0f, 14.0f);
        CGContextAddLineToPoint(ctx, 14.0f, 14.0f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"lineguide"]) {
        CGContextSetLineWidth(ctx, 1.2f);
        CGContextMoveToPoint(ctx, 2.5f, 3.0f); CGContextAddLineToPoint(ctx, 13.5f, 3.0f);
        CGContextMoveToPoint(ctx, 2.5f, 13.0f); CGContextAddLineToPoint(ctx, 13.5f, 13.0f);
        CGContextStrokePath(ctx);
        UIBezierPath *band = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(1.5f, 5.8f, 13.0f, 4.4f) cornerRadius:1.2f];
        band.lineWidth = 1.5f;
        [band stroke];
        return YES;
    }

    if ([name isEqualToString:@"draw"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 11.2f, 2.0f);
        CGContextAddLineToPoint(ctx, 13.8f, 4.6f);
        CGContextAddLineToPoint(ctx, 5.8f, 12.6f);
        CGContextAddLineToPoint(ctx, 2.2f, 13.6f);
        CGContextAddLineToPoint(ctx, 3.2f, 10.0f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 9.4f, 3.8f); CGContextAddLineToPoint(ctx, 12.0f, 6.4f);
        CGContextMoveToPoint(ctx, 8.5f, 13.8f); CGContextAddLineToPoint(ctx, 14.0f, 13.8f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"dictionary"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 8.0f, 4.2f);
        CGContextAddQuadCurveToPoint(ctx, 4.8f, 2.8f, 1.5f, 3.6f);
        CGContextAddLineToPoint(ctx, 1.5f, 12.4f);
        CGContextAddQuadCurveToPoint(ctx, 4.8f, 11.6f, 8.0f, 13.2f);
        CGContextAddQuadCurveToPoint(ctx, 11.2f, 11.6f, 14.5f, 12.4f);
        CGContextAddLineToPoint(ctx, 14.5f, 3.6f);
        CGContextAddQuadCurveToPoint(ctx, 11.2f, 2.8f, 8.0f, 4.2f);
        CGContextMoveToPoint(ctx, 8.0f, 4.2f);
        CGContextAddLineToPoint(ctx, 8.0f, 13.2f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"clock"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(1.5f, 1.5f, 13.0f, 13.0f));
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 8.0f, 4.2f);
        CGContextAddLineToPoint(ctx, 8.0f, 8.2f);
        CGContextAddLineToPoint(ctx, 11.2f, 9.8f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"moon"]) {
        UIBezierPath *p = [UIBezierPath bezierPath];
        [p addArcWithCenter:CGPointMake(8.0f, 8.0f) radius:5.8f
                 startAngle:(CGFloat)(M_PI * 0.28) endAngle:(CGFloat)(-M_PI * 0.62) clockwise:YES];
        [p addArcWithCenter:CGPointMake(10.8f, 5.6f) radius:4.6f
                 startAngle:(CGFloat)(-M_PI * 0.92) endAngle:(CGFloat)(M_PI * 0.56) clockwise:NO];
        [p closePath];
        p.lineWidth = 1.5f;
        p.lineJoinStyle = kCGLineJoinRound;
        [p stroke];
        return YES;
    }

    if ([name isEqualToString:@"book"]) {
        UIBezierPath *cover = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(2.5f, 1.8f, 11.0f, 12.4f) cornerRadius:1.6f];
        cover.lineWidth = 1.4f;
        [cover stroke];
        CGContextSetLineWidth(ctx, 1.3f);
        CGContextMoveToPoint(ctx, 5.2f, 2.0f); CGContextAddLineToPoint(ctx, 5.2f, 14.0f);
        CGContextMoveToPoint(ctx, 7.2f, 5.2f); CGContextAddLineToPoint(ctx, 11.2f, 5.2f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"notes"]) {
        CGContextSetLineWidth(ctx, 1.4f);
        CGContextMoveToPoint(ctx, 3.0f, 1.8f);
        CGContextAddLineToPoint(ctx, 9.8f, 1.8f);
        CGContextAddLineToPoint(ctx, 13.0f, 5.0f);
        CGContextAddLineToPoint(ctx, 13.0f, 14.2f);
        CGContextAddLineToPoint(ctx, 3.0f, 14.2f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        CGContextMoveToPoint(ctx, 9.6f, 1.8f); CGContextAddLineToPoint(ctx, 9.6f, 5.2f); CGContextAddLineToPoint(ctx, 13.0f, 5.2f);
        CGContextMoveToPoint(ctx, 5.2f, 8.0f); CGContextAddLineToPoint(ctx, 10.8f, 8.0f);
        CGContextMoveToPoint(ctx, 5.2f, 11.0f); CGContextAddLineToPoint(ctx, 9.8f, 11.0f);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"chapters"]) {
        CGContextSetLineWidth(ctx, 1.5f);
        CGContextMoveToPoint(ctx, 4.0f, 2.0f);
        CGContextAddLineToPoint(ctx, 12.0f, 2.0f);
        CGContextAddLineToPoint(ctx, 12.0f, 14.0f);
        CGContextAddLineToPoint(ctx, 8.0f, 10.6f);
        CGContextAddLineToPoint(ctx, 4.0f, 14.0f);
        CGContextClosePath(ctx);
        CGContextStrokePath(ctx);
        return YES;
    }

    if ([name isEqualToString:@"web"]) {
        CGContextSetLineWidth(ctx, 1.3f);
        CGContextStrokeEllipseInRect(ctx, CGRectMake(1.5f, 1.5f, 13.0f, 13.0f));
        CGContextStrokeEllipseInRect(ctx, CGRectMake(5.0f, 1.5f, 6.0f, 13.0f));
        CGContextMoveToPoint(ctx, 1.8f, 8.0f); CGContextAddLineToPoint(ctx, 14.2f, 8.0f);
        CGContextMoveToPoint(ctx, 3.0f, 4.8f); CGContextAddLineToPoint(ctx, 13.0f, 4.8f);
        CGContextMoveToPoint(ctx, 3.0f, 11.2f); CGContextAddLineToPoint(ctx, 13.0f, 11.2f);
        CGContextStrokePath(ctx);
        return YES;
    }

    return NO;
}

static NSString *k93_colorCacheKey(UIColor * _Nullable color) {
    if (!color) return @"tpl";
    CGFloat r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    if ([color getRed:&r green:&g blue:&b alpha:&a]) {
        return [NSString stringWithFormat:@"%02x%02x%02x%02x",
                (unsigned)llround((double)r * 255.0),
                (unsigned)llround((double)g * 255.0),
                (unsigned)llround((double)b * 255.0),
                (unsigned)llround((double)a * 255.0)];
    }
    CGFloat w = 0.0f;
    if ([color getWhite:&w alpha:&a]) {
        return [NSString stringWithFormat:@"w%02x%02x",
                (unsigned)llround((double)w * 255.0),
                (unsigned)llround((double)a * 255.0)];
    }
    return [NSString stringWithFormat:@"%lu", (unsigned long)color.hash];
}

+ (nullable UIImage *)vectorIconNamed:(NSString *)iconName color:(nullable UIColor *)color {
    return [self vectorIconNamed:iconName size:16.0f color:color];
}

+ (nullable UIImage *)vectorIconNamed:(NSString *)iconName size:(CGFloat)size color:(nullable UIColor *)color {
    if (iconName.length == 0) return nil;
    k93_glassInstallObserversOnce();

    NSString *keyName = [iconName lowercaseString];
    CGFloat s = floorf((float)MAX(8.0f, MIN(64.0f, size)));
    NSString *cacheKey = [NSString stringWithFormat:@"%@:%.0f:%@", keyName, (double)s, k93_colorCacheKey(color)];
    UIImage *cached = [gK93VectorIconCache objectForKey:cacheKey];
    if (cached) return cached;

    UIGraphicsBeginImageContextWithOptions(CGSizeMake(s, s), NO, 1.0f);
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    BOOL drew = NO;
    if (ctx) {
        CGContextSetAllowsAntialiasing(ctx, true);
        CGContextSetShouldAntialias(ctx, true);
        if (fabs((double)(s - 16.0f)) > 0.01) {
            CGFloat sc = s / 16.0f;
            CGContextScaleCTM(ctx, sc, sc);
        }
        UIColor *drawColor = color ?: [UIColor blackColor];
        drew = k93_drawVectorIconInContext(ctx, keyName, drawColor);
    }
    UIImage *raw = drew ? UIGraphicsGetImageFromCurrentImageContext() : nil;
    UIGraphicsEndImageContext();
    if (!raw) return nil;

    UIImage *finalImg = color
        ? [raw imageWithRenderingMode:UIImageRenderingModeAlwaysOriginal]
        : [raw imageWithRenderingMode:UIImageRenderingModeAlwaysTemplate];
    NSUInteger cost = (NSUInteger)(s * s * 4.0f);
    [gK93VectorIconCache setObject:finalImg forKey:cacheKey cost:cost];
    return finalImg;
}

+ (UIImage *)circularCloseIconWithColor:(UIColor *)color
                        backgroundColor:(nullable UIColor *)backgroundColor
                                   size:(CGFloat)size {
    CGFloat s = floorf((float)MAX(12.0f, MIN(44.0f, size)));
    UIColor *fg = color ?: [UIColor blackColor];
    UIColor *bg = backgroundColor ?: [fg colorWithAlphaComponent:0.14f];

    UIGraphicsBeginImageContextWithOptions(CGSizeMake(s, s), NO, 1.0f);
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (ctx) {
        CGContextSetAllowsAntialiasing(ctx, true);
        CGContextSetShouldAntialias(ctx, true);
        CGRect circleRect = CGRectMake(0.5f, 0.5f, s - 1.0f, s - 1.0f);
        CGContextSetFillColorWithColor(ctx, bg.CGColor);
        CGContextFillEllipseInRect(ctx, circleRect);

        CGFloat inset = floorf((float)(s * 0.30f)) + 0.5f;
        CGFloat far = s - inset;
        CGContextSetStrokeColorWithColor(ctx, fg.CGColor);
        CGContextSetLineWidth(ctx, s >= 18.0f ? 1.8f : 1.5f);
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextMoveToPoint(ctx, inset, inset);
        CGContextAddLineToPoint(ctx, far, far);
        CGContextMoveToPoint(ctx, far, inset);
        CGContextAddLineToPoint(ctx, inset, far);
        CGContextStrokePath(ctx);
    }
    UIImage *img = UIGraphicsGetImageFromCurrentImageContext() ?: [[UIImage alloc] init];
    UIGraphicsEndImageContext();
    return [img imageWithRenderingMode:UIImageRenderingModeAlwaysOriginal];
}

@end
