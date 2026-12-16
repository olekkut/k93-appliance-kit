/*
 * K93GLESNV12Renderer.h
 * K93ApplianceKit - Zero-copy CVOpenGLESTextureCache NV12 (Y GL_LUMINANCE +
 * UV GL_LUMINANCE_ALPHA) BT.601/BT.709 OpenGL ES 2.0 renderer for Apple A5
 * VideoToolbox CVPixelBufferRef frames, with memory-warning and background flush.
 */

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <CoreVideo/CoreVideo.h>
#import "gpu/K93GLESContext.h"

typedef NS_ENUM(NSInteger, K93ColorMatrix) {
    K93ColorMatrixBT601 = 0,
    K93ColorMatrixBT709 = 1
};

@interface K93GLESNV12Renderer : NSObject

@property (nonatomic, readonly, strong) K93GLESContext *glesContext;
@property (nonatomic, assign) K93ColorMatrix colorMatrix;
@property (nonatomic, assign) BOOL fitAspect;
@property (nonatomic, readonly) uint64_t renderedFrameCount;

- (instancetype)initWithGLESContext:(K93GLESContext *)context;

/*
 * Renders an NV12 (kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange or FullRange)
 * CVPixelBufferRef into the currently bound framebuffer using zero-copy
 * CVOpenGLESTextureCacheCreateTextureFromImage.
 */
- (BOOL)renderPixelBuffer:(CVPixelBufferRef)pixelBuffer
             viewportSize:(CGSize)viewportSize;

/* Flushes CVOpenGLESTextureCache (called automatically on memory warning & background). */
- (void)flushCache;

/* Releases shader, texture cache, and memory-coordinator registration. */
- (void)invalidateGLResources;

@end

/* Ready-to-use CAEAGLLayer UIView hosting K93GLESContext + K93GLESNV12Renderer. */
@interface K93GLESNV12View : UIView

@property (nonatomic, readonly, strong) K93GLESContext *glesContext;
@property (nonatomic, readonly, strong) K93GLESNV12Renderer *renderer;

- (BOOL)displayPixelBuffer:(CVPixelBufferRef)pixelBuffer;
- (void)flushCache;
- (UIImage *)snapshotImage;

@end
