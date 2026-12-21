// a3-allocator: android.hardware.graphics.allocator.IAllocator/default (V2)
// for the A3 boots.  Each buffer is one dma-buf from /dev/dma_heap/system, so
// the A12 GPU (Mesa asahi, u_gralloc_a3) can import it and the CPU, SwiftShader
// and a3-composer can mmap it; without the heap (VM rehearsal) a sealed memfd.
// The matching stable-C mapper is mapper.a3.so (getIMapperLibrarySuffix() ==
// "a3").
#include <aidl/android/hardware/graphics/allocator/AllocationError.h>
#include <aidl/android/hardware/graphics/allocator/BnAllocator.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/log.h>
#include <fcntl.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>

#include "gralloc/a3_buffer.h"

using aidl::android::hardware::common::NativeHandle;
using aidl::android::hardware::graphics::allocator::AllocationError;
using aidl::android::hardware::graphics::allocator::AllocationResult;
using aidl::android::hardware::graphics::allocator::BnAllocator;
using aidl::android::hardware::graphics::allocator::BufferDescriptorInfo;
using aidl::android::hardware::graphics::common::BufferUsage;

#define TAG "a3-allocator"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

namespace {

constexpr int64_t kProtected = static_cast<int64_t>(BufferUsage::PROTECTED);

ndk::ScopedAStatus error(AllocationError e)
{
    return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(e));
}

/* Validates and fills geometry; false if unsupported. */
bool describe(const BufferDescriptorInfo& d, A3HandleInts* h)
{
    if (d.width <= 0 || d.height <= 0 || d.layerCount <= 0 || d.layerCount > 8 ||
        d.width > 16384 || d.height > 16384 || d.reservedSize < 0 || d.reservedSize > (1 << 20))
        return false;
    if (static_cast<int64_t>(d.usage) & kProtected)
        return false;
    memset(h, 0, sizeof(*h));
    h->magic = A3_GRALLOC_MAGIC;
    h->version = A3_GRALLOC_VERSION;
    h->width = static_cast<uint32_t>(d.width);
    h->height = static_cast<uint32_t>(d.height);
    h->layerCount = static_cast<uint32_t>(d.layerCount);
    h->formatRequested = static_cast<int32_t>(d.format);
    h->format = h->formatRequested == A3_PF_IMPLEMENTATION_DEFINED ? A3_PF_RGBA_8888
                                                                   : h->formatRequested;
    const uint64_t usage = static_cast<uint64_t>(d.usage);
    h->usageLo = static_cast<uint32_t>(usage);
    h->usageHi = static_cast<uint32_t>(usage >> 32);
    if (h->format == A3_PF_BLOB && (d.height != 1 || d.layerCount != 1))
        return false;
    return a3_layout(h, static_cast<uint32_t>(d.reservedSize)) == 0;
}

class Allocator final : public BnAllocator {
  public:
    ndk::ScopedAStatus allocate(const std::vector<uint8_t>&, int32_t, AllocationResult*) override
    {
        return error(AllocationError::UNSUPPORTED);  // mapper@4 descriptors not supported
    }

    ndk::ScopedAStatus allocate2(const BufferDescriptorInfo& d, int32_t count,
                                 AllocationResult* out) override
    {
        A3HandleInts h;
        if (count <= 0 || count > 64)
            return error(AllocationError::BAD_DESCRIPTOR);
        if (!describe(d, &h)) {
            LOGE("unsupported %dx%d layers=%d format=0x%x usage=0x%llx", d.width, d.height,
                 d.layerCount, static_cast<int>(d.format),
                 static_cast<unsigned long long>(static_cast<int64_t>(d.usage)));
            return error(AllocationError::UNSUPPORTED);
        }
        char name[129] = {};
        memcpy(name, d.name.data(), d.name.size());
        out->stride = static_cast<int32_t>(h.stridePx);
        out->buffers.clear();
        for (int32_t i = 0; i < count; i++) {
            int fd = allocFd(a3_size(&h));
            if (fd < 0) {
                out->buffers.clear();
                return error(AllocationError::NO_RESOURCES);
            }
            void* m = mmap(nullptr, sizeof(A3SharedMeta), PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                           static_cast<off_t>(a3_meta_offset(&h)));
            if (m == MAP_FAILED) {
                LOGE("mmap meta: %s", strerror(errno));
                close(fd);
                out->buffers.clear();
                return error(AllocationError::NO_RESOURCES);
            }
            A3SharedMeta* meta = static_cast<A3SharedMeta*>(m);
            memset(meta, 0, sizeof(*meta));
            meta->magic = A3_GRALLOC_MAGIC;
            memcpy(meta->name, name, sizeof(meta->name) - 1);
            munmap(m, sizeof(A3SharedMeta));
            const uint64_t id = (static_cast<uint64_t>(getpid()) << 32) | ++mNextId;
            h.idLo = static_cast<uint32_t>(id);
            h.idHi = static_cast<uint32_t>(id >> 32);
            NativeHandle nh;
            nh.fds.emplace_back(fd);
            const int32_t* words = reinterpret_cast<const int32_t*>(&h);
            nh.ints.assign(words, words + A3_HANDLE_NUM_INTS);
            out->buffers.push_back(std::move(nh));
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus isSupported(const BufferDescriptorInfo& d, bool* out) override
    {
        A3HandleInts h;
        *out = describe(d, &h);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getIMapperLibrarySuffix(std::string* out) override
    {
        *out = "a3";
        return ndk::ScopedAStatus::ok();
    }

  private:
    /* A dma-buf of the system heap (zeroed by the kernel), else a sealed memfd. */
    int allocFd(uint64_t size)
    {
        if (mHeap == -2)
            mHeap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
        if (mHeap >= 0) {
            struct dma_heap_allocation_data a = {};
            a.len = size;
            a.fd_flags = O_RDWR | O_CLOEXEC;
            if (ioctl(mHeap, DMA_HEAP_IOCTL_ALLOC, &a) == 0)
                return static_cast<int>(a.fd);
            LOGE("dma_heap %llu bytes: %s", static_cast<unsigned long long>(size), strerror(errno));
            return -1;
        }
        int fd = memfd_create("a3-gralloc", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) < 0) {
            LOGE("memfd %llu bytes: %s", static_cast<unsigned long long>(size), strerror(errno));
            if (fd >= 0)
                close(fd);
            return -1;
        }
        (void)fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
        return fd;
    }

    int mHeap = -2;
    std::atomic<uint32_t> mNextId{0};
};

}  // namespace

int main()
{
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto alloc = ndk::SharedRefBase::make<Allocator>();
    const std::string instance = std::string(Allocator::descriptor) + "/default";
    binder_status_t st = AServiceManager_addService(alloc->asBinder().get(), instance.c_str());
    if (st != STATUS_OK) {
        LOGE("addService %s failed: %d", instance.c_str(), st);
        return 1;
    }
    LOGI("registered %s (dma-heap buffers, mapper suffix a3)", instance.c_str());
    ABinderProcess_joinThreadPool();
    return 1;
}
