/*
 * K93GLESNV12Renderer.m
 * K93ApplianceKit - Zero-copy CVOpenGLESTextureCache NV12 (Y GL_LUMINANCE +
 * UV GL_LUMINANCE_ALPHA) BT.601/BT.709 OpenGL ES 2.0 renderer for Apple A5
 * VideoToolbox CVPixelBufferRef frames, with memory-warning and background flush.
 */

#import "gpu/K93GLESNV12Renderer.h"
#import "runtime/K93MemoryCoordinator.h"
#import <CoreVideo/CVOpenGLESTextureCache.h>
#include <stdint.h>

static NSString * const kK93NV12VertexShader =
    @"attribute vec2 a_pos;\n"
     "attribute vec2 a_uv;\n"
     "uniform vec2 u_scale;\n"
     "varying vec2 v_uv;\n"
     "void main() {\n"
     "    gl_Position = vec4(a_pos * u_scale, 0.0, 1.0);\n"
     "    v_uv = a_uv;\n"
     "}\n";

static NSString * const kK93NV12FragmentShader =
    @"precision mediump float;\n"
     "uniform sampler2D u_texY;\n"
     "uniform sampler2D u_texUV;\n"
     "uniform mat3 u_colorMatrix;\n"
     "uniform vec3 u_yOffset;\n"
     "varying vec2 v_uv;\n"
     "void main() {\n"
     "    vec3 yuv;\n"
     "    yuv.x = texture2D(u_texY, v_uv).r;\n"
     "    yuv.yz = texture2D(u_texUV, v_uv).ra;\n"
     "    vec3 rgb = u_colorMatrix * (yuv - u_yOffset);\n"
     "    gl_FragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);\n"
     "}\n";

/* Column-major 3x3 matrices for GLSL mat3 */
static const GLfloat kK93MatrixBT601Video[9] = {
    1.164f,  1.164f, 1.164f,
    0.000f, -0.392f, 2.017f,
    1.596f, -0.813f, 0.000f
};

static const GLfloat kK93MatrixBT601Full[9] = {
    1.000f,  1.000f, 1.000f,
    0.000f, -0.343f, 1.765f,
    1.400f, -0.711f, 0.000f
};

static const GLfloat kK93MatrixBT709Video[9] = {
    1.164f,  1.164f, 1.164f,
    0.000f, -0.213f, 2.112f,
    1.793f, -0.533f, 0.000f
};

static const GLfloat kK93MatrixBT709Full[9] = {
    1.000f,  1.000f, 1.000f,
    0.000f, -0.187f, 1.856f,
    1.575f, -0.468f, 0.000f
};

@interface K93GLESNV12Renderer ()
@property (nonatomic, strong, readwrite) K93GLESContext *glesContext;
@property (nonatomic, assign, readwrite) uint64_t renderedFrameCount;
@property (nonatomic, strong) K93GLESShaderProgram *shader;
@property (nonatomic, assign) GLint uScaleLoc;
@property (nonatomic, assign) GLint uTexYLoc;
@property (nonatomic, assign) GLint uTexUVLoc;
@property (nonatomic, assign) GLint uMatrixLoc;
@property (nonatomic, assign) GLint uOffsetLoc;
@property (nonatomic, copy) NSString *memoryHandlerKey;
@end

@implementation K93GLESNV12Renderer {
    CVOpenGLESTextureCacheRef _textureCache;
}

- (instancetype)initWithGLESContext:(K93GLESContext *)context {
    self = [super init];
    if (!self) {
        return nil;
    }
    _glesContext = context;
    _colorMatrix = K93ColorMatrixBT709;
    _fitAspect = YES;
    _uScaleLoc = -1;
    _uTexYLoc = -1;
    _uTexUVLoc = -1;
    _uMatrixLoc = -1;
    _uOffsetLoc = -1;

    _memoryHandlerKey = [NSString stringWithFormat:@"K93GLESNV12Renderer_%p", (void *)self];
    __weak typeof(self) weakSelf = self;
    [[K93MemoryCoordinator sharedCoordinator] registerHandler:^(K93MemoryTier tier) {
        (void)tier;
        [weakSelf flushCache];
    } forMinTier:K93MemoryTier1 key:_memoryHandlerKey];

    /* Flush texture cache BEFORE K93GLESContext runs glFinish() on background transition. */
    if (_glesContext) {
        void (^prevBg)(K93GLESContext *) = [_glesContext.willEnterBackgroundCallback copy];
        _glesContext.willEnterBackgroundCallback = ^(K93GLESContext *ctx) {
            if (prevBg) prevBg(ctx);
            [weakSelf flushCacheBeforeFinish];
        };
    }
    return self;
}

- (void)flushCacheBeforeFinish {
    if (_textureCache != NULL && _glesContext && [_glesContext makeCurrent]) {
        CVOpenGLESTextureCacheFlush(_textureCache, 0);
    }
}

