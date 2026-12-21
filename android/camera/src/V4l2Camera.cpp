/*
 * A3 camera HAL: see V4l2Camera.h.  Modelled on goldfish's QemuCamera
 * (Apache 2.0, The Android Open Source Project).
 */

#define FAILURE_DEBUG_PREFIX "V4l2Camera"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <algorithm>

#include <libyuv/convert_argb.h>
#include <libyuv/planar_functions.h>
#include <libyuv/scale.h>
#include <log/log.h>
#include <system/camera_metadata.h>

#include "V4l2Camera.h"
#include "debug.h"
#include "metadata_utils.h"

namespace android {
namespace hardware {
namespace camera {
namespace provider {
namespace implementation {
namespace hw {

using base::unique_fd;

namespace {
constexpr char kClass[] = "V4l2Camera";

constexpr int kMinFPS = 15;
constexpr int kMaxFPS = 30;
constexpr int64_t kOneSecondNs = 1000000000;
constexpr int64_t kMinFrameDurationNs = kOneSecondNs / kMaxFPS;
constexpr int64_t kMaxFrameDurationNs = kOneSecondNs / kMinFPS;
// The ISP's own auto exposure decides; these are what the results report.
constexpr int64_t kDefaultSensorExposureTimeNs = kOneSecondNs / 60;
constexpr int32_t kMinSensorSensitivity = 25;
constexpr int32_t kMaxSensorSensitivity = 2400;
constexpr int32_t kDefaultSensorSensitivity = 200;
constexpr unsigned kNumV4l2Buffers = 4;
// the session paces on our dequeue, which waits for the ISP's next frame
constexpr int64_t kPacingNs = 1000;

const float kColorCorrectionGains[4] = {1.0f, 1.0f, 1.0f, 1.0f};
const camera_metadata_rational_t kRationalZero = {.numerator = 0, .denominator = 128};
const camera_metadata_rational_t kRationalOne = {.numerator = 128, .denominator = 128};
const camera_metadata_rational_t kColorCorrectionTransform[9] = {
    kRationalOne, kRationalZero, kRationalZero,
    kRationalZero, kRationalOne, kRationalZero,
    kRationalZero, kRationalZero, kRationalOne};

constexpr BufferUsage usageOr(const BufferUsage a, const BufferUsage b) {
    return static_cast<BufferUsage>(static_cast<uint64_t>(a) | static_cast<uint64_t>(b));
}

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r < 0 && errno == EINTR);
    return r;
}

// The centre of `f` with the aspect ratio of `target` (even offsets and sizes).
struct Nv12View {
    const uint8_t* y;
    const uint8_t* uv;
    unsigned stride;
    unsigned w, h;
};

Nv12View cropToAspect(const uint8_t* y, const uint8_t* uv, unsigned stride, unsigned w,
                      unsigned h, const Rect<uint16_t> target) {
    unsigned cw = w, ch = h;
    const uint64_t lhs = uint64_t(w) * target.height, rhs = uint64_t(target.width) * h;
    if (lhs > rhs) {
        cw = std::min(w, unsigned(uint64_t(h) * target.width / target.height) & ~1u);
    } else if (lhs < rhs) {
        ch = std::min(h, unsigned(uint64_t(w) * target.height / target.width) & ~1u);
    }
    const unsigned cx = ((w - cw) / 2) & ~1u, cy = ((h - ch) / 2) & ~1u;
    return {y + size_t(cy) * stride + cx, uv + size_t(cy / 2) * stride + cx, stride, cw, ch};
}

// Scales (and crops to aspect) an NV12 frame into an NV12 destination.
void scaleNv12(const Nv12View& s, uint8_t* dy, unsigned dys, uint8_t* duv, unsigned duvs,
               unsigned dw, unsigned dh) {
    if (s.w == dw && s.h == dh) {
        libyuv::NV12Copy(s.y, s.stride, s.uv, s.stride, dy, dys, duv, duvs, dw, dh);
    } else {
        libyuv::NV12Scale(s.y, s.stride, s.uv, s.stride, s.w, s.h, dy, dys, duv, duvs, dw, dh,
                          libyuv::kFilterBilinear);
    }
}
}  // namespace

V4l2Camera::V4l2Camera(const Parameters& params)
        : mParams(params), mAFStateMachine(200, 1, 2) {}

V4l2Camera::~V4l2Camera() {
    close();
}

std::tuple<PixelFormat, BufferUsage, Dataspace, int32_t>
V4l2Camera::overrideStreamParams(const PixelFormat format, const BufferUsage usage,
                                 const Dataspace dataspace) const {
    constexpr BufferUsage kExtraUsage =
        usageOr(BufferUsage::CAMERA_OUTPUT, BufferUsage::CPU_WRITE_OFTEN);

    switch (format) {
    case PixelFormat::IMPLEMENTATION_DEFINED:
        // the A3 allocator makes these RGBA_8888: displayed and sampled as is
        return {PixelFormat::RGBA_8888, usageOr(usage, kExtraUsage), Dataspace::UNKNOWN, 4};

    case PixelFormat::YCBCR_420_888:  // NV12 in the A3 allocator
        return {PixelFormat::YCBCR_420_888, usageOr(usage, kExtraUsage), Dataspace::JFIF, 4};

    case PixelFormat::BLOB:
        if (dataspace == Dataspace::JFIF) {
            return {PixelFormat::BLOB, usageOr(usage, kExtraUsage), Dataspace::JFIF, 4};
        }
        return {format, usage, dataspace, FAILURE(kErrorBadDataspace)};

    default:
        return {format, usage, dataspace, FAILURE(kErrorBadFormat)};
    }
}

bool V4l2Camera::configure(const CameraMetadata& sessionParams, size_t nStreams,
                           const Stream* streams, const HalStream* halStreams) {
    applyMetadata(sessionParams);

    // The smallest mode that covers every stream, else the largest.
    unsigned needW = 0, needH = 0;
    mStreamInfoCache.clear();
    for (; nStreams > 0; --nStreams, ++streams, ++halStreams) {
        const int32_t id = streams->id;
        LOG_ALWAYS_FATAL_IF(halStreams->id != id);
        StreamInfo& si = mStreamInfoCache[id];
        si.size.width = streams->width;
        si.size.height = streams->height;
        si.pixelFormat = halStreams->overrideFormat;
        si.blobBufferSize = streams->bufferSize;
        needW = std::max<unsigned>(needW, streams->width);
        needH = std::max<unsigned>(needH, streams->height);
    }

    Rect<uint16_t> mode = {0, 0};
    for (const auto& m : mParams.modes) {
        const uint64_t area = uint64_t(m.width) * m.height;
        if (m.width >= needW && m.height >= needH &&
            (!mode.width || area < uint64_t(mode.width) * mode.height)) {
            mode = m;
        }
    }
    if (!mode.width) {
        for (const auto& m : mParams.modes) {
            if (uint64_t(m.width) * m.height > uint64_t(mode.width) * mode.height) {
                mode = m;
            }
        }
    }

    if (mFd.ok() && mode.width == mMode.width && mode.height == mMode.height) {
        return true;
    }
    stopStreaming();
    return startStreaming(mode);
}

bool V4l2Camera::startStreaming(const Rect<uint16_t> mode) {
    unique_fd fd(open(mParams.devPath.c_str(), O_RDWR | O_CLOEXEC));
    if (!fd.ok()) {
        return FAILURE_V(false, "open(%s): %s", mParams.devPath.c_str(), strerror(errno));
    }

    struct v4l2_format fmt = {};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = mode.width;
    fmt.fmt.pix.height = mode.height;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd.get(), VIDIOC_S_FMT, &fmt) < 0) {
        return FAILURE_V(false, "S_FMT %ux%u: %s", mode.width, mode.height, strerror(errno));
    }

