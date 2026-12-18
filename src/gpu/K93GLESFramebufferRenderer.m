/*
 * K93GLESFramebufferRenderer.m
 * K93ApplianceKit v2.0.0 - Persistent RGBA8/BGRA8/RGB565 OpenGL ES 2.0
 * framebuffer texture renderer with zero-alloc glTexSubImage2D dirty-rect
 * updates, zero-memmove circular waterfall shader (uRowOffset), nearest/bilinear
 * filtering, orthographic pan/zoom/fit-aspect presentation, and pixel-exact
 * content rect mapping.
 */

#import "gpu/K93GLESFramebufferRenderer.h"
#include "gpu/K93GLESFramebufferMath.h"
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

/*
 * Uses highp when available (supported on PowerVR SGX543MP2) and gates circular
 * fract() wrapping strictly on `uRowOffset > 0.0` so desktop rendering at
 * uRowOffset == 0.0 is bit-exact and NPOT waterfalls (e.g. 128x96) never wrap
 * through GL_REPEAT (which is unsupported for NPOT textures in GLES 2.0).
 */
static NSString * const kK93FBFragmentShader =
    @"#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
     "precision highp float;\n"
     "#else\n"
     "precision mediump float;\n"
     "#endif\n"
     "uniform sampler2D u_tex;\n"
     "uniform float uRowOffset;\n"
     "varying vec2 v_uv;\n"
     "void main() {\n"
     "    vec2 uv = v_uv;\n"
     "    if (uRowOffset > 0.0) {\n"
     "        uv.y = fract(uv.y + uRowOffset);\n"
     "    }\n"
     "    gl_FragColor = texture2D(u_tex, uv);\n"
     "}\n";

@interface K93GLESFramebufferRenderer ()
@property (nonatomic, strong, readwrite) K93GLESContext *glesContext;
@property (nonatomic, assign, readwrite) GLuint textureID;
@property (nonatomic, assign, readwrite) NSInteger framebufferWidth;
@property (nonatomic, assign, readwrite) NSInteger framebufferHeight;
@property (nonatomic, assign, readwrite) K93GLESPixelFormat pixelFormat;
@property (nonatomic, assign, readwrite) BOOL hasPendingContent;
@property (nonatomic, strong) K93GLESShaderProgram *shader;
@property (nonatomic, assign) GLint uScaleLoc;
@property (nonatomic, assign) GLint uOffsetLoc;
@property (nonatomic, assign) GLint uTexLoc;
@property (nonatomic, assign) GLint uRowOffsetLoc;
@end

static BOOL k93_gles_is_backgrounded(K93GLESContext *ctx) {
    if (!ctx || ctx.backgrounded) {
        return YES;
    }
    if ([NSThread isMainThread]) {
        UIApplication *app = [UIApplication sharedApplication];
        if (app && app.applicationState == UIApplicationStateBackground) {
            return YES;
        }
    }
    return NO;
}

@implementation K93GLESFramebufferRenderer {
    NSRecursiveLock       *_glLock;
    uint8_t               *_scratchBuf;
    size_t                 _scratchCap;
    float                  _rowOffset;
    BOOL                   _waterfallScrollUp;
    K93WaterfallRingState  _waterfallState;
}

- (instancetype)initWithGLESContext:(K93GLESContext *)context {
    self = [super init];
    if (!self) {
        return nil;
    }
    _glLock = [[NSRecursiveLock alloc] init];
    _glesContext = context;
    _filterMode = K93GLESFilterModeLinear;
    _zoomScale = 1.0;
    _panOffset = CGPointZero;
    _fitAspect = YES;
    _rowOffset = 0.0f;
    _waterfallScrollUp = NO;
    memset(&_waterfallState, 0, sizeof(_waterfallState));
    _uScaleLoc = -1;
    _uOffsetLoc = -1;
    _uTexLoc = -1;
    _uRowOffsetLoc = -1;
    return self;
}

- (size_t)scratchBufferCapacity {
    [_glLock lock];
    size_t cap = _scratchCap;
    [_glLock unlock];
    return cap;
}

- (float)rowOffset {
    [_glLock lock];
    float v = _rowOffset;
    [_glLock unlock];
    return v;
}