- (BOOL)ensureGLObjects {
    if (!_glesContext || _glesContext.backgrounded || ![_glesContext makeCurrent]) {
        return NO;
    }

    if (!_shader || !_shader.valid) {
        _shader = [[K93GLESShaderProgram alloc] initWithVertexSource:kK93NV12VertexShader
                                                      fragmentSource:kK93NV12FragmentShader
                                                   attributeBindings:@{ @(0): @"a_pos", @(1): @"a_uv" }];
        if (!_shader.valid) {
            return NO;
        }
        _uScaleLoc = [_shader uniformLocation:@"u_scale"];
        _uTexYLoc = [_shader uniformLocation:@"u_texY"];
        _uTexUVLoc = [_shader uniformLocation:@"u_texUV"];
        _uMatrixLoc = [_shader uniformLocation:@"u_colorMatrix"];
        _uOffsetLoc = [_shader uniformLocation:@"u_yOffset"];
    }

    if (_textureCache == NULL) {
        CVReturn rc = CVOpenGLESTextureCacheCreate(kCFAllocatorDefault,
                                                   NULL,
                                                   _glesContext.eaglContext,
                                                   NULL,
                                                   &_textureCache);
        if (rc != kCVReturnSuccess || _textureCache == NULL) {
            return NO;
        }
    }

    return YES;
}

- (BOOL)renderPixelBuffer:(CVPixelBufferRef)pixelBuffer
             viewportSize:(CGSize)viewportSize {
    if (!pixelBuffer || viewportSize.width < 1.0 || viewportSize.height < 1.0) {
        return NO;
    }
    if (![self ensureGLObjects]) {
        return NO;
    }

    OSType fmt = CVPixelBufferGetPixelFormatType(pixelBuffer);
    if (fmt != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
        fmt != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) {
        return NO;
    }
    size_t planeCount = CVPixelBufferGetPlaneCount(pixelBuffer);
    if (planeCount != 2u) {
        return NO;
    }

    GLsizei yW = (GLsizei)CVPixelBufferGetWidthOfPlane(pixelBuffer, 0);
    GLsizei yH = (GLsizei)CVPixelBufferGetHeightOfPlane(pixelBuffer, 0);
    GLsizei uvW = (GLsizei)CVPixelBufferGetWidthOfPlane(pixelBuffer, 1);
    GLsizei uvH = (GLsizei)CVPixelBufferGetHeightOfPlane(pixelBuffer, 1);
    if (yW <= 0 || yH <= 0 || uvW <= 0 || uvH <= 0) {
        return NO;
    }
    GLsizei frameW = yW;
    GLsizei frameH = yH;

    CVOpenGLESTextureRef lumaTex = NULL;
    CVOpenGLESTextureRef chromaTex = NULL;

    /* Plane 0: Y (GL_LUMINANCE, full resolution) */
    CVReturn rcY = CVOpenGLESTextureCacheCreateTextureFromImage(kCFAllocatorDefault,
                                                                _textureCache,
                                                                pixelBuffer,
                                                                NULL,
                                                                GL_TEXTURE_2D,
                                                                GL_LUMINANCE,
                                                                yW,
                                                                yH,
                                                                GL_LUMINANCE,
                                                                GL_UNSIGNED_BYTE,
                                                                0,
                                                                &lumaTex);
    if (rcY != kCVReturnSuccess || lumaTex == NULL) {
        return NO;
    }

    /* Plane 1: UV interleaved (GL_LUMINANCE_ALPHA, plane 1 native dimensions) */
    CVReturn rcUV = CVOpenGLESTextureCacheCreateTextureFromImage(kCFAllocatorDefault,
                                                                 _textureCache,
                                                                 pixelBuffer,
                                                                 NULL,
                                                                 GL_TEXTURE_2D,
                                                                 GL_LUMINANCE_ALPHA,
                                                                 uvW,
                                                                 uvH,
                                                                 GL_LUMINANCE_ALPHA,
                                                                 GL_UNSIGNED_BYTE,
                                                                 1,
                                                                 &chromaTex);
    if (rcUV != kCVReturnSuccess || chromaTex == NULL) {
        CFRelease(lumaTex);
        return NO;
    }

    BOOL fullRange = (fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange);

    const GLfloat *mat = NULL;
    if (_colorMatrix == K93ColorMatrixBT601) {
        mat = fullRange ? kK93MatrixBT601Full : kK93MatrixBT601Video;
    } else {
        mat = fullRange ? kK93MatrixBT709Full : kK93MatrixBT709Video;
    }
    GLfloat yBias = fullRange ? 0.0f : (16.0f / 255.0f);

    float sx = 1.0f;
    float sy = 1.0f;
    if (_fitAspect) {
        float vpAspect = (float)(viewportSize.width / viewportSize.height);
        float vidAspect = (float)frameW / (float)frameH;
        if (vidAspect > vpAspect) {
            sy = vpAspect / vidAspect;
        } else {
            sx = vidAspect / vpAspect;
        }
    }

    static const GLfloat quadVerts[16] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 0.0f
    };

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);

    [_shader use];
    glUniform2f(_uScaleLoc, sx, sy);
    glUniformMatrix3fv(_uMatrixLoc, 1, GL_FALSE, mat);
    glUniform3f(_uOffsetLoc, yBias, 0.5f, 0.5f);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(CVOpenGLESTextureGetTarget(lumaTex), CVOpenGLESTextureGetName(lumaTex));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUniform1i(_uTexYLoc, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(CVOpenGLESTextureGetTarget(chromaTex), CVOpenGLESTextureGetName(chromaTex));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUniform1i(_uTexUVLoc, 1);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), &quadVerts[0]);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), &quadVerts[2]);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);

    /* Unbind zero-copy textures before CFRelease + Flush so IOSurface is not pinned */
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);

    /* Mandatory immediate CFRelease of zero-copy CVOpenGLESTextureRefs */
    CFRelease(lumaTex);
    CFRelease(chromaTex);
    CVOpenGLESTextureCacheFlush(_textureCache, 0);

    _renderedFrameCount++;
    return YES;
}