    struct v4l2_requestbuffers rb = {};
    rb.count = kNumV4l2Buffers;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    rb.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd.get(), VIDIOC_REQBUFS, &rb) < 0 || rb.count < 2) {
        return FAILURE_V(false, "REQBUFS: %s", strerror(errno));
    }

    mBuffers.clear();
    for (unsigned i = 0; i < rb.count; ++i) {
        struct v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (xioctl(fd.get(), VIDIOC_QUERYBUF, &b) < 0) {
            break;
        }
        void* p = mmap(nullptr, b.length, PROT_READ, MAP_SHARED, fd.get(), b.m.offset);
        if (p == MAP_FAILED) {
            break;
        }
        mBuffers.emplace_back(static_cast<uint8_t*>(p), b.length);
        if (xioctl(fd.get(), VIDIOC_QBUF, &b) < 0) {
            break;
        }
    }
    if (mBuffers.size() != rb.count) {
        for (auto& [p, n] : mBuffers) {
            munmap(p, n);
        }
        mBuffers.clear();
        return FAILURE_V(false, "buffer setup: %s", strerror(errno));
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd.get(), VIDIOC_STREAMON, &type) < 0) {
        for (auto& [p, n] : mBuffers) {
            munmap(p, n);
        }
        mBuffers.clear();
        return FAILURE_V(false, "STREAMON: %s", strerror(errno));
    }

    mFd = std::move(fd);
    mMode = {static_cast<uint16_t>(fmt.fmt.pix.width), static_cast<uint16_t>(fmt.fmt.pix.height)};
    mStride = fmt.fmt.pix.bytesperline;
    ALOGI("%s: %s streaming %ux%u NV12", kClass, mParams.label.c_str(), mMode.width,
          mMode.height);
    return true;
}

