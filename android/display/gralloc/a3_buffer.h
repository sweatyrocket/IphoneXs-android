// A3 gralloc buffer layout shared by a3-allocator, mapper.a3.so, a3-composer
// and Mesa's u_gralloc_a3.  One dma-buf (memfd in the VM):
//   [0, metaOffset)                     pixel planes (dataOffset is 0)
//   [metaOffset, metaOffset+4096)       A3SharedMeta (mutable, cross-process)
//   [metaOffset+4096, +reserved)        client reserved region (getReservedRegion)
// metaOffset is 16 KiB aligned.  Version 1 put the metadata first and the
// pixels at 16 KiB; Mesa asahi ignores a non-zero offset when the GPU writes
// a linear imported image (glTexSubImage2D landed 16 KiB early, R10.1 icons).
// Immutable geometry travels in the native handle ints (A3HandleInts).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define A3_GRALLOC_MAGIC 0x42473341u /* 'A3GB' */
#define A3_GRALLOC_VERSION 2u
#define A3_META_SIZE 4096u
#define A3_PAGE 16384u
#define A3_MAX_PLANES 3

/* android.hardware.graphics.common.PixelFormat values used here. */
enum {
    A3_PF_RGBA_8888 = 1, A3_PF_RGBX_8888 = 2, A3_PF_RGB_888 = 3, A3_PF_RGB_565 = 4,
    A3_PF_BGRA_8888 = 5, A3_PF_YCRCB_420_SP = 0x11, A3_PF_RGBA_FP16 = 0x16,
    A3_PF_BLOB = 0x21, A3_PF_IMPLEMENTATION_DEFINED = 0x22, A3_PF_YCBCR_420_888 = 0x23,
    A3_PF_RGBA_1010102 = 0x2b, A3_PF_R_8 = 0x38, A3_PF_YV12 = 0x32315659,
};

struct A3Plane {
    uint32_t offset;     /* from dataOffset */
    uint32_t stride;     /* bytes */
    uint32_t width;      /* samples */
    uint32_t height;     /* samples */
    uint32_t sampleBits; /* sample increment in bits */
    uint32_t hsub, vsub;
    uint32_t size;       /* bytes */
};

/* Immutable, in native_handle ints (all 32-bit words). */
struct A3HandleInts {
    uint32_t magic, version;
    uint32_t width, height, layerCount;
    int32_t format;        /* resolved format (IMPLEMENTATION_DEFINED -> RGBA_8888) */
    int32_t formatRequested;
    uint32_t usageLo, usageHi;
    uint32_t stridePx;     /* stride in pixels for plane 0 (0 for BLOB/YUV) */
    uint32_t sizeLo, sizeHi;
    uint32_t idLo, idHi;
    uint32_t dataOffset, reservedSize;
    uint32_t planeCount;
    struct A3Plane planes[A3_MAX_PLANES];
};
#define A3_HANDLE_NUM_INTS (sizeof(struct A3HandleInts) / sizeof(int32_t))

/* Mutable metadata shared through the memfd. */
struct A3SharedMeta {
    uint32_t magic;
    int32_t dataspace;
    int32_t blendMode;
    uint32_t hasSmpte2086, hasCta861_3;
    float smpte2086[10]; /* rx,ry,gx,gy,bx,by,wx,wy,maxLum,minLum */
    float cta861_3[2];   /* maxContentLight, maxFrameAverageLight */
    char name[128];
};

static inline uint32_t a3_align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

/* Bytes per pixel for single-plane RGB-ish formats; 0 if not single-plane. */
static inline uint32_t a3_bpp(int32_t f)
{
    switch (f) {
    case A3_PF_RGBA_8888: case A3_PF_RGBX_8888: case A3_PF_BGRA_8888:
    case A3_PF_RGBA_1010102: return 4;
    case A3_PF_RGBA_FP16: return 8;
    case A3_PF_RGB_888: return 3;
    case A3_PF_RGB_565: return 2;
    case A3_PF_R_8: return 1;
    default: return 0;
    }
}

