#!/usr/bin/env python3
"""
Generate crisp 4x supersampled RGB PNG app icons for K93KitDemo:
  - resources/Icon-76.png    (76x76, iPad non-Retina / iPad 2)
  - resources/Icon-76@2x.png (152x152, iPad Retina)
  - resources/Icon-60@2x.png (120x120, iPhone Retina)

Design: Precision hardware appliance module grid on deep archival slate with
crisp hairline bezel, warm ivory telemetry modules, and amber-terracotta
active core indicator. Pure Python standard library only.
"""

import math
import os
import struct
import zlib


def clamp(v, lo, hi):
    return lo if v < lo else (hi if v > hi else v)


def smoothstep(edge0, edge1, x):
    t = clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    return a + (b - a) * t


def blend(bg, fg, alpha):
    a = clamp(alpha, 0.0, 1.0)
    return (
        bg[0] * (1.0 - a) + fg[0] * a,
        bg[1] * (1.0 - a) + fg[1] * a,
        bg[2] * (1.0 - a) + fg[2] * a,
    )


def sdf_rounded_box(px, py, cx, cy, hw, hh, r):
    qx = abs(px - cx) - hw + r
    qy = abs(py - cy) - hh + r
    outside = math.hypot(max(qx, 0.0), max(qy, 0.0))
    inside = min(max(qx, qy), 0.0)
    return outside + inside - r


def sdf_segment(px, py, ax, ay, bx, by):
    pax = px - ax
    pay = py - ay
    bax = bx - ax
    bay = by - ay
    denom = bax * bax + bay * bay
    h = clamp((pax * bax + pay * bay) / denom, 0.0, 1.0) if denom > 1e-12 else 0.0
    return math.hypot(pax - bax * h, pay - bay * h)