void V4l2Camera::stopStreaming() {
    if (!mFd.ok()) {
        return;
    }
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    xioctl(mFd.get(), VIDIOC_STREAMOFF, &type);
    for (auto& [p, n] : mBuffers) {
        munmap(p, n);
    }
    mBuffers.clear();
    mFd.reset();  // the ISP powers down once nobody holds it
    mMode = {0, 0};
}

void V4l2Camera::close() {
    mStreamInfoCache.clear();
    stopStreaming();
}

int V4l2Camera::dequeueNewest() {
    int newest = -1;
    for (int timeoutMs = 1000;; timeoutMs = 0) {
        struct pollfd p = {mFd.get(), POLLIN, 0};
        if (poll(&p, 1, timeoutMs) != 1) {
            break;
        }
        struct v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (xioctl(mFd.get(), VIDIOC_DQBUF, &b) < 0) {
            break;
        }
        if (newest >= 0) {
            requeue(newest);  // a newer frame is ready: drop the older one
        }
        newest = b.index;
    }
    return newest;
}

void V4l2Camera::requeue(const int index) {
    struct v4l2_buffer b = {};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = index;
    xioctl(mFd.get(), VIDIOC_QBUF, &b);
}

std::tuple<int64_t, int64_t, CameraMetadata, std::vector<StreamBuffer>,
           std::vector<DelayedStreamBuffer>>
V4l2Camera::processCaptureRequest(CameraMetadata metadataUpdate, Span<CachedStreamBuffer*> csbs) {
    CameraMetadata resultMetadata = metadataUpdate.metadata.empty()
                                        ? updateCaptureResultMetadata()
                                        : applyMetadata(std::move(metadataUpdate));

    const size_t csbsSize = csbs.size();
    std::vector<StreamBuffer> outputBuffers;
    std::vector<DelayedStreamBuffer> delayedOutputBuffers;
    outputBuffers.reserve(csbsSize);

    const int index = mFd.ok() ? dequeueNewest() : -1;
    Frame f;
    if (index >= 0) {
        f.y = mBuffers[index].first;
        f.uv = f.y + size_t(mStride) * mMode.height;
        f.stride = mStride;
        f.size = mMode;
    }

    for (size_t i = 0; i < csbsSize; ++i) {
        CachedStreamBuffer* csb = csbs[i];
        LOG_ALWAYS_FATAL_IF(!csb);

        const StreamInfo* si = csb->getStreamInfo<StreamInfo>();
        if (!si) {
            const auto sii = mStreamInfoCache.find(csb->getStreamId());
            if (sii == mStreamInfoCache.end()) {
                ALOGE("%s:%s:%d could not find stream=%d in the cache", kClass, __func__,
                      __LINE__, csb->getStreamId());
            } else {
                si = &sii->second;
                csb->setStreamInfo(si);
            }
        }

        if (!si || index < 0) {
            outputBuffers.push_back(csb->finish(false));
        } else if (si->pixelFormat == PixelFormat::BLOB) {
            delayedOutputBuffers.push_back(captureJpeg(f, *si, csb));
        } else {
            outputBuffers.push_back(csb->finish(fillBuffer(f, *si, csb)));
        }
    }

    if (index >= 0) {
        requeue(index);
    }

    return make_tuple(index >= 0 ? kPacingNs : FAILURE(-1), kDefaultSensorExposureTimeNs,
                      std::move(resultMetadata), std::move(outputBuffers),
                      std::move(delayedOutputBuffers));
}

