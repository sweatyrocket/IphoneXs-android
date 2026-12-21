/*
 * A3 camera HAL: CPU access to A3 gralloc buffers (a3display/gralloc/a3_buffer.h)
 * without libui.  The framework's buffers come from our own allocator: one
 * dma-buf (fds[0]) with the geometry in the handle's ints, so the HAL maps it
 * itself and brackets CPU writes with DMA_BUF_IOCTL_SYNC.
 */
#pragma once

#include <linux/dma-buf.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cutils/native_handle.h>
#include <system/graphics.h>

#include "gralloc/a3_buffer.h"

namespace android {
namespace hardware {
namespace camera {
namespace provider {
namespace implementation {

/* The handle's geometry, or nullptr if it is not an A3 buffer. */
inline const A3HandleInts* a3Info(const native_handle_t* h) {
    if (!h || h->numFds < 1 || h->numInts < static_cast<int>(A3_HANDLE_NUM_INTS)) {
        return nullptr;
    }
    const auto* info = reinterpret_cast<const A3HandleInts*>(&h->data[h->numFds]);
    return info->magic == A3_GRALLOC_MAGIC && info->version == A3_GRALLOC_VERSION ? info
                                                                                  : nullptr;
}

/* A mapping of one buffer, kept while the framework keeps the buffer cached. */
struct A3Mapping {
    A3Mapping() = default;
    A3Mapping(const A3Mapping&) = delete;
    A3Mapping& operator=(const A3Mapping&) = delete;
    ~A3Mapping() { unmap(); }

    bool map(const native_handle_t* h) {
        if (mBase) {
            return true;
        }
        mInfo = a3Info(h);
        if (!mInfo) {
            return false;
        }
        mSize = a3_size(mInfo);
        void* p = mmap(nullptr, mSize, PROT_READ | PROT_WRITE, MAP_SHARED, h->data[0], 0);
        if (p == MAP_FAILED) {
            mInfo = nullptr;
            return false;
        }
        mBase = static_cast<uint8_t*>(p);
        mFd = h->data[0];
        return true;
    }

    void unmap() {
        if (mBase) {
            munmap(mBase, mSize);
        }
        mBase = nullptr;
        mInfo = nullptr;
    }

    /* CPU access brackets (cache maintenance for GPU and display readers). */
    void beginWrite() const { sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW); }
    void endWrite() const { sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW); }

    uint8_t* data() const { return mBase + mInfo->dataOffset; }
    const A3HandleInts& info() const { return *mInfo; }

    /* NV12 / NV21 / YV12 planes in android_ycbcr form. */
    bool ycbcr(android_ycbcr* out) const {
        const A3HandleInts& i = *mInfo;
        uint8_t* d = data();
        memset(out, 0, sizeof(*out));
        out->y = d + i.planes[0].offset;
        out->ystride = i.planes[0].stride;
        switch (i.format) {
        case A3_PF_YCBCR_420_888:  // NV12
            out->cb = d + i.planes[1].offset;
            out->cr = d + i.planes[1].offset + 1;
            out->cstride = i.planes[1].stride;
            out->chroma_step = 2;
            return true;
        case A3_PF_YCRCB_420_SP:  // NV21
            out->cr = d + i.planes[1].offset;
            out->cb = d + i.planes[1].offset + 1;
            out->cstride = i.planes[1].stride;
            out->chroma_step = 2;
            return true;
        case A3_PF_YV12:
            out->cr = d + i.planes[1].offset;
            out->cb = d + i.planes[2].offset;
            out->cstride = i.planes[1].stride;
            out->chroma_step = 1;
            return true;
        default:
            return false;
        }
    }

private:
    void sync(uint64_t flags) const {
        struct dma_buf_sync s = {flags};
        (void)ioctl(mFd, DMA_BUF_IOCTL_SYNC, &s);  // ENOTTY on a memfd: fine
    }

    uint8_t* mBase = nullptr;
    size_t mSize = 0;
    int mFd = -1;
    const A3HandleInts* mInfo = nullptr;
};

}  // namespace implementation
}  // namespace provider
}  // namespace camera
}  // namespace hardware
}  // namespace android
