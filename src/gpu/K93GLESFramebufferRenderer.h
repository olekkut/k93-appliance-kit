/*
 * K93GLESFramebufferRenderer.h
 * K93ApplianceKit v2.0.0 - Persistent RGBA8/BGRA8/RGB565 OpenGL ES 2.0
 * framebuffer texture renderer with zero-alloc glTexSubImage2D dirty-rect
 * updates, zero-memmove circular waterfall row-offset shader (uRowOffset),
 * nearest/bilinear filtering, orthographic pan/zoom/fit-aspect presentation,
 * and pixel-exact content rect mapping.
 */

#ifndef K93_GLES_FRAMEBUFFER_RENDERER_H
#define K93_GLES_FRAMEBUFFER_RENDERER_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "gpu/K93GLESFramebufferMath.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Pure-C99 Circular Waterfall UV Math & Dirty-Rect Validation Helpers
 * ========================================================================= */

typedef enum K93WaterfallScrollDirectionC {
    K93_WATERFALL_SCROLL_DOWN = 0, /* Newest row at top (v=0), history scrolls downward */
    K93_WATERFALL_SCROLL_UP   = 1  /* Newest row at bottom (v=1), history scrolls upward */
} K93WaterfallScrollDirectionC;

typedef struct K93WaterfallRingState {
    int32_t  height;
    int32_t  head_row;      /* Texture row mapped to screen top (v = 0) */
    int32_t  direction;     /* K93WaterfallScrollDirectionC */
    uint64_t rows_uploaded;
} K93WaterfallRingState;

/*
 * Normalizes any finite row offset into [0.0f, 1.0f).
 * Non-finite inputs (NaN / +-Inf) clamp safely to 0.0f.
 */
static inline float k93_gles_normalize_row_offset(float offset) {
    if (!isfinite((double)offset)) {
        return 0.0f;
    }
    double d = (double)offset;
    double wrapped = d - floor(d);
    float f = (float)wrapped;
    if (!isfinite((double)f) || f < 0.0f || f >= 1.0f) {
        f = 0.0f;
    }
    return f;
}

/*
 * Evaluates the exact fragment-shader circular V wrap formula:
 *   row_offset == 0.0f -> returns v unchanged (bit-exact desktop rendering)
 *   row_offset  > 0.0f -> returns fract(v + row_offset) in [0.0f, 1.0f)
 */
static inline float k93_gles_waterfall_wrap_v(float v, float row_offset) {
    float norm = k93_gles_normalize_row_offset(row_offset);
    if (norm <= 0.0f) {
        return v;
    }
    double sum = (double)v + (double)norm;
    double frac = sum - floor(sum);
    float f = (float)frac;
    if (!isfinite((double)f) || f < 0.0f || f >= 1.0f) {
        f = 0.0f;
    }
    return f;
}

static inline int k93_gles_waterfall_init(K93WaterfallRingState *st,
                                          int32_t height,
                                          int32_t direction) {
    if (!st || height <= 0 || height > 2048) {
        return -1;
    }
    st->height = height;
    st->head_row = 0;
    st->direction = (direction == K93_WATERFALL_SCROLL_UP)
                        ? K93_WATERFALL_SCROLL_UP
                        : K93_WATERFALL_SCROLL_DOWN;
    st->rows_uploaded = 0u;
    return 0;
}

static inline void k93_gles_waterfall_reset(K93WaterfallRingState *st) {
    if (!st) {
        return;
    }
    st->head_row = 0;
    st->rows_uploaded = 0u;
}

/*
 * Advances the circular waterfall ring by 1 row (zero memmove!) and returns
 * the texture Y row index [0, height-1] into which the new spectrum row
 * should be uploaded via glTexSubImage2D(0, row, width, 1, ...).
 * Writes the matching normalized `uRowOffset` into *out_row_offset.
 * Returns -1 if `st` is uninitialized or invalid.
 */
