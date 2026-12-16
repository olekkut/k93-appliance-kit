/*
 * K93GLESTerminalView.m
 * K93ApplianceKit - 60-FPS OpenGL ES 2.0 Terminal View backed by K93TerminalCore.
 * Pre-rasterizes ASCII + box-drawing/common Unicode monospace glyphs via CoreText
 * into a single 512x512 GL_ALPHA atlas (256 KB VRAM) and draws the entire 128x49
 * terminal + cursor in 2 batched GLES2 draw calls!
 */

#import "gpu/K93GLESTerminalView.h"
#import "ui/K93KeyboardAccessoryBar.h"
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define K93_ATLAS_DIM          512
#define K93_ATLAS_VRAM_BYTES   ((size_t)(K93_ATLAS_DIM * K93_ATLAS_DIM))
#define K93_GLYPH_HASH_BUCKETS 4096u

typedef struct K93GlyphSlot {
    uint32_t codepoint;
    uint16_t slotIndex;
    uint8_t  occupied;
    uint8_t  pad;
    float    u0, v0, u1, v1;
} K93GlyphSlot;

/* Pass 1 vertex: 12 bytes (NDC xy + RGBA8) */
typedef struct K93BGVertex {
    GLfloat x;
    GLfloat y;
    GLubyte r;
    GLubyte g;
    GLubyte b;
    GLubyte a;
} K93BGVertex;

/* Pass 2 vertex: 20 bytes (NDC xy + atlas uv + RGBA8) */
typedef struct K93GlyphVertex {
    GLfloat x;
    GLfloat y;
    GLfloat u;
    GLfloat v;
    GLubyte r;
    GLubyte g;
    GLubyte b;
    GLubyte a;
} K93GlyphVertex;

static NSString * const kK93TermBGVertexShader =
    @"attribute vec2 a_pos;\n"
     "attribute vec4 a_color;\n"
     "varying vec4 v_color;\n"
     "void main() {\n"
     "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
     "    v_color = a_color;\n"
     "}\n";

static NSString * const kK93TermBGFragmentShader =
    @"precision mediump float;\n"
     "varying vec4 v_color;\n"
     "void main() {\n"
     "    gl_FragColor = v_color;\n"
     "}\n";

static NSString * const kK93TermGlyphVertexShader =
    @"attribute vec2 a_pos;\n"
     "attribute vec2 a_uv;\n"
     "attribute vec4 a_color;\n"
     "varying vec2 v_uv;\n"
     "varying vec4 v_color;\n"
     "void main() {\n"
     "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
     "    v_uv = a_uv;\n"
     "    v_color = a_color;\n"
     "}\n";

static NSString * const kK93TermGlyphFragmentShader =
    @"precision mediump float;\n"
     "uniform sampler2D u_atlas;\n"
     "varying vec2 v_uv;\n"
     "varying vec4 v_color;\n"
     "void main() {\n"
     "    float a = texture2D(u_atlas, v_uv).a;\n"
     "    gl_FragColor = vec4(v_color.rgb, v_color.a * a);\n"
     "}\n";

@interface K93GLESTerminalView () <K93KeyboardAccessoryBarDelegate>
@property (nonatomic, strong, readwrite) K93GLESContext *glesContext;
@property (nonatomic, assign, readwrite) NSInteger rows;
@property (nonatomic, assign, readwrite) NSInteger cols;
@property (nonatomic, assign, readwrite) CGFloat fontSize;
@property (nonatomic, assign, readwrite) NSInteger lastFrameDrawCalls;
@property (nonatomic, strong) K93GLESShaderProgram *bgShader;
@property (nonatomic, strong) K93GLESShaderProgram *glyphShader;
@property (nonatomic, assign) GLint uAtlasLoc;
@end

@implementation K93GLESTerminalView {
    K93TerminalCore *_terminalCore;

    uint32_t _fgRGBA;
    uint32_t _bgRGBA;
    uint32_t _cursorRGBA;

    /* 512x512 GL_ALPHA glyph atlas state (256 KB VRAM) */
    GLuint        _atlasTex;
    CTFontRef     _ctFont;
    CGFloat       _cellWidth;
    CGFloat       _cellHeight;
    CGFloat       _fontDescent;
    NSInteger     _slotWidth;
    NSInteger     _slotHeight;
    NSInteger     _slotsPerRow;
    NSInteger     _maxSlots;
    NSInteger     _nextSlot;
    BOOL          _atlasBuilt;
    float         _whiteU0, _whiteV0, _whiteU1, _whiteV1;
    K93GlyphSlot  _glyphTable[K93_GLYPH_HASH_BUCKETS];

    /* GPU batched vertex/index buffers */
    GLuint          _bgVBO;
    GLuint          _glyphVBO;
    GLuint          _quadIBO;
    size_t          _maxQuads;
    K93BGVertex    *_bgVerts;
    K93GlyphVertex *_glyphVerts;
    BOOL            _geometryDirty;

    /* Touch scrollback accumulator */
    CGFloat _panAccumY;
}

+ (Class)layerClass {
    return [CAEAGLLayer class];
}

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithFrame:frame
                          rows:K93_TERM_DEFAULT_ROWS
                          cols:K93_TERM_DEFAULT_COLS
               scrollbackLines:K93_TERM_DEFAULT_SCROLLBACK];
}