- (void)setRowOffset:(float)rowOffset {
    float norm = k93_gles_normalize_row_offset(rowOffset);
    [_glLock lock];
    if (_rowOffset != norm) {
        _rowOffset = norm;
        _hasPendingContent = YES;
    }
    [_glLock unlock];
}

- (NSInteger)waterfallHeadRow {
    [_glLock lock];
    NSInteger row = (NSInteger)_waterfallState.head_row;
    [_glLock unlock];
    return row;
}

- (BOOL)waterfallScrollUp {
    [_glLock lock];
    BOOL v = _waterfallScrollUp;
    [_glLock unlock];
    return v;
}

- (void)setWaterfallScrollUp:(BOOL)waterfallScrollUp {
    [_glLock lock];
    _waterfallScrollUp = waterfallScrollUp;
    _waterfallState.direction = waterfallScrollUp ? K93_WATERFALL_SCROLL_UP : K93_WATERFALL_SCROLL_DOWN;
    [_glLock unlock];
}

- (BOOL)ensureShader {
    if (_shader && _shader.valid) {
        return YES;
    }
    if (k93_gles_is_backgrounded(_glesContext) || ![_glesContext makeCurrent]) {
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
    _uRowOffsetLoc = [_shader uniformLocation:@"uRowOffset"];
    return YES;
}

+ (GLenum)glInternalFormatForPixelFormat:(K93GLESPixelFormat)fmt {
    return (fmt == K93GLESPixelFormatRGB565) ? GL_RGB : GL_RGBA;
}

+ (GLenum)glExternalFormatForPixelFormat:(K93GLESPixelFormat)fmt {
    if (fmt == K93GLESPixelFormatRGB565) {
        return GL_RGB;
    }
    return (fmt == K93GLESPixelFormatBGRA8) ? GL_BGRA_EXT : GL_RGBA;
}

+ (GLenum)glPixelTypeForPixelFormat:(K93GLESPixelFormat)fmt {
    return (fmt == K93GLESPixelFormatRGB565) ? GL_UNSIGNED_SHORT_5_6_5 : GL_UNSIGNED_BYTE;
}

- (void)applyTextureFilter {
    [_glLock lock];
    if (_textureID == 0 || k93_gles_is_backgrounded(_glesContext) || ![_glesContext makeCurrent]) {
        [_glLock unlock];
        return;
    }
    GLint mode = (_filterMode == K93GLESFilterModeNearest) ? GL_NEAREST : GL_LINEAR;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, _textureID);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mode);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mode);
    glBindTexture(GL_TEXTURE_2D, 0);
    [_glLock unlock];
}

- (void)setFilterMode:(K93GLESFilterMode)filterMode {
    [_glLock lock];
    _filterMode = filterMode;
    [self applyTextureFilter];
    [_glLock unlock];
}

