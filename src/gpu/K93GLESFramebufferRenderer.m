/*
 * K93GLESFramebufferRenderer.m
 * K93ApplianceKit - Persistent RGBA8/BGRA8 OpenGL ES 2.0 framebuffer texture
 * renderer with glTexSubImage2D dirty-rect updates, nearest/bilinear filtering,
 * and orthographic pan/zoom/fit-aspect presentation.
 */

#import "gpu/K93GLESFramebufferRenderer.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static NSString * const kK93FBVertexShader =
    @"attribute vec2 a_pos;\n"
     "attribute vec2 a_uv;\n"
     "uniform vec2 u_scale;\n"
     "uniform vec2 u_offset;\n"
     "varying vec2 v_uv;\n"
     "void main() {\n"
     "    gl_Position = vec4(a_pos * u_scale + u_offset, 0.0, 1.0);\n"
     "    v_uv = a_uv;\n"
     "}\n";

static NSString * const kK93FBFragmentShader =
    @"precision mediump float;\n"
     "uniform sampler2D u_tex;\n"
     "varying vec2 v_uv;\n"
     "void main() {\n"
     "    gl_FragColor = texture2D(u_tex, v_uv);\n"
     "}\n";

@interface K93GLESFramebufferRenderer ()
@property (nonatomic, strong, readwrite) K93GLESContext *glesContext;
@property (nonatomic, assign, readwrite) GLuint textureID;
@property (nonatomic, assign, readwrite) NSInteger framebufferWidth;
@property (nonatomic, assign, readwrite) NSInteger framebufferHeight;
@property (nonatomic, assign, readwrite) K93GLESPixelFormat pixelFormat;
@property (nonatomic, strong) K93GLESShaderProgram *shader;
@property (nonatomic, assign) GLint uScaleLoc;
@property (nonatomic, assign) GLint uOffsetLoc;
@property (nonatomic, assign) GLint uTexLoc;
@end

@implementation K93GLESFramebufferRenderer {
    uint8_t *_scratchBuf;
    size_t   _scratchCap;
}

- (instancetype)initWithGLESContext:(K93GLESContext *)context {
    self = [super init];
    if (!self) {
        return nil;
    }
    _glesContext = context;
    _filterMode = K93GLESFilterModeLinear;
    _zoomScale = 1.0;
    _panOffset = CGPointZero;
    _fitAspect = YES;
    _uScaleLoc = -1;
    _uOffsetLoc = -1;
    _uTexLoc = -1;
    return self;
}

- (BOOL)ensureShader {
    if (_shader && _shader.valid) {
        return YES;
    }
    if (!_glesContext || _glesContext.backgrounded || ![_glesContext makeCurrent]) {
        return NO;
    }
    _shader = [[K93GLESShaderProgram alloc] initWithVertexSource:kK93FBVertexShader
                                                  fragmentSource:kK93FBFragmentShader
                                               attributeBindings:@{ @(0): @"a_pos", @(1): @"a_uv" }];
    if (!_shader.valid) {
        return NO;
    }
    _uScaleLoc = [_shader uniformLocation:@"u_scale"];
    _uOffsetLoc = [_shader uniformLocation:@"u_offset"];
    _uTexLoc = [_shader uniformLocation:@"u_tex"];
    return YES;
}

- (GLenum)glExternalFormat {
    return (_pixelFormat == K93GLESPixelFormatBGRA8) ? GL_BGRA_EXT : GL_RGBA;
}

- (void)applyTextureFilter {
    if (_textureID == 0 || !_glesContext || _glesContext.backgrounded || ![_glesContext makeCurrent]) {
        return;
    }
    GLint mode = (_filterMode == K93GLESFilterModeNearest) ? GL_NEAREST : GL_LINEAR;
    glBindTexture(GL_TEXTURE_2D, _textureID);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mode);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mode);
}

- (void)setFilterMode:(K93GLESFilterMode)filterMode {
    _filterMode = filterMode;
    [self applyTextureFilter];
}

