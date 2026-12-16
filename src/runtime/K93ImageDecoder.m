#import "runtime/K93ImageDecoder.h"
#import "runtime/K93MemoryCoordinator.h"

#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>

static const NSUInteger kK93DefaultMaxDecodeDim    = 1024u;
static const NSUInteger kK93HardCapDecodeDim       = 4096u;
static const NSUInteger kK93DefaultImageCacheBytes = 4u * 1024u * 1024u; /* 4 MB */

@implementation K93ImageDecoder

+ (CGSize)pixelSizeFromSource:(CGImageSourceRef)source {
    if (!source || CGImageSourceGetCount(source) == 0) {
        return CGSizeZero;
    }
    NSDictionary *opts = @{ (id)kCGImageSourceShouldCache: @NO };
    CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(source, 0, (__bridge CFDictionaryRef)opts);
    if (!props) {
        return CGSizeZero;
    }

    NSNumber *wNum = (__bridge NSNumber *)CFDictionaryGetValue(props, kCGImagePropertyPixelWidth);
    NSNumber *hNum = (__bridge NSNumber *)CFDictionaryGetValue(props, kCGImagePropertyPixelHeight);
    NSNumber *orientNum = (__bridge NSNumber *)CFDictionaryGetValue(props, kCGImagePropertyOrientation);

    CGFloat w = wNum ? (CGFloat)wNum.doubleValue : 0.0f;
    CGFloat h = hNum ? (CGFloat)hNum.doubleValue : 0.0f;
    int orient = orientNum ? orientNum.intValue : 1;
    CFRelease(props);

    /* EXIF orientations 5..8 swap width and height. */
    if (orient >= 5 && orient <= 8) {
        CGFloat tmp = w;
        w = h;
        h = tmp;
    }
    return CGSizeMake(w, h);
}

+ (nullable UIImage *)decodeFromSource:(CGImageSourceRef)source
                     maxPixelDimension:(NSUInteger)maxPixelDimension
                                opaque:(BOOL)opaque {
    if (!source || CGImageSourceGetCount(source) == 0) {
        return nil;
    }

    NSUInteger targetMaxDim = maxPixelDimension;
    if (targetMaxDim == 0) {
        CGSize nativeSize = [self pixelSizeFromSource:source];
        CGFloat longest = (nativeSize.width > nativeSize.height) ? nativeSize.width : nativeSize.height;
        if (longest > 0.0f) {
            targetMaxDim = (NSUInteger)ceil((double)longest);
        } else {
            targetMaxDim = kK93DefaultMaxDecodeDim;
        }
    }
    if (targetMaxDim > kK93HardCapDecodeDim) {
        targetMaxDim = kK93HardCapDecodeDim;
    }
    if (targetMaxDim == 0) {
        targetMaxDim = 1u;
    }

    NSDictionary *thumbOpts = @{
        (id)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
        (id)kCGImageSourceCreateThumbnailWithTransform: @YES,
        (id)kCGImageSourceShouldCache: @NO,
        (id)kCGImageSourceShouldCacheImmediately: @YES,
        (id)kCGImageSourceThumbnailMaxPixelSize: @(targetMaxDim)
    };

    CGImageRef decoded = CGImageSourceCreateThumbnailAtIndex(source,
                                                             0,
                                                             (__bridge CFDictionaryRef)thumbOpts);
    if (!decoded) {
        return nil;
    }

    CGImageRef finalImage = decoded;
    if (opaque) {
        size_t width = CGImageGetWidth(decoded);
        size_t height = CGImageGetHeight(decoded);
        if (width > 0 && height > 0 && width <= kK93HardCapDecodeDim && height <= kK93HardCapDecodeDim) {
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            if (cs) {
                CGBitmapInfo info = (CGBitmapInfo)(kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
                CGContextRef ctx = CGBitmapContextCreate(NULL,
                                                         width,
                                                         height,
                                                         8,
                                                         width * 4u,
                                                         cs,
                                                         info);
                CGColorSpaceRelease(cs);
                if (ctx) {
                    CGContextSetBlendMode(ctx, kCGBlendModeCopy);
                    CGContextDrawImage(ctx, CGRectMake(0.0f, 0.0f, (CGFloat)width, (CGFloat)height), decoded);
                    CGImageRef bgrx = CGBitmapContextCreateImage(ctx);
                    CGContextRelease(ctx);
                    if (bgrx) {
                        CGImageRelease(decoded);
                        finalImage = bgrx;
                    }
                }
            }
        }
    }

    UIImage *result = [UIImage imageWithCGImage:finalImage
                                          scale:1.0f
                                    orientation:UIImageOrientationUp];
    CGImageRelease(finalImage);
    return result;
}

+ (nullable UIImage *)decodeImageFromData:(NSData *)data
                        maxPixelDimension:(NSUInteger)maxPixelDimension
                                   opaque:(BOOL)opaque {
    if (data.length == 0) {
        return nil;
    }
    NSDictionary *srcOpts = @{ (id)kCGImageSourceShouldCache: @NO };
    CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)data,
                                                          (__bridge CFDictionaryRef)srcOpts);
    if (!source) {
        return nil;
    }
    UIImage *img = [self decodeFromSource:source maxPixelDimension:maxPixelDimension opaque:opaque];
    CFRelease(source);
    return img;
}