static inline int32_t k93_gles_waterfall_next_upload_row(K93WaterfallRingState *st,
                                                         float *out_row_offset) {
    if (!st || st->height <= 0) {
        if (out_row_offset) {
            *out_row_offset = 0.0f;
        }
        return -1;
    }

    int32_t h = st->height;
    int32_t write_row = 0;
    if (st->direction == K93_WATERFALL_SCROLL_UP) {
        write_row = st->head_row % h;
        if (write_row < 0) {
            write_row += h;
        }
        st->head_row = (write_row + 1) % h;
    } else {
        int32_t cur = st->head_row % h;
        if (cur < 0) {
            cur += h;
        }
        write_row = (cur + h - 1) % h;
        st->head_row = write_row;
    }

    st->rows_uploaded++;
    if (out_row_offset) {
        *out_row_offset = k93_gles_normalize_row_offset((float)((double)st->head_row / (double)h));
    }
    return write_row;
}

/* Maps a screen row [0, height-1] (0 = top) to the backing texture row. */
static inline int32_t k93_gles_waterfall_screen_row_to_tex_row(const K93WaterfallRingState *st,
                                                               int32_t screen_row) {
    if (!st || st->height <= 0 || screen_row < 0 || screen_row >= st->height) {
        return -1;
    }
    int32_t head = st->head_row % st->height;
    if (head < 0) {
        head += st->height;
    }
    return (head + screen_row) % st->height;
}

/*
 * Validates a dirty-rect upload request against framebuffer bounds, pixel
 * format, row byte size, GL_UNPACK_ALIGNMENT, and stride.
 * Returns 0 on success, -1 on any invalid/out-of-bounds/overflow parameter.
 */
static inline int k93_gles_validate_dirty_rect(int32_t fb_width,
                                               int32_t fb_height,
                                               int pixel_format,
                                               double origin_x,
                                               double origin_y,
                                               double width,
                                               double height,
                                               size_t stride_bytes,
                                               int32_t *out_rx,
                                               int32_t *out_ry,
                                               int32_t *out_rw,
                                               int32_t *out_rh,
                                               size_t *out_row_bytes,
                                               int *out_unpack_align) {
    if (fb_width <= 0 || fb_height <= 0 || fb_width > 2048 || fb_height > 2048) {
        return -1;
    }
    if (!isfinite(origin_x) || !isfinite(origin_y) ||
        !isfinite(width) || !isfinite(height)) {
        return -1;
    }

    size_t bpp = k93_gles_bytes_per_pixel(pixel_format);
    int unpack_align = k93_gles_unpack_alignment(pixel_format);
    if (bpp == 0u || unpack_align <= 0) {
        return -1;
    }

    double fx = floor(origin_x);
    double fy = floor(origin_y);
    double fw = ceil(width);
    double fh = ceil(height);
    if (fx < 0.0 || fy < 0.0 || fw <= 0.0 || fh <= 0.0 ||
        fx > (double)fb_width || fy > (double)fb_height ||
        fw > (double)fb_width || fh > (double)fb_height) {
        return -1;
    }

    int32_t rx = (int32_t)fx;
    int32_t ry = (int32_t)fy;
    int32_t rw = (int32_t)fw;
    int32_t rh = (int32_t)fh;
    if (rx < 0 || ry < 0 || rw <= 0 || rh <= 0 ||
        rw > fb_width - rx || rh > fb_height - ry) {
        return -1;
    }

    if ((size_t)rw > SIZE_MAX / bpp) {
        return -1;
    }
    size_t row_bytes = (size_t)rw * bpp;
    if (stride_bytes != 0u && stride_bytes < row_bytes) {
        return -1;
    }
    /* Verify packed row size satisfies GL_UNPACK_ALIGNMENT (2 for RGB565, 4 for RGBA8/BGRA8). */
    if ((row_bytes % (size_t)unpack_align) != 0u) {
        return -1;
    }

    if (out_rx) *out_rx = rx;
    if (out_ry) *out_ry = ry;
    if (out_rw) *out_rw = rw;
    if (out_rh) *out_rh = rh;
    if (out_row_bytes) *out_row_bytes = row_bytes;
    if (out_unpack_align) *out_unpack_align = unpack_align;
    return 0;
}