- (instancetype)initWithFrame:(CGRect)frame
                         rows:(NSInteger)rows
                         cols:(NSInteger)cols
              scrollbackLines:(NSInteger)scrollbackLines {
    self = [super initWithFrame:frame];
    if (!self) {
        return nil;
    }

    self.opaque = YES;
    self.contentScaleFactor = 1.0;
    self.multipleTouchEnabled = NO;

    _rows = (rows > 0) ? rows : K93_TERM_DEFAULT_ROWS;
    _cols = (cols > 0) ? cols : K93_TERM_DEFAULT_COLS;
    _targetFPS = 60;
    _fgRGBA = 0xE6EDF3FFu;
    _bgRGBA = 0x0D1117FFu;
    _cursorRGBA = 0x58A6FFFFu;
    _uAtlasLoc = -1;
    _geometryDirty = YES;

    _terminalCore = k93_terminal_create((int)_rows, (int)_cols, (int)scrollbackLines);
    if (_terminalCore) {
        _rows = k93_terminal_rows(_terminalCore);
        _cols = k93_terminal_cols(_terminalCore);
        k93_terminal_set_default_colors(_terminalCore, _fgRGBA, _bgRGBA);
    }

    _glesContext = [[K93GLESContext alloc] initWithLayer:(CAEAGLLayer *)self.layer];
    if (_glesContext) {
        _glesContext.preferredFPS = _targetFPS;
        __weak typeof(self) weakSelf = self;
        _glesContext.renderCallback = ^(K93GLESContext *ctx, CFTimeInterval ts) {
            (void)ctx;
            (void)ts;
            [weakSelf displayLinkTick];
        };
    }

    UIPanGestureRecognizer *pan =
        [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handlePan:)];
    pan.maximumNumberOfTouches = 1;
    [self addGestureRecognizer:pan];

    UITapGestureRecognizer *tap =
        [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleTap:)];
    [self addGestureRecognizer:tap];

    [self recomputeCellMetrics];
    return self;
}

- (K93TerminalCore *)terminalCore {
    return _terminalCore;
}

- (NSInteger)atlasWidth {
    return K93_ATLAS_DIM;
}

- (NSInteger)atlasHeight {
    return K93_ATLAS_DIM;
}

- (size_t)atlasVRAMBytes {
    return K93_ATLAS_VRAM_BYTES;
}

- (void)setTargetFPS:(NSInteger)targetFPS {
    _targetFPS = targetFPS;
    _glesContext.preferredFPS = targetFPS;
}

- (void)setAccessoryBar:(K93KeyboardAccessoryBar *)accessoryBar {
    if (_accessoryBar.delegate == self) {
        _accessoryBar.delegate = nil;
    }
    _accessoryBar = accessoryBar;
    if (_accessoryBar) {
        _accessoryBar.delegate = self;
    }
}

/* =========================================================================
 * UIKeyInput & K93KeyboardAccessoryBar Wiring
 * ========================================================================= */

- (BOOL)canBecomeFirstResponder {
    return YES;
}

- (UIView *)inputAccessoryView {
    if (_accessoryBar) {
        return _accessoryBar;
    }
    return _customInputAccessoryView;
}

- (BOOL)hasText {
    return YES;
}

- (uint8_t)terminalModsFromAccessoryFlags:(K93KeyModifierFlags)flags {
    uint8_t mods = K93_TERM_MOD_NONE;
    if (flags & K93KeyModifierControl) mods |= K93_TERM_MOD_CTRL;
    if (flags & K93KeyModifierAlt)     mods |= K93_TERM_MOD_ALT;
    if (flags & K93KeyModifierShift)   mods |= K93_TERM_MOD_SHIFT;
    return mods;
}

- (void)emitInputBytes:(const uint8_t *)bytes length:(size_t)len {
    if (!bytes || len == 0u) {
        return;
    }
    [self scrollToBottom];
    void (^cb)(NSData *) = self.onUserInput;
    if (cb) {
        cb([NSData dataWithBytes:bytes length:len]);
    }
}

- (void)insertText:(NSString *)text {
    if (!text || text.length == 0) {
        return;
    }
    K93KeyModifierFlags flags = _accessoryBar ? [_accessoryBar consumeActiveModifiers] : K93KeyModifierNone;
    uint8_t mods = [self terminalModsFromAccessoryFlags:flags];

    if (mods == K93_TERM_MOD_NONE) {
        NSString *normalized = [text stringByReplacingOccurrencesOfString:@"\n" withString:@"\r"];
        NSData *utf8 = [normalized dataUsingEncoding:NSUTF8StringEncoding];
        if (utf8.length > 0) {
            [self emitInputBytes:(const uint8_t *)utf8.bytes length:utf8.length];
        }
        return;
    }

    uint8_t encoded[32];
    NSUInteger idx = 0;
    while (idx < text.length) {
        unichar c = [text characterAtIndex:idx];
        uint32_t cp = (uint32_t)c;
        if (c >= 0xD800 && c <= 0xDBFF && idx + 1 < text.length) {
            unichar lo = [text characterAtIndex:idx + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000u + (((uint32_t)(c - 0xD800) << 10) | (uint32_t)(lo - 0xDC00));
                idx++;
            }
        }
        size_t n = k93_terminal_encode_utf8(_terminalCore, cp, mods, encoded, sizeof(encoded));
        if (n > 0u) {
            [self emitInputBytes:encoded length:n];
        }
        idx++;
    }
}