- (void)flushCache {
    if (_textureCache != NULL && _glesContext && !_glesContext.backgrounded && [_glesContext makeCurrent]) {
        CVOpenGLESTextureCacheFlush(_textureCache, 0);
    }
}

- (void)invalidateGLResources {
    if (_memoryHandlerKey) {
        [[K93MemoryCoordinator sharedCoordinator] unregisterHandlerForKey:_memoryHandlerKey];
        _memoryHandlerKey = nil;
    }
    BOOL canRunGL = (_glesContext != nil && !_glesContext.backgrounded && [_glesContext makeCurrent]);
    if (_textureCache != NULL) {
        if (canRunGL) {
            CVOpenGLESTextureCacheFlush(_textureCache, 0);
        }
        CFRelease(_textureCache);
        _textureCache = NULL;
    }
    if (canRunGL) {
        [_shader invalidate];
    } else {
        [_shader abandonWithoutGL];
    }
    _shader = nil;
}

- (void)dealloc {
    [self invalidateGLResources];
}

@end

/* =========================================================================
 * K93GLESNV12View
 * ========================================================================= */

@interface K93GLESNV12View ()
@property (nonatomic, strong, readwrite) K93GLESContext *glesContext;
@property (nonatomic, strong, readwrite) K93GLESNV12Renderer *renderer;
@end

@implementation K93GLESNV12View {
    CVPixelBufferRef _lastPixelBuffer;
}

+ (Class)layerClass {
    return [CAEAGLLayer class];
}

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (!self) {
        return nil;
    }
    self.opaque = YES;
    self.contentScaleFactor = 1.0;
    _glesContext = [[K93GLESContext alloc] initWithLayer:(CAEAGLLayer *)self.layer];
    if (_glesContext) {
        _renderer = [[K93GLESNV12Renderer alloc] initWithGLESContext:_glesContext];
    }
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(releaseRetainedFrame)
                                                 name:UIApplicationDidEnterBackgroundNotification
                                               object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(releaseRetainedFrame)
                                                 name:UIApplicationDidReceiveMemoryWarningNotification
                                               object:nil];
    return self;
}

- (void)releaseRetainedFrame {
    if (_lastPixelBuffer) {
        CVPixelBufferRelease(_lastPixelBuffer);
        _lastPixelBuffer = NULL;
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    if (_glesContext && !_glesContext.backgrounded) {
        [_glesContext resizeFromLayerIfNeeded];
    }
}

- (BOOL)displayPixelBuffer:(CVPixelBufferRef)pixelBuffer {
    if (!pixelBuffer || !_glesContext || !_renderer || _glesContext.backgrounded) {
        return NO;
    }
    if (![_glesContext bindDefaultFramebuffer]) {
        return NO;
    }
    BOOL ok = [_renderer renderPixelBuffer:pixelBuffer
                              viewportSize:CGSizeMake(_glesContext.drawableWidth,
                                                      _glesContext.drawableHeight)];
    if (ok) {
        if (_lastPixelBuffer != pixelBuffer) {
            if (_lastPixelBuffer) CVPixelBufferRelease(_lastPixelBuffer);
            _lastPixelBuffer = CVPixelBufferRetain(pixelBuffer);
        }
        [_glesContext present];
    }
    return ok;
}

- (void)flushCache {
    [self releaseRetainedFrame];
    [_renderer flushCache];
}

- (UIImage *)snapshotImage {
    if (!_glesContext || !_renderer || _glesContext.backgrounded) {
        return nil;
    }
    if (_lastPixelBuffer) {
        if (![_glesContext bindDefaultFramebuffer]) {
            return nil;
        }
        if (![_renderer renderPixelBuffer:_lastPixelBuffer
                              viewportSize:CGSizeMake(_glesContext.drawableWidth,
                                                      _glesContext.drawableHeight)]) {
            return nil;
        }
        UIImage *img = [_glesContext snapshotCurrentFramebuffer];
        [_glesContext present];
        return img;
    }
    return [_glesContext snapshotCurrentFramebuffer];
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self releaseRetainedFrame];
    [_renderer invalidateGLResources];
    [_glesContext invalidate];
}

@end
