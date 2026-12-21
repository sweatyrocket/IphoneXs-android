// mapper.a3.so: AIMapper (stable-C, version 5) for a3-allocator buffers.
// Loaded into every gralloc client through the sphal namespace, so it only
// depends on libc/liblog (static libc++, no libcutils).
#include <aidl/android/hardware/graphics/common/BlendMode.h>
#include <aidl/android/hardware/graphics/common/ChromaSiting.h>
#include <aidl/android/hardware/graphics/common/Compression.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/Interlaced.h>
#include <aidl/android/hardware/graphics/common/PlaneLayoutComponentType.h>
#include <android/hardware/graphics/mapper/IMapper.h>
#include <android/hardware/graphics/mapper/utils/IMapperMetadataTypes.h>
#include <android/hardware/graphics/mapper/utils/IMapperProvider.h>
#include <android/log.h>
#include <cutils/native_handle.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#include <mutex>
#include <unordered_map>

#include "gralloc/a3_buffer.h"

using namespace aidl::android::hardware::graphics::common;
using namespace ::android::hardware::graphics::mapper;

#define TAG "mapper.a3"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

namespace {

struct Record {
    native_handle_t* handle;
    uint8_t* base;
    uint64_t size;
    const A3HandleInts* info;  // points into handle->data
    int lockCount;
};

ExtendableType ext(const char* name, int64_t v) { return ExtendableType{name, v}; }

uint32_t fourcc(int32_t f)
{
    auto cc = [](char a, char b, char c, char d) {
        return uint32_t(a) | uint32_t(b) << 8 | uint32_t(c) << 16 | uint32_t(d) << 24;
    };
    switch (f) {
    case A3_PF_RGBA_8888: return cc('A', 'B', '2', '4');
    case A3_PF_RGBX_8888: return cc('X', 'B', '2', '4');
    case A3_PF_BGRA_8888: return cc('A', 'R', '2', '4');
    case A3_PF_RGB_565: return cc('R', 'G', '1', '6');
    case A3_PF_RGB_888: return cc('B', 'G', '2', '4');
    case A3_PF_RGBA_FP16: return cc('A', 'B', '4', 'H');
    case A3_PF_RGBA_1010102: return cc('A', 'B', '3', '0');
    case A3_PF_R_8: return cc('R', '8', ' ', ' ');
    case A3_PF_YCBCR_420_888: return cc('N', 'V', '1', '2');
    case A3_PF_YCRCB_420_SP: return cc('N', 'V', '2', '1');
    case A3_PF_YV12: return cc('Y', 'V', '1', '2');
    default: return 0;
    }
}

PlaneLayoutComponent comp(PlaneLayoutComponentType t, int64_t off, int64_t bits)
{
    return PlaneLayoutComponent{
            ext("android.hardware.graphics.common.PlaneLayoutComponentType", static_cast<int64_t>(t)),
            off, bits};
}

std::vector<PlaneLayout> planeLayouts(const A3HandleInts& h)
{
    using T = PlaneLayoutComponentType;
    std::vector<std::vector<PlaneLayoutComponent>> c(h.planeCount);
    switch (h.format) {
    case A3_PF_RGBA_8888: c[0] = {comp(T::R, 0, 8), comp(T::G, 8, 8), comp(T::B, 16, 8), comp(T::A, 24, 8)}; break;
    case A3_PF_RGBX_8888: c[0] = {comp(T::R, 0, 8), comp(T::G, 8, 8), comp(T::B, 16, 8)}; break;
    case A3_PF_BGRA_8888: c[0] = {comp(T::B, 0, 8), comp(T::G, 8, 8), comp(T::R, 16, 8), comp(T::A, 24, 8)}; break;
    case A3_PF_RGB_565: c[0] = {comp(T::B, 0, 5), comp(T::G, 5, 6), comp(T::R, 11, 5)}; break;
    case A3_PF_RGB_888: c[0] = {comp(T::R, 0, 8), comp(T::G, 8, 8), comp(T::B, 16, 8)}; break;
    case A3_PF_RGBA_FP16: c[0] = {comp(T::R, 0, 16), comp(T::G, 16, 16), comp(T::B, 32, 16), comp(T::A, 48, 16)}; break;
    case A3_PF_RGBA_1010102: c[0] = {comp(T::R, 0, 10), comp(T::G, 10, 10), comp(T::B, 20, 10), comp(T::A, 30, 2)}; break;
    case A3_PF_R_8: c[0] = {comp(T::R, 0, 8)}; break;
    case A3_PF_BLOB: c[0] = {comp(T::RAW, 0, 8)}; break;
    case A3_PF_YCBCR_420_888: c[0] = {comp(T::Y, 0, 8)}; c[1] = {comp(T::CB, 0, 8), comp(T::CR, 8, 8)}; break;
    case A3_PF_YCRCB_420_SP: c[0] = {comp(T::Y, 0, 8)}; c[1] = {comp(T::CR, 0, 8), comp(T::CB, 8, 8)}; break;
    case A3_PF_YV12: c[0] = {comp(T::Y, 0, 8)}; c[1] = {comp(T::CR, 0, 8)}; c[2] = {comp(T::CB, 0, 8)}; break;
    }
    std::vector<PlaneLayout> out;
    for (uint32_t i = 0; i < h.planeCount; i++) {
        const A3Plane& p = h.planes[i];
        PlaneLayout pl;
        pl.components = c[i];
        pl.offsetInBytes = p.offset;
        pl.sampleIncrementInBits = p.sampleBits;
        pl.strideInBytes = p.stride;
        pl.widthInSamples = p.width;
        pl.heightInSamples = p.height;
        pl.totalSizeInBytes = p.size;
        pl.horizontalSubsampling = p.hsub;
        pl.verticalSubsampling = p.vsub;
        out.push_back(std::move(pl));
    }
    return out;
}

void waitFence(int fd)
{
    if (fd < 0)
        return;
    struct pollfd p = {fd, POLLIN, 0};
    while (poll(&p, 1, -1) < 0 && errno == EINTR) {
    }
    close(fd);
}

class A3Mapper final : public vendor::mapper::IMapperV5Impl {
  public:
    AIMapper_Error importBuffer(const native_handle_t* raw, buffer_handle_t* out) override
    {
        if (!raw || raw->numFds != 1 || raw->numInts != static_cast<int>(A3_HANDLE_NUM_INTS))
            return AIMAPPER_ERROR_BAD_BUFFER;
        const auto* info = reinterpret_cast<const A3HandleInts*>(&raw->data[1]);
        if (info->magic != A3_GRALLOC_MAGIC || info->version != A3_GRALLOC_VERSION)
            return AIMAPPER_ERROR_BAD_BUFFER;
        const size_t bytes = sizeof(native_handle_t) + sizeof(int) * (1 + A3_HANDLE_NUM_INTS);
        auto* h = static_cast<native_handle_t*>(calloc(1, bytes));
        if (!h)
            return AIMAPPER_ERROR_NO_RESOURCES;
        h->version = sizeof(native_handle_t);
        h->numFds = 1;
        h->numInts = A3_HANDLE_NUM_INTS;
        h->data[0] = fcntl(raw->data[0], F_DUPFD_CLOEXEC, 0);
        memcpy(&h->data[1], &raw->data[1], sizeof(int) * A3_HANDLE_NUM_INTS);
        const auto* hinfo = reinterpret_cast<const A3HandleInts*>(&h->data[1]);
        const uint64_t size = a3_size(hinfo);
        void* base = h->data[0] < 0 ? MAP_FAILED
                                    : mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, h->data[0], 0);
        if (base == MAP_FAILED) {
            LOGE("import mmap %llu: %s", static_cast<unsigned long long>(size), strerror(errno));
            if (h->data[0] >= 0)
                close(h->data[0]);
            free(h);
            return AIMAPPER_ERROR_NO_RESOURCES;
        }
        std::lock_guard<std::mutex> l(mLock);
        mRecords[h] = Record{h, static_cast<uint8_t*>(base), size, hinfo, 0};
        *out = h;
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error freeBuffer(buffer_handle_t b) override
    {
        Record r;
        {
            std::lock_guard<std::mutex> l(mLock);
            auto it = mRecords.find(b);
            if (it == mRecords.end())
                return AIMAPPER_ERROR_BAD_BUFFER;
            r = it->second;
            mRecords.erase(it);
        }
        munmap(r.base, r.size);
        close(r.handle->data[0]);
        free(r.handle);
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error getTransportSize(buffer_handle_t b, uint32_t* fds, uint32_t* ints) override
    {
        if (!find(b))
            return AIMAPPER_ERROR_BAD_BUFFER;
        *fds = 1;
        *ints = A3_HANDLE_NUM_INTS;
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error lock(buffer_handle_t b, uint64_t, ARect, int acquireFence, void** out) override
    {
        Record* r = find(b);
        if (!r) {
            if (acquireFence >= 0)
                close(acquireFence);
            return AIMAPPER_ERROR_BAD_BUFFER;
        }
        waitFence(acquireFence);
        cpuSync(r, DMA_BUF_SYNC_START);
        std::lock_guard<std::mutex> l(mLock);
        r->lockCount++;
        *out = r->base + r->info->dataOffset;
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error unlock(buffer_handle_t b, int* releaseFence) override
    {
        *releaseFence = -1;
        Record* r = find(b);
        if (!r)
            return AIMAPPER_ERROR_BAD_BUFFER;
        std::lock_guard<std::mutex> l(mLock);
        if (r->lockCount <= 0)
            return AIMAPPER_ERROR_BAD_BUFFER;
        r->lockCount--;
        cpuSync(r, DMA_BUF_SYNC_END);
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error flushLockedBuffer(buffer_handle_t b) override
    {
        Record* r = find(b);
        if (!r)
            return AIMAPPER_ERROR_BAD_BUFFER;
        cpuSync(r, DMA_BUF_SYNC_END);
        cpuSync(r, DMA_BUF_SYNC_START);
        return AIMAPPER_ERROR_NONE;
    }
    AIMapper_Error rereadLockedBuffer(buffer_handle_t b) override { return flushLockedBuffer(b); }

    /* dma-buf CPU access brackets (cache maintenance for the GPU); a memfd
     * (VM rehearsal) answers ENOTTY, which is fine. */
    static void cpuSync(const Record* r, uint64_t phase)
    {
        struct dma_buf_sync s = {phase | DMA_BUF_SYNC_RW};
        (void)ioctl(r->handle->data[0], DMA_BUF_IOCTL_SYNC, &s);
    }

    int32_t getMetadata(buffer_handle_t b, AIMapper_MetadataType type, void* dst, size_t size) override
    {
        if (strcmp(type.name, "android.hardware.graphics.common.StandardMetadataType") == 0)
            return getStandardMetadata(b, type.value, dst, size);
        return -AIMAPPER_ERROR_UNSUPPORTED;
    }

    int32_t getStandardMetadata(buffer_handle_t b, int64_t type, void* dst, size_t size) override
    {
        Record* r = find(b);
        if (!r)
            return -AIMAPPER_ERROR_BAD_BUFFER;
        const A3HandleInts& h = *r->info;
        const A3SharedMeta* m = reinterpret_cast<const A3SharedMeta*>(r->base + a3_meta_offset(r->info));
        using SMT = StandardMetadataType;
        return provideStandardMetadata(static_cast<SMT>(type), dst, size,
                                       [&]<SMT T>(auto&& provide) -> int32_t {
            if constexpr (T == SMT::BUFFER_ID) return provide(a3_id(&h));
            else if constexpr (T == SMT::NAME) return provide(std::string(m->name, strnlen(m->name, sizeof(m->name))));
            else if constexpr (T == SMT::WIDTH) return provide(uint64_t{h.width});
            else if constexpr (T == SMT::HEIGHT) return provide(uint64_t{h.height});
            else if constexpr (T == SMT::LAYER_COUNT) return provide(uint64_t{h.layerCount});
            else if constexpr (T == SMT::PIXEL_FORMAT_REQUESTED) return provide(static_cast<PixelFormat>(h.formatRequested));
            else if constexpr (T == SMT::PIXEL_FORMAT_FOURCC) return provide(fourcc(h.format));
            else if constexpr (T == SMT::PIXEL_FORMAT_MODIFIER) return provide(uint64_t{0});
            else if constexpr (T == SMT::USAGE) return provide(static_cast<BufferUsage>(a3_usage(&h)));
            else if constexpr (T == SMT::ALLOCATION_SIZE) return provide(a3_meta_offset(&h));
            else if constexpr (T == SMT::PROTECTED_CONTENT) return provide(uint64_t{0});
            else if constexpr (T == SMT::COMPRESSION) return provide(ext("android.hardware.graphics.common.Compression", static_cast<int64_t>(Compression::NONE)));
            else if constexpr (T == SMT::INTERLACED) return provide(ext("android.hardware.graphics.common.Interlaced", static_cast<int64_t>(Interlaced::NONE)));
            else if constexpr (T == SMT::CHROMA_SITING) return provide(ext("android.hardware.graphics.common.ChromaSiting",
                    static_cast<int64_t>(h.planeCount > 1 ? ChromaSiting::SITED_INTERSTITIAL : ChromaSiting::NONE)));
            else if constexpr (T == SMT::PLANE_LAYOUTS) return provide(planeLayouts(h));
            else if constexpr (T == SMT::CROP) {
                std::vector<Rect> crop;
                for (uint32_t i = 0; i < h.planeCount; i++)
                    crop.push_back(Rect{0, 0, static_cast<int32_t>(h.planes[i].width), static_cast<int32_t>(h.planes[i].height)});
                return provide(crop);
            }
            else if constexpr (T == SMT::DATASPACE) return provide(static_cast<Dataspace>(m->dataspace));
            else if constexpr (T == SMT::BLEND_MODE) return provide(static_cast<BlendMode>(m->blendMode));
            else if constexpr (T == SMT::SMPTE2086) {
                if (!m->hasSmpte2086) return provide(std::optional<Smpte2086>{});
                const float* s = m->smpte2086;
                return provide(std::optional<Smpte2086>{Smpte2086{XyColor{s[0], s[1]}, XyColor{s[2], s[3]},
                        XyColor{s[4], s[5]}, XyColor{s[6], s[7]}, s[8], s[9]}});
            }
            else if constexpr (T == SMT::CTA861_3) {
                if (!m->hasCta861_3) return provide(std::optional<Cta861_3>{});
                return provide(std::optional<Cta861_3>{Cta861_3{m->cta861_3[0], m->cta861_3[1]}});
            }
            else if constexpr (T == SMT::SMPTE2094_10 || T == SMT::SMPTE2094_40) return provide(std::optional<std::vector<uint8_t>>{});
            else if constexpr (T == SMT::STRIDE) return provide(uint32_t{h.stridePx});
            else return -AIMAPPER_ERROR_UNSUPPORTED;
        });
    }

    AIMapper_Error setMetadata(buffer_handle_t b, AIMapper_MetadataType type, const void* md, size_t size) override
    {
        if (strcmp(type.name, "android.hardware.graphics.common.StandardMetadataType") == 0)
            return setStandardMetadata(b, type.value, md, size);
        return AIMAPPER_ERROR_UNSUPPORTED;
    }

    AIMapper_Error setStandardMetadata(buffer_handle_t b, int64_t type, const void* md, size_t size) override
    {
        Record* r = find(b);
        if (!r)
            return AIMAPPER_ERROR_BAD_BUFFER;
        A3SharedMeta* m = reinterpret_cast<A3SharedMeta*>(r->base + a3_meta_offset(r->info));
        using SMT = StandardMetadataType;
        return applyStandardMetadata(static_cast<SMT>(type), md, size, [&]<SMT T>(auto&& v) -> AIMapper_Error {
            if constexpr (T == SMT::DATASPACE) { m->dataspace = static_cast<int32_t>(v); return AIMAPPER_ERROR_NONE; }
            else if constexpr (T == SMT::BLEND_MODE) { m->blendMode = static_cast<int32_t>(v); return AIMAPPER_ERROR_NONE; }
            else if constexpr (T == SMT::SMPTE2086) {
                m->hasSmpte2086 = v.has_value();
                if (v) {
                    const Smpte2086& s = *v;
                    const float f[10] = {s.primaryRed.x, s.primaryRed.y, s.primaryGreen.x, s.primaryGreen.y,
                                         s.primaryBlue.x, s.primaryBlue.y, s.whitePoint.x, s.whitePoint.y,
                                         s.maxLuminance, s.minLuminance};
                    memcpy(m->smpte2086, f, sizeof(f));
                }
                return AIMAPPER_ERROR_NONE;
            }
            else if constexpr (T == SMT::CTA861_3) {
                m->hasCta861_3 = v.has_value();
                if (v) { m->cta861_3[0] = v->maxContentLightLevel; m->cta861_3[1] = v->maxFrameAverageLightLevel; }
                return AIMAPPER_ERROR_NONE;
            }
            else return AIMAPPER_ERROR_UNSUPPORTED;
        });
    }

    AIMapper_Error listSupportedMetadataTypes(const AIMapper_MetadataTypeDescription** list, size_t* count) override
    {
        static const auto descs = [] {
            std::vector<AIMapper_MetadataTypeDescription> d;
            for (int64_t t = 1; t <= static_cast<int64_t>(StandardMetadataType::STRIDE); t++) {
                const auto st = static_cast<StandardMetadataType>(t);
                const bool settable = st == StandardMetadataType::DATASPACE || st == StandardMetadataType::BLEND_MODE ||
                                      st == StandardMetadataType::SMPTE2086 || st == StandardMetadataType::CTA861_3;
                d.push_back({{"android.hardware.graphics.common.StandardMetadataType", t}, nullptr, true, settable, {}});
            }
            return d;
        }();
        *list = descs.data();
        *count = descs.size();
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error dumpBuffer(buffer_handle_t b, AIMapper_DumpBufferCallback cb, void* ctx) override
    {
        if (!find(b))
            return AIMAPPER_ERROR_BAD_BUFFER;
        std::vector<uint8_t> buf(4096);
        for (int64_t t = 1; t <= static_cast<int64_t>(StandardMetadataType::STRIDE); t++) {
            int32_t n = getStandardMetadata(b, t, buf.data(), buf.size());
            if (n > 0 && static_cast<size_t>(n) <= buf.size())
                cb(ctx, {"android.hardware.graphics.common.StandardMetadataType", t}, buf.data(), n);
        }
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error dumpAllBuffers(AIMapper_BeginDumpBufferCallback begin, AIMapper_DumpBufferCallback cb, void* ctx) override
    {
        std::vector<buffer_handle_t> all;
        {
            std::lock_guard<std::mutex> l(mLock);
            for (auto& [h, r] : mRecords)
                all.push_back(h);
        }
        for (auto h : all) {
            begin(ctx);
            dumpBuffer(h, cb, ctx);
        }
        return AIMAPPER_ERROR_NONE;
    }

    AIMapper_Error getReservedRegion(buffer_handle_t b, void** out, uint64_t* size) override
    {
        Record* r = find(b);
        if (!r)
            return AIMAPPER_ERROR_BAD_BUFFER;
        *size = r->info->reservedSize;
        *out = r->info->reservedSize ? r->base + a3_meta_offset(r->info) + A3_META_SIZE : nullptr;
        return AIMAPPER_ERROR_NONE;
    }

  private:
    Record* find(buffer_handle_t b)
    {
        std::lock_guard<std::mutex> l(mLock);
        auto it = mRecords.find(b);
        return it == mRecords.end() ? nullptr : &it->second;
    }

    std::mutex mLock;
    std::unordered_map<buffer_handle_t, Record> mRecords;
};

vendor::mapper::IMapperProvider<A3Mapper> sProvider;

}  // namespace

extern "C" uint32_t ANDROID_HAL_STABLEC_VERSION = AIMAPPER_VERSION_5;

extern "C" AIMapper_Error AIMapper_loadIMapper(AIMapper** out)
{
    return sProvider.load(out);
}