bool V4l2Camera::fillBuffer(const Frame& f, const StreamInfo& si, CachedStreamBuffer* csb) const {
    if (!csb->waitAcquireFence(kMaxFrameDurationNs / 1000000)) {
        return FAILURE(false);
    }
    A3Mapping* m = csb->map();
    if (!m) {
        return FAILURE(false);
    }

    const A3HandleInts& info = m->info();
    const unsigned w = std::min<unsigned>(si.size.width, info.width);
    const unsigned h = std::min<unsigned>(si.size.height, info.height);
    const Nv12View src = cropToAspect(f.y, f.uv, f.stride, f.size.width, f.size.height,
                                      {static_cast<uint16_t>(w), static_cast<uint16_t>(h)});
    uint8_t* const d = m->data();
    bool ok = true;

    m->beginWrite();
    switch (info.format) {
    case A3_PF_YCBCR_420_888:  // NV12
        scaleNv12(src, d + info.planes[0].offset, info.planes[0].stride,
                  d + info.planes[1].offset, info.planes[1].stride, w, h);
        break;

    case A3_PF_RGBA_8888:
    case A3_PF_RGBX_8888: {
        // libyuv's ABGR is R, G, B, A in memory: Android's RGBA_8888
        const unsigned dstStride = info.planes[0].stride;
        if (src.w == w && src.h == h) {
            libyuv::NV12ToABGR(src.y, src.stride, src.uv, src.stride, d, dstStride, w, h);
        } else {
            thread_local std::vector<uint8_t> tmp;
            const unsigned ts = (w + 1) & ~1u;
            tmp.resize(size_t(ts) * h + size_t(ts) * ((h + 1) / 2));
            uint8_t* ty = tmp.data();
            uint8_t* tuv = ty + size_t(ts) * h;
            scaleNv12(src, ty, ts, tuv, ts, w, h);
            libyuv::NV12ToABGR(ty, ts, tuv, ts, d, dstStride, w, h);
        }
        break;
    }

    default:
        ALOGE("%s:%s:%d: unexpected buffer format 0x%x", kClass, __func__, __LINE__,
              static_cast<unsigned>(info.format));
        ok = false;
        break;
    }
    m->endWrite();
    return ok;
}

DelayedStreamBuffer V4l2Camera::captureJpeg(const Frame& f, const StreamInfo& si,
                                            CachedStreamBuffer* csb) const {
    // Copy the frame (cropped and scaled to the JPEG size) now; compress later
    // on the session's delayed thread.
    const Rect<uint16_t> size = si.size;
    const unsigned stride = (size.width + 1) & ~1u;
    auto image = std::make_shared<std::vector<uint8_t>>(size_t(stride) * size.height +
                                                         size_t(stride) * ((size.height + 1) / 2));
    uint8_t* const ty = image->data();
    uint8_t* const tuv = ty + size_t(stride) * size.height;
    scaleNv12(cropToAspect(f.y, f.uv, f.stride, f.size.width, f.size.height, size), ty, stride,
              tuv, stride, size.width, size.height);

    const uint32_t jpegBufferSize = si.blobBufferSize;
    CameraMetadata metadata = mCaptureResultMetadata;

    return [csb, image, size, stride, ty, tuv, metadata = std::move(metadata),
            jpegBufferSize](const bool ok) -> StreamBuffer {
        if (!ok || !csb->waitAcquireFence(kMaxFrameDurationNs / 1000000)) {
            return csb->finish(false);
        }
        android_ycbcr ycbcr = {};
        ycbcr.y = ty;
        ycbcr.cb = tuv;
        ycbcr.cr = tuv + 1;
        ycbcr.ystride = stride;
        ycbcr.cstride = stride;
        ycbcr.chroma_step = 2;
        return csb->finish(compressJpeg(size, ycbcr, metadata, csb, jpegBufferSize));
    };
}

