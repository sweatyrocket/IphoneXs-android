// a3-composer: android.hardware.graphics.composer3.IComposer/default (V3)
// for the A3 boots.  One internal display sized from the KMS mode.  When
// every layer is a plain buffer (RGBA/RGBX/BGRA, no transform, premultiplied
// or opaque) or a solid colour, the layers are DEVICE-composed on the CPU
// straight into the KMS dumb buffer (hwc/compose.h), so SurfaceFlinger skips
// its software-GPU pass; otherwise every layer goes CLIENT and
// presentDisplay copies SurfaceFlinger's client target.  Composition is
// synchronous, so no present/release fences are returned.
#include <aidl/android/hardware/graphics/composer3/BnComposer.h>
#include <aidl/android/hardware/graphics/composer3/BnComposerClient.h>
#include <aidl/android/hardware/graphics/composer3/IComposerCallback.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/log.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/system_properties.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <string>
#include <map>
#include <mutex>
#include <thread>

extern "C" {
#include "kms.h"
}
#include "gralloc/a3_buffer.h"
#include "hwc/compose.h"

using namespace aidl::android::hardware::graphics::composer3;
namespace common = aidl::android::hardware::graphics::common;
using aidl::android::hardware::common::NativeHandle;
using ndk::ScopedAStatus;
using ndk::ScopedFileDescriptor;

#define TAG "a3-composer"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

namespace {

constexpr int64_t kDisplay = 0;
constexpr int32_t kConfig = 0;
constexpr int32_t kVsyncPeriodNs = 16666666;

ScopedAStatus err(int32_t code) { return ScopedAStatus::fromServiceSpecificError(code); }
ScopedAStatus badDisplay() { return err(IComposerClient::EX_BAD_DISPLAY); }
ScopedAStatus unsupported() { return err(IComposerClient::EX_UNSUPPORTED); }

// The OLED panel's brightness (kernel apple_dsi_bl: DCS 0x51, 0..2047, clamped
// up to the panel's minimum unless blanked).  init.d321.rc hands both files
// to the composer's user.
constexpr const char* kBacklight = "/sys/class/backlight/230400000.backlight/";
constexpr int kBacklightMax = 2047;

void writeBacklight(const char* file, int value)
{
    std::string path = std::string(kBacklight) + file;
    int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        LOGE("open %s: %s", path.c_str(), strerror(errno));
        return;
    }
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", value);
    if (write(fd, buf, n) != n)
        LOGE("write %s=%d: %s", path.c_str(), value, strerror(errno));
    close(fd);
}

int64_t nowNs()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

void waitFence(const ScopedFileDescriptor& f)
{
    if (f.get() < 0)
        return;
    struct pollfd p = {f.get(), POLLIN, 0};
    while (poll(&p, 1, 3000) < 0 && errno == EINTR) {
    }
}

/* A client-target slot: a dup'd a3-gralloc handle and its CPU mapping. */
struct Slot {
    int fd = -1;
    A3HandleInts info{};
    uint8_t* base = nullptr;
    uint64_t size = 0;
    Slot() = default;
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;
    Slot(Slot&& o) noexcept : fd(o.fd), info(o.info), base(o.base), size(o.size)
    {
        o.fd = -1, o.base = nullptr, o.size = 0;
    }
    Slot& operator=(Slot&& o) noexcept
    {
        if (this != &o) {
            reset();
            fd = o.fd, info = o.info, base = o.base, size = o.size;
            o.fd = -1, o.base = nullptr, o.size = 0;
        }
        return *this;
    }
    ~Slot() { reset(); }
    void reset()
    {
        if (base)
            munmap(base, size);
        if (fd >= 0)
            close(fd);
        fd = -1, base = nullptr, size = 0, info = A3HandleInts{};
    }
    /* dma-buf CPU read brackets: the GPU may have written the buffer (cache
     * maintenance); a memfd answers ENOTTY. */
    void beginRead() const
    {
        struct dma_buf_sync s = {DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        (void)ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
    }
    void endRead() const
    {
        struct dma_buf_sync s = {DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ};
        (void)ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
    }
    bool set(const NativeHandle& h)
    {
        reset();
        if (h.fds.size() != 1 || h.ints.size() != A3_HANDLE_NUM_INTS)
            return false;
        memcpy(&info, h.ints.data(), sizeof(info));
        if (info.magic != A3_GRALLOC_MAGIC)
            return false;
        fd = fcntl(h.fds[0].get(), F_DUPFD_CLOEXEC, 0);
        size = a3_size(&info);
        void* p = fd < 0 ? MAP_FAILED : mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED) {
            reset();
            return false;
        }
        base = static_cast<uint8_t*>(p);
        return true;
    }
};

struct Layer {
    Composition requested = Composition::INVALID;
    std::map<int32_t, Slot> slots;
    int32_t slot = -1;
    common::Rect frame{};
    common::FRect crop{};
    common::BlendMode blend = common::BlendMode::NONE;
    common::Transform transform = common::Transform::NONE;
    float alpha = 1.0f;
    int32_t z = 0;
    Color color{};
    bool colorTransform = false;  // a non-identity per-layer matrix
    float brightness = 1.0f;
    // The scaled copy of the buffer (crop != frame size), rebuilt when the
    // buffer, crop or frame changes.
    std::vector<uint32_t> scaled;
    bool scaledValid = false;
};

