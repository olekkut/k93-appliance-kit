#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

/*
 * K93ImageDecoder: iOS 8.4.1-safe 1x image downsampler backed strictly by
 * CGImageSourceCreateThumbnailAtIndex with immediate decoded bitmap caching off.
 */
@interface K93ImageDecoder : NSObject

/*
 * Downsample encoded image data (JPEG/PNG/GIF/TIFF/BMP) directly to <= maxPixelDimension
 * pixels on the longest edge (0 = full native pixel size, capped safely).
 * If `opaque` is YES, pre-decodes into an opaque BGRX bitmap (zero alpha blend on PowerVR).
 */
+ (nullable UIImage *)decodeImageFromData:(NSData *)data
                        maxPixelDimension:(NSUInteger)maxPixelDimension
                                   opaque:(BOOL)opaque;

+ (nullable UIImage *)decodeImageAtFilePath:(NSString *)filePath
                          maxPixelDimension:(NSUInteger)maxPixelDimension
                                     opaque:(BOOL)opaque;

/* Inspect pixel dimensions from image headers without decoding bitmap pixels. */
+ (CGSize)imagePixelSizeFromData:(NSData *)data;
+ (CGSize)imagePixelSizeAtFilePath:(NSString *)filePath;

/* Estimate decoded backing store size in bytes (bytesPerRow * height). */
+ (NSUInteger)estimatedMemoryBytesForImage:(nullable UIImage *)image;

@end

/*
 * K93ImageCache: Thread-safe, byte-budgeted LRU UIImage cache automatically wired
 * into K93MemoryCoordinator (trims to 25% on Tier 1, clears completely on Tier 2/3).
 */
@interface K93ImageCache : NSObject

@property (nonatomic, assign) NSUInteger maxBytes;
@property (nonatomic, assign, readonly) NSUInteger currentBytes;
@property (nonatomic, assign, readonly) NSUInteger itemCount;

/* Shared 4 MB byte-budgeted image cache. */
+ (instancetype)sharedCache;

/* Create a custom-budget cache registered with K93MemoryCoordinator under `coordinatorKey`. */
- (instancetype)initWithMaxBytes:(NSUInteger)maxBytes
                  coordinatorKey:(nullable NSString *)coordinatorKey;

- (nullable UIImage *)imageForKey:(NSString *)key;
- (void)setImage:(UIImage *)image forKey:(NSString *)key;
- (void)removeImageForKey:(NSString *)key;

/* Evict least-recently-used entries until currentBytes <= targetBytes. */
- (void)trimToBytes:(NSUInteger)targetBytes;
- (void)clearCache;

@end

NS_ASSUME_NONNULL_END