CameraMetadata V4l2Camera::applyMetadata(const CameraMetadata& metadata) {
    const camera_metadata_t* const raw =
        reinterpret_cast<const camera_metadata_t*>(metadata.metadata.data());
    camera_metadata_ro_entry_t entry;

    const int64_t frameDurationNs =
        getFrameDuration(raw, kMinFrameDurationNs, kMinFrameDurationNs, kMaxFrameDurationNs);

    const camera_metadata_enum_android_control_af_mode_t afMode =
        find_camera_metadata_ro_entry(raw, ANDROID_CONTROL_AF_MODE, &entry)
            ? ANDROID_CONTROL_AF_MODE_OFF
            : static_cast<camera_metadata_enum_android_control_af_mode_t>(entry.data.u8[0]);

    const camera_metadata_enum_android_control_af_trigger_t afTrigger =
        find_camera_metadata_ro_entry(raw, ANDROID_CONTROL_AF_TRIGGER, &entry)
            ? ANDROID_CONTROL_AF_TRIGGER_IDLE
            : static_cast<camera_metadata_enum_android_control_af_trigger_t>(entry.data.u8[0]);

    const auto af = mAFStateMachine(afMode, afTrigger);

    CameraMetadataMap m = parseCameraMetadataMap(metadata);

    m[ANDROID_COLOR_CORRECTION_GAINS] = kColorCorrectionGains;
    m[ANDROID_COLOR_CORRECTION_TRANSFORM] = kColorCorrectionTransform;
    m[ANDROID_CONTROL_AE_STATE] = uint8_t(ANDROID_CONTROL_AE_STATE_CONVERGED);
    m[ANDROID_CONTROL_AF_STATE] = uint8_t(af.first);
    m[ANDROID_CONTROL_AWB_STATE] = uint8_t(ANDROID_CONTROL_AWB_STATE_CONVERGED);
    m[ANDROID_FLASH_STATE] = uint8_t(ANDROID_FLASH_STATE_UNAVAILABLE);
    m[ANDROID_LENS_APERTURE] = getDefaultAperture();
    m[ANDROID_LENS_FOCAL_LENGTH] = getDefaultFocalLength();
    m[ANDROID_LENS_FOCUS_DISTANCE] = af.second;
    m[ANDROID_LENS_STATE] = uint8_t(getAfLensState(af.first));
    m[ANDROID_REQUEST_PIPELINE_DEPTH] = uint8_t(4);
    m[ANDROID_SENSOR_FRAME_DURATION] = frameDurationNs;
    m[ANDROID_SENSOR_EXPOSURE_TIME] = kDefaultSensorExposureTimeNs;
    m[ANDROID_SENSOR_SENSITIVITY] = kDefaultSensorSensitivity;
    m[ANDROID_SENSOR_TIMESTAMP] = int64_t(0);
    m[ANDROID_SENSOR_ROLLING_SHUTTER_SKEW] = kMinFrameDurationNs / 2;
    m[ANDROID_STATISTICS_SCENE_FLICKER] = uint8_t(ANDROID_STATISTICS_SCENE_FLICKER_NONE);

    std::optional<CameraMetadata> maybeSerialized = serializeCameraMetadataMap(m);
    if (maybeSerialized) {
        mCaptureResultMetadata = std::move(maybeSerialized.value());
    }

    {  // reset ANDROID_CONTROL_AF_TRIGGER to IDLE
        camera_metadata_t* const raw =
            reinterpret_cast<camera_metadata_t*>(mCaptureResultMetadata.metadata.data());

        camera_metadata_ro_entry_t entry;
        const auto newTriggerValue = ANDROID_CONTROL_AF_TRIGGER_IDLE;

        if (find_camera_metadata_ro_entry(raw, ANDROID_CONTROL_AF_TRIGGER, &entry)) {
            return mCaptureResultMetadata;
        } else if (entry.data.i32[0] == newTriggerValue) {
            return mCaptureResultMetadata;
        } else {
            CameraMetadata result = mCaptureResultMetadata;

            if (update_camera_metadata_entry(raw, entry.index, &newTriggerValue, 1, nullptr)) {
                ALOGW("%s:%s:%d: update_camera_metadata_entry(ANDROID_CONTROL_AF_TRIGGER) "
                      "failed", kClass, __func__, __LINE__);
            }

            return result;
        }
    }
}

CameraMetadata V4l2Camera::updateCaptureResultMetadata() {
    camera_metadata_t* const raw =
        reinterpret_cast<camera_metadata_t*>(mCaptureResultMetadata.metadata.data());

    const auto af = mAFStateMachine();

    camera_metadata_ro_entry_t entry;

    if (!find_camera_metadata_ro_entry(raw, ANDROID_CONTROL_AF_STATE, &entry)) {
        update_camera_metadata_entry(raw, entry.index, &af.first, 1, nullptr);
    }
    if (!find_camera_metadata_ro_entry(raw, ANDROID_LENS_FOCUS_DISTANCE, &entry)) {
        update_camera_metadata_entry(raw, entry.index, &af.second, 1, nullptr);
    }

    return metadataCompact(mCaptureResultMetadata);
}

