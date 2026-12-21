/*
 * A3 camera HAL: android.hardware.camera.provider (AIDL V1) for the
 * iPhone XS.  Lists the ISP's V4L2 capture devices (Orchard's t8010_isp:
 * "Rear camera", "Front camera") and serves them through goldfish's camera
 * provider (Apache 2.0, The Android Open Source Project) with V4l2Camera.
 */

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

#include <log/log.h>

#include "V4l2Camera.h"
#include "service_entry.h"

using android::hardware::camera::provider::implementation::Rect;
using android::hardware::camera::provider::implementation::serviceEntry;
using android::hardware::camera::provider::implementation::hw::HwCameraFactory;
using android::hardware::camera::provider::implementation::hw::HwCameraFactoryProduct;
using android::hardware::camera::provider::implementation::hw::V4l2Camera;

namespace {
constexpr char kDriver[] = "t8010-isp";

// Smaller sizes the HAL scales to, for apps that ask for them.
const Rect<uint16_t> kExtraSizes[] = {{320, 240}, {176, 144}};
// t8010_isp modes that are not enumerated but taken when asked for: the A12
// rear camera's full 4032x3024 (preset 8, about 20-30 fps).
const Rect<uint16_t> kUnlistedSizes[] = {{4032, 3024}};

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r < 0 && errno == EINTR);
    return r;
}

bool probe(const std::string& path, V4l2Camera::Parameters* p) {
    const int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    struct v4l2_capability cap = {};
    bool ok = xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 &&
              !strcmp(reinterpret_cast<const char*>(cap.driver), kDriver) &&
              (cap.device_caps & V4L2_CAP_VIDEO_CAPTURE);
    if (ok) {
        p->devPath = path;
        p->label = reinterpret_cast<const char*>(cap.card);
        p->isBackFacing = p->label.find("Front") == std::string::npos;

        struct v4l2_frmsizeenum s = {};
        s.pixel_format = V4L2_PIX_FMT_NV12;
        for (; xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &s) == 0; ++s.index) {
            if (s.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                p->modes.push_back({static_cast<uint16_t>(s.discrete.width),
                                    static_cast<uint16_t>(s.discrete.height)});
            }
        }
        // Unlisted sizes the driver takes when asked (the rear's 12 MP preset)
        for (const Rect<uint16_t> u : kUnlistedSizes) {
            struct v4l2_format f = {};
            f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            f.fmt.pix.width = u.width;
            f.fmt.pix.height = u.height;
            f.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12;
            f.fmt.pix.field = V4L2_FIELD_NONE;
            if (xioctl(fd, VIDIOC_TRY_FMT, &f) == 0 && f.fmt.pix.width == u.width &&
                f.fmt.pix.height == u.height &&
                std::none_of(p->modes.begin(), p->modes.end(), [&](const Rect<uint16_t>& m) {
                    return m.width == u.width && m.height == u.height;
                })) {
                p->modes.push_back(u);
            }
        }
        ok = !p->modes.empty();

        // V4L2: counter-clockwise correction; Android: clockwise.
        struct v4l2_control c = {V4L2_CID_CAMERA_SENSOR_ROTATION, 0};
        const int rot = xioctl(fd, VIDIOC_G_CTRL, &c) == 0 ? c.value : 270;
        p->sensorOrientation = (360 - rot) % 360;
    }
    close(fd);
    if (!ok) {
        return false;
    }

    p->supportedResolutions = p->modes;
    for (const auto& e : kExtraSizes) {
        if (std::none_of(p->modes.begin(), p->modes.end(),
                         [&](const Rect<uint16_t>& m) { return m.width == e.width && m.height == e.height; })) {
            p->supportedResolutions.push_back(e);
        }
    }
    std::sort(p->supportedResolutions.begin(), p->supportedResolutions.end(),
              [](const Rect<uint16_t>& a, const Rect<uint16_t>& b) {
                  return uint32_t(a.width) * a.height > uint32_t(b.width) * b.height;
              });
    p->availableThumbnailResolutions = {{0, 0}, {160, 120}, {192, 108}, {256, 144}};
    // the sensors' full sizes: rear wide 12 MP (4:3), front 7 MP
    p->sensorSize = p->isBackFacing ? Rect<uint16_t>{4032, 3024} : Rect<uint16_t>{3088, 2320};
    return true;
}

std::vector<V4l2Camera::Parameters>& cameras() {
    static std::vector<V4l2Camera::Parameters> list;
    return list;
}
}  // namespace

void listCameras(std::vector<V4l2Camera::Parameters>* list) {
    std::vector<std::string> paths;
    if (DIR* d = opendir("/dev")) {
        while (const dirent* e = readdir(d)) {
            if (!strncmp(e->d_name, "video", 5)) {
                paths.push_back(std::string("/dev/") + e->d_name);
            }
        }
        closedir(d);
    }
    std::sort(paths.begin(), paths.end());

    for (const auto& path : paths) {
        V4l2Camera::Parameters p;
        if (probe(path, &p)) {
            ALOGI("camera %zu: %s on %s, %zu modes, orientation %d", list->size(),
                  p.label.c_str(), path.c_str(), p.modes.size(), p.sensorOrientation);
            list->push_back(std::move(p));
        }
    }
}

int main() {
    // The camera list is fixed for the provider's life (no hotplug), so a
    // probe that races the ISP's power-down or ueventd's permissions must not
    // leave Android with no camera: try for up to 10 s.
    auto& list = cameras();
    for (int tries = 0; list.empty() && tries < 20; ++tries) {
        if (tries) {
            usleep(500000);
        }
        listCameras(&list);
    }
    if (list.empty()) {
        ALOGE("no t8010-isp capture device");
    }
    // the rear camera first: camera 0 is what apps open by default
    std::stable_sort(list.begin(), list.end(),
                     [](const V4l2Camera::Parameters& a, const V4l2Camera::Parameters& b) {
                         return a.isBackFacing && !b.isBackFacing;
                     });

    static std::vector<HwCameraFactory> factories;
    for (const auto& p : list) {
        const V4l2Camera::Parameters* pp = &p;
        factories.push_back([pp]() -> HwCameraFactoryProduct {
            return std::make_unique<V4l2Camera>(*pp);
        });
    }

    return serviceEntry(0, {factories.data(), factories.data() + factories.size()}, 4);
}
