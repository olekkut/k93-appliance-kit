/*
 * K93GLESContext.m
 * K93ApplianceKit - PowerVR SGX543MP2 safe OpenGL ES 2.0 context, CAEAGLLayer
 * FBO/renderbuffer manager, CADisplayLink loop with mandatory background pause
 * and glFinish(), and GLSL ES 1.00 shader compiler/linker.
 */

#import "gpu/K93GLESContext.h"
#import <CoreGraphics/CoreGraphics.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * K93GLESShaderProgram
 * ========================================================================= */

@interface K93GLESShaderProgram ()
@property (nonatomic, assign, readwrite) GLuint program;
@property (nonatomic, copy, readwrite) NSString *lastError;
@property (nonatomic, weak) EAGLContext *ownerContext;
@end

@implementation K93GLESShaderProgram

+ (GLuint)compileShaderOfType:(GLenum)type
                       source:(NSString *)source
                        error:(NSString **)outError {
    if (!source || source.length == 0) {
        if (outError) {
            *outError = @"Shader source is empty";
        }
        return 0;
    }

    GLuint shader = glCreateShader(type);
    if (shader == 0) {
        if (outError) {
            *outError = @"glCreateShader returned 0 (no active ES2 context?)";
        }
        return 0;
    }

    const GLchar *src = (const GLchar *)[source UTF8String];
    glShaderSource(shader, 1, &src, NULL);
    glCompileShader(shader);

    GLint status = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (status == GL_FALSE) {
        GLint logLen = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLen);
        NSString *logStr = @"Unknown shader compile error";
        if (logLen > 1 && logLen < 65536) {
            char *buf = (char *)malloc((size_t)logLen);
            if (buf) {
                GLsizei written = 0;
                glGetShaderInfoLog(shader, (GLsizei)logLen, &written, buf);
                buf[logLen - 1] = '\0';
                NSString *decoded = [NSString stringWithUTF8String:buf];
                if (decoded) {
                    logStr = decoded;
                }
                free(buf);
            }
        }
        glDeleteShader(shader);
        if (outError) {
            *outError = [NSString stringWithFormat:@"%@ shader compile failed: %@",
                         (type == GL_VERTEX_SHADER) ? @"Vertex" : @"Fragment",
                         logStr];
        }
        return 0;
    }

    return shader;
}

- (instancetype)initWithVertexSource:(NSString *)vertexSource
                      fragmentSource:(NSString *)fragmentSource
                   attributeBindings:(NSDictionary *)attributeBindings {
    self = [super init];
    if (!self) {
        return nil;
    }

    NSString *err = nil;
    GLuint vs = [[self class] compileShaderOfType:GL_VERTEX_SHADER
                                           source:vertexSource
                                            error:&err];
    if (vs == 0) {
        _lastError = [err copy];
        return self;
    }

    GLuint fs = [[self class] compileShaderOfType:GL_FRAGMENT_SHADER
                                           source:fragmentSource
                                            error:&err];
    if (fs == 0) {
        glDeleteShader(vs);
        _lastError = [err copy];
        return self;
    }

    GLuint prog = glCreateProgram();
    if (prog == 0) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        _lastError = @"glCreateProgram returned 0";
        return self;
    }

    glAttachShader(prog, vs);
    glAttachShader(prog, fs);

    if (attributeBindings) {
        for (NSNumber *indexNum in attributeBindings) {
            NSString *attrName = attributeBindings[indexNum];
            if ([indexNum isKindOfClass:[NSNumber class]] &&
                [attrName isKindOfClass:[NSString class]] &&
                attrName.length > 0) {
                glBindAttribLocation(prog, (GLuint)[indexNum unsignedIntValue], [attrName UTF8String]);
            }
        }
    }

    glLinkProgram(prog);

    /* Shaders can be detached and deleted immediately after linking */
    glDetachShader(prog, vs);
    glDetachShader(prog, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linkStatus = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linkStatus);
    if (linkStatus == GL_FALSE) {
        GLint logLen = 0;
        glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &logLen);
        NSString *logStr = @"Unknown program link error";
        if (logLen > 1 && logLen < 65536) {
            char *buf = (char *)malloc((size_t)logLen);
            if (buf) {
                GLsizei written = 0;
                glGetProgramInfoLog(prog, (GLsizei)logLen, &written, buf);
                buf[logLen - 1] = '\0';
                NSString *decoded = [NSString stringWithUTF8String:buf];
                if (decoded) {
                    logStr = decoded;
                }
                free(buf);
            }
        }
        glDeleteProgram(prog);
        _lastError = [NSString stringWithFormat:@"Shader program link failed: %@", logStr];
        return self;
    }

    _program = prog;
    _ownerContext = [EAGLContext currentContext];
    return self;
}