- (void)deleteBackward {
    K93KeyModifierFlags flags = _accessoryBar ? [_accessoryBar consumeActiveModifiers] : K93KeyModifierNone;
    uint8_t mods = [self terminalModsFromAccessoryFlags:flags];
    uint8_t buf[16];
    size_t n = k93_terminal_encode_key(_terminalCore, K93_TERM_KEY_BACKSPACE,
                                       mods, buf, sizeof(buf));
    [self emitInputBytes:buf length:n];
}

- (void)keyboardAccessoryBar:(K93KeyboardAccessoryBar *)bar
                  didTapText:(NSString *)text
                   modifiers:(K93KeyModifierFlags)modifiers {
    (void)bar;
    if (!text || text.length == 0) {
        return;
    }
    uint8_t mods = [self terminalModsFromAccessoryFlags:modifiers];
    if (mods == K93_TERM_MOD_NONE) {
        NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
        if (utf8.length > 0) {
            [self emitInputBytes:(const uint8_t *)utf8.bytes length:utf8.length];
        }
        return;
    }
    uint8_t buf[32];
    NSUInteger idx = 0;
    while (idx < text.length) {
        unichar c = [text characterAtIndex:idx];
        uint32_t cp = (uint32_t)c;
        if (c >= 0xD800 && c <= 0xDBFF && idx + 1 < text.length) {
            unichar lo = [text characterAtIndex:idx + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000u + (((uint32_t)(c - 0xD800) << 10) | (uint32_t)(lo - 0xDC00));
                idx++;
            }
        }
        size_t n = k93_terminal_encode_utf8(_terminalCore, cp, mods, buf, sizeof(buf));
        if (n > 0u) {
            [self emitInputBytes:buf length:n];
        }
        idx++;
    }
}

- (void)keyboardAccessoryBar:(K93KeyboardAccessoryBar *)bar
            didTapSpecialKey:(K93SpecialKey)specialKey
                   modifiers:(K93KeyModifierFlags)modifiers {
    (void)bar;
    if (specialKey == K93SpecialKeyDismissKeyboard) {
        [self resignFirstResponder];
        return;
    }

    K93TerminalKey tkey = K93_TERM_KEY_NONE;
    switch (specialKey) {
        case K93SpecialKeyEscape:    tkey = K93_TERM_KEY_ESCAPE; break;
        case K93SpecialKeyTab:       tkey = K93_TERM_KEY_TAB; break;
        case K93SpecialKeyUp:        tkey = K93_TERM_KEY_UP; break;
        case K93SpecialKeyDown:      tkey = K93_TERM_KEY_DOWN; break;
        case K93SpecialKeyLeft:      tkey = K93_TERM_KEY_LEFT; break;
        case K93SpecialKeyRight:     tkey = K93_TERM_KEY_RIGHT; break;
        case K93SpecialKeyHome:      tkey = K93_TERM_KEY_HOME; break;
        case K93SpecialKeyEnd:       tkey = K93_TERM_KEY_END; break;
        case K93SpecialKeyPageUp:    tkey = K93_TERM_KEY_PAGE_UP; break;
        case K93SpecialKeyPageDown:  tkey = K93_TERM_KEY_PAGE_DOWN; break;
        case K93SpecialKeyEnter:     tkey = K93_TERM_KEY_ENTER; break;
        case K93SpecialKeyBackspace: tkey = K93_TERM_KEY_BACKSPACE; break;
        case K93SpecialKeyDelete:    tkey = K93_TERM_KEY_DELETE; break;
        default:                     return;
    }

    uint8_t buf[32];
    uint8_t mods = [self terminalModsFromAccessoryFlags:modifiers];
    size_t n = k93_terminal_encode_key(_terminalCore, tkey, mods, buf, sizeof(buf));
    [self emitInputBytes:buf length:n];
}

/* =========================================================================
 * Touch Scrollback & Tap Handling
 * ========================================================================= */

- (void)handleTap:(UITapGestureRecognizer *)tap {
    if (tap.state == UIGestureRecognizerStateEnded) {
        [self becomeFirstResponder];
    }
}

- (void)handlePan:(UIPanGestureRecognizer *)pan {
    CGPoint delta = [pan translationInView:self];
    [pan setTranslation:CGPointZero inView:self];
    if (_cellHeight < 4.0) {
        return;
    }
    _panAccumY += delta.y;
    NSInteger lineSteps = (NSInteger)(_panAccumY / _cellHeight);
    if (lineSteps != 0) {
        _panAccumY -= (CGFloat)lineSteps * _cellHeight;
        /* Dragging down reveals older history (positive scroll_offset) */
        [self scrollByLines:lineSteps];
    }
}

/* =========================================================================
 * Terminal Data & Layout
 * ========================================================================= */

- (void)recomputeCellMetrics {
    CGSize sz = self.bounds.size;
    CGFloat w = sz.width > 64.0 ? sz.width : 1024.0;
    CGFloat h = sz.height > 64.0 ? sz.height : 735.0;

    _cellWidth = floor(w / (CGFloat)_cols);
    if (_cellWidth < 6.0) _cellWidth = 6.0;
    _cellHeight = floor(h / (CGFloat)_rows);
    if (_cellHeight < 12.0) _cellHeight = 12.0;

    /* Choose crisp monospace font size fitting inside cell */
    CGFloat desiredFont = floor(_cellHeight * 0.78);
    if (desiredFont > _cellWidth * 1.62) {
        desiredFont = floor(_cellWidth * 1.62);
    }
    if (desiredFont < 9.0) desiredFont = 9.0;
    if (desiredFont > 22.0) desiredFont = 22.0;

    if (fabs(desiredFont - _fontSize) > 0.25) {
        _fontSize = desiredFont;
        _atlasBuilt = NO;
    }
    _geometryDirty = YES;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    [self recomputeCellMetrics];
    if (_glesContext && !_glesContext.backgrounded) {
        [_glesContext resizeFromLayerIfNeeded];
        [self renderFrameNow];
    }
}

