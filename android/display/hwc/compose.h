// CPU layer composition for a3-composer (DEVICE composition): blends
// SurfaceFlinger's layers straight into the XRGB8888 KMS scanout, so
// SurfaceFlinger skips its software-GPU (SwiftShader) pass.
//
// Pixels: KMS XRGB8888 and BGRA_8888 buffers are 0xAARRGGBB as uint32
// (memory B,G,R,A); RGBA/RGBX_8888 buffers are 0xAABBGGRR (memory R,G,B,A).
// Android layer buffers are premultiplied.  Header-only, no Android
// dependencies, so the host test (compose_test.cpp) builds the same code.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <vector>

namespace a3c {

enum class Src { ARGB, ABGR };  // uint32 channel order of a source buffer

struct Layer {
    // Destination rectangle on the screen (already intersected with it).
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    // Buffer layers: pixel (x, y) of the destination reads source pixel
    // (sx + x - x0, sy + y - y0); 1:1, scaling is done beforehand (scale()).
    const uint8_t* px = nullptr;
    size_t stride = 0;  // bytes
    int sx = 0, sy = 0;
    Src order = Src::ABGR;
    bool opaque = false;  // blend NONE or an X format: ignore source alpha
    // Solid colour layers (px == nullptr): premultiplied 0xAARRGGBB.
    uint32_t color = 0;
    uint32_t alpha = 256;  // plane alpha, 0..256
};

static inline uint32_t toArgb(uint32_t p, Src o)
{
    if (o == Src::ARGB)
        return p;
    return (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu);
}

// d = s + d * (255 - sa) / 255 on all four channels (premultiplied over).
static inline uint32_t over(uint32_t s, uint32_t d)
{
    const uint32_t inv = 255 - (s >> 24);
    uint32_t rb = (d & 0x00ff00ffu) * inv + 0x00800080u;
    rb = ((rb + ((rb >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
    uint32_t ag = ((d >> 8) & 0x00ff00ffu) * inv + 0x00800080u;
    ag = (ag + ((ag >> 8) & 0x00ff00ffu)) & 0xff00ff00u;
    return s + (rb | ag);
}

// Scales all four channels of p by a/256.
static inline uint32_t mulAlpha(uint32_t p, uint32_t a)
{
    const uint32_t rb = (((p & 0x00ff00ffu) * a) >> 8) & 0x00ff00ffu;
    const uint32_t ag = (((p >> 8) & 0x00ff00ffu) * a) & 0xff00ff00u;
    return rb | ag;
}

// Composes rows [r0, r1) of the screen: clears what no opaque layer covers
// first is the caller's job (clear()).  Layers bottom to top.
static inline void composeRows(uint8_t* dst, size_t pitch, const std::vector<Layer>& layers,
                               int r0, int r1)
{
    for (const Layer& l : layers) {
        const int y0 = std::max(l.y0, r0), y1 = std::min(l.y1, r1);
        if (y0 >= y1 || l.x0 >= l.x1)
            continue;
        const int w = l.x1 - l.x0;
        for (int y = y0; y < y1; y++) {
            uint32_t* out = reinterpret_cast<uint32_t*>(dst + size_t(y) * pitch) + l.x0;
            if (!l.px) {
                const uint32_t c = l.alpha >= 256 ? l.color : mulAlpha(l.color, l.alpha);
                if ((c >> 24) == 255) {
                    std::fill(out, out + w, c | 0xff000000u);
                } else if (c) {
                    for (int x = 0; x < w; x++)
                        out[x] = over(c, out[x]);
                }
                continue;
            }
            const uint32_t* in = reinterpret_cast<const uint32_t*>(
                    l.px + size_t(l.sy + y - l.y0) * l.stride) + l.sx;
            if (l.alpha >= 256) {
                if (l.opaque) {
                    if (l.order == Src::ARGB) {
                        memcpy(out, in, size_t(w) * 4);
                    } else {
                        for (int x = 0; x < w; x++)
                            out[x] = toArgb(in[x], Src::ABGR);
                    }
                    continue;
                }
                for (int x = 0; x < w; x++) {
                    const uint32_t s = in[x];
                    const uint32_t a = s >> 24;
                    if (a == 255)
                        out[x] = toArgb(s, l.order);
                    else if (a)
                        out[x] = over(toArgb(s, l.order), out[x]);
                }
                continue;
            }
            for (int x = 0; x < w; x++) {
                uint32_t s = toArgb(in[x], l.order);
                if (l.opaque)
                    s |= 0xff000000u;
                s = mulAlpha(s, l.alpha);
                if (s)
                    out[x] = over(s, out[x]);
            }
        }
    }
}

// Fills rows [r0, r1) outside the rectangle (cx0, cy0, cx1, cy1) with black.
static inline void clearRows(uint8_t* dst, size_t pitch, int width, int r0, int r1, int cx0,
                             int cy0, int cx1, int cy1)
{
    for (int y = r0; y < r1; y++) {
        uint32_t* out = reinterpret_cast<uint32_t*>(dst + size_t(y) * pitch);
        if (y < cy0 || y >= cy1 || cx0 >= cx1) {
            memset(out, 0, size_t(width) * 4);
            continue;
        }
        memset(out, 0, size_t(cx0) * 4);
        memset(out + cx1, 0, size_t(width - cx1) * 4);
    }
}

// XRGB8888 rows [r0, r1) of src to XRGB2101010 (the iPhone framebuffer's own
// format, so simpledrm only copies instead of converting every pixel).
static inline void toXrgb2101010(const uint8_t* src, size_t spitch, uint8_t* dst, size_t dpitch,
                                 int width, int r0, int r1)
{
    for (int y = r0; y < r1; y++) {
        const uint32_t* in = reinterpret_cast<const uint32_t*>(src + size_t(y) * spitch);
        uint32_t* out = reinterpret_cast<uint32_t*>(dst + size_t(y) * dpitch);
        for (int x = 0; x < width; x++) {
            const uint32_t p = in[x];
            const uint32_t r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
            out[x] = 0xc0000000u | ((r << 2 | r >> 6) << 20) | ((g << 2 | g >> 6) << 10) |
                     (b << 2 | b >> 6);
        }
    }
}

// (a * (256 - w) + b * w) / 256 per channel.
static inline uint32_t lerp(uint32_t a, uint32_t b, uint32_t w)
{
    const uint32_t iw = 256 - w;
    const uint32_t rb = ((((a & 0x00ff00ffu) * iw) + ((b & 0x00ff00ffu) * w)) >> 8) & 0x00ff00ffu;
    const uint32_t ag = ((((a >> 8) & 0x00ff00ffu) * iw) + (((b >> 8) & 0x00ff00ffu) * w)) & 0xff00ff00u;
    return rb | ag;
}

// Bilinear resample of the source crop (cl, ct, cr, cb in source pixels) to
// a dw x dh premultiplied 0xAARRGGBB image (rows [r0, r1) of it).
static inline void scaleRows(const uint8_t* px, size_t stride, int sw, int sh, Src order,
                             bool opaque, float cl, float ct, float cr, float cb, uint32_t* outImg,
                             int dw, int dh, int r0, int r1)
{
    const float fx = (cr - cl) / float(dw), fy = (cb - ct) / float(dh);
    for (int y = r0; y < r1; y++) {
        float syf = ct + (float(y) + 0.5f) * fy - 0.5f;
        syf = std::min(std::max(syf, 0.0f), float(sh - 1));
        const int sy0 = int(syf), sy1 = std::min(sy0 + 1, sh - 1);
        const uint32_t wy = uint32_t((syf - float(sy0)) * 256.0f);
        const uint32_t* row0 = reinterpret_cast<const uint32_t*>(px + size_t(sy0) * stride);
        const uint32_t* row1 = reinterpret_cast<const uint32_t*>(px + size_t(sy1) * stride);
        uint32_t* out = outImg + size_t(y) * dw;
        for (int x = 0; x < dw; x++) {
            float sxf = cl + (float(x) + 0.5f) * fx - 0.5f;
            sxf = std::min(std::max(sxf, 0.0f), float(sw - 1));
            const int sx0 = int(sxf), sx1 = std::min(sx0 + 1, sw - 1);
            const uint32_t wx = uint32_t((sxf - float(sx0)) * 256.0f);
            const uint32_t top = lerp(row0[sx0], row0[sx1], wx);
            const uint32_t bot = lerp(row1[sx0], row1[sx1], wx);
            uint32_t p = toArgb(lerp(top, bot, wy), order);
            if (opaque)
                p |= 0xff000000u;
            out[x] = p;
        }
    }
}

}  // namespace a3c
