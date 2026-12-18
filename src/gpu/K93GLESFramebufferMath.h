/*
 * K93GLESFramebufferMath.h
 * K93ApplianceKit v1.1.0 - Pure C99 pixel-format metrics, zero-alloc dirty-rect
 * row packing, and aspect-fit / pan / zoom viewport geometry helpers shared by
 * K93GLESFramebufferRenderer and dual-compiler host unit tests.
 */

#ifndef K93_GLES_FRAMEBUFFER_MATH_H
#define K93_GLES_FRAMEBUFFER_MATH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum K93GLESPixelFormatC {
    K93_GLES_PIXFMT_RGBA8  = 0,
    K93_GLES_PIXFMT_BGRA8  = 1,
    K93_GLES_PIXFMT_RGB565 = 2
} K93GLESPixelFormatC;

typedef struct K93GLESRectD {
    double x;
    double y;
    double width;
    double height;
} K93GLESRectD;

/* Returns bytes per pixel (4 for RGBA8/BGRA8, 2 for RGB565, 0 if invalid). */
size_t k93_gles_bytes_per_pixel(int pixel_format);

/* Returns GL_UNPACK_ALIGNMENT (4 for RGBA8/BGRA8, 2 for RGB565, 0 if invalid). */
int k93_gles_unpack_alignment(int pixel_format);

/*
 * Computes the exact OpenGL NDC scale factors (sx, sy) used by
 * K93GLESFramebufferRenderer -renderInViewportSize:.
 */
void k93_gles_compute_viewport_scale(int fb_width,
                                     int fb_height,
                                     double vp_width,
                                     double vp_height,
                                     int fit_aspect,
                                     double zoom_scale,
                                     double *out_sx,
                                     double *out_sy);

/*
 * Computes the exact UIKit-coordinate rendered content rect inside `bounds`
 * matching -renderInViewportSize: for aspect-fit + zoomScale + panOffset.
 * Returns {0, 0, 0, 0} if `bounds` has non-positive or non-finite dimensions.
 */
K93GLESRectD k93_gles_rendered_content_rect(K93GLESRectD bounds,
                                            int fb_width,
                                            int fb_height,
                                            int fit_aspect,
                                            double zoom_scale,
                                            double pan_x,
                                            double pan_y);

/*
 * Prepares tightly packed pixel rows for glTexSubImage2D (OpenGL ES 2.0 lacks
 * GL_UNPACK_ROW_LENGTH). When stride_bytes == row_bytes (or 0), returns `pixels`
 * directly with zero copy and zero allocation. When stride_bytes > row_bytes,
 * packs rows into *io_scratch_buf, growing via realloc only when needed.
 *
 * Returns:
 *   0  on success (*out_upload_ptr points to uploadable tightly-packed rows)
 *  -1  on invalid arguments / stride_bytes < row_bytes / integer overflow
 *  -2  on allocation failure (preserves existing *io_scratch_buf / *io_scratch_cap)
 */
int k93_gles_pack_dirty_rows(const void *pixels,
                             size_t row_bytes,
                             size_t height,
                             size_t stride_bytes,
                             uint8_t **io_scratch_buf,
                             size_t *io_scratch_cap,
                             const void **out_upload_ptr);

#ifdef __cplusplus
}
#endif

#endif /* K93_GLES_FRAMEBUFFER_MATH_H */