- (void)feedData:(NSData *)data {
    if (!_terminalCore || !data || data.length == 0) {
        return;
    }
    k93_terminal_feed(_terminalCore, (const uint8_t *)data.bytes, data.length);
    _geometryDirty = YES;
}

- (void)feedUTF8String:(NSString *)text {
    if (!text || text.length == 0) {
        return;
    }
    NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
    [self feedData:utf8];
}

- (void)applyThemeForegroundRGBA:(uint32_t)fgRGBA
                  backgroundRGBA:(uint32_t)bgRGBA
                      cursorRGBA:(uint32_t)cursorRGBA {
    _fgRGBA = fgRGBA;
    _bgRGBA = bgRGBA;
    _cursorRGBA = cursorRGBA;
    if (_terminalCore) {
        k93_terminal_set_default_colors(_terminalCore, fgRGBA, bgRGBA);
    }
    _geometryDirty = YES;
}

- (void)scrollByLines:(NSInteger)deltaLines {
    if (!_terminalCore) {
        return;
    }
    int cur = k93_terminal_scroll_offset(_terminalCore);
    k93_terminal_set_scroll_offset(_terminalCore, cur + (int)deltaLines);
    _geometryDirty = YES;
    [self renderFrameNow];
}

- (void)scrollToBottom {
    if (!_terminalCore) {
        return;
    }
    if (k93_terminal_scroll_offset(_terminalCore) != 0) {
        k93_terminal_set_scroll_offset(_terminalCore, 0);
        _geometryDirty = YES;
    }
}

- (void)resetTerminal:(BOOL)hard {
    if (!_terminalCore) {
        return;
    }
    k93_terminal_reset(_terminalCore, hard ? 1 : 0);
    _geometryDirty = YES;
    [self renderFrameNow];
}

/* =========================================================================
 * 512x512 GL_ALPHA CoreText Glyph Atlas (256 KB VRAM)
 * ========================================================================= */

static uint32_t k93_hash_codepoint(uint32_t cp) {
    cp ^= cp >> 16;
    cp *= 0x7FEB352Du;
    cp ^= cp >> 15;
    return cp & (K93_GLYPH_HASH_BUCKETS - 1u);
}

- (K93GlyphSlot *)lookupGlyphSlot:(uint32_t)cp {
    uint32_t idx = k93_hash_codepoint(cp);
    for (uint32_t probe = 0u; probe < K93_GLYPH_HASH_BUCKETS; ++probe) {
        K93GlyphSlot *slot = &_glyphTable[(idx + probe) & (K93_GLYPH_HASH_BUCKETS - 1u)];
        if (!slot->occupied) {
            return NULL;
        }
        if (slot->codepoint == cp) {
            return slot;
        }
    }
    return NULL;
}

- (K93GlyphSlot *)insertGlyphSlot:(uint32_t)cp
                        slotIndex:(NSInteger)slotIndex
                         u0:(float)u0 v0:(float)v0 u1:(float)u1 v1:(float)v1 {
    uint32_t idx = k93_hash_codepoint(cp);
    for (uint32_t probe = 0u; probe < K93_GLYPH_HASH_BUCKETS; ++probe) {
        K93GlyphSlot *slot = &_glyphTable[(idx + probe) & (K93_GLYPH_HASH_BUCKETS - 1u)];
        if (!slot->occupied || slot->codepoint == cp) {
            slot->occupied = 1u;
            slot->codepoint = cp;
            slot->slotIndex = (uint16_t)slotIndex;
            slot->u0 = u0;
            slot->v0 = v0;
            slot->u1 = u1;
            slot->v1 = v1;
            return slot;
        }
    }
    return NULL;
}