+ (nullable UIImage *)decodeImageAtFilePath:(NSString *)filePath
                          maxPixelDimension:(NSUInteger)maxPixelDimension
                                     opaque:(BOOL)opaque {
    if (filePath.length == 0) {
        return nil;
    }
    NSURL *url = [NSURL fileURLWithPath:filePath];
    if (!url) {
        return nil;
    }
    NSDictionary *srcOpts = @{ (id)kCGImageSourceShouldCache: @NO };
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url,
                                                         (__bridge CFDictionaryRef)srcOpts);
    if (!source) {
        return nil;
    }
    UIImage *img = [self decodeFromSource:source maxPixelDimension:maxPixelDimension opaque:opaque];
    CFRelease(source);
    return img;
}

+ (CGSize)imagePixelSizeFromData:(NSData *)data {
    if (data.length == 0) {
        return CGSizeZero;
    }
    NSDictionary *srcOpts = @{ (id)kCGImageSourceShouldCache: @NO };
    CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)data,
                                                          (__bridge CFDictionaryRef)srcOpts);
    if (!source) {
        return CGSizeZero;
    }
    CGSize sz = [self pixelSizeFromSource:source];
    CFRelease(source);
    return sz;
}

+ (CGSize)imagePixelSizeAtFilePath:(NSString *)filePath {
    if (filePath.length == 0) {
        return CGSizeZero;
    }
    NSURL *url = [NSURL fileURLWithPath:filePath];
    if (!url) {
        return CGSizeZero;
    }
    NSDictionary *srcOpts = @{ (id)kCGImageSourceShouldCache: @NO };
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url,
                                                         (__bridge CFDictionaryRef)srcOpts);
    if (!source) {
        return CGSizeZero;
    }
    CGSize sz = [self pixelSizeFromSource:source];
    CFRelease(source);
    return sz;
}

+ (NSUInteger)estimatedMemoryBytesForImage:(nullable UIImage *)image {
    if (!image) {
        return 0;
    }
    CGImageRef cg = image.CGImage;
    if (cg) {
        size_t bpr = CGImageGetBytesPerRow(cg);
        size_t h = CGImageGetHeight(cg);
        if (bpr > 0 && h > 0 && bpr <= (SIZE_MAX / h)) {
            return (NSUInteger)(bpr * h);
        }
    }
    CGFloat scale = image.scale > 0.0f ? image.scale : 1.0f;
    NSUInteger w = (NSUInteger)ceil((double)(image.size.width * scale));
    NSUInteger h = (NSUInteger)ceil((double)(image.size.height * scale));
    if (w > 0 && h > 0 && w <= (NSUIntegerMax / 4u) / h) {
        return w * h * 4u;
    }
    return 0;
}

@end

/* =========================================================================
 * K93ImageCache (Byte-Budgeted LRU)
 * ========================================================================= */

@interface K93ImageCacheNode : NSObject
@property (nonatomic, copy) NSString *key;
@property (nonatomic, strong) UIImage *image;
@property (nonatomic, assign) NSUInteger costBytes;
@property (nonatomic, weak) K93ImageCacheNode *prev;
@property (nonatomic, strong, nullable) K93ImageCacheNode *next;
@end

@implementation K93ImageCacheNode
@end

@interface K93ImageCache () {
    NSLock *_lock;
    NSUInteger _maxBytes;
    NSUInteger _currentBytes;
    NSMutableDictionary<NSString *, K93ImageCacheNode *> *_map;
    K93ImageCacheNode *_head;
    __weak K93ImageCacheNode *_tail;
    NSString *_coordinatorKey;
}
@end

@implementation K93ImageCache

+ (instancetype)sharedCache {
    static K93ImageCache *shared = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        shared = [[K93ImageCache alloc] initWithMaxBytes:kK93DefaultImageCacheBytes
                                          coordinatorKey:@"K93ImageCache.shared"];
    });
    return shared;
}

- (instancetype)init {
    return [self initWithMaxBytes:kK93DefaultImageCacheBytes coordinatorKey:nil];
}

- (instancetype)initWithMaxBytes:(NSUInteger)maxBytes
                  coordinatorKey:(nullable NSString *)coordinatorKey {
    self = [super init];
    if (self) {
        _lock = [[NSLock alloc] init];
        _maxBytes = (maxBytes > 0) ? maxBytes : kK93DefaultImageCacheBytes;
        _currentBytes = 0;
        _map = [NSMutableDictionary dictionary];
        _coordinatorKey = [coordinatorKey copy];

        if (_coordinatorKey.length > 0) {
            __weak typeof(self) weakSelf = self;
            [[K93MemoryCoordinator sharedCoordinator] registerHandler:^(K93MemoryTier tier) {
                __strong typeof(weakSelf) strongSelf = weakSelf;
                if (!strongSelf) {
                    return;
                }
                if (tier >= K93MemoryTier2) {
                    [strongSelf clearCache];
                } else {
                    [strongSelf trimToBytes:(strongSelf.maxBytes / 4u)];
                }
            }
                                                           forMinTier:K93MemoryTier1
                                                             priority:K93MemoryHandlerPriorityHigh
                                                                  key:_coordinatorKey];
        }
    }
    return self;
}