- (BOOL)configureWithWidth:(NSInteger)width
                    height:(NSInteger)height
               pixelFormat:(K93GLESPixelFormat)pixelFormat {
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048) {
        return NO;
    }
    size_t bpp = k93_gles_bytes_per_pixel((int)pixelFormat);
    int unpackAlign = k93_gles_unpack_alignment((int)pixelFormat);
    if (bpp == 0u || unpackAlign <= 0) {
        return NO;
    }

    [_glLock lock];
    if (k93_gles_is_backgrounded(_glesContext) ||
        ![_glesContext makeCurrent] || ![self ensureShader]) {
        [_glLock unlock];
        return NO;
    }

    BOOL generatedTex = NO;
    if (_textureID == 0) {
        glGenTextures(1, &_textureID);
        if (_textureID == 0) {
            [_glLock unlock];
            return NO;
        }
        generatedTex = YES;
    }

    /* Drain stale GL error queue before texture allocation */
    while (glGetError() != GL_NO_ERROR) {
    }

    GLint filter = (_filterMode == K93GLESFilterModeNearest) ? GL_NEAREST : GL_LINEAR;
    GLenum intFmt = [[self class] glInternalFormatForPixelFormat:pixelFormat];
    GLenum extFmt = [[self class] glExternalFormatForPixelFormat:pixelFormat];
    GLenum glType = [[self class] glPixelTypeForPixelFormat:pixelFormat];

    /*
     * Allocate persistent GPU texture storage with NULL, then zero-clear via
     * bounded <= 64 KB strips so reallocating 1440x900 RGBA8 never causes a
     * transient 5.18 MB CPU heap spike on 512 MB iPad 2 silicon.
     */
    size_t rowBytes = (size_t)width * bpp;
    size_t stripRows = 65536u / rowBytes;
    if (stripRows == 0u) {
        stripRows = 1u;
    }
    if (stripRows > (size_t)height) {
        stripRows = (size_t)height;
    }
    void *zeroStrip = calloc(1u, stripRows * rowBytes);
    if (!zeroStrip) {
        if (generatedTex && _textureID != 0) {
            glDeleteTextures(1, &_textureID);
            _textureID = 0;
        }
        [_glLock unlock];
        return NO;
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, _textureID);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glPixelStorei(GL_UNPACK_ALIGNMENT, (GLint)unpackAlign);
    glTexImage2D(GL_TEXTURE_2D,
                 0,
                 (GLint)intFmt,
                 (GLsizei)width,
                 (GLsizei)height,
                 0,
                 extFmt,
                 glType,
                 NULL);
    GLenum allocErr = glGetError();
    GLenum subErr = GL_NO_ERROR;
    if (allocErr == GL_NO_ERROR) {
        for (NSInteger y = 0; y < height; ) {
            NSInteger rem = height - y;
            NSInteger chunkH = ((size_t)rem > stripRows) ? (NSInteger)stripRows : rem;
            glTexSubImage2D(GL_TEXTURE_2D,
                            0,
                            0,
                            (GLint)y,
                            (GLsizei)width,
                            (GLsizei)chunkH,
                            extFmt,
                            glType,
                            zeroStrip);
            GLenum e = glGetError();
            if (e != GL_NO_ERROR && subErr == GL_NO_ERROR) {
                subErr = e;
            }
            y += chunkH;
        }
    }
    if (unpackAlign != 4) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    free(zeroStrip);

    while (glGetError() != GL_NO_ERROR) {
    }

    if (allocErr != GL_NO_ERROR || subErr != GL_NO_ERROR) {
        /* Always drop the corrupted/orphaned GPU texture and reset metadata so CPU/GPU never desync. */
        if (_textureID != 0) {
            glDeleteTextures(1, &_textureID);
            _textureID = 0;
        }
        _framebufferWidth = 0;
        _framebufferHeight = 0;
        _rowOffset = 0.0f;
        memset(&_waterfallState, 0, sizeof(_waterfallState));
        _hasPendingContent = NO;
        [_glLock unlock];
        return NO;
    }

    /* Reclaim oversized CPU staging buffer when shrinking resolution or moving RGBA8 -> RGB565 */
    size_t maxFrameBytes = rowBytes * (size_t)height;
    if (_scratchBuf != NULL && _scratchCap > maxFrameBytes) {
        free(_scratchBuf);
        _scratchBuf = NULL;
        _scratchCap = 0u;
    }

    _pixelFormat = pixelFormat;
    _framebufferWidth = width;
    _framebufferHeight = height;
    k93_gles_waterfall_init(&_waterfallState,
                            (int32_t)height,
                            _waterfallScrollUp ? K93_WATERFALL_SCROLL_UP : K93_WATERFALL_SCROLL_DOWN);
    _rowOffset = 0.0f;
    _hasPendingContent = YES;
    [_glLock unlock];
    return YES;
}