- (void)rasterizeCodepoint:(uint32_t)cp
                  intoSlot:(NSInteger)slotIndex
                atlasBytes:(uint8_t *)atlasBytes
                    upload:(BOOL)uploadSubImage {
    if (!_ctFont || slotIndex <= 0 || slotIndex >= _maxSlots) {
        return;
    }

    NSInteger sx = (slotIndex % _slotsPerRow) * _slotWidth;
    NSInteger sy = (slotIndex / _slotsPerRow) * _slotHeight;
    if (sx + _slotWidth > K93_ATLAS_DIM || sy + _slotHeight > K93_ATLAS_DIM) {
        return;
    }

    size_t sw = (size_t)_slotWidth;
    size_t sh = (size_t)_slotHeight;
    uint8_t tile[64 * 64];
    if (sw > 64u || sh > 64u) {
        return;
    }
    memset(tile, 0, sw * sh);

    CGColorSpaceRef grayCS = CGColorSpaceCreateDeviceGray();
    CGContextRef cg = CGBitmapContextCreate(tile,
                                            sw,
                                            sh,
                                            8,
                                            sw,
                                            grayCS,
                                            kCGImageAlphaNone);
    if (cg) {
        CGContextSetAllowsAntialiasing(cg, true);
        CGContextSetShouldAntialias(cg, true);
        CGContextSetGrayFillColor(cg, 1.0, 1.0);

        unichar chars[2];
        CFIndex charCount = 0;
        if (cp <= 0xFFFFu) {
            chars[0] = (unichar)cp;
            charCount = 1;
        } else if (cp <= 0x10FFFFu) {
            uint32_t v = cp - 0x10000u;
            chars[0] = (unichar)(0xD800u + (v >> 10));
            chars[1] = (unichar)(0xDC00u + (v & 0x3FFu));
            charCount = 2;
        }

        if (charCount > 0) {
            CFStringRef str = CFStringCreateWithCharacters(kCFAllocatorDefault, chars, charCount);
            if (str) {
                const void *keys[2] = { kCTFontAttributeName, kCTForegroundColorFromContextAttributeName };
                const void *vals[2] = { _ctFont, kCFBooleanTrue };
                CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault,
                                                           keys,
                                                           vals,
                                                           2,
                                                           &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
                if (attrs) {
                    CFAttributedStringRef astr =
                        CFAttributedStringCreate(kCFAllocatorDefault, str, attrs);
                    if (astr) {
                        CTLineRef line = CTLineCreateWithAttributedString(astr);
                        if (line) {
                            CGContextSetTextPosition(cg, 0.5, ceil(_fontDescent) + 0.5);
                            CTLineDraw(line, cg);
                            CFRelease(line);
                        }
                        CFRelease(astr);
                    }
                    CFRelease(attrs);
                }
                CFRelease(str);
            }
        }
        CGContextRelease(cg);
    }
    if (grayCS) {
        CGColorSpaceRelease(grayCS);
    }

    if (atlasBytes) {
        for (size_t row = 0u; row < sh; ++row) {
            memcpy(atlasBytes + ((size_t)sy + row) * (size_t)K93_ATLAS_DIM + (size_t)sx,
                   tile + row * sw,
                   sw);
        }
    } else if (uploadSubImage && _atlasTex != 0) {
        glBindTexture(GL_TEXTURE_2D, _atlasTex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D,
                        0,
                        (GLint)sx,
                        (GLint)sy,
                        (GLsizei)sw,
                        (GLsizei)sh,
                        GL_ALPHA,
                        GL_UNSIGNED_BYTE,
                        tile);
    }

    float inv = 1.0f / (float)K93_ATLAS_DIM;
    float u0 = (float)sx * inv;
    float v0 = (float)sy * inv;
    float u1 = (float)(sx + _slotWidth) * inv;
    float v1 = (float)(sy + _slotHeight) * inv;
    [self insertGlyphSlot:cp slotIndex:slotIndex u0:u0 v0:v0 u1:u1 v1:v1];
}

- (BOOL)ensureShadersAndBuffers {
    if (!_glesContext || _glesContext.backgrounded || ![_glesContext makeCurrent]) {
        return NO;
    }

    if (!_bgShader || !_bgShader.valid) {
        _bgShader = [[K93GLESShaderProgram alloc] initWithVertexSource:kK93TermBGVertexShader
                                                        fragmentSource:kK93TermBGFragmentShader
                                                     attributeBindings:@{ @(0): @"a_pos",
                                                                          @(1): @"a_color" }];
        if (!_bgShader.valid) {
            return NO;
        }
    }

    if (!_glyphShader || !_glyphShader.valid) {
        _glyphShader = [[K93GLESShaderProgram alloc] initWithVertexSource:kK93TermGlyphVertexShader
                                                           fragmentSource:kK93TermGlyphFragmentShader
                                                        attributeBindings:@{ @(0): @"a_pos",
                                                                             @(1): @"a_uv",
                                                                             @(2): @"a_color" }];
        if (!_glyphShader.valid) {
            return NO;
        }
        _uAtlasLoc = [_glyphShader uniformLocation:@"u_atlas"];
    }

    /* Up to 2 quads/cell in Pass 2 (glyph + underline) plus cursor */
    size_t cells = (size_t)_rows * (size_t)_cols;
    size_t neededQuads = (cells <= 7992u) ? (cells * 2u + 16u) : 16000u;

    if (neededQuads > _maxQuads || !_bgVerts || !_glyphVerts ||
        _bgVBO == 0 || _glyphVBO == 0 || _quadIBO == 0) {
        K93BGVertex *newBg = (K93BGVertex *)malloc(neededQuads * 4u * sizeof(K93BGVertex));
        K93GlyphVertex *newGlyph = (K93GlyphVertex *)malloc(neededQuads * 4u * sizeof(K93GlyphVertex));
        GLushort *indices = (GLushort *)malloc(neededQuads * 6u * sizeof(GLushort));
        if (!newBg || !newGlyph || !indices) {
            free(newBg);
            free(newGlyph);
            free(indices);
            if (!_bgVerts || !_glyphVerts) {
                _maxQuads = 0u;
            }
            return NO;
        }

        for (size_t q = 0u; q < neededQuads; ++q) {
            GLushort base = (GLushort)(q * 4u);
            indices[q * 6u + 0u] = base + 0u;
            indices[q * 6u + 1u] = base + 1u;
            indices[q * 6u + 2u] = base + 2u;
            indices[q * 6u + 3u] = base + 2u;
            indices[q * 6u + 4u] = base + 1u;
            indices[q * 6u + 5u] = base + 3u;
        }

        if (_bgVBO == 0) glGenBuffers(1, &_bgVBO);
        if (_glyphVBO == 0) glGenBuffers(1, &_glyphVBO);
        if (_quadIBO == 0) glGenBuffers(1, &_quadIBO);

        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, _quadIBO);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     (GLsizeiptr)(neededQuads * 6u * sizeof(GLushort)),
                     indices,
                     GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        free(indices);

        free(_bgVerts);
        free(_glyphVerts);
        _bgVerts = newBg;
        _glyphVerts = newGlyph;
        _maxQuads = neededQuads;
    }

    return YES;
}