static bool identity(const std::vector<float>& m)
{
    if (m.size() != 16)
        return false;
    for (int i = 0; i < 16; i++)
        if (std::fabs(m[i] - ((i % 5) == 0 ? 1.0f : 0.0f)) > 1e-4f)
            return false;
    return true;
}

static bool cpuFormat(int32_t f)
{
    return f == A3_PF_RGBA_8888 || f == A3_PF_RGBX_8888 || f == A3_PF_BGRA_8888;
}

// Can a3-composer compose this layer itself?
static bool deviceComposable(const Layer& l)
{
    if (l.requested == Composition::SOLID_COLOR)
        return !l.colorTransform;
    if (l.requested != Composition::DEVICE)
        return false;
    auto it = l.slots.find(l.slot);
    if (it == l.slots.end() || !it->second.base)
        return false;
    const A3HandleInts& h = it->second.info;
    return cpuFormat(h.format) && h.planeCount >= 1 && l.transform == common::Transform::NONE &&
           (l.blend == common::BlendMode::NONE || l.blend == common::BlendMode::PREMULTIPLIED) &&
           !l.colorTransform && l.brightness >= 0.999f && l.crop.right > l.crop.left &&
           l.crop.bottom > l.crop.top;
}

class Client;

class Display {
  public:
    explicit Display(a3_kms* kms) : mKms(kms) {}

    a3_kms* kms() const { return mKms; }
    std::map<int64_t, Layer> layers;
    std::map<int32_t, Slot> targetSlots;
    int32_t currentTarget = -1;
    bool validated = false;
    bool deviceMode = false;  // the last validate kept every layer on the CPU compositor
    common::Dataspace targetDataspace = common::Dataspace::UNKNOWN;
    PowerMode power = PowerMode::OFF;
    uint64_t frames = 0;
    int64_t clientConvNs = 0, clientFlushNs = 0;

    int presentAttempts = 0;

    void present()
    {
        ++presentAttempts;
        const bool log = presentAttempts <= 3 || presentAttempts % 600 == 0;
        auto it = targetSlots.find(currentTarget);
        if (it == targetSlots.end() || !it->second.base) {
            if (log)
                LOGI("present#%d: no mapped client target slot %d (known=%zu)",
                     presentAttempts, currentTarget, targetSlots.size());
            return;
        }
        const Slot& s = it->second;
        const A3HandleInts& h = s.info;
        if (h.planeCount < 1 || (h.format != A3_PF_RGBA_8888 && h.format != A3_PF_RGBX_8888 &&
                                 h.format != A3_PF_BGRA_8888)) {
            if (log)
                LOGI("present#%d: unsupported target format 0x%x planes=%u %ux%u",
                     presentAttempts, h.format, h.planeCount, h.width, h.height);
            return;
        }
        const bool swap = h.format != A3_PF_BGRA_8888;  // KMS XRGB8888 is B,G,R,X in memory
        const uint32_t w = std::min(h.width, mKms->width), ht = std::min(h.height, mKms->height);
        const uint8_t* src = s.base + h.dataOffset + h.planes[0].offset;
        const size_t sstride = h.planes[0].stride;
        const int64_t t0 = nowNs();
        s.beginRead();
        if (tenBit()) {
            // 0xAABBGGRR / 0xAARRGGBB straight to XRGB2101010, rows in parallel.
            parallelRows(int(ht), [&](int r0, int r1) {
                for (int y = r0; y < r1; y++) {
                    const uint32_t* in = reinterpret_cast<const uint32_t*>(src + size_t(y) * sstride);
                    uint32_t* out = reinterpret_cast<uint32_t*>(mKms->map + size_t(y) * mKms->pitch);
                    for (uint32_t x = 0; x < w; x++) {
                        const uint32_t p = in[x];
                        uint32_t r = swap ? p & 0xff : (p >> 16) & 0xff, g = (p >> 8) & 0xff,
                                 b = swap ? (p >> 16) & 0xff : p & 0xff;
                        out[x] = 0xc0000000u | ((r << 2 | r >> 6) << 20) |
                                 ((g << 2 | g >> 6) << 10) | (b << 2 | b >> 6);
                    }
                }
            });
        } else {
            for (uint32_t y = 0; y < ht; y++) {
                const uint32_t* in = reinterpret_cast<const uint32_t*>(src + size_t(y) * sstride);
                uint32_t* out = reinterpret_cast<uint32_t*>(mKms->map + size_t(y) * mKms->pitch);
                if (!swap) {
                    memcpy(out, in, size_t(w) * 4);
                    continue;
                }
                for (uint32_t x = 0; x < w; x++) {
                    const uint32_t p = in[x];  // memory R,G,B,A -> 0xAABBGGRR
                    out[x] = 0xff000000u | ((p & 0xffu) << 16) | (p & 0xff00u) | ((p >> 16) & 0xffu);
                }
            }
        }
        s.endRead();
        const int64_t t1 = nowNs();
        a3_kms_flush(mKms);
        clientConvNs += t1 - t0;
        clientFlushNs += nowNs() - t1;
        if (frames % 240 == 239) {
            LOGI("client frames (last 240): convert %.1f ms, flush %.1f ms (%s)", clientConvNs / 2.4e8,
                 clientFlushNs / 2.4e8, tenBit() ? "XR30" : "XR24");
            clientConvNs = 0, clientFlushNs = 0;
        }
        ++frames;
        writeStatus(h.width, h.height, h.format);
        if (frames == 1 || frames % 600 == 0)
            LOGI("presented frame %llu (%ux%u fmt=0x%x)", static_cast<unsigned long long>(frames),
                 h.width, h.height, h.format);
    }