- (BOOL)updateDirtyRect:(CGRect)dirtyRect
                 pixels:(const void *)pixels
                 stride:(size_t)strideBytes {
    if (!pixels) {
        return NO;
    }
    [_glLock lock];
    if (_textureID == 0 || _framebufferWidth <= 0 || _framebufferHeight <= 0 ||
        k93_gles_is_backgrounded(_glesContext)) {
        [_glLock unlock];
        return NO;
    }

    int32_t rx = 0;
    int32_t ry = 0;
    int32_t rw = 0;
    int32_t rh = 0;
    size_t rowBytes = 0u;
    int unpackAlign = 0;
    if (k93_gles_validate_dirty_rect((int32_t)_framebufferWidth,
                                     (int32_t)_framebufferHeight,
                                     (int)_pixelFormat,
                                     (double)dirtyRect.origin.x,
                                     (double)dirtyRect.origin.y,
                                     (double)dirtyRect.size.width,
                                     (double)dirtyRect.size.height,
                                     strideBytes,
                                     &rx,
                                     &ry,
                                     &rw,
                                     &rh,
                                     &rowBytes,
                                     &unpackAlign) != 0) {
        [_glLock unlock];
        return NO;
    }

    const void *uploadPtr = NULL;
    if (k93_gles_pack_dirty_rows(pixels,
                                 rowBytes,
                                 (size_t)rh,
                                 strideBytes,
                                 &_scratchBuf,
                                 &_scratchCap,
                                 &uploadPtr) != 0) {
        [_glLock unlock];
        return NO;
    }

    if (![_glesContext makeCurrent]) {
        [_glLock unlock];
        return NO;
    }

    while (glGetError() != GL_NO_ERROR) {
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, _textureID);
    glPixelStorei(GL_UNPACK_ALIGNMENT, (GLint)unpackAlign);
    glTexSubImage2D(GL_TEXTURE_2D,
                    0,
                    (GLint)rx,
                    (GLint)ry,
                    (GLsizei)rw,
                    (GLsizei)rh,
                    [[self class] glExternalFormatForPixelFormat:_pixelFormat],
                    [[self class] glPixelTypeForPixelFormat:_pixelFormat],
                    uploadPtr);
    GLenum upErr = glGetError();
    if (unpackAlign != 4) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    if (upErr != GL_NO_ERROR) {
        [_glLock unlock];
        return NO;
    }
    _hasPendingContent = YES;
    [_glLock unlock];
    return YES;
}

- (BOOL)updateFullFramePixels:(const void *)pixels stride:(size_t)strideBytes {
    [_glLock lock];
    CGRect full = CGRectMake(0.0, 0.0, (CGFloat)_framebufferWidth, (CGFloat)_framebufferHeight);
    BOOL ok = [self updateDirtyRect:full pixels:pixels stride:strideBytes];
    [_glLock unlock];
    return ok;
}

- (BOOL)uploadWaterfallRow:(const void *)rowPixels {
    return [self uploadWaterfallRow:rowPixels stride:0u];
}

- (BOOL)uploadWaterfallRow:(const void *)rowPixels stride:(size_t)strideBytes {
    if (!rowPixels) {
        return NO;
    }
    [_glLock lock];
    if (_textureID == 0 || _framebufferWidth <= 0 || _framebufferHeight <= 0) {
        [_glLock unlock];
        return NO;
    }
    if (_waterfallState.height != (int32_t)_framebufferHeight) {
        k93_gles_waterfall_init(&_waterfallState,
                                (int32_t)_framebufferHeight,
                                _waterfallScrollUp ? K93_WATERFALL_SCROLL_UP : K93_WATERFALL_SCROLL_DOWN);
    }

    K93WaterfallRingState nextState = _waterfallState;
    float nextOffset = 0.0f;
    int32_t writeRow = k93_gles_waterfall_next_upload_row(&nextState, &nextOffset);
    if (writeRow < 0) {
        [_glLock unlock];
        return NO;
    }

    CGRect rowRect = CGRectMake(0.0f, (CGFloat)writeRow, (CGFloat)_framebufferWidth, 1.0f);
    if (![self updateDirtyRect:rowRect pixels:rowPixels stride:strideBytes]) {
        [_glLock unlock];
        return NO;
    }

    _waterfallState = nextState;
    _rowOffset = nextOffset;
    _hasPendingContent = YES;
    [_glLock unlock];
    return YES;
}

- (void)resetWaterfall {
    [_glLock lock];
    k93_gles_waterfall_reset(&_waterfallState);
    _rowOffset = 0.0f;
    _hasPendingContent = YES;
    [_glLock unlock];
}

- (void)trimScratchBuffer {
    [_glLock lock];
    if (_scratchBuf) {
        free(_scratchBuf);
        _scratchBuf = NULL;
        _scratchCap = 0u;
    }
    [_glLock unlock];
}