- (BOOL)rebuildGlyphAtlasIfNeeded {
    if (_atlasBuilt && _atlasTex != 0) {
        return YES;
    }
    if (!_glesContext || _glesContext.backgrounded || ![_glesContext makeCurrent]) {
        return NO;
    }

    if (_ctFont) {
        CFRelease(_ctFont);
        _ctFont = NULL;
    }

    _ctFont = CTFontCreateWithName(CFSTR("Menlo-Regular"), _fontSize, NULL);
    if (!_ctFont) {
        _ctFont = CTFontCreateWithName(CFSTR("Courier"), _fontSize, NULL);
    }
    if (!_ctFont) {
        return NO;
    }

    _fontDescent = CTFontGetDescent(_ctFont);
    _slotWidth = (NSInteger)ceil(_cellWidth);
    _slotHeight = (NSInteger)ceil(_cellHeight);
    if (_slotWidth < 8) _slotWidth = 8;
    if (_slotHeight < 14) _slotHeight = 14;
    if (_slotWidth > 32) _slotWidth = 32;
    if (_slotHeight > 40) _slotHeight = 40;

    _slotsPerRow = K93_ATLAS_DIM / _slotWidth;
    NSInteger slotRows = K93_ATLAS_DIM / _slotHeight;
    _maxSlots = _slotsPerRow * slotRows;
    /* Keep hash table load factor <= 0.75 (4096 buckets) */
    if (_maxSlots > 3072) {
        _maxSlots = 3072;
    }
    if (_maxSlots < 128) {
        return NO;
    }

    memset(_glyphTable, 0, sizeof(_glyphTable));
    uint8_t *atlasBytes = (uint8_t *)calloc(1u, K93_ATLAS_VRAM_BYTES);
    if (!atlasBytes) {
        return NO;
    }

    /* Slot 0: solid white block (used for cursor & underlines inside Pass 2!) */
    for (NSInteger y = 0; y < _slotHeight; ++y) {
        memset(atlasBytes + (size_t)y * (size_t)K93_ATLAS_DIM, 0xFF, (size_t)_slotWidth);
    }
    float inv = 1.0f / (float)K93_ATLAS_DIM;
    _whiteU0 = 1.0f * inv;
    _whiteV0 = 1.0f * inv;
    _whiteU1 = (float)(_slotWidth - 1) * inv;
    _whiteV1 = (float)(_slotHeight - 1) * inv;
    _nextSlot = 1;

    /* Pre-rasterize printable ASCII (0x21..0x7E) */
    for (uint32_t cp = 0x21u; cp <= 0x7Eu && _nextSlot < _maxSlots; ++cp) {
        [self rasterizeCodepoint:cp intoSlot:_nextSlot++ atlasBytes:atlasBytes upload:NO];
    }

    /* Pre-rasterize box-drawing (0x2500..0x257F) & block elements (0x2580..0x259F) */
    for (uint32_t cp = 0x2500u; cp <= 0x259Fu && _nextSlot < _maxSlots; ++cp) {
        [self rasterizeCodepoint:cp intoSlot:_nextSlot++ atlasBytes:atlasBytes upload:NO];
    }

    /* Common terminal symbols & arrows */
    static const uint32_t kExtraGlyphs[] = {
        0x2190u, 0x2191u, 0x2192u, 0x2193u, 0x25A0u, 0x25B6u, 0x25C0u,
        0x2713u, 0x2717u, 0x00A9u, 0x00B0u, 0x00B1u, 0x00D7u, 0x00F7u
    };
    for (size_t i = 0u; i < sizeof(kExtraGlyphs) / sizeof(kExtraGlyphs[0]); ++i) {
        if (_nextSlot < _maxSlots) {
            [self rasterizeCodepoint:kExtraGlyphs[i]
                            intoSlot:_nextSlot++
                          atlasBytes:atlasBytes
                              upload:NO];
        }
    }

    if (_atlasTex == 0) {
        glGenTextures(1, &_atlasTex);
    }
    glBindTexture(GL_TEXTURE_2D, _atlasTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D,
                 0,
                 GL_ALPHA,
                 K93_ATLAS_DIM,
                 K93_ATLAS_DIM,
                 0,
                 GL_ALPHA,
                 GL_UNSIGNED_BYTE,
                 atlasBytes);
    free(atlasBytes);

    _atlasBuilt = YES;
    return YES;
}

- (K93GlyphSlot *)glyphForCodepoint:(uint32_t)cp {
    if (cp <= 0x20u) {
        return NULL;
    }
    K93GlyphSlot *found = [self lookupGlyphSlot:cp];
    if (found) {
        return found;
    }
    if (_nextSlot < _maxSlots) {
        [self rasterizeCodepoint:cp intoSlot:_nextSlot++ atlasBytes:NULL upload:YES];
        return [self lookupGlyphSlot:cp];
    }
    return [self lookupGlyphSlot:(uint32_t)'?'];
}

/* =========================================================================
 * 2-Draw-Call Batched Rendering
 * ========================================================================= */