    /* DEVICE composition: every layer blended on the CPU into the scanout,
     * bottom (lowest z) first, rows split over a few threads. */
    void presentDevice()
    {
        const int64_t t0 = nowNs();
        ++presentAttempts;
        const int W = int(mKms->width), H = int(mKms->height);
        std::vector<Layer*> order;
        for (auto& [id, l] : layers)
            order.push_back(&l);
        std::stable_sort(order.begin(), order.end(),
                         [](const Layer* a, const Layer* b) { return a->z < b->z; });
        std::vector<a3c::Layer> cl;
        std::vector<const Slot*> reading;  // buffers inside a CPU read bracket
        int cover[4] = {0, 0, 0, 0};  // the opaque rectangle the bottom layer covers
        for (Layer* l : order) {
            a3c::Layer c;
            c.x0 = std::max(l->frame.left, 0), c.y0 = std::max(l->frame.top, 0);
            c.x1 = std::min(l->frame.right, W), c.y1 = std::min(l->frame.bottom, H);
            if (c.x0 >= c.x1 || c.y0 >= c.y1)
                continue;
            c.alpha = uint32_t(std::lround(std::clamp(l->alpha, 0.0f, 1.0f) * 256.0f));
            if (l->requested == Composition::SOLID_COLOR) {
                const float a = std::clamp(l->color.a, 0.0f, 1.0f);
                auto ch = [a](float v) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * a * 255.0f)); };
                c.color = uint32_t(std::lround(a * 255.0f)) << 24 | ch(l->color.r) << 16 |
                          ch(l->color.g) << 8 | ch(l->color.b);
            } else {
                const Slot& s = l->slots[l->slot];
                s.beginRead();
                reading.push_back(&s);
                const A3HandleInts& h = s.info;
                const uint8_t* px = s.base + h.dataOffset + h.planes[0].offset;
                const size_t stride = h.planes[0].stride;
                const bool opaque = l->blend == common::BlendMode::NONE || h.format == A3_PF_RGBX_8888;
                const a3c::Src srcOrder = h.format == A3_PF_BGRA_8888 ? a3c::Src::ARGB : a3c::Src::ABGR;
                const int fw = l->frame.right - l->frame.left, fh = l->frame.bottom - l->frame.top;
                const float cw = l->crop.right - l->crop.left, chh = l->crop.bottom - l->crop.top;
                const bool oneToOne = std::fabs(cw - float(fw)) < 0.01f && std::fabs(chh - float(fh)) < 0.01f &&
                                      std::fabs(l->crop.left - std::round(l->crop.left)) < 0.01f &&
                                      std::fabs(l->crop.top - std::round(l->crop.top)) < 0.01f;
                if (oneToOne) {
                    c.px = px, c.stride = stride, c.order = srcOrder, c.opaque = opaque;
                    c.sx = int(std::lround(l->crop.left)) + c.x0 - l->frame.left;
                    c.sy = int(std::lround(l->crop.top)) + c.y0 - l->frame.top;
                    // Never read outside the buffer.
                    if (c.sx < 0 || c.sy < 0 || c.sx + (c.x1 - c.x0) > int(h.width) ||
                        c.sy + (c.y1 - c.y0) > int(h.height))
                        continue;
                } else {
                    if (!l->scaledValid || l->scaled.size() != size_t(fw) * fh) {
                        l->scaled.resize(size_t(fw) * fh);
                        parallelRows(fh, [&](int r0, int r1) {
                            a3c::scaleRows(px, stride, int(h.width), int(h.height), srcOrder, opaque,
                                           std::clamp(l->crop.left, 0.0f, float(h.width)),
                                           std::clamp(l->crop.top, 0.0f, float(h.height)),
                                           std::clamp(l->crop.right, 0.0f, float(h.width)),
                                           std::clamp(l->crop.bottom, 0.0f, float(h.height)),
                                           l->scaled.data(), fw, fh, r0, r1);
                        });
                        l->scaledValid = true;
                    }
                    c.px = reinterpret_cast<const uint8_t*>(l->scaled.data());
                    c.stride = size_t(fw) * 4, c.order = a3c::Src::ARGB, c.opaque = opaque;
                    c.sx = c.x0 - l->frame.left, c.sy = c.y0 - l->frame.top;
                }
            }
            const bool covers = c.alpha >= 256 && (c.px ? c.opaque : (c.color >> 24) == 255);
            if (cl.empty() && covers)
                cover[0] = c.x0, cover[1] = c.y0, cover[2] = c.x1, cover[3] = c.y1;
            cl.push_back(c);
        }
        // A 10-bit scanout: compose 8 bits per channel in a scratch frame,
        // then convert each band of rows while it is still in the cache.
        const bool ten = tenBit();
        if (ten && mScratch.size() != size_t(W) * H)
            mScratch.assign(size_t(W) * H, 0);
        uint8_t* dst = ten ? reinterpret_cast<uint8_t*>(mScratch.data()) : mKms->map;
        const size_t pitch = ten ? size_t(W) * 4 : mKms->pitch;
        parallelRows(H, [&](int r0, int r1) {
            for (int b0 = r0; b0 < r1; b0 += 64) {
                const int b1 = std::min(r1, b0 + 64);
                a3c::clearRows(dst, pitch, W, b0, b1, cover[0], cover[1], cover[2], cover[3]);
                a3c::composeRows(dst, pitch, cl, b0, b1);
                if (ten)
                    a3c::toXrgb2101010(dst, pitch, mKms->map, mKms->pitch, W, b0, b1);
            }
        });
        for (const Slot* s : reading)
            s->endRead();
        const int64_t t1 = nowNs();
        a3_kms_flush(mKms);
        ++frames;
        writeStatus(mKms->width, mKms->height, -1);
        mComposeNs += t1 - t0, mFlushNs += nowNs() - t1;
        if (frames % 120 == 0 || presentAttempts <= 3) {
            const uint64_t n = presentAttempts <= 3 ? 1 : 120;
            LOGI("device-composed frame %llu (%zu layers): compose %.1f ms, flush %.1f ms (avg)",
                 static_cast<unsigned long long>(frames), cl.size(), mComposeNs / 1e6 / n,
                 mFlushNs / 1e6 / n);
            mComposeNs = mFlushNs = 0;
        }
    }

  private:
    bool tenBit() const { return mKms->fourcc == 0x30335258u; }

    template <class F>
    static void parallelRows(int rows, F&& fn)
    {
        constexpr int kThreads = 4;
        std::thread t[kThreads - 1];
        const int step = (rows + kThreads - 1) / kThreads;
        for (int i = 1; i < kThreads; i++)
            t[i - 1] = std::thread([&, i] { fn(std::min(rows, i * step), std::min(rows, (i + 1) * step)); });
        fn(0, std::min(rows, step));
        for (auto& th : t)
            th.join();
    }

    /* Fixed-width record at offset 0 of $A3_HWC_STATUS, read by A3 PID 1. */
    void writeStatus(uint32_t w, uint32_t hgt, int32_t fmt)
    {
        if (mStatusFd == -2) {
            const char* p = getenv("A3_HWC_STATUS");
            mStatusFd = p ? open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
        }
        if (mStatusFd < 0)
            return;
        char buf[128];
        int n = snprintf(buf, sizeof(buf), "frames=%012llu src=%ux%u fmt=0x%x kms=%ux%u\n",
                         static_cast<unsigned long long>(frames), w, hgt, fmt,
                         mKms->width, mKms->height);
        if (n > 0) {
            ssize_t w = pwrite(mStatusFd, buf, size_t(n), 0);
            if (frames <= 5 || frames % 600 == 0)
                LOGI("status write frames=%llu pwrite=%zd",
                     static_cast<unsigned long long>(frames), w);
        }
    }

  public:
    /* Optional framebuffer snapshot: when $A3_HWC_SNAPSHOT names an existing
     * empty file (created by A3 PID 1 on request), write the KMS scanout
     * buffer (XRGB8888, kms width x height, pitch-packed) into it.  Polled
     * from its own thread: an idle screen presents no frames.  Unset in the
     * hardware build. */
    void snapshotLoop(const char* p)
    {
        for (;;) {
            struct timespec ts = {0, 500 * 1000 * 1000};
            nanosleep(&ts, nullptr);
            snapshotOnce(p);
        }
    }

  private:
    void snapshotOnce(const char* p)
    {
        struct stat st;
        if (stat(p, &st) < 0 || st.st_size != 0)
            return;
        int fd = open(p, O_WRONLY | O_CLOEXEC);
        if (fd < 0)
            return;
        for (uint32_t y = 0; y < mKms->height; y++)
            if (write(fd, mKms->map + size_t(y) * mKms->pitch, size_t(mKms->width) * 4) < 0)
                break;
        close(fd);
        LOGI("snapshot written frame=%llu %ux%u", static_cast<unsigned long long>(frames),
             mKms->width, mKms->height);
    }

    a3_kms* mKms;
    int mStatusFd = -2;
    int64_t mComposeNs = 0, mFlushNs = 0;
    std::vector<uint32_t> mScratch;  // 8-bit composition target for a 10-bit scanout
};