- (BOOL)isValid {
    return _program != 0;
}

- (GLint)uniformLocation:(NSString *)name {
    if (_program == 0 || !name || name.length == 0) {
        return -1;
    }
    return glGetUniformLocation(_program, [name UTF8String]);
}

- (GLint)attribLocation:(NSString *)name {
    if (_program == 0 || !name || name.length == 0) {
        return -1;
    }
    return glGetAttribLocation(_program, [name UTF8String]);
}

- (void)use {
    if (_program != 0) {
        glUseProgram(_program);
    }
}

- (void)abandonWithoutGL {
    _program = 0;
    _ownerContext = nil;
}

- (void)invalidate {
    if (_program != 0) {
        GLuint prog = _program;
        EAGLContext *owner = _ownerContext;
        _program = 0;
        _ownerContext = nil;
        UIApplicationState appState = [UIApplication sharedApplication].applicationState;
        if (owner != nil && appState != UIApplicationStateBackground) {
            EAGLContext *prev = [EAGLContext currentContext];
            if (prev == owner || [EAGLContext setCurrentContext:owner]) {
                glDeleteProgram(prog);
                if (prev != owner) {
                    [EAGLContext setCurrentContext:prev];
                }
            }
        }
    }
}

- (void)dealloc {
    [self invalidate];
}

@end

/* =========================================================================
 * Weak DisplayLink Proxy (prevents CADisplayLink -> K93GLESContext cycle)
 * ========================================================================= */

@interface K93GLESDisplayLinkProxy : NSObject
@property (nonatomic, weak) id target;
@property (nonatomic, assign) SEL selector;
- (void)onTick:(CADisplayLink *)link;
@end

@implementation K93GLESDisplayLinkProxy
- (void)onTick:(CADisplayLink *)link {
    id strongTarget = self.target;
    if (strongTarget && [strongTarget respondsToSelector:self.selector]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Warc-performSelector-leaks"
        [strongTarget performSelector:self.selector withObject:link];
#pragma clang diagnostic pop
    } else {
        [link invalidate];
    }
}
@end

/* =========================================================================
 * K93GLESContext
 * ========================================================================= */

@interface K93GLESContext ()
@property (nonatomic, strong, readwrite) EAGLContext *eaglContext;
@property (nonatomic, weak, readwrite) CAEAGLLayer *layer;
@property (nonatomic, assign, readwrite) GLuint framebuffer;
@property (nonatomic, assign, readwrite) GLuint colorRenderbuffer;
@property (nonatomic, assign, readwrite) GLint drawableWidth;
@property (nonatomic, assign, readwrite) GLint drawableHeight;
@property (nonatomic, assign, readwrite, getter=isPaused) BOOL paused;
@property (nonatomic, assign, readwrite, getter=isBackgrounded) BOOL backgrounded;
@property (nonatomic, strong) CADisplayLink *displayLink;
@property (nonatomic, assign) BOOL wasRunningBeforeBackground;
@property (nonatomic, assign) BOOL observersInstalled;
@property (nonatomic, assign) CGSize lastLayerBoundsSize;
@property (nonatomic, assign) BOOL invalidated;
@end