- (BOOL)configureWithWidth:(NSInteger)width
                    height:(NSInteger)height
               pixelFormat:(K93GLESPixelFormat)pixelFormat {
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048) {
        return NO;
    }
    if (!_glesContext || _glesContext.backgrounded ||
        ![_glesContext makeCurrent] || ![self ensureShader]) {
        return NO;
    }

    if (_textureID == 0) {
        glGenTextures(1, &_textureID);
        if (_textureID == 0) {
            return NO;
        }
    }

    /* Drain stale GL error queue before texture allocation */
    while (glGetError() != GL_NO_ERROR) {
    }

    GLint filter = (_filterMode == K93GLESFilterModeNearest) ? GL_NEAREST : GL_LINEAR;
    GLenum extFmt = (pixelFormat == K93GLESPixelFormatBGRA8) ? GL_BGRA_EXT : GL_RGBA;
    glBindTexture(GL_TEXTURE_2D, _textureID);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    /* Allocate single persistent texture backing store once */
    size_t zeroSize = (size_t)width * (size_t)height * 4u;
    void *zeros = calloc(1u, zeroSize);
    if (!zeros) {
        return NO;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D,
                 0,
                 GL_RGBA,
                 (GLsizei)width,
                 (GLsizei)height,
                 0,
                 extFmt,
                 GL_UNSIGNED_BYTE,
                 zeros);
    free(zeros);

    if (glGetError() != GL_NO_ERROR) {
        return NO;
    }

    _pixelFormat = pixelFormat;
    _framebufferWidth = width;
    _framebufferHeight = height;
    return YES;
}

- (BOOL)updateDirtyRect:(CGRect)dirtyRect
                 pixels:(const void *)pixels
                 stride:(size_t)strideBytes {
    if (!pixels || _textureID == 0 || _framebufferWidth <= 0 || _framebufferHeight <= 0) {
        return NO;
    }
    if (!_glesContext || _glesContext.backgrounded) {
        return NO;
    }
    if (!isfinite((double)dirtyRect.origin.x) || !isfinite((double)dirtyRect.origin.y) ||
        !isfinite((double)dirtyRect.size.width) || !isfinite((double)dirtyRect.size.height)) {
        return NO;
    }
    double fx = floor((double)dirtyRect.origin.x);
    double fy = floor((double)dirtyRect.origin.y);
    double fw = ceil((double)dirtyRect.size.width);
    double fh = ceil((double)dirtyRect.size.height);
    if (fx < 0.0 || fy < 0.0 || fw <= 0.0 || fh <= 0.0 ||
        fx > (double)_framebufferWidth || fy > (double)_framebufferHeight ||
        fw > (double)_framebufferWidth || fh > (double)_framebufferHeight) {
        return NO;
    }

    NSInteger rx = (NSInteger)fx;
    NSInteger ry = (NSInteger)fy;
    NSInteger rw = (NSInteger)fw;
    NSInteger rh = (NSInteger)fh;

    if (rx < 0 || ry < 0 || rw <= 0 || rh <= 0 ||
        rw > _framebufferWidth - rx || rh > _framebufferHeight - ry) {
        return NO;
    }

    size_t rowBytes = (size_t)rw * 4u;
    if (strideBytes == 0u) {
        strideBytes = rowBytes;
    }
    if (strideBytes < rowBytes) {
        return NO;
    }

    if (![_glesContext makeCurrent]) {
        return NO;
    }

    const void *uploadPtr = pixels;
    if (strideBytes > rowBytes) {
        /* OpenGL ES 2.0 lacks GL_UNPACK_ROW_LENGTH: tightly pack rows in scratch buffer */
        if ((size_t)rh > SIZE_MAX / rowBytes) {
            return NO;
        }
        size_t needed = rowBytes * (size_t)rh;
        if (needed > _scratchCap) {
            uint8_t *grown = (uint8_t *)realloc(_scratchBuf, needed);
            if (!grown) {
                return NO;
            }
            _scratchBuf = grown;
            _scratchCap = needed;
        }
        const uint8_t *src = (const uint8_t *)pixels;
        for (NSInteger y = 0; y < rh; ++y) {
            memcpy(_scratchBuf + (size_t)y * rowBytes,
                   src + (size_t)y * strideBytes,
                   rowBytes);
        }
        uploadPtr = _scratchBuf;
    }

    glBindTexture(GL_TEXTURE_2D, _textureID);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D,
                    0,
                    (GLint)rx,
                    (GLint)ry,
                    (GLsizei)rw,
                    (GLsizei)rh,
                    [self glExternalFormat],
                    GL_UNSIGNED_BYTE,
                    uploadPtr);
    return YES;
}

- (BOOL)updateFullFramePixels:(const void *)pixels stride:(size_t)strideBytes {
    return [self updateDirtyRect:CGRectMake(0.0,
                                            0.0,
                                            (CGFloat)_framebufferWidth,
                                            (CGFloat)_framebufferHeight)
                          pixels:pixels
                          stride:strideBytes];
}