class Client final : public BnComposerClient {
  public:
    explicit Client(a3_kms* kms) : mDisplay(kms)
    {
        mVsyncThread = std::thread([this] { vsyncLoop(); });
        if (const char* p = getenv("A3_HWC_SNAPSHOT"))
            std::thread([this, p] { mDisplay.snapshotLoop(p); }).detach();
    }

    // ---- display/config queries ------------------------------------------
    ScopedAStatus getDisplayConfigs(int64_t d, std::vector<int32_t>* out) override
    {
        if (d != kDisplay) return badDisplay();
        *out = {kConfig};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDisplayConfigurations(int64_t d, int32_t, std::vector<DisplayConfiguration>* out) override
    {
        if (d != kDisplay) return badDisplay();
        DisplayConfiguration c;
        c.configId = kConfig;
        c.width = int32_t(mDisplay.kms()->width);
        c.height = int32_t(mDisplay.kms()->height);
        c.dpi = DisplayConfiguration::Dpi{dpi(), dpi()};
        c.configGroup = 0;
        c.vsyncPeriod = kVsyncPeriodNs;
        *out = {c};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDisplayAttribute(int64_t d, int32_t cfg, DisplayAttribute a, int32_t* out) override
    {
        if (d != kDisplay) return badDisplay();
        if (cfg != kConfig) return err(IComposerClient::EX_BAD_CONFIG);
        switch (a) {
        case DisplayAttribute::WIDTH: *out = int32_t(mDisplay.kms()->width); break;
        case DisplayAttribute::HEIGHT: *out = int32_t(mDisplay.kms()->height); break;
        case DisplayAttribute::VSYNC_PERIOD: *out = kVsyncPeriodNs; break;
        case DisplayAttribute::DPI_X:
        case DisplayAttribute::DPI_Y: *out = int32_t(dpi() * 1000); break;
        case DisplayAttribute::CONFIG_GROUP: *out = 0; break;
        default: return err(IComposerClient::EX_BAD_PARAMETER);
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus getActiveConfig(int64_t d, int32_t* out) override { return d == kDisplay ? (*out = kConfig, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getDisplayVsyncPeriod(int64_t d, int32_t* out) override { return d == kDisplay ? (*out = kVsyncPeriodNs, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getDisplayName(int64_t d, std::string* out) override { return d == kDisplay ? (*out = "A3 internal", ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getDisplayConnectionType(int64_t d, DisplayConnectionType* out) override { return d == kDisplay ? (*out = DisplayConnectionType::INTERNAL, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getDisplayCapabilities(int64_t d, std::vector<DisplayCapability>* out) override { return d == kDisplay ? (*out = {DisplayCapability::BRIGHTNESS}, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getDisplayIdentificationData(int64_t, DisplayIdentification*) override { return unsupported(); }
    ScopedAStatus getColorModes(int64_t d, std::vector<ColorMode>* out) override { return d == kDisplay ? (*out = {ColorMode::NATIVE}, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getRenderIntents(int64_t d, ColorMode, std::vector<RenderIntent>* out) override { return d == kDisplay ? (*out = {RenderIntent::COLORIMETRIC}, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus setColorMode(int64_t d, ColorMode m, RenderIntent i) override
    {
        if (d != kDisplay) return badDisplay();
        return (m == ColorMode::NATIVE && i == RenderIntent::COLORIMETRIC) ? ScopedAStatus::ok() : unsupported();
    }
    ScopedAStatus getDataspaceSaturationMatrix(common::Dataspace, std::vector<float>* out) override
    {
        *out = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDisplayPhysicalOrientation(int64_t d, common::Transform* out) override { return d == kDisplay ? (*out = common::Transform::NONE, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getHdrCapabilities(int64_t d, HdrCapabilities* out) override { return d == kDisplay ? (*out = HdrCapabilities{}, ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus getPerFrameMetadataKeys(int64_t, std::vector<PerFrameMetadataKey>*) override { return unsupported(); }
    ScopedAStatus getReadbackBufferAttributes(int64_t, ReadbackBufferAttributes*) override { return unsupported(); }
    ScopedAStatus getReadbackBufferFence(int64_t, ScopedFileDescriptor*) override { return unsupported(); }
    ScopedAStatus setReadbackBuffer(int64_t, const NativeHandle&, const ScopedFileDescriptor&) override { return unsupported(); }
    ScopedAStatus getSupportedContentTypes(int64_t d, std::vector<ContentType>* out) override { return d == kDisplay ? (out->clear(), ScopedAStatus::ok()) : badDisplay(); }
    ScopedAStatus setContentType(int64_t, ContentType t) override { return t == ContentType::NONE ? ScopedAStatus::ok() : unsupported(); }
    ScopedAStatus getDisplayDecorationSupport(int64_t, std::optional<common::DisplayDecorationSupport>* out) override { out->reset(); return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayedContentSamplingAttributes(int64_t, DisplayContentSamplingAttributes*) override { return unsupported(); }
    ScopedAStatus setDisplayedContentSamplingEnabled(int64_t, bool, FormatColorComponent, int64_t) override { return unsupported(); }
    ScopedAStatus getDisplayedContentSample(int64_t, int64_t, int64_t, DisplayContentSample*) override { return unsupported(); }
    ScopedAStatus getMaxVirtualDisplayCount(int32_t* out) override { *out = 0; return ScopedAStatus::ok(); }
    ScopedAStatus createVirtualDisplay(int32_t, int32_t, common::PixelFormat, int32_t, VirtualDisplay*) override { return err(IComposerClient::EX_NO_RESOURCES); }
    ScopedAStatus destroyVirtualDisplay(int64_t) override { return badDisplay(); }
    ScopedAStatus getOverlaySupport(OverlayProperties*) override { return unsupported(); }
    ScopedAStatus getHdrConversionCapabilities(std::vector<common::HdrConversionCapability>* out) override { out->clear(); return ScopedAStatus::ok(); }
    ScopedAStatus setHdrConversionStrategy(const common::HdrConversionStrategy&, common::Hdr*) override { return unsupported(); }
    ScopedAStatus setBootDisplayConfig(int64_t, int32_t) override { return unsupported(); }
    ScopedAStatus clearBootDisplayConfig(int64_t) override { return unsupported(); }
    ScopedAStatus getPreferredBootDisplayConfig(int64_t, int32_t*) override { return unsupported(); }
    ScopedAStatus setAutoLowLatencyMode(int64_t, bool) override { return unsupported(); }
    ScopedAStatus setIdleTimerEnabled(int64_t, int32_t) override { return unsupported(); }
    ScopedAStatus setRefreshRateChangedCallbackDebugEnabled(int64_t, bool) override { return unsupported(); }
    ScopedAStatus notifyExpectedPresent(int64_t, const ClockMonotonicTimestamp&, int32_t) override { return ScopedAStatus::ok(); }

    // ---- state changes ----------------------------------------------------
    ScopedAStatus setActiveConfig(int64_t d, int32_t cfg) override
    {
        if (d != kDisplay) return badDisplay();
        return cfg == kConfig ? ScopedAStatus::ok() : err(IComposerClient::EX_BAD_CONFIG);
    }
    ScopedAStatus setActiveConfigWithConstraints(int64_t d, int32_t cfg, const VsyncPeriodChangeConstraints&,
                                                 VsyncPeriodChangeTimeline* out) override
    {
        if (d != kDisplay) return badDisplay();
        if (cfg != kConfig) return err(IComposerClient::EX_BAD_CONFIG);
        *out = VsyncPeriodChangeTimeline{nowNs(), false, 0};
        return ScopedAStatus::ok();
    }
    ScopedAStatus setPowerMode(int64_t d, PowerMode m) override
    {
        if (d != kDisplay) return badDisplay();
        if (m == PowerMode::DOZE || m == PowerMode::DOZE_SUSPEND || m == PowerMode::ON_SUSPEND)
            return unsupported();
        std::lock_guard<std::mutex> l(mLock);
        LOGI("setPowerMode %d", int(m));
        mDisplay.power = m;
        // Screen off/on: blank the panel's backlight (DBV 0), then restore.
        writeBacklight("bl_power", m == PowerMode::OFF ? 4 : 0);
        return ScopedAStatus::ok();
    }
    ScopedAStatus setVsyncEnabled(int64_t d, bool on) override
    {
        if (d != kDisplay) return badDisplay();
        LOGI("setVsyncEnabled %d", on);
        {
            std::lock_guard<std::mutex> l(mVsyncLock);
            mVsyncOn = on;
        }
        mVsyncCv.notify_all();
        return ScopedAStatus::ok();
    }
    ScopedAStatus setClientTargetSlotCount(int64_t d, int32_t) override { return d == kDisplay ? ScopedAStatus::ok() : badDisplay(); }

    ScopedAStatus createLayer(int64_t d, int32_t, int64_t* out) override
    {
        if (d != kDisplay) return badDisplay();
        std::lock_guard<std::mutex> l(mLock);
        *out = ++mNextLayer;
        mDisplay.layers[*out] = Layer{};
        return ScopedAStatus::ok();
    }
    ScopedAStatus destroyLayer(int64_t d, int64_t layer) override
    {
        if (d != kDisplay) return badDisplay();
        std::lock_guard<std::mutex> l(mLock);
        return mDisplay.layers.erase(layer) ? ScopedAStatus::ok() : err(IComposerClient::EX_BAD_LAYER);
    }

    ScopedAStatus registerCallback(const std::shared_ptr<IComposerCallback>& cb) override
    {
        {
            std::lock_guard<std::mutex> l(mVsyncLock);
            mCallback = cb;
        }
        /* SurfaceFlinger::init() runs configureLocked() immediately after
         * RenderEngine setup and requires the boot display's hotplug to be
         * pending by then, so report it synchronously here.  The callback
         * only queues the event (SurfaceFlinger::onComposerHalHotplugEvent). */
        if (cb) {
            auto st = cb->onHotplug(kDisplay, true);
            LOGI("onHotplug(display 0) -> %s", st.isOk() ? "ok" : st.getDescription().c_str());
        }
        return ScopedAStatus::ok();
    }

    // ---- command stream ---------------------------------------------------
    ScopedAStatus executeCommands(const std::vector<DisplayCommand>& cmds,
                                  std::vector<CommandResultPayload>* out) override
    {
        std::lock_guard<std::mutex> l(mLock);
        out->clear();
        if (++mExecCalls <= 8 || mExecCalls % 300 == 0) {
            const DisplayCommand* f = cmds.empty() ? nullptr : &cmds[0];
            LOGI("exec#%llu n=%zu display=%lld layers=%zu validate=%d accept=%d present=%d "
                 "pov=%d target=%d", static_cast<unsigned long long>(mExecCalls), cmds.size(),
                 f ? (long long)f->display : -1LL, f ? f->layers.size() : 0,
                 f ? int(f->validateDisplay) : 0, f ? int(f->acceptDisplayChanges) : 0,
                 f ? int(f->presentDisplay) : 0, f ? int(f->presentOrValidateDisplay) : 0,
                 f ? int(bool(f->clientTarget)) : 0);
        }
        for (size_t i = 0; i < cmds.size(); i++) {
            const DisplayCommand& c = cmds[i];
            if (c.display != kDisplay) {
                out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::error>(
                        CommandError{int32_t(i), IComposerClient::EX_BAD_DISPLAY}));
                continue;
            }
            if (c.brightness) {
                // 0..1 (SurfaceFlinger's brightness), -1 = off.
                float b = c.brightness->brightness;
                int level = b < 0 ? 0 : int(b * kBacklightMax + 0.5f);
                if (level != mBrightness) {
                    mBrightness = level;
                    writeBacklight("brightness", level);
                }
            }
            if (c.colorTransformMatrix)
                mColorTransform = !identity(*c.colorTransformMatrix);
            bool layerError = false;
            for (const LayerCommand& lc : c.layers) {
                auto it = mDisplay.layers.find(lc.layer);
                if (it == mDisplay.layers.end()) {
                    layerError = true;
                    continue;
                }
                Layer& l = it->second;
                if (lc.composition && l.requested != lc.composition->composition) {
                    l.requested = lc.composition->composition;
                    mDisplay.validated = false;
                }
                if (lc.bufferSlotsToClear)
                    for (int32_t s : *lc.bufferSlotsToClear)
                        l.slots.erase(s);
                if (lc.buffer) {
                    const Buffer& b = *lc.buffer;
                    if (b.handle && !l.slots[b.slot].set(*b.handle))
                        LOGE("layer %lld slot %d: unusable handle", (long long)lc.layer, b.slot);
                    l.slot = b.slot;
                    l.scaledValid = false;
                    waitFence(b.fence);
                }
                if (lc.displayFrame) {
                    l.frame = *lc.displayFrame;
                    l.scaledValid = false;
                }
                if (lc.sourceCrop) {
                    l.crop = *lc.sourceCrop;
                    l.scaledValid = false;
                }
                if (lc.blendMode)
                    l.blend = lc.blendMode->blendMode;
                if (lc.transform)
                    l.transform = lc.transform->transform;
                if (lc.planeAlpha)
                    l.alpha = lc.planeAlpha->alpha;
                if (lc.z)
                    l.z = lc.z->z;
                if (lc.color)
                    l.color = *lc.color;
                if (lc.colorTransform)
                    l.colorTransform = !identity(*lc.colorTransform);
                if (lc.brightness)
                    l.brightness = lc.brightness->brightness;
            }
            if (layerError)
                out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::error>(
                        CommandError{int32_t(i), IComposerClient::EX_BAD_LAYER}));
            if (c.clientTarget) {
                const Buffer& b = c.clientTarget->buffer;
                if (b.handle && !mDisplay.targetSlots[b.slot].set(*b.handle))
                    LOGE("client target slot %d: unusable handle", b.slot);
                mDisplay.currentTarget = b.slot;
                mDisplay.targetDataspace = c.clientTarget->dataspace;
                waitFence(b.fence);
            }
            if (c.validateDisplay || c.presentOrValidateDisplay) {
                validate(out);
                if (c.presentOrValidateDisplay)
                    out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::presentOrValidateResult>(
                            PresentOrValidate{kDisplay, PresentOrValidate::Result::Validated}));
            }
            if (c.acceptDisplayChanges)
                mDisplay.validated = true;
            if (c.presentDisplay) {
                if (mDisplay.presentAttempts < 3)
                    LOGI("presentDisplay validated=%d power=%d target=%d", mDisplay.validated,
                         int(mDisplay.power), mDisplay.currentTarget);
                if (!mDisplay.validated) {
                    out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::error>(
                            CommandError{int32_t(i), IComposerClient::EX_NOT_VALIDATED}));
                    continue;
                }
                if (mDisplay.power != PowerMode::OFF) {
                    if (mDisplay.deviceMode)
                        mDisplay.presentDevice();
                    else
                        mDisplay.present();
                }
                /* Synchronous copy: no present/release fences to report. */
            }
        }
        return ScopedAStatus::ok();
    }

    ~Client() override
    {
        {
            std::lock_guard<std::mutex> l(mVsyncLock);
            mQuit = true;
        }
        mVsyncCv.notify_all();
        if (mVsyncThread.joinable())
            mVsyncThread.join();
    }

  private:
    static float dpi()
    {
        const char* e = getenv("A3_DISPLAY_DPI");
        return e ? float(atof(e)) : 458.0f;  // iPhone XS panel
    }

    void validate(std::vector<CommandResultPayload>* out)
    {
        ChangedCompositionTypes changed{kDisplay, {}};
        // All or nothing: either every layer is composed here, or SurfaceFlinger
        // composes all of them (CLIENT) and only its target is copied.
        // vendor.a3.hwc.client_only=1: always let SurfaceFlinger (the GPU with
        // Mesa) compose, for comparing the two paths.
        char clientOnly[PROP_VALUE_MAX] = "";
        __system_property_get("vendor.a3.hwc.client_only", clientOnly);
        bool device = !mColorTransform && !getenv("A3_HWC_CLIENT_ONLY") && strcmp(clientOnly, "1") != 0;
        for (auto& [id, layer] : mDisplay.layers)
            device = device && deviceComposable(layer);
        if (device != mDisplay.deviceMode || mExecCalls <= 8)
            LOGI("validate: %s composition (%zu layers)", device ? "DEVICE" : "CLIENT",
                 mDisplay.layers.size());
        mDisplay.deviceMode = device;
        for (auto& [id, layer] : mDisplay.layers)
            if (!device && layer.requested != Composition::CLIENT) {
                changed.layers.push_back(ChangedCompositionLayer{id, Composition::CLIENT});
                /* Remember the forced type: SurfaceFlinger will not send a
                 * composition command for a layer it already considers
                 * CLIENT, and re-reporting it every frame would keep the
                 * validate -> accept -> present loop spin forever. */
                layer.requested = Composition::CLIENT;
            }
        if (mExecCalls <= 8 || mExecCalls % 600 == 0)
            LOGI("validate: layers=%zu changed=%zu target=%d", mDisplay.layers.size(),
                 changed.layers.size(), mDisplay.currentTarget);
        if (!changed.layers.empty())
            out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::changedCompositionTypes>(changed));
        out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::displayRequest>(
                DisplayRequest{kDisplay, 0, {}}));
        ClientTargetPropertyWithBrightness prop;
        prop.clientTargetProperty.pixelFormat = common::PixelFormat::RGBA_8888;
        prop.clientTargetProperty.dataspace = common::Dataspace::UNKNOWN;
        prop.brightness = 1.0f;
        prop.dimmingStage = DimmingStage::NONE;
        out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::clientTargetProperty>(prop));
        mDisplay.validated = changed.layers.empty();
    }

    void vsyncLoop()
    {
        int64_t next = nowNs();
        std::unique_lock<std::mutex> l(mVsyncLock);
        while (!mQuit) {
            if (!mVsyncOn || !mCallback) {
                mVsyncCv.wait(l);
                next = nowNs();
                continue;
            }
            next += kVsyncPeriodNs;
            const int64_t now = nowNs();
            if (next < now)
                next = now + kVsyncPeriodNs - (now - next) % kVsyncPeriodNs;
            auto cb = mCallback;
            l.unlock();
            struct timespec ts = {time_t(next / 1000000000LL), long(next % 1000000000LL)};
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
            if (mVsyncSent < 5)
                LOGI("onVsync #%d ts=%lld", ++mVsyncSent, (long long)next);
            else
                ++mVsyncSent;
            cb->onVsync(kDisplay, next, kVsyncPeriodNs);
            l.lock();
        }
    }

    std::mutex mLock;
    uint64_t mExecCalls = 0;
    int mBrightness = -1;  // last DBV written to the backlight
    bool mColorTransform = false;  // a display colour matrix (e.g. night light) is set
    Display mDisplay;
    int64_t mNextLayer = 0;
    std::mutex mVsyncLock;
    std::condition_variable mVsyncCv;
    std::shared_ptr<IComposerCallback> mCallback;
    bool mVsyncOn = false;
    bool mQuit = false;
    int mVsyncSent = 0;
    std::thread mVsyncThread;
};

class Composer final : public BnComposer {
  public:
    explicit Composer(a3_kms* kms) : mKms(kms) {}
    ScopedAStatus createClient(std::shared_ptr<IComposerClient>* out) override
    {
        std::lock_guard<std::mutex> l(mLock);
        if (auto c = mClient.lock()) {
            return ScopedAStatus::fromServiceSpecificError(IComposer::EX_NO_RESOURCES);
        }
        auto c = ndk::SharedRefBase::make<Client>(mKms);
        mClient = c;
        *out = c;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCapabilities(std::vector<Capability>* out) override
    {
        out->clear();
        return ScopedAStatus::ok();
    }

  private:
    a3_kms* mKms;
    std::mutex mLock;
    std::weak_ptr<Client> mClient;
};

}  // namespace

int main(int argc, char** argv)
{
    const char* card = argc > 1 ? argv[1] : "/dev/dri/card0";
    static a3_kms kms;
    char e[160] = "";
    if (a3_kms_open(&kms, card, e, sizeof(e)) < 0) {
        LOGE("KMS %s: %s", card, e);
        fprintf(stderr, "a3-composer: KMS %s: %s\n", card, e);
        return 1;
    }
    LOGI("KMS %s %ux%u pitch=%u mode=%s format=%.4s", card, kms.width, kms.height, kms.pitch,
         kms.mode_name, reinterpret_cast<const char*>(&kms.fourcc));
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto composer = ndk::SharedRefBase::make<Composer>(&kms);
    const std::string instance = std::string(Composer::descriptor) + "/default";
    if (AServiceManager_addService(composer->asBinder().get(), instance.c_str()) != STATUS_OK) {
        LOGE("addService %s failed", instance.c_str());
        return 1;
    }
    LOGI("registered %s", instance.c_str());
    ABinderProcess_joinThreadPool();
    return 1;
}
