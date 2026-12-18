#ifndef K93_THEME_TOKENS_H
#define K93_THEME_TOKENS_H

#include <stdint.h>

/*
 * Pure C99 WCAG 2.1 AA/AAA specular glass and semantic token table for
 * K93ApplianceKit v1.1.0 (1024x768 1x IPS LCD, iPad 2 / iOS 8.4.1).
 *
 * Shared directly by src/ui/K93Theme.m and host C99 WCAG unit tests so
 * production constants and mathematical contrast proofs never drift.
 * Zero UIKit, Foundation, or <math.h> (-lm) dependencies.
 *
 * All 5 IPS LCD themes:
 *   0: Day Paper
 *   1: Warm Sepia
 *   2: E-Ink
 *   3: Night IPS
 *   4: Warm Night
 */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t rgb;   /* 0xRRGGBB */
    float    alpha; /* 0.0f .. 1.0f */
} K93RGBA;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} K93RGB8;

typedef struct {
    int          mode_index;
    const char  *name;
    int          is_dark;                   /* 0 = light, 1 = dark */
    int          is_eink;                   /* 1 = E-Ink (disables glass translucency & frost) */

    uint32_t     canvas_rgb;
    uint32_t     elevated_rgb;
    uint32_t     hairline_rgb;
    uint32_t     page_text_rgb;

    K93RGBA      capsule_fill;
    K93RGBA      sheet_fill;
    uint32_t     reduce_transparency_rgb;   /* opaque @ 1.0f */

    K93RGBA      specular_top;
    K93RGBA      specular_bottom;
    K93RGBA      outer_border;

    uint32_t     primary_on_glass_rgb;
    uint32_t     secondary_on_glass_rgb;
    uint32_t     accent_on_glass_rgb;
    uint32_t     on_accent_button_rgb;
    uint32_t     destructive_on_glass_rgb;
    K93RGBA      active_pill_fill;

    K93RGB8      line_guide_mask_rgb;

    /* Universal K93ApplianceKit semantic tokens */
    uint32_t     successRGB;
    uint32_t     warningRGB;
    uint32_t     dangerRGB;
    uint32_t     infoRGB;
    uint32_t     codeBgRGB;
    uint32_t     codeTextRGB;
    uint32_t     gridLineRGB;
    uint32_t     chartLine1RGB;
    uint32_t     chartLine2RGB;
} K93ThemeTokenSpec;

#define K93_THEME_TOKEN_COUNT 5

#define K93_THEME_ID_DAY        0
#define K93_THEME_ID_SEPIA      1
#define K93_THEME_ID_EINK       2
#define K93_THEME_ID_NIGHT      3
#define K93_THEME_ID_WARM_NIGHT 4

static const K93ThemeTokenSpec kK93ThemeTokenSpecs[K93_THEME_TOKEN_COUNT] = {
    /* 0: Day Paper */
    {
        0, "Day Paper", 0, 0,
        0xF7F5F0u, 0xFCFBF8u, 0xDDD9D0u, 0x1B1B1Du,
        { 0xFFFFFFu, 0.88f }, { 0xFCFBF8u, 0.94f }, 0xF2F0EAu,
        { 0xFFFFFFu, 0.96f }, { 0xFFFFFFu, 0.45f }, { 0x1B1B1Du, 0.16f },
        0x141416u, 0x4A4A50u, 0x0052B4u, 0xFFFFFFu, 0xB81D24u,
        { 0x141416u, 0.09f },
        { 20, 20, 24 },
        0x116633u, 0x8A4700u, 0xB81D24u, 0x0052B4u,
        0xEFECE4u, 0x1B1B1Du, 0xDDD9D0u, 0x0052B4u, 0x8F3A09u
    },
    /* 1: Warm Sepia */
    {
        1, "Warm Sepia", 0, 0,
        0xF3E9D2u, 0xFAF2DFu, 0xD7C9B0u, 0x3B2D1Fu,
        { 0xFCF6E8u, 0.90f }, { 0xFAF2DFu, 0.95f }, 0xEFE3C8u,
        { 0xFFFDF7u, 0.94f }, { 0xFFFDF7u, 0.40f }, { 0x4A3724u, 0.22f },
        0x2D2014u, 0x5A4632u, 0x8F3A09u, 0xFFFDF7u, 0xA8201Au,
        { 0x3B2D1Fu, 0.10f },
        { 42, 30, 18 },
        0x1A6030u, 0x7E4600u, 0xA8201Au, 0x184F8Cu,
        0xE6DAC2u, 0x2D2014u, 0xD7C9B0u, 0x8F3A09u, 0x184F8Cu
    },
    /* 2: E-Ink */
    {
        2, "E-Ink", 0, 1,
        0xFFFFFFu, 0xF5F5F5u, 0xCCCCCCu, 0x000000u,
        { 0xFFFFFFu, 0.96f }, { 0xFFFFFFu, 0.98f }, 0xFFFFFFu,
        { 0xFFFFFFu, 1.00f }, { 0xE5E5E5u, 0.60f }, { 0x000000u, 0.48f },
        0x000000u, 0x333333u, 0x000000u, 0xFFFFFFu, 0x990000u,
        { 0x000000u, 0.12f },
        { 0, 0, 0 },
        0x0E5A2Au, 0x7A3E00u, 0x990000u, 0x003D8Fu,
        0xEAEAEAu, 0x000000u, 0xCCCCCCu, 0x000000u, 0x4A4A4Au
    },
    /* 3: Night IPS */
    {
        3, "Night IPS", 1, 0,
        0x111418u, 0x191E25u, 0x2B313Bu, 0xE4E8EEu,
        { 0x1D222Au, 0.90f }, { 0x191E25u, 0.95f }, 0x1C2128u,
        { 0xFFFFFFu, 0.24f }, { 0xFFFFFFu, 0.08f }, { 0x000000u, 0.72f },
        0xEEF2F7u, 0xA6B1BFu, 0x6EAEFFu, 0x09101Au, 0xFF7575u,
        { 0xFFFFFFu, 0.13f },
        { 5, 7, 10 },
        0x4FD685u, 0xF2B84Bu, 0xFF7575u, 0x6EAEFFu,
        0x222730u, 0xEEF2F7u, 0x2B313Bu, 0x6EAEFFu, 0x4FD685u
    },
    /* 4: Warm Night */
    {
        4, "Warm Night", 1, 0,
        0x16120Eu, 0x201A15u, 0x332B23u, 0xE6D8C5u,
        { 0x251E18u, 0.90f }, { 0x201A15u, 0.95f }, 0x241D17u,
        { 0xFFE8CCu, 0.22f }, { 0xFFE8CCu, 0.07f }, { 0x080604u, 0.75f },
        0xF2E6D6u, 0xB8A690u, 0xEE9850u, 0x1A1109u, 0xF57C73u,
        { 0xFFE4C4u, 0.13f },
        { 8, 6, 4 },
        0x76D48Au, 0xF0BA5Cu, 0xF57C73u, 0x82B8F2u,
        0x27201Au, 0xF2E6D6u, 0x332B23u, 0xEE9850u, 0x76D48Au
    }
};