def sample_icon(u, v):
    # Deep archival slate background gradient with subtle top specular lift
    r_bg = lerp(30.0, 18.0, v)
    g_bg = lerp(47.0, 30.0, v)
    b_bg = lerp(65.0, 44.0, v)
    dist_top = math.hypot(u - 0.5, v - 0.25)
    lift = max(0.0, 1.0 - dist_top * 1.25) ** 2
    col = (r_bg + 16.0 * lift, g_bg + 22.0 * lift, b_bg + 28.0 * lift)

    # Outer precision bezel hairline
    frame_d = abs(sdf_rounded_box(u, v, 0.5, 0.5, 0.435, 0.435, 0.09)) - 0.0055
    if frame_d < 0.01:
        a = 1.0 - smoothstep(-0.003, 0.004, frame_d)
        col = blend(col, (176.0, 204.0, 228.0), a * 0.28)

    # Inner appliance chassis plate
    plate_d = sdf_rounded_box(u, v, 0.5, 0.5, 0.365, 0.365, 0.062)
    if plate_d < 0.01:
        a = 1.0 - smoothstep(-0.003, 0.004, plate_d)
        plate_col = (
            lerp(42.0, 31.0, v),
            lerp(62.0, 47.0, v),
            lerp(82.0, 64.0, v),
        )
        col = blend(col, plate_col, a)

    # Top-left wide dashboard telemetry card (2x1 module)
    tl_d = sdf_rounded_box(u, v, 0.382, 0.335, 0.175, 0.105, 0.032)
    if tl_d < 0.01:
        a = 1.0 - smoothstep(-0.003, 0.004, tl_d)
        col = blend(col, (242.0, 238.0, 228.0), a)

        # Sparkline waveform inside telemetry card
        pts = [
            (0.245, 0.370),
            (0.295, 0.348),
            (0.340, 0.362),
            (0.392, 0.305),
            (0.445, 0.326),
            (0.515, 0.285),
        ]
        min_seg = 1.0
        for i in range(len(pts) - 1):
            d = sdf_segment(u, v, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1])
            if d < min_seg:
                min_seg = d
        line_d = min_seg - 0.013
        if line_d < 0.008:
            la = (1.0 - smoothstep(-0.003, 0.004, line_d)) * a
            col = blend(col, (34.0, 118.0, 138.0), la)

    # Top-right terracotta/amber status core tile (1x1 module)
    tr_d = sdf_rounded_box(u, v, 0.692, 0.335, 0.102, 0.105, 0.032)
    if tr_d < 0.01:
        a = 1.0 - smoothstep(-0.003, 0.004, tr_d)
        accent_col = (
            lerp(222.0, 194.0, clamp((v - 0.23) / 0.21, 0.0, 1.0)),
            lerp(108.0, 82.0, clamp((v - 0.23) / 0.21, 0.0, 1.0)),
            lerp(70.0, 52.0, clamp((v - 0.23) / 0.21, 0.0, 1.0)),
        )
        col = blend(col, accent_col, a)
        # Crisp white power ring inside accent tile
        ring_d = abs(math.hypot(u - 0.692, v - 0.335) - 0.044) - 0.010
        if ring_d < 0.008:
            ra = (1.0 - smoothstep(-0.003, 0.004, ring_d)) * a
            col = blend(col, (250.0, 246.0, 238.0), ra)

    # Bottom-left dark terminal tile (1x1 module)
    bl_d = sdf_rounded_box(u, v, 0.308, 0.625, 0.102, 0.145, 0.032)
    if bl_d < 0.01:
        a = 1.0 - smoothstep(-0.003, 0.004, bl_d)
        col = blend(col, (22.0, 32.0, 44.0), a)
        # Terminal prompt chevron ">" and cursor bar "_"
        c1 = sdf_segment(u, v, 0.250, 0.560, 0.292, 0.592) - 0.011
        c2 = sdf_segment(u, v, 0.292, 0.592, 0.250, 0.624) - 0.011
        c3 = sdf_segment(u, v, 0.312, 0.624, 0.365, 0.624) - 0.011
        cd = min(c1, c2, c3)
        if cd < 0.008:
            ca = (1.0 - smoothstep(-0.003, 0.004, cd)) * a
            col = blend(col, (104.0, 214.0, 178.0), ca)
        # Lower status bar line
        bar_d = sdf_rounded_box(u, v, 0.308, 0.708, 0.062, 0.012, 0.006)
        if bar_d < 0.008:
            ba = (1.0 - smoothstep(-0.003, 0.004, bar_d)) * a
            col = blend(col, (124.0, 152.0, 178.0), ba * 0.75)

    # Bottom-right glass kit module card (2x1 vertical-tall module)
    br_d = sdf_rounded_box(u, v, 0.618, 0.625, 0.175, 0.145, 0.032)
    if br_d < 0.01:
        a = 1.0 - smoothstep(-0.003, 0.004, br_d)
        col = blend(col, (232.0, 236.0, 240.0), a)
        # Three precision horizontal hardware rack bars
        bar_specs = [
            (0.555, 0.125, (44.0, 74.0, 102.0)),
            (0.625, 0.105, (64.0, 134.0, 148.0)),
            (0.695, 0.125, (92.0, 108.0, 124.0)),
        ]
        for by, bw, bcol in bar_specs:
            cx = 0.482 + bw
            bd = sdf_rounded_box(u, v, cx, by, bw, 0.017, 0.008)
            if bd < 0.008:
                ba = (1.0 - smoothstep(-0.003, 0.004, bd)) * a
                col = blend(col, bcol, ba * 0.92)

    return col


def png_chunk(chunk_type, data):
    crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)


def render_png(size, out_path, ss=4):
    raw = bytearray()
    inv_size = 1.0 / size
    inv_ss = 1.0 / ss
    inv_ss2 = 1.0 / (ss * ss)
    offsets = [(i + 0.5) * inv_ss for i in range(ss)]

    for y in range(size):
        raw.append(0)
        for x in range(size):
            sr = sg = sb = 0.0
            for oy in offsets:
                v = (y + oy) * inv_size
                for ox in offsets:
                    u = (x + ox) * inv_size
                    r, g, b = sample_icon(u, v)
                    sr += r
                    sg += g
                    sb += b
            raw.append(int(clamp(round(sr * inv_ss2), 0, 255)))
            raw.append(int(clamp(round(sg * inv_ss2), 0, 255)))
            raw.append(int(clamp(round(sb * inv_ss2), 0, 255)))

    ihdr = struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=9)
    png = b"\x89PNG\r\n\x1a\n"
    png += png_chunk(b"IHDR", ihdr)
    png += png_chunk(b"IDAT", idat)
    png += png_chunk(b"IEND", b"")

    with open(out_path, "wb") as f:
        f.write(png)
    print(f"Generated {out_path} ({size}x{size} RGB PNG, {len(png)} bytes)")


def main():
    out_dir = os.path.dirname(os.path.abspath(__file__))
    targets = [
        ("Icon-76.png", 76),
        ("Icon-76@2x.png", 152),
        ("Icon-60@2x.png", 120),
    ]
    for name, sz in targets:
        render_png(sz, os.path.join(out_dir, name), ss=4)


if __name__ == "__main__":
    main()
