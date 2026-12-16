/*
 * K93GLESFramebufferRenderer.h
 * K93ApplianceKit - Persistent RGBA8/BGRA8 OpenGL ES 2.0 framebuffer texture
 * renderer with glTexSubImage2D dirty-rect updates, nearest/bilinear filtering,
 * and orthographic pan/zoom/fit-aspect presentation.
 */

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import "gpu/K93GLESContext.h"

typedef NS_ENUM(NSInteger, K93GLESPixelFormat) {
    K93GLESPixelFormatRGBA8 = 0,
    K93GLESPixelFormatBGRA8 = 1
};

typedef NS_ENUM(NSInteger, K93GLESFilterMode) {
    K93GLESFilterModeNearest = 0,
    K93GLESFilterModeLinear  = 1
};

@interface K93GLESFramebufferRenderer : NSObject

@property (nonatomic, readonly, strong) K93GLESContext *glesContext;
@property (nonatomic, readonly) GLuint textureID;
@property (nonatomic, readonly) NSInteger framebufferWidth;
@property (nonatomic, readonly) NSInteger framebufferHeight;
@property (nonatomic, readonly) K93GLESPixelFormat pixelFormat;
@property (nonatomic, assign) K93GLESFilterMode filterMode;
@property (nonatomic, assign) CGPoint panOffset; /* In normalized viewport units */
@property (nonatomic, assign) CGFloat zoomScale; /* 1.0 = fit-aspect */
@property (nonatomic, assign) BOOL fitAspect;    /* YES = letterbox/pillarbox */

- (instancetype)initWithGLESContext:(K93GLESContext *)context;

/* Allocates (or reallocates) the single persistent GLES2 texture. */
- (BOOL)configureWithWidth:(NSInteger)width
                    height:(NSInteger)height
               pixelFormat:(K93GLESPixelFormat)pixelFormat;

/*
 * Updates only the specified dirty rectangle via glTexSubImage2D (zero full-frame
 * re-uploads!). pixels points to the top-left of the dirty rect; strideBytes is
 * the row stride in bytes (>= rect.size.width * 4).
 */
- (BOOL)updateDirtyRect:(CGRect)dirtyRect
                 pixels:(const void *)pixels
                 stride:(size_t)strideBytes;

/* Convenience full-frame upload (delegates to updateDirtyRect). */
- (BOOL)updateFullFramePixels:(const void *)pixels stride:(size_t)strideBytes;

/* Draws the texture into the currently bound framebuffer viewport. */
- (void)renderInViewportSize:(CGSize)viewportSize;

/* Resets pan/zoom to fit-aspect defaults. */
- (void)resetTransform;

/* Deletes GL texture and shader program cleanly. */
- (void)invalidateGLResources;

@end

/* Ready-to-use CAEAGLLayer UIView hosting K93GLESContext + K93GLESFramebufferRenderer. */
@interface K93GLESFramebufferView : UIView

@property (nonatomic, readonly, strong) K93GLESContext *glesContext;
@property (nonatomic, readonly, strong) K93GLESFramebufferRenderer *renderer;

- (BOOL)configureWithWidth:(NSInteger)width
                    height:(NSInteger)height
               pixelFormat:(K93GLESPixelFormat)pixelFormat;
- (BOOL)updateDirtyRect:(CGRect)dirtyRect
                 pixels:(const void *)pixels
                 stride:(size_t)strideBytes;
- (void)renderNow;
- (UIImage *)snapshotImage;

@end