static inline void k93_push_bg_quad(K93BGVertex *verts,
                                    size_t quadIdx,
                                    float x0, float y0, float x1, float y1,
                                    uint32_t rgba) {
    GLubyte r = (GLubyte)((rgba >> 24) & 0xFFu);
    GLubyte g = (GLubyte)((rgba >> 16) & 0xFFu);
    GLubyte b = (GLubyte)((rgba >> 8)  & 0xFFu);
    GLubyte a = (GLubyte)(rgba         & 0xFFu);
    K93BGVertex *v = verts + quadIdx * 4u;

    v[0].x = x0; v[0].y = y0; v[0].r = r; v[0].g = g; v[0].b = b; v[0].a = a;
    v[1].x = x1; v[1].y = y0; v[1].r = r; v[1].g = g; v[1].b = b; v[1].a = a;
    v[2].x = x0; v[2].y = y1; v[2].r = r; v[2].g = g; v[2].b = b; v[2].a = a;
    v[3].x = x1; v[3].y = y1; v[3].r = r; v[3].g = g; v[3].b = b; v[3].a = a;
}

static inline void k93_push_glyph_quad(K93GlyphVertex *verts,
                                       size_t quadIdx,
                                       float x0, float y0, float x1, float y1,
                                       float u0, float v0, float u1, float v1,
                                       uint32_t rgba) {
    GLubyte r = (GLubyte)((rgba >> 24) & 0xFFu);
    GLubyte g = (GLubyte)((rgba >> 16) & 0xFFu);
    GLubyte b = (GLubyte)((rgba >> 8)  & 0xFFu);
    GLubyte a = (GLubyte)(rgba         & 0xFFu);
    K93GlyphVertex *v = verts + quadIdx * 4u;

    v[0].x = x0; v[0].y = y0; v[0].u = u0; v[0].v = v0; v[0].r = r; v[0].g = g; v[0].b = b; v[0].a = a;
    v[1].x = x1; v[1].y = y0; v[1].u = u1; v[1].v = v0; v[1].r = r; v[1].g = g; v[1].b = b; v[1].a = a;
    v[2].x = x0; v[2].y = y1; v[2].u = u0; v[2].v = v1; v[2].r = r; v[2].g = g; v[2].b = b; v[2].a = a;
    v[3].x = x1; v[3].y = y1; v[3].u = u1; v[3].v = v1; v[3].r = r; v[3].g = g; v[3].b = b; v[3].a = a;
}

