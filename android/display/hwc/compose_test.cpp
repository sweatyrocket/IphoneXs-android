// Host test for compose.h: per-pixel results against a float reference
// (premultiplied "over", plane alpha, channel order, opaque, solid colour,
// clipping offsets, bilinear identity), and the time of a home-screen-like
// frame at the iPhone XS size.  c++ -O2 -std=c++17 compose_test.cpp
#include "compose.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

using namespace a3c;

static int fails = 0;

static void ch(uint32_t p, float c[4])  // 0xAARRGGBB -> a,r,g,b in 0..255
{
    c[0] = float(p >> 24), c[1] = float((p >> 16) & 255), c[2] = float((p >> 8) & 255),
    c[3] = float(p & 255);
}

static uint32_t refOver(uint32_t s, uint32_t d, float pa, bool opaque)
{
    float cs[4], cd[4], o[4];
    ch(s, cs), ch(d, cd);
    if (opaque)
        cs[0] = 255;
    for (float& v : cs)
        v *= pa;
    for (int i = 0; i < 4; i++)
        o[i] = cs[i] + cd[i] * (255.0f - cs[0]) / 255.0f;
    uint32_t r = 0;
    for (int i = 0; i < 4; i++)
        r = (r << 8) | uint32_t(std::lround(std::min(o[i], 255.0f)));
    return r;
}

static void expectNear(uint32_t got, uint32_t want, const char* what, int tol, int bits = 32)
{
    for (int sh = 0; sh < bits; sh += 8) {
        int g = (got >> sh) & 255, w = (want >> sh) & 255;
        if (std::abs(g - w) > tol) {
            if (fails++ < 10)
                printf("FAIL %s: got %08x want %08x\n", what, got, want);
            return;
        }
    }
}

static uint32_t premul(std::mt19937& rng)
{
    uint32_t a = rng() % 256, r = rng() % (a + 1), g = rng() % (a + 1), b = rng() % (a + 1);
    return a << 24 | r << 16 | g << 8 | b;
}

int main()
{
    std::mt19937 rng(321);
    // 1. pixel-level: random premultiplied src over random dst, both orders,
    // plane alpha, opaque.
    for (int iter = 0; iter < 20000; iter++) {
        uint32_t s = premul(rng), d = 0xff000000u | (rng() & 0xffffff);
        const bool abgr = iter & 1, opaque = (iter % 7) == 0;
        const uint32_t pa = (iter % 3) ? 256 : rng() % 257;
        uint32_t src = abgr ? toArgb(s, Src::ABGR) : s;  // toArgb is its own inverse
        uint32_t buf = d;
        Layer l;
        l.x0 = 0, l.y0 = 0, l.x1 = 1, l.y1 = 1;
        l.px = reinterpret_cast<const uint8_t*>(&src), l.stride = 4;
        l.order = abgr ? Src::ABGR : Src::ARGB, l.opaque = opaque, l.alpha = pa;
        composeRows(reinterpret_cast<uint8_t*>(&buf), 4, {l}, 0, 1);
        // The scanout is XRGB: only colour channels matter on screen.
        expectNear(buf, refOver(s, d, float(pa) / 256.0f, opaque), "over", 2, 24);
    }
    // 2. solid colour layer
    for (int iter = 0; iter < 2000; iter++) {
        uint32_t c = premul(rng), d = 0xff000000u | (rng() & 0xffffff), buf = d;
        Layer l;
        l.x1 = l.y1 = 1, l.color = c;
        composeRows(reinterpret_cast<uint8_t*>(&buf), 4, {l}, 0, 1);
        expectNear(buf, (c >> 24) == 255 ? c : refOver(c, d, 1.0f, false), "color", 2);
    }
    // 3. offsets/clipping: a 4x3 source at (2,1) of a 8x5 screen, sx/sy 1.
    {
        uint32_t src[4 * 3], scr[8 * 5];
        for (int i = 0; i < 12; i++)
            src[i] = 0xff000000u | uint32_t(i);
        for (uint32_t& p : scr)
            p = 0xff123456u;
        Layer l;
        l.x0 = 2, l.y0 = 1, l.x1 = 5, l.y1 = 3, l.sx = 1, l.sy = 1;
        l.px = reinterpret_cast<const uint8_t*>(src), l.stride = 16, l.order = Src::ARGB;
        composeRows(reinterpret_cast<uint8_t*>(scr), 32, {l}, 0, 5);
        for (int y = 0; y < 5; y++)
            for (int x = 0; x < 8; x++) {
                bool in = x >= 2 && x < 5 && y >= 1 && y < 3;
                uint32_t want = in ? src[(1 + y - 1) * 4 + 1 + x - 2] : 0xff123456u;
                expectNear(scr[y * 8 + x], want, "clip", 0);
            }
    }
    // 4. bilinear at scale 1 reproduces the source.
    {
        std::vector<uint32_t> src(37 * 23), out(37 * 23);
        for (uint32_t& p : src)
            p = premul(rng);
        scaleRows(reinterpret_cast<const uint8_t*>(src.data()), 37 * 4, 37, 23, Src::ARGB, false,
                  0, 0, 37, 23, out.data(), 37, 23, 0, 23);
        for (size_t i = 0; i < src.size(); i++)
            expectNear(out[i], src[i], "scale1", 1);
    }
    // 5. home-screen-like frame: opaque wallpaper, a full-screen launcher
    // layer that is mostly transparent, two bars.
    const int W = 1125, H = 2436;
    std::vector<uint32_t> screen(size_t(W) * H), wall(size_t(W) * H), launcher(size_t(W) * H),
            bar(size_t(W) * 69);
    for (uint32_t& p : wall)
        p = 0xff000000u | (rng() & 0xffffff);
    for (size_t i = 0; i < launcher.size(); i++)
        launcher[i] = (i % 9 == 0) ? premul(rng) : 0;
    for (uint32_t& p : bar)
        p = premul(rng);
    std::vector<Layer> ls(4);
    ls[0].x1 = W, ls[0].y1 = H, ls[0].px = reinterpret_cast<uint8_t*>(wall.data());
    ls[0].stride = W * 4, ls[0].order = Src::ARGB, ls[0].opaque = true;
    ls[1] = ls[0], ls[1].px = reinterpret_cast<uint8_t*>(launcher.data()), ls[1].opaque = false;
    ls[1].order = Src::ABGR;
    ls[2].x1 = W, ls[2].y1 = 69, ls[2].px = reinterpret_cast<uint8_t*>(bar.data());
    ls[2].stride = W * 4, ls[2].order = Src::ABGR;
    ls[3] = ls[2], ls[3].y0 = H - 69, ls[3].y1 = H, ls[3].sy = 0;
    auto t0 = std::chrono::steady_clock::now();
    const int frames = 20;
    for (int f = 0; f < frames; f++)
        composeRows(reinterpret_cast<uint8_t*>(screen.data()), W * 4, ls, 0, H);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
    printf("frame %dx%d, 4 layers, 1 thread: %.2f ms\n", W, H, ms);
    printf(fails ? "FAILED %d\n" : "PASS\n", fails);
    return fails != 0;
}