#ifdef __cplusplus
}
#endif

/* =========================================================================
 * Objective-C OpenGL ES 2.0 Framebuffer Renderer & View
 * ========================================================================= */
#ifdef __OBJC__

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import "gpu/K93GLESContext.h"

typedef NS_ENUM(NSInteger, K93GLESPixelFormat) {
    K93GLESPixelFormatRGBA8  = 0,
    K93GLESPixelFormatBGRA8  = 1,
    K93GLESPixelFormatRGB565 = 2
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
@property (nonatomic, readonly) size_t scratchBufferCapacity;
@property (nonatomic, readonly) BOOL hasPendingContent;
@property (nonatomic, assign) K93GLESFilterMode filterMode;
@property (nonatomic, assign) CGPoint panOffset; /* In normalized viewport units */
@property (nonatomic, assign) CGFloat zoomScale; /* 1.0 = fit-aspect */
@property (nonatomic, assign) BOOL fitAspect;    /* YES = letterbox/pillarbox */

/*
 * Normalized circular vertical UV offset [0.0, 1.0) uploaded to fragment
 * shader uniform `uRowOffset` for zero-memmove 60-FPS waterfalls.
 * 0.0f disables V wrapping (bit-exact desktop rendering).
 */
@property (nonatomic, assign) float rowOffset;
@property (nonatomic, readonly) NSInteger waterfallHeadRow;
@property (nonatomic, assign) BOOL waterfallScrollUp; /* NO = newest at top (scroll down) */

- (instancetype)initWithGLESContext:(K93GLESContext *)context;

/* Allocates (or reallocates) the single persistent GLES2 texture. */
- (BOOL)configureWithWidth:(NSInteger)width
                    height:(NSInteger)height
               pixelFormat:(K93GLESPixelFormat)pixelFormat;

/*
 * Updates only the specified dirty rectangle via glTexSubImage2D (zero full-frame
 * re-uploads and zero per-call heap allocations on steady-state frames!).
 * pixels points to the top-left of the dirty rect; strideBytes is the row stride
 * in bytes (>= rect.size.width * bytesPerPixel, or 0 for tightly packed rows).
 */
- (BOOL)updateDirtyRect:(CGRect)dirtyRect
                 pixels:(const void *)pixels
                 stride:(size_t)strideBytes;

/* Convenience full-frame upload (delegates to updateDirtyRect). */
- (BOOL)updateFullFramePixels:(const void *)pixels stride:(size_t)strideBytes;

/*
 * Zero-memmove circular waterfall row upload: writes a single 1-pixel-tall row
 * of `_framebufferWidth` pixels into the next circular texture row via
 * glTexSubImage2D and advances `rowOffset` (`uRowOffset`) automatically.
 */
- (BOOL)uploadWaterfallRow:(const void *)rowPixels;
- (BOOL)uploadWaterfallRow:(const void *)rowPixels stride:(size_t)strideBytes;

/* Resets circular waterfall head row and rowOffset to 0.0f. */
- (void)resetWaterfall;

/* Releases the CPU row-packing scratch buffer without touching GL texture state. */
- (void)trimScratchBuffer;

/* Draws the texture into the currently bound framebuffer viewport. */
- (void)renderInViewportSize:(CGSize)viewportSize;

/*
 * Computes the exact aspect-fit + zoomScale + panOffset rect inside `bounds`
 * (in UIKit coordinates) matching -renderInViewportSize: for pixel-exact touch
 * coordinate mapping.
 */
- (CGRect)renderedContentRectForBounds:(CGRect)bounds;

/* Resets pan/zoom to fit-aspect defaults. */
- (void)resetTransform;

/* Deletes GL texture, shader program, and reusable scratch buffer cleanly. */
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
- (BOOL)uploadWaterfallRow:(const void *)rowPixels;
- (CGRect)renderedContentRect;
- (void)renderNow;
- (UIImage *)snapshotImage;

@end

#endif /* __OBJC__ */

#endif /* K93_GLES_FRAMEBUFFER_RENDERER_H */