- (BOOL)renderIntoBoundFramebuffer {
    if (!_terminalCore || !_glesContext || _glesContext.backgrounded) {
        return NO;
    }
    if (![_glesContext bindDefaultFramebuffer]) {
        return NO;
    }
    if (![self ensureShadersAndBuffers] || ![self rebuildGlyphAtlasIfNeeded]) {
        return NO;
    }

    float vpW = (float)_glesContext.drawableWidth;
    float vpH = (float)_glesContext.drawableHeight;
    if (vpW < 1.0f || vpH < 1.0f) {
        return NO;
    }

    float bgR = (float)((_bgRGBA >> 24) & 0xFFu) / 255.0f;
    float bgG = (float)((_bgRGBA >> 16) & 0xFFu) / 255.0f;
    float bgB = (float)((_bgRGBA >> 8)  & 0xFFu) / 255.0f;
    glClearColor(bgR, bgG, bgB, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);

    float cw = (float)_cellWidth;
    float ch = (float)_cellHeight;
    float gridW = cw * (float)_cols;
    float gridH = ch * (float)_rows;
    float originX = floorf((vpW - gridW) * 0.5f);
    float originY = floorf((vpH - gridH) * 0.5f);
    if (originX < 0.0f) originX = 0.0f;
    if (originY < 0.0f) originY = 0.0f;

    float invHalfW = 2.0f / vpW;
    float invHalfH = 2.0f / vpH;

    size_t bgQuads = 0u;
    size_t glyphQuads = 0u;

    K93TerminalCell cell;
    for (int r = 0; r < (int)_rows; ++r) {
        float pyTop = originY + (float)r * ch;
        float pyBot = pyTop + ch;
        float ndcTop = 1.0f - pyTop * invHalfH;
        float ndcBot = 1.0f - pyBot * invHalfH;

        for (int c = 0; c < (int)_cols; ++c) {
            if (k93_terminal_get_cell(_terminalCore, r, c, &cell) != 0) {
                continue;
            }
            if (cell.attrs & K93_TERM_ATTR_CONTINUATION) {
                continue;
            }

            float pxLeft = originX + (float)c * cw;
            float pxRight = pxLeft + cw * (float)(cell.width > 0 ? cell.width : 1);
            float ndcLeft = pxLeft * invHalfW - 1.0f;
            float ndcRight = pxRight * invHalfW - 1.0f;

            /* Pass 1: emit non-default background cell quads */
            if (cell.bg_rgba != _bgRGBA && bgQuads < _maxQuads) {
                k93_push_bg_quad(_bgVerts, bgQuads++,
                                 ndcLeft, ndcTop, ndcRight, ndcBot,
                                 cell.bg_rgba);
            }

            /* Pass 2: emit tinted glyph quad */
            if (cell.codepoint > 0x20u && glyphQuads < _maxQuads) {
                K93GlyphSlot *slot = [self glyphForCodepoint:cell.codepoint];
                if (slot) {
                    k93_push_glyph_quad(_glyphVerts, glyphQuads++,
                                        ndcLeft, ndcTop, ndcRight, ndcBot,
                                        slot->u0, slot->v0, slot->u1, slot->v1,
                                        cell.fg_rgba);
                }
            }

            /* Underline inside Pass 2 using solid white atlas slot 0 */
            if ((cell.attrs & K93_TERM_ATTR_UNDERLINE) && glyphQuads < _maxQuads) {
                float uTop = 1.0f - (pyBot - 1.5f) * invHalfH;
                k93_push_glyph_quad(_glyphVerts, glyphQuads++,
                                    ndcLeft, uTop, ndcRight, ndcBot,
                                    _whiteU0, _whiteV0, _whiteU1, _whiteV1,
                                    cell.fg_rgba);
            }
        }
    }

    /* Cursor quad appended to Pass 2 using solid white atlas slot 0 */
    K93TerminalCursor cursor;
    k93_terminal_get_cursor(_terminalCore, &cursor);
    if (cursor.visible && cursor.row >= 0 && cursor.row < (int)_rows &&
        cursor.col >= 0 && cursor.col < (int)_cols && glyphQuads < _maxQuads) {
        float px0 = originX + (float)cursor.col * cw;
        float py0 = originY + (float)cursor.row * ch;
        float px1 = px0 + cw;
        float py1 = py0 + ch;

        if (cursor.shape == K93_TERM_CURSOR_UNDERLINE) {
            py0 = py1 - 2.0f;
        } else if (cursor.shape == K93_TERM_CURSOR_BAR) {
            px1 = px0 + 2.0f;
        }

        uint32_t curColor = (_cursorRGBA & 0xFFFFFF00u) | 0xB8u;
        k93_push_glyph_quad(_glyphVerts, glyphQuads++,
                            px0 * invHalfW - 1.0f, 1.0f - py0 * invHalfH,
                            px1 * invHalfW - 1.0f, 1.0f - py1 * invHalfH,
                            _whiteU0, _whiteV0, _whiteU1, _whiteV1,
                            curColor);
    }

    NSInteger drawCalls = 0;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, _quadIBO);

    /* Draw Call 1: Cell Background Quads */
    if (bgQuads > 0u) {
        glDisable(GL_BLEND);
        [_bgShader use];
        glBindBuffer(GL_ARRAY_BUFFER, _bgVBO);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)(bgQuads * 4u * sizeof(K93BGVertex)),
                     _bgVerts,
                     GL_STREAM_DRAW);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(K93BGVertex),
                              (const void *)offsetof(K93BGVertex, x));
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(K93BGVertex),
                              (const void *)offsetof(K93BGVertex, r));
        glDrawElements(GL_TRIANGLES, (GLsizei)(bgQuads * 6u), GL_UNSIGNED_SHORT, 0);
        glDisableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        drawCalls++;
    }

    /* Draw Call 2: Tinted Glyph Quads + Underlines + Cursor */
    if (glyphQuads > 0u) {
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        [_glyphShader use];
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, _atlasTex);
        glUniform1i(_uAtlasLoc, 0);

        glBindBuffer(GL_ARRAY_BUFFER, _glyphVBO);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)(glyphQuads * 4u * sizeof(K93GlyphVertex)),
                     _glyphVerts,
                     GL_STREAM_DRAW);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(K93GlyphVertex),
                              (const void *)offsetof(K93GlyphVertex, x));
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(K93GlyphVertex),
                              (const void *)offsetof(K93GlyphVertex, u));
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(K93GlyphVertex),
                              (const void *)offsetof(K93GlyphVertex, r));
        glDrawElements(GL_TRIANGLES, (GLsizei)(glyphQuads * 6u), GL_UNSIGNED_SHORT, 0);
        glDisableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        glDisableVertexAttribArray(2);
        drawCalls++;
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    k93_terminal_clear_dirty(_terminalCore);
    _geometryDirty = NO;
    _lastFrameDrawCalls = drawCalls;
    return YES;
}

- (void)displayLinkTick {
    if (!_terminalCore) {
        return;
    }
    if (_geometryDirty || k93_terminal_has_dirty_rows(_terminalCore)) {
        [self renderFrameNow];
    }
}

- (void)startRendering {
    [_glesContext startDisplayLink];
    [self renderFrameNow];
}

- (void)pauseRendering {
    [_glesContext pause];
}

- (void)renderFrameNow {
    if ([self renderIntoBoundFramebuffer]) {
        [_glesContext present];
    }
}

- (UIImage *)snapshotImage {
    if (![self renderIntoBoundFramebuffer]) {
        return nil;
    }
    UIImage *img = [_glesContext snapshotCurrentFramebuffer];
    [_glesContext present];
    return img;
}

- (void)dealloc {
    if (_accessoryBar.delegate == self) {
        _accessoryBar.delegate = nil;
    }
    if (_glesContext && !_glesContext.backgrounded && [_glesContext makeCurrent]) {
        if (_atlasTex != 0) glDeleteTextures(1, &_atlasTex);
        if (_bgVBO != 0) glDeleteBuffers(1, &_bgVBO);
        if (_glyphVBO != 0) glDeleteBuffers(1, &_glyphVBO);
        if (_quadIBO != 0) glDeleteBuffers(1, &_quadIBO);
        [_bgShader invalidate];
        [_glyphShader invalidate];
    } else {
        [_bgShader abandonWithoutGL];
        [_glyphShader abandonWithoutGL];
    }
    _bgShader = nil;
    _glyphShader = nil;
    [_glesContext invalidate];
    if (_ctFont) {
        CFRelease(_ctFont);
        _ctFont = NULL;
    }
    free(_bgVerts);
    free(_glyphVerts);
    if (_terminalCore) {
        k93_terminal_destroy(_terminalCore);
        _terminalCore = NULL;
    }
}

@end
