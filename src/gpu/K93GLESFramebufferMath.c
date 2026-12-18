/*
 * K93GLESFramebufferMath.c
 * K93ApplianceKit v1.1.0 - Pure C99 pixel-format metrics, zero-alloc dirty-rect
 * row packing, and aspect-fit / pan / zoom viewport geometry helpers.
 */

#include "gpu/K93GLESFramebufferMath.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

size_t k93_gles_bytes_per_pixel(int pixel_format) {
    switch (pixel_format) {
        case K93_GLES_PIXFMT_RGBA8:
        case K93_GLES_PIXFMT_BGRA8:
            return 4u;
        case K93_GLES_PIXFMT_RGB565:
            return 2u;
        default:
            return 0u;
    }
}

int k93_gles_unpack_alignment(int pixel_format) {
    switch (pixel_format) {
        case K93_GLES_PIXFMT_RGBA8:
        case K93_GLES_PIXFMT_BGRA8:
            return 4;
        case K93_GLES_PIXFMT_RGB565:
            return 2;
        default:
            return 0;
    }
}

void k93_gles_compute_viewport_scale(int fb_width,
                                     int fb_height,
                                     double vp_width,
                                     double vp_height,
                                     int fit_aspect,
                                     double zoom_scale,
                                     double *out_sx,
                                     double *out_sy) {
    double sx = 1.0;
    double sy = 1.0;
    if (fit_aspect &&
        fb_width > 0 && fb_height > 0 &&
        isfinite(vp_width) && isfinite(vp_height) &&
        vp_width > 0.0 && vp_height > 0.0) {
        double vp_aspect = vp_width / vp_height;
        double fb_aspect = (double)fb_width / (double)fb_height;
        if (fb_aspect > vp_aspect) {
            sy = vp_aspect / fb_aspect;
        } else {
            sx = fb_aspect / vp_aspect;
        }
    }

    double zoom = (isfinite(zoom_scale) && zoom_scale > 0.05) ? zoom_scale : 0.05;
    sx *= zoom;
    sy *= zoom;

    if (out_sx) *out_sx = sx;
    if (out_sy) *out_sy = sy;
}

K93GLESRectD k93_gles_rendered_content_rect(K93GLESRectD bounds,
                                            int fb_width,
                                            int fb_height,
                                            int fit_aspect,
                                            double zoom_scale,
                                            double pan_x,
                                            double pan_y) {
    K93GLESRectD zero = { 0.0, 0.0, 0.0, 0.0 };
    if (!isfinite(bounds.x) || !isfinite(bounds.y) ||
        !isfinite(bounds.width) || !isfinite(bounds.height) ||
        bounds.width <= 0.0 || bounds.height <= 0.0) {
        return zero;
    }

    double sx = 1.0;
    double sy = 1.0;
    k93_gles_compute_viewport_scale(fb_width,
                                    fb_height,
                                    bounds.width,
                                    bounds.height,
                                    fit_aspect,
                                    zoom_scale,
                                    &sx,
                                    &sy);

    double px = isfinite(pan_x) ? pan_x : 0.0;
    double py = isfinite(pan_y) ? pan_y : 0.0;

    /*
     * Vertex shader maps quad corners [-1,+1] via:
     *   ndcX = a_pos.x * sx + pan_x
     *   ndcY = a_pos.y * sy + pan_y
     * Converting OpenGL NDC (Y up) to UIKit bounds (Y down):
     *   left   = bounds.x + (( -sx + px + 1.0) * 0.5) * bounds.width
     *   top    = bounds.y + (( 1.0 - (sy + py)) * 0.5) * bounds.height
     *   width  = sx * bounds.width
     *   height = sy * bounds.height
     */
    K93GLESRectD out;
    out.x = bounds.x + (1.0 - sx + px) * 0.5 * bounds.width;
    out.y = bounds.y + (1.0 - sy - py) * 0.5 * bounds.height;
    out.width = sx * bounds.width;
    out.height = sy * bounds.height;
    return out;
}

int k93_gles_pack_dirty_rows(const void *pixels,
                             size_t row_bytes,
                             size_t height,
                             size_t stride_bytes,
                             uint8_t **io_scratch_buf,
                             size_t *io_scratch_cap,
                             const void **out_upload_ptr) {
    if (!pixels || row_bytes == 0u || height == 0u ||
        !io_scratch_buf || !io_scratch_cap || !out_upload_ptr) {
        return -1;
    }

    if (stride_bytes == 0u) {
        stride_bytes = row_bytes;
    }
    if (stride_bytes < row_bytes) {
        return -1;
    }

    if (stride_bytes == row_bytes || height == 1u) {
        *out_upload_ptr = pixels;
        return 0;
    }

    if (height > SIZE_MAX / row_bytes) {
        return -1;
    }
    size_t needed = row_bytes * height;
    if (needed > *io_scratch_cap) {
        uint8_t *grown = (uint8_t *)realloc(*io_scratch_buf, needed);
        if (!grown) {
            return -2;
        }
        *io_scratch_buf = grown;
        *io_scratch_cap = needed;
    }

    const uint8_t *src = (const uint8_t *)pixels;
    uint8_t *dst = *io_scratch_buf;
    for (size_t y = 0u; y < height; ++y) {
        memcpy(dst + y * row_bytes, src + y * stride_bytes, row_bytes);
    }

    *out_upload_ptr = dst;
    return 0;
}
