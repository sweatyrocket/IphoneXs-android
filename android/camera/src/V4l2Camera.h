/*
 * A3 camera HAL: an HwCamera over a V4L2 NV12 capture device, the
 * iPhone XS's ISP (Orchard's t8010_isp).  The ISP runs its own auto exposure,
 * white balance and focus; this camera streams the mode that covers the
 * configured streams and scales/crops/converts each frame into the
 * framework's buffers (libyuv), JPEG through libjpeg.
 */
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include <android-base/unique_fd.h>

#include "AFStateMachine.h"
#include "HwCamera.h"

namespace android {
namespace hardware {
namespace camera {
namespace provider {
namespace implementation {
namespace hw {

struct V4l2Camera : public HwCamera {
    struct Parameters {
        std::string devPath;
        std::string label;
        std::vector<Rect<uint16_t>> modes;  // the device's NV12 sizes
        std::vector<Rect<uint16_t>> supportedResolutions;
        std::vector<Rect<uint16_t>> availableThumbnailResolutions;
        Rect<uint16_t> sensorSize;
        int32_t sensorOrientation;
        bool isBackFacing;
    };

    explicit V4l2Camera(const Parameters& params);
    ~V4l2Camera() override;

    std::tuple<PixelFormat, BufferUsage, Dataspace, int32_t>
        overrideStreamParams(PixelFormat, BufferUsage, Dataspace) const override;

    bool configure(const CameraMetadata& sessionParams, size_t nStreams,
                   const Stream* streams, const HalStream* halStreams) override;
    void close() override;

    std::tuple<int64_t, int64_t, CameraMetadata, std::vector<StreamBuffer>,
               std::vector<DelayedStreamBuffer>>
        processCaptureRequest(CameraMetadata, Span<CachedStreamBuffer*>) override;

    // metadata
    uint32_t getAvailableCapabilitiesBitmap() const override;
    Span<const std::pair<int32_t, int32_t>> getTargetFpsRanges() const override;
    Span<const Rect<uint16_t>> getAvailableThumbnailSizes() const override;
    bool isBackFacing() const override;
    Span<const float> getAvailableApertures() const override;
    Span<const float> getAvailableFocalLength() const override;
    std::tuple<int32_t, int32_t, int32_t> getMaxNumOutputStreams() const override;
    Span<const PixelFormat> getSupportedPixelFormats() const override;
    Span<const Rect<uint16_t>> getSupportedResolutions() const override;
    int64_t getMinFrameDurationNs() const override;
    int64_t getStallFrameDurationNs() const override;
    int32_t getSensorOrientation() const override;
    Rect<uint16_t> getSensorSize() const override;
    uint8_t getSensorColorFilterArrangement() const override;
    std::pair<int32_t, int32_t> getSensorSensitivityRange() const override;
    std::pair<int64_t, int64_t> getSensorExposureTimeRange() const override;
    int64_t getSensorMaxFrameDuration() const override;

    std::pair<int32_t, int32_t> getDefaultTargetFpsRange(RequestTemplate) const override;
    float getDefaultAperture() const override;
    float getDefaultFocalLength() const override;
    int64_t getDefaultSensorExpTime() const override;
    int64_t getDefaultSensorFrameDuration() const override;
    int32_t getDefaultSensorSensitivity() const override;

private:
    struct StreamInfo {
        Rect<uint16_t> size;
        PixelFormat pixelFormat;
        uint32_t blobBufferSize;
    };

    // A dequeued V4L2 frame: NV12, `stride` bytes per row for both planes.
    struct Frame {
        const uint8_t* y = nullptr;
        const uint8_t* uv = nullptr;
        unsigned stride = 0;
        Rect<uint16_t> size;
    };

    bool startStreaming(Rect<uint16_t> mode);
    void stopStreaming();
    int dequeueNewest();  // buffer index, or -1
    void requeue(int index);

    bool fillBuffer(const Frame& f, const StreamInfo& si, CachedStreamBuffer* csb) const;
    DelayedStreamBuffer captureJpeg(const Frame& f, const StreamInfo& si,
                                    CachedStreamBuffer* csb) const;
    CameraMetadata applyMetadata(const CameraMetadata& metadata);
    CameraMetadata updateCaptureResultMetadata();

    const Parameters& mParams;
    AFStateMachine mAFStateMachine;
    std::unordered_map<int32_t, StreamInfo> mStreamInfoCache;
    base::unique_fd mFd;
    Rect<uint16_t> mMode = {0, 0};
    unsigned mStride = 0;
    std::vector<std::pair<uint8_t*, size_t>> mBuffers;  // V4L2 MMAP buffers
    CameraMetadata mCaptureResultMetadata;
};

}  // namespace hw
}  // namespace implementation
}  // namespace provider
}  // namespace camera
}  // namespace hardware
}  // namespace android