/* Fills geometry for a supported format.  Returns 0 or -1 (unsupported). */
static inline int a3_layout(struct A3HandleInts *h, uint32_t reserved)
{
    uint32_t w = h->width, ht = h->height * (h->layerCount ? h->layerCount : 1);
    int32_t f = h->format;
    uint32_t bpp = a3_bpp(f);
    h->planeCount = 0;
    memset(h->planes, 0, sizeof(h->planes));
    uint64_t total;
    if (bpp) {
        uint32_t stride = a3_align(w * bpp, 64);
        h->stridePx = stride / bpp;
        h->planes[0] = (struct A3Plane){0, stride, w, ht, bpp * 8, 1, 1, stride * ht};
        h->planeCount = 1;
        total = (uint64_t)stride * ht;
    } else if (f == A3_PF_BLOB) {
        h->stridePx = 0;
        h->planes[0] = (struct A3Plane){0, w, w, 1, 8, 1, 1, w};
        h->planeCount = 1;
        total = w;
    } else if (f == A3_PF_YCBCR_420_888 || f == A3_PF_YCRCB_420_SP) {
        /* NV12 (YCbCr_420_888) / NV21 (YCrCb_420_SP): Y then interleaved chroma. */
        uint32_t ys = a3_align(w, 64), cs = ys;
        uint32_t ysize = ys * ht, csize = cs * ((ht + 1) / 2);
        h->stridePx = 0;
        h->planes[0] = (struct A3Plane){0, ys, w, ht, 8, 1, 1, ysize};
        h->planes[1] = (struct A3Plane){ysize, cs, (w + 1) / 2, (ht + 1) / 2, 16, 2, 2, csize};
        h->planeCount = 2;
        total = (uint64_t)ysize + csize;
    } else if (f == A3_PF_YV12) {
        /* YV12: Y, Cr, Cb; strides 16-aligned per the Android definition. */
        uint32_t ys = a3_align(w, 16), cs = a3_align(ys / 2, 16);
        uint32_t ch = (ht + 1) / 2, ysize = ys * ht, csize = cs * ch;
        h->stridePx = ys;
        h->planes[0] = (struct A3Plane){0, ys, w, ht, 8, 1, 1, ysize};
        h->planes[1] = (struct A3Plane){ysize, cs, (w + 1) / 2, ch, 8, 2, 2, csize};
        h->planes[2] = (struct A3Plane){ysize + csize, cs, (w + 1) / 2, ch, 8, 2, 2, csize};
        h->planeCount = 3;
        total = (uint64_t)ysize + 2ull * csize;
    } else {
        return -1;
    }
    if (total == 0 || total > (1ull << 30))
        return -1;
    h->reservedSize = reserved;
    h->dataOffset = 0;
    uint64_t size = (uint64_t)a3_align((uint32_t)total, A3_PAGE) + a3_align(A3_META_SIZE + reserved, A3_PAGE);
    h->sizeLo = (uint32_t)size;
    h->sizeHi = (uint32_t)(size >> 32);
    return 0;
}

static inline uint64_t a3_size(const struct A3HandleInts *h)
{
    return ((uint64_t)h->sizeHi << 32) | h->sizeLo;
}
/* Where A3SharedMeta starts (after the pixel planes). */
static inline uint64_t a3_meta_offset(const struct A3HandleInts *h)
{
    return a3_size(h) - a3_align(A3_META_SIZE + h->reservedSize, A3_PAGE);
}
static inline uint64_t a3_usage(const struct A3HandleInts *h)
{
    return ((uint64_t)h->usageHi << 32) | h->usageLo;
}
static inline uint64_t a3_id(const struct A3HandleInts *h)
{
    return ((uint64_t)h->idHi << 32) | h->idLo;
}
