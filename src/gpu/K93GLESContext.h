/*
 * K93GLESContext.h
 * K93ApplianceKit - PowerVR SGX543MP2 safe OpenGL ES 2.0 context, CAEAGLLayer
 * FBO/renderbuffer manager, CADisplayLink loop with mandatory background pause
 * and glFinish(), and GLSL ES 1.00 shader program compiler/linker.
 */

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>
#import <OpenGLES/EAGL.h>
#import <OpenGLES/ES2/gl.h>
#import <OpenGLES/ES2/glext.h>

@class K93GLESContext;

@interface K93GLESShaderProgram : NSObject

@property (nonatomic, readonly) GLuint program;
@property (nonatomic, readonly, getter=isValid) BOOL valid;
@property (nonatomic, readonly, copy) NSString *lastError;

/*
 * Compiles vertex and fragment GLSL ES 1.00 sources and links program.
 * Optional attributeBindings maps @(attributeIndex) -> @"attributeName"
 * bound via glBindAttribLocation prior to linking.
 */
- (instancetype)initWithVertexSource:(NSString *)vertexSource
                      fragmentSource:(NSString *)fragmentSource
                   attributeBindings:(NSDictionary *)attributeBindings;

- (GLint)uniformLocation:(NSString *)name;
- (GLint)attribLocation:(NSString *)name;
- (void)use;
- (void)invalidate;
/* Clears handle without issuing GL calls (safe during background teardown). */
- (void)abandonWithoutGL;

@end

@interface K93GLESContext : NSObject

@property (nonatomic, readonly) EAGLContext *eaglContext;
@property (nonatomic, readonly, weak) CAEAGLLayer *layer;
@property (nonatomic, readonly) GLuint framebuffer;
@property (nonatomic, readonly) GLuint colorRenderbuffer;
@property (nonatomic, readonly) GLint drawableWidth;
@property (nonatomic, readonly) GLint drawableHeight;
@property (nonatomic, readonly, getter=isPaused) BOOL paused;
@property (nonatomic, readonly, getter=isBackgrounded) BOOL backgrounded;

/* Preferred frame rate: 30 or 60 (clamped to [1, 60], default 60). */
@property (nonatomic, assign) NSInteger preferredFPS;

/* Invoked on CADisplayLink ticks when active and foregrounded. */
@property (nonatomic, copy) void (^renderCallback)(K93GLESContext *ctx, CFTimeInterval timestamp);

/* Optional hook invoked right before background glFinish() pause. */
@property (nonatomic, copy) void (^willEnterBackgroundCallback)(K93GLESContext *ctx);

/*
 * Configures layer (opaque=YES, contentsScale=1.0, RGBA8 drawableProperties)
 * and creates an OpenGL ES 2.0 EAGLContext with automatic lifecycle guards.
 */
- (instancetype)initWithLayer:(CAEAGLLayer *)layer;

/* Creates a standalone offscreen-capable ES 2.0 context (layer may be nil). */
- (instancetype)initStandalone;

/* Makes this EAGLContext current on the calling thread. */
- (BOOL)makeCurrent;

/* Rebuilds FBO/color renderbuffer storage when the layer bounds change. */
- (BOOL)resizeFromLayerIfNeeded;

/* Binds the default framebuffer and sets glViewport(0, 0, w, h). */
- (BOOL)bindDefaultFramebuffer;

/* Presents the color renderbuffer to CoreAnimation (safe no-op if backgrounded). */
- (BOOL)present;

/* Starts/stops the CADisplayLink loop. */
- (void)startDisplayLink;
- (void)stopDisplayLink;

/* Explicit pause/resume (calls glFinish() on pause so iOS 8 never faults GPU). */
- (void)pause;
- (void)resume;

/*
 * Captures the currently bound default framebuffer via glReadPixels and flips
 * vertically into a 1x UIImage. Call BEFORE -present for guaranteed contents.
 */
- (UIImage *)snapshotCurrentFramebuffer;

/* Releases FBO/renderbuffer, stops CADisplayLink, and removes observers. */
- (void)invalidate;

@end