/*
 * Exact pure-C99 sRGB transfer function without requiring <math.h> / -lm.
 * For c > 0.04045, computes t^2.4 = t^2 * t^(2/5) via 18 Newton iterations
 * solving y^5 = t^2, accurate to IEEE-754 double machine precision (~1e-15).
 */
static inline double k93_wcag_srgb_channel_to_linear(double c) {
    if (c <= 0.0) {
        return 0.0;
    }
    if (c >= 1.0) {
        return 1.0;
    }
    if (c <= 0.04045) {
        return c / 12.92;
    }
    double t = (c + 0.055) / 1.055;
    double t2 = t * t;
    double y = 0.5 + 0.5 * t;
    for (int i = 0; i < 18; i++) {
        double y2 = y * y;
        double y4 = y2 * y2;
        y = 0.8 * y + 0.2 * (t2 / y4);
    }
    return t2 * y;
}

static inline double k93_wcag_relative_luminance_f(double r, double g, double b) {
    double rl = k93_wcag_srgb_channel_to_linear(r);
    double gl = k93_wcag_srgb_channel_to_linear(g);
    double bl = k93_wcag_srgb_channel_to_linear(b);
    return 0.2126 * rl + 0.7152 * gl + 0.0722 * bl;
}

static inline double k93_wcag_relative_luminance(uint32_t rgb) {
    double r = (double)((rgb >> 16) & 0xFFu) / 255.0;
    double g = (double)((rgb >> 8) & 0xFFu) / 255.0;
    double b = (double)(rgb & 0xFFu) / 255.0;
    return k93_wcag_relative_luminance_f(r, g, b);
}

static inline double k93_wcag_contrast_from_lum(double lum_a, double lum_b) {
    double hi = (lum_a > lum_b) ? lum_a : lum_b;
    double lo = (lum_a > lum_b) ? lum_b : lum_a;
    return (hi + 0.05) / (lo + 0.05);
}

static inline double k93_wcag_contrast_ratio(uint32_t rgb_a, uint32_t rgb_b) {
    return k93_wcag_contrast_from_lum(
        k93_wcag_relative_luminance(rgb_a),
        k93_wcag_relative_luminance(rgb_b));
}

static inline double k93_wcag_contrast_over_glass(uint32_t fg_rgb,
                                                  K93RGBA surface,
                                                  uint32_t backdrop_rgb) {
    double a = (double)surface.alpha;
    if (a < 0.0) a = 0.0;
    if (a > 1.0) a = 1.0;

    double sr = (double)((surface.rgb >> 16) & 0xFFu) / 255.0;
    double sg = (double)((surface.rgb >> 8) & 0xFFu) / 255.0;
    double sb = (double)(surface.rgb & 0xFFu) / 255.0;

    double br = (double)((backdrop_rgb >> 16) & 0xFFu) / 255.0;
    double bg = (double)((backdrop_rgb >> 8) & 0xFFu) / 255.0;
    double bb = (double)(backdrop_rgb & 0xFFu) / 255.0;

    double lum_bg = k93_wcag_relative_luminance_f(
        a * sr + (1.0 - a) * br,
        a * sg + (1.0 - a) * bg,
        a * sb + (1.0 - a) * bb);
    double lum_fg = k93_wcag_relative_luminance(fg_rgb);
    return k93_wcag_contrast_from_lum(lum_fg, lum_bg);
}

static inline double k93_wcag_worst_case_on_glass(uint32_t fg_rgb,
                                                  K93RGBA surface,
                                                  uint32_t canvas_rgb) {
    double c_canvas = k93_wcag_contrast_over_glass(fg_rgb, surface, canvas_rgb);
    double c_black  = k93_wcag_contrast_over_glass(fg_rgb, surface, 0x000000u);
    double c_white  = k93_wcag_contrast_over_glass(fg_rgb, surface, 0xFFFFFFu);
    double wc = c_canvas;
    if (c_black < wc) wc = c_black;
    if (c_white < wc) wc = c_white;
    return wc;
}

#ifdef __cplusplus
}
#endif

#endif /* K93_THEME_TOKENS_H */