@implementation K93GLESContext

- (instancetype)initWithLayer:(CAEAGLLayer *)layer {
    self = [super init];
    if (!self) {
        return nil;
    }

    _preferredFPS = 60;
    _paused = YES;
    _layer = layer;

    if (layer) {
        layer.opaque = YES;
        layer.contentsScale = 1.0;
        layer.drawableProperties = @{
            kEAGLDrawablePropertyRetainedBacking : @NO,
            kEAGLDrawablePropertyColorFormat     : kEAGLColorFormatRGBA8
        };
    }

    _eaglContext = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES2];
    if (!_eaglContext) {
        return nil;
    }

    UIApplicationState state = [UIApplication sharedApplication].applicationState;
    _backgrounded = (state == UIApplicationStateBackground);

    [self installLifecycleObservers];

    if (layer && !CGSizeEqualToSize(layer.bounds.size, CGSizeZero)) {
        [self resizeFromLayerIfNeeded];
    }

    return self;
}

- (instancetype)initStandalone {
    return [self initWithLayer:nil];
}

- (void)installLifecycleObservers {
    if (_observersInstalled) {
        return;
    }
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self
           selector:@selector(handleWillResignActive:)
               name:UIApplicationWillResignActiveNotification
             object:nil];
    [nc addObserver:self
           selector:@selector(handleDidEnterBackground:)
               name:UIApplicationDidEnterBackgroundNotification
             object:nil];
    [nc addObserver:self
           selector:@selector(handleDidBecomeActive:)
               name:UIApplicationDidBecomeActiveNotification
             object:nil];
    _observersInstalled = YES;
}

- (void)removeLifecycleObservers {
    if (!_observersInstalled) {
        return;
    }
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _observersInstalled = NO;
}

- (void)handleWillResignActive:(NSNotification *)note {
    (void)note;
    if (_invalidated) {
        return;
    }
    if (!_backgrounded) {
        _wasRunningBeforeBackground = (_displayLink != nil && !_displayLink.paused);
    }
    _backgrounded = YES;
    [self pauseWithFinish:YES];
}

- (void)handleDidEnterBackground:(NSNotification *)note {
    (void)note;
    if (_invalidated) {
        return;
    }
    if (!_backgrounded) {
        _wasRunningBeforeBackground = (_displayLink != nil && !_displayLink.paused);
    }
    _backgrounded = YES;
    [self pauseWithFinish:YES];
}

- (void)handleDidBecomeActive:(NSNotification *)note {
    (void)note;
    if (_invalidated) {
        return;
    }
    _backgrounded = NO;
    if (_wasRunningBeforeBackground) {
        _wasRunningBeforeBackground = NO;
        [self resume];
    }
}

- (BOOL)makeCurrent {
    if (_invalidated || !_eaglContext) {
        return NO;
    }
    if ([EAGLContext currentContext] == _eaglContext) {
        return YES;
    }
    return [EAGLContext setCurrentContext:_eaglContext];
}

- (BOOL)resizeFromLayerIfNeeded {
    if (_invalidated || _backgrounded || !_eaglContext) {
        return NO;
    }
    CAEAGLLayer *strongLayer = _layer;
    if (!strongLayer) {
        return NO;
    }

    CGSize boundsSize = strongLayer.bounds.size;
    if (boundsSize.width < 1.0 || boundsSize.height < 1.0) {
        return NO;
    }

    if (_framebuffer != 0 && _colorRenderbuffer != 0 &&
        CGSizeEqualToSize(boundsSize, _lastLayerBoundsSize) &&
        _drawableWidth > 0 && _drawableHeight > 0) {
        return YES;
    }

    if (![self makeCurrent]) {
        return NO;
    }

    if (_framebuffer == 0) {
        glGenFramebuffers(1, &_framebuffer);
    }
    if (_colorRenderbuffer == 0) {
        glGenRenderbuffers(1, &_colorRenderbuffer);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, _colorRenderbuffer);

    if (![_eaglContext renderbufferStorage:GL_RENDERBUFFER fromDrawable:strongLayer]) {
        _drawableWidth = 0;
        _drawableHeight = 0;
        _lastLayerBoundsSize = CGSizeZero;
        return NO;
    }

    glFramebufferRenderbuffer(GL_FRAMEBUFFER,
                              GL_COLOR_ATTACHMENT0,
                              GL_RENDERBUFFER,
                              _colorRenderbuffer);

    GLint w = 0;
    GLint h = 0;
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &w);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &h);

    if (w <= 0 || h <= 0 ||
        glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        _drawableWidth = 0;
        _drawableHeight = 0;
        _lastLayerBoundsSize = CGSizeZero;
        return NO;
    }

    _drawableWidth = w;
    _drawableHeight = h;
    _lastLayerBoundsSize = boundsSize;
    return YES;
}