- (CGRect)renderedContentRectForBounds:(CGRect)bounds {
    [_glLock lock];
    K93GLESRectD inRect = {
        (double)bounds.origin.x,
        (double)bounds.origin.y,
        (double)bounds.size.width,
        (double)bounds.size.height
    };
    K93GLESRectD out = k93_gles_rendered_content_rect(inRect,
                                                      (int)_framebufferWidth,
                                                      (int)_framebufferHeight,
                                                      _fitAspect ? 1 : 0,
                                                      (double)_zoomScale,
                                                      (double)_panOffset.x,
                                                      (double)_panOffset.y);
    [_glLock unlock];
    return CGRectMake((CGFloat)out.x, (CGFloat)out.y, (CGFloat)out.width, (CGFloat)out.height);
}

- (void)renderInViewportSize:(CGSize)viewportSize {
    if (!isfinite((double)viewportSize.width) || !isfinite((double)viewportSize.height) ||
        viewportSize.width < 1.0 || viewportSize.height < 1.0) {
        return;
    }
    [_glLock lock];
    if (_textureID == 0 || _framebufferWidth <= 0 || _framebufferHeight <= 0 ||
        k93_gles_is_backgrounded(_glesContext)) {
        [_glLock unlock];
        return;
    }
    if (![_glesContext makeCurrent] || ![self ensureShader]) {
        [_glLock unlock];
        return;
    }

    double sxD = 1.0;
    double syD = 1.0;
    k93_gles_compute_viewport_scale((int)_framebufferWidth,
                                    (int)_framebufferHeight,
                                    (double)viewportSize.width,
                                    (double)viewportSize.height,
                                    _fitAspect ? 1 : 0,
                                    (double)_zoomScale,
                                    &sxD,
                                    &syD);
    GLfloat sx = (GLfloat)sxD;
    GLfloat sy = (GLfloat)syD;
    GLfloat panX = isfinite((double)_panOffset.x) ? (GLfloat)_panOffset.x : 0.0f;
    GLfloat panY = isfinite((double)_panOffset.y) ? (GLfloat)_panOffset.y : 0.0f;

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
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);

    [_shader use];
    if (_uScaleLoc >= 0) {
        glUniform2f(_uScaleLoc, sx, sy);
    }
    if (_uOffsetLoc >= 0) {
        glUniform2f(_uOffsetLoc, panX, panY);
    }
    if (_uRowOffsetLoc >= 0) {
        glUniform1f(_uRowOffsetLoc, _rowOffset);
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, _textureID);
    if (_uTexLoc >= 0) {
        glUniform1i(_uTexLoc, 0);
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), &quadVerts[0]);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), &quadVerts[2]);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glBindTexture(GL_TEXTURE_2D, 0);
    _hasPendingContent = NO;
    [_glLock unlock];
}

- (void)resetTransform {
    [_glLock lock];
    _panOffset = CGPointZero;
    _zoomScale = 1.0;
    _fitAspect = YES;
    [_glLock unlock];
}

- (void)invalidateGLResources {
    [_glLock lock];
    [self trimScratchBuffer];
    EAGLContext *prevCtx = [EAGLContext currentContext];
    if (!k93_gles_is_backgrounded(_glesContext) && [_glesContext makeCurrent]) {
        if (_textureID != 0) {
            glDeleteTextures(1, &_textureID);
            _textureID = 0;
        }
        [_shader invalidate];
        if (prevCtx != _glesContext.eaglContext) {
            [EAGLContext setCurrentContext:prevCtx];
        }
    } else {
        _textureID = 0;
        [_shader abandonWithoutGL];
    }
    _shader = nil;
    _uScaleLoc = -1;
    _uOffsetLoc = -1;
    _uTexLoc = -1;
    _uRowOffsetLoc = -1;
    _framebufferWidth = 0;
    _framebufferHeight = 0;
    _rowOffset = 0.0f;
    memset(&_waterfallState, 0, sizeof(_waterfallState));
    _hasPendingContent = NO;
    [_glLock unlock];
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

- (BOOL)uploadWaterfallRow:(const void *)rowPixels {
    return [_renderer uploadWaterfallRow:rowPixels];
}

- (CGRect)renderedContentRect {
    if (!_renderer) {
        return self.bounds;
    }
    return [_renderer renderedContentRectForBounds:self.bounds];
}

- (void)renderNow {
    if (!_glesContext || !_renderer || _renderer.textureID == 0 || k93_gles_is_backgrounded(_glesContext)) {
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
    if (!_glesContext || !_renderer || _renderer.textureID == 0 || k93_gles_is_backgrounded(_glesContext)) {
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