- (void)renderInViewportSize:(CGSize)viewportSize {
    if (_textureID == 0 || _framebufferWidth <= 0 || _framebufferHeight <= 0 ||
        viewportSize.width < 1.0 || viewportSize.height < 1.0 ||
        _glesContext.backgrounded) {
        return;
    }
    if (![_glesContext makeCurrent] || ![self ensureShader]) {
        return;
    }

    float sx = 1.0f;
    float sy = 1.0f;
    if (_fitAspect) {
        float vpAspect = (float)(viewportSize.width / viewportSize.height);
        float fbAspect = (float)_framebufferWidth / (float)_framebufferHeight;
        if (fbAspect > vpAspect) {
            sy = vpAspect / fbAspect;
        } else {
            sx = fbAspect / vpAspect;
        }
    }

    float zoom = (float)(_zoomScale > 0.05 ? _zoomScale : 0.05);
    sx *= zoom;
    sy *= zoom;

    /* Flip V so row 0 of pixel buffer renders at top of screen */
    static const GLfloat quadVerts[16] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 0.0f
    };

    glClearColor(0.05f, 0.06f, 0.08f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);

    [_shader use];
    glUniform2f(_uScaleLoc, sx, sy);
    glUniform2f(_uOffsetLoc, (GLfloat)_panOffset.x, (GLfloat)_panOffset.y);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, _textureID);
    glUniform1i(_uTexLoc, 0);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), &quadVerts[0]);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), &quadVerts[2]);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
}

- (void)resetTransform {
    _panOffset = CGPointZero;
    _zoomScale = 1.0;
    _fitAspect = YES;
}

- (void)invalidateGLResources {
    if (_scratchBuf) {
        free(_scratchBuf);
        _scratchBuf = NULL;
        _scratchCap = 0u;
    }
    if (_glesContext && !_glesContext.backgrounded && [_glesContext makeCurrent]) {
        if (_textureID != 0) {
            glDeleteTextures(1, &_textureID);
            _textureID = 0;
        }
        [_shader invalidate];
    } else {
        _textureID = 0;
        [_shader abandonWithoutGL];
    }
    _shader = nil;
}

- (void)dealloc {
    [self invalidateGLResources];
}

@end

/* =========================================================================
 * K93GLESFramebufferView
 * ========================================================================= */

@interface K93GLESFramebufferView ()
@property (nonatomic, strong, readwrite) K93GLESContext *glesContext;
@property (nonatomic, strong, readwrite) K93GLESFramebufferRenderer *renderer;
@end

@implementation K93GLESFramebufferView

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
        _renderer = [[K93GLESFramebufferRenderer alloc] initWithGLESContext:_glesContext];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    if (_glesContext && !_glesContext.backgrounded) {
        [_glesContext resizeFromLayerIfNeeded];
        if (_renderer.textureID != 0) {
            [self renderNow];
        }
    }
}

- (BOOL)configureWithWidth:(NSInteger)width
                    height:(NSInteger)height
               pixelFormat:(K93GLESPixelFormat)pixelFormat {
    return [_renderer configureWithWidth:width height:height pixelFormat:pixelFormat];
}

- (BOOL)updateDirtyRect:(CGRect)dirtyRect
                 pixels:(const void *)pixels
                 stride:(size_t)strideBytes {
    return [_renderer updateDirtyRect:dirtyRect pixels:pixels stride:strideBytes];
}

- (void)renderNow {
    if (!_glesContext || !_renderer || _glesContext.backgrounded) {
        return;
    }
    if (![_glesContext bindDefaultFramebuffer]) {
        return;
    }
    [_renderer renderInViewportSize:CGSizeMake(_glesContext.drawableWidth,
                                               _glesContext.drawableHeight)];
    [_glesContext present];
}

- (UIImage *)snapshotImage {
    if (!_glesContext || !_renderer || _glesContext.backgrounded) {
        return nil;
    }
    if (![_glesContext bindDefaultFramebuffer]) {
        return nil;
    }
    [_renderer renderInViewportSize:CGSizeMake(_glesContext.drawableWidth,
                                               _glesContext.drawableHeight)];
    UIImage *img = [_glesContext snapshotCurrentFramebuffer];
    [_glesContext present];
    return img;
}

- (void)dealloc {
    [_renderer invalidateGLResources];
    [_glesContext invalidate];
}

@end