- (void)dealloc {
    if (_coordinatorKey.length > 0) {
        [[K93MemoryCoordinator sharedCoordinator] unregisterHandlerForKey:_coordinatorKey];
    }
    [self clearCache];
}

- (NSUInteger)maxBytes {
    [_lock lock];
    NSUInteger v = _maxBytes;
    [_lock unlock];
    return v;
}

- (void)setMaxBytes:(NSUInteger)maxBytes {
    [_lock lock];
    _maxBytes = maxBytes;
    [self trimLockedToBytes:_maxBytes];
    [_lock unlock];
}

- (NSUInteger)currentBytes {
    [_lock lock];
    NSUInteger v = _currentBytes;
    [_lock unlock];
    return v;
}

- (NSUInteger)itemCount {
    [_lock lock];
    NSUInteger c = _map.count;
    [_lock unlock];
    return c;
}

/* Lock MUST be held when calling link/unlink helpers. */
- (void)unlinkNodeLocked:(K93ImageCacheNode *)node {
    K93ImageCacheNode *p = node.prev;
    K93ImageCacheNode *n = node.next;

    if (p) {
        p.next = n;
    } else {
        _head = n;
    }
    if (n) {
        n.prev = p;
    } else {
        _tail = p;
    }
    node.prev = nil;
    node.next = nil;
}

- (void)insertHeadLocked:(K93ImageCacheNode *)node {
    node.prev = nil;
    node.next = _head;
    if (_head) {
        _head.prev = node;
    } else {
        _tail = node;
    }
    _head = node;
}

- (void)trimLockedToBytes:(NSUInteger)targetBytes {
    while (_currentBytes > targetBytes) {
        K93ImageCacheNode *victim = _tail;
        if (!victim) {
            _currentBytes = 0;
            break;
        }
        [self unlinkNodeLocked:victim];
        [_map removeObjectForKey:victim.key];
        _currentBytes = (_currentBytes >= victim.costBytes) ? (_currentBytes - victim.costBytes) : 0;
    }
}

- (nullable UIImage *)imageForKey:(NSString *)key {
    if (key.length == 0) {
        return nil;
    }
    [_lock lock];
    K93ImageCacheNode *node = _map[key];
    UIImage *img = nil;
    if (node) {
        img = node.image;
        if (node != _head) {
            [self unlinkNodeLocked:node];
            [self insertHeadLocked:node];
        }
    }
    [_lock unlock];
    return img;
}

- (void)setImage:(UIImage *)image forKey:(NSString *)key {
    if (!image || key.length == 0) {
        return;
    }
    NSUInteger cost = [K93ImageDecoder estimatedMemoryBytesForImage:image];
    if (cost == 0) {
        cost = 4096u;
    }

    [_lock lock];
    K93ImageCacheNode *existing = _map[key];
    if (existing) {
        [self unlinkNodeLocked:existing];
        [_map removeObjectForKey:key];
        _currentBytes = (_currentBytes >= existing.costBytes) ? (_currentBytes - existing.costBytes) : 0;
    }

    if (cost <= _maxBytes) {
        [self trimLockedToBytes:(_maxBytes - cost)];
        K93ImageCacheNode *node = [[K93ImageCacheNode alloc] init];
        node.key = key;
        node.image = image;
        node.costBytes = cost;
        _map[key] = node;
        [self insertHeadLocked:node];
        _currentBytes += cost;
    }
    [_lock unlock];
}

- (void)removeImageForKey:(NSString *)key {
    if (key.length == 0) {
        return;
    }
    [_lock lock];
    K93ImageCacheNode *node = _map[key];
    if (node) {
        [self unlinkNodeLocked:node];
        [_map removeObjectForKey:key];
        _currentBytes = (_currentBytes >= node.costBytes) ? (_currentBytes - node.costBytes) : 0;
    }
    [_lock unlock];
}

- (void)trimToBytes:(NSUInteger)targetBytes {
    [_lock lock];
    [self trimLockedToBytes:targetBytes];
    [_lock unlock];
}

- (void)clearCache {
    [_lock lock];
    K93ImageCacheNode *cur = _head;
    while (cur) {
        K93ImageCacheNode *next = cur.next;
        cur.prev = nil;
        cur.next = nil;
        cur = next;
    }
    _head = nil;
    _tail = nil;
    [_map removeAllObjects];
    _currentBytes = 0;
    [_lock unlock];
}

@end