- (BOOL)bindDefaultFramebuffer {
    if (_invalidated || _backgrounded) {
        return NO;
    }
    if (![self makeCurrent]) {
        return NO;
    }
    if (_layer != nil && ![self resizeFromLayerIfNeeded]) {
        return NO;
    }
    if (_framebuffer == 0 || _drawableWidth <= 0 || _drawableHeight <= 0) {
        return NO;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
    glViewport(0, 0, _drawableWidth, _drawableHeight);
    return YES;
}

- (BOOL)present {
    if (_invalidated || _backgrounded || !_eaglContext || _colorRenderbuffer == 0) {
        return NO;
    }
    if (![self makeCurrent]) {
        return NO;
    }
    glBindRenderbuffer(GL_RENDERBUFFER, _colorRenderbuffer);
    return [_eaglContext presentRenderbuffer:GL_RENDERBUFFER];
}

- (void)setPreferredFPS:(NSInteger)preferredFPS {
    if (preferredFPS < 1) {
        preferredFPS = 1;
    } else if (preferredFPS > 60) {
        preferredFPS = 60;
    }
    _preferredFPS = preferredFPS;
    if (_displayLink) {
        NSInteger interval = (NSInteger)llround(60.0 / (double)preferredFPS);
        if (interval < 1) {
            interval = 1;
        }
        _displayLink.frameInterval = interval;
    }
}

- (void)startDisplayLink {
    if (_invalidated) {
        return;
    }
    if (!_displayLink) {
        K93GLESDisplayLinkProxy *proxy = [[K93GLESDisplayLinkProxy alloc] init];
        proxy.target = self;
        proxy.selector = @selector(displayLinkFired:);
        _displayLink = [CADisplayLink displayLinkWithTarget:proxy selector:@selector(onTick:)];
        NSInteger interval = (NSInteger)llround(60.0 / (double)_preferredFPS);
        if (interval < 1) {
            interval = 1;
        }
        _displayLink.frameInterval = interval;
        [_displayLink addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
    }
    if (_backgrounded) {
        _displayLink.paused = YES;
        _paused = YES;
        _wasRunningBeforeBackground = YES;
    } else {
        _displayLink.paused = NO;
        _paused = NO;
    }
}

- (void)stopDisplayLink {
    if (_displayLink) {
        [_displayLink invalidate];
        _displayLink = nil;
    }
    _paused = YES;
    _wasRunningBeforeBackground = NO;
}

- (void)pauseWithFinish:(BOOL)callFinish {
    _paused = YES;
    if (_displayLink) {
        _displayLink.paused = YES;
    }
    if (_willEnterBackgroundCallback && _backgrounded) {
        _willEnterBackgroundCallback(self);
    }
    if (callFinish && _eaglContext && !_invalidated) {
        if ([self makeCurrent]) {
            /* Mandatory on iOS 8: drain all SGX543MP2 GPU commands before backgrounding */
            glFinish();
        }
        if (_backgrounded && [EAGLContext currentContext] == _eaglContext) {
            [EAGLContext setCurrentContext:nil];
        }
    }
}

- (void)pause {
    [self pauseWithFinish:YES];
}

- (void)resume {
    if (_invalidated || _backgrounded) {
        return;
    }
    _paused = NO;
    if (_displayLink) {
        _displayLink.paused = NO;
    }
}

- (void)displayLinkFired:(CADisplayLink *)link {
    if (_invalidated || _paused || _backgrounded) {
        return;
    }
    void (^cb)(K93GLESContext *, CFTimeInterval) = self.renderCallback;
    if (cb) {
        cb(self, link.timestamp);
    }
}

- (UIImage *)snapshotCurrentFramebuffer {
    if (_invalidated || _backgrounded || _framebuffer == 0 ||
        _drawableWidth <= 0 || _drawableHeight <= 0) {
        return nil;
    }
    if (![self makeCurrent]) {
        return nil;
    }

    size_t w = (size_t)_drawableWidth;
    size_t h = (size_t)_drawableHeight;
    if (w > 4096u || h > 4096u || w > SIZE_MAX / 4u || h > SIZE_MAX / (w * 4u)) {
        return nil;
    }
    size_t rowBytes = w * 4u;
    size_t totalBytes = rowBytes * h;

    uint8_t *pixels = (uint8_t *)malloc(totalBytes);
    uint8_t *rowTmp = (uint8_t *)malloc(rowBytes);
    if (!pixels || !rowTmp) {
        free(pixels);
        free(rowTmp);
        return nil;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

    /* OpenGL origin is bottom-left; flip vertically in-place to save transient RAM */
    for (size_t y = 0u; y < h / 2u; ++y) {
        uint8_t *topRow = pixels + y * rowBytes;
        uint8_t *botRow = pixels + (h - 1u - y) * rowBytes;
        memcpy(rowTmp, topRow, rowBytes);
        memcpy(topRow, botRow, rowBytes);
        memcpy(botRow, rowTmp, rowBytes);
    }
    free(rowTmp);

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(pixels,
                                            w,
                                            h,
                                            8,
                                            rowBytes,
                                            cs,
                                            kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big);
    CGImageRef cgImg = cg ? CGBitmapContextCreateImage(cg) : NULL;
    UIImage *result = cgImg ? [UIImage imageWithCGImage:cgImg
                                                  scale:1.0
                                            orientation:UIImageOrientationUp] : nil;

    if (cgImg) CGImageRelease(cgImg);
    if (cg) CGContextRelease(cg);
    if (cs) CGColorSpaceRelease(cs);
    free(pixels);

    return result;
}

- (void)invalidate {
    if (_invalidated) {
        return;
    }
    _invalidated = YES;
    [self stopDisplayLink];
    [self removeLifecycleObservers];

    if (_eaglContext) {
        if (!_backgrounded) {
            EAGLContext *prev = [EAGLContext currentContext];
            if ([EAGLContext setCurrentContext:_eaglContext]) {
                if (_framebuffer != 0) {
                    glDeleteFramebuffers(1, &_framebuffer);
                    _framebuffer = 0;
                }
                if (_colorRenderbuffer != 0) {
                    glDeleteRenderbuffers(1, &_colorRenderbuffer);
                    _colorRenderbuffer = 0;
                }
                glFinish();
            }
            if (prev == _eaglContext) {
                [EAGLContext setCurrentContext:nil];
            } else if (prev) {
                [EAGLContext setCurrentContext:prev];
            }
        } else {
            _framebuffer = 0;
            _colorRenderbuffer = 0;
            if ([EAGLContext currentContext] == _eaglContext) {
                [EAGLContext setCurrentContext:nil];
            }
        }
    }

    _eaglContext = nil;
    _renderCallback = nil;
    _willEnterBackgroundCallback = nil;
    _drawableWidth = 0;
    _drawableHeight = 0;
}

- (void)dealloc {
    [self invalidate];
}

@end