////////////////////////////////////////////////////////////////////////////////

Span<const std::pair<int32_t, int32_t>> V4l2Camera::getTargetFpsRanges() const {
    // ordered to satisfy testPreviewFpsRangeByCamera
    static const std::pair<int32_t, int32_t> targetFpsRanges[] = {
        {kMinFPS, kMaxFPS},
        {kMaxFPS, kMaxFPS},
    };
    return targetFpsRanges;
}

Span<const Rect<uint16_t>> V4l2Camera::getAvailableThumbnailSizes() const {
    return {mParams.availableThumbnailResolutions.begin(),
            mParams.availableThumbnailResolutions.end()};
}

bool V4l2Camera::isBackFacing() const {
    return mParams.isBackFacing;
}

// iPhone XS: rear wide f/1.8, 4.25 mm; front f/2.2, 2.87 mm.
Span<const float> V4l2Camera::getAvailableApertures() const {
    static const float rear[] = {1.8f};
    static const float front[] = {2.2f};
    return mParams.isBackFacing ? Span<const float>(rear) : Span<const float>(front);
}

Span<const float> V4l2Camera::getAvailableFocalLength() const {
    static const float rear[] = {4.25f};
    static const float front[] = {2.87f};
    return mParams.isBackFacing ? Span<const float>(rear) : Span<const float>(front);
}

float V4l2Camera::getDefaultAperture() const {
    return getAvailableApertures()[0];
}

float V4l2Camera::getDefaultFocalLength() const {
    return getAvailableFocalLength()[0];
}

std::tuple<int32_t, int32_t, int32_t> V4l2Camera::getMaxNumOutputStreams() const {
    return {
        0,  // raw
        2,  // processed
        1,  // jpeg
    };
}

uint32_t V4l2Camera::getAvailableCapabilitiesBitmap() const {
    return 1U << ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE;
}

Span<const PixelFormat> V4l2Camera::getSupportedPixelFormats() const {
    static const PixelFormat supportedPixelFormats[] = {
        PixelFormat::IMPLEMENTATION_DEFINED,
        PixelFormat::YCBCR_420_888,
        PixelFormat::BLOB,
    };
    return {supportedPixelFormats};
}

Span<const Rect<uint16_t>> V4l2Camera::getSupportedResolutions() const {
    return {mParams.supportedResolutions.begin(), mParams.supportedResolutions.end()};
}

int64_t V4l2Camera::getMinFrameDurationNs() const {
    return kMinFrameDurationNs;
}

int64_t V4l2Camera::getStallFrameDurationNs() const {
    return kMinFrameDurationNs;  // JPEG is compressed off the capture thread
}

int32_t V4l2Camera::getSensorOrientation() const {
    return mParams.sensorOrientation;
}

Rect<uint16_t> V4l2Camera::getSensorSize() const {
    return mParams.sensorSize;
}

uint8_t V4l2Camera::getSensorColorFilterArrangement() const {
    return ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB;
}

std::pair<int32_t, int32_t> V4l2Camera::getSensorSensitivityRange() const {
    return {kMinSensorSensitivity, kMaxSensorSensitivity};
}

std::pair<int64_t, int64_t> V4l2Camera::getSensorExposureTimeRange() const {
    return {kOneSecondNs / 10000, kMaxFrameDurationNs};
}

int64_t V4l2Camera::getSensorMaxFrameDuration() const {
    return kMaxFrameDurationNs;
}

std::pair<int32_t, int32_t> V4l2Camera::getDefaultTargetFpsRange(const RequestTemplate tpl) const {
    switch (tpl) {
    case RequestTemplate::PREVIEW:
    case RequestTemplate::VIDEO_RECORD:
    case RequestTemplate::VIDEO_SNAPSHOT:
        return {kMaxFPS, kMaxFPS};
    default:
        return {kMinFPS, kMaxFPS};
    }
}

int64_t V4l2Camera::getDefaultSensorExpTime() const {
    return kDefaultSensorExposureTimeNs;
}

int64_t V4l2Camera::getDefaultSensorFrameDuration() const {
    return kMinFrameDurationNs;
}

int32_t V4l2Camera::getDefaultSensorSensitivity() const {
    return kDefaultSensorSensitivity;
}

}  // namespace hw
}  // namespace implementation
}  // namespace provider
}  // namespace camera
}  // namespace hardware
}  // namespace android
