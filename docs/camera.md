# Rear camera on the A12

## Kernel: the ISP

The camera sensors sit behind Apple's ISP, a coprocessor with its own firmware. Orchard's `t8010_isp` driver
supported the A10/A11. This port takes four of Orchard's open T8020/ISP pull requests (#369, #477, #481, #485) and
adds:

- **Firmware memory from the image header.** The XS's ISP firmware (iOS 17.7 `Firmware/isp_bni/adc-petra-d3x.im4p`)
  asks for 0x1410000 bytes of private memory. The driver had reserved 17 MB, the XR firmware's size.
- **A12 set-file loading** (below), and continuous autofocus enabled at stream start.
- **ISP_SYS power-off retry.** After rapid stop/start cycles the power-domain framework could leave `ISP_SYS` on,
  and the next start failed until a reboot. The driver now asks once more for it to be switched off. A stress
  test hit the condition twice, and both times it recovered.

On the XS, the firmware reports the wide sensor on channel 0 and the telephoto on channel 1. The driver offers six
NV12 modes up to 1080p at 30 fps, plus the full 3024×4032 still size, which the HAL probes at start-up.

## Set-files (colour and lens tuning)

Set-files carry Apple's per-module colour and lens calibration. On iOS they are not separate files. They are arrays
inside the camera plugin `H10ISP.mediacapture`, which lives in the `dyld_shared_cache`.

How they were extracted:

1. **Pick an iOS where the cache is easy to reach.** iOS 15.6.1 for `iPhone11,2` is the last release whose dyld
   cache sits directly in the system volume, so it can be read from the IPSW by byte range. Only about 70 MB of
   the IPSW had to be downloaded.
2. **Find the plugin** in the cache image list (subcache `.1`), and read its `__DATA.__data` section (2.7 MB).
3. **Find the files.** Each set-file starts on a page boundary with its module ID and a BCD version.
4. **Get the exact sizes** by disassembling the selector function that returns `{data, size, name}` for a sensor
   ID and platform. For the XS sensors:
   - telephoto: always `4521_01`;
   - wide: one of `7521_01/02/03/05/07/08/09`, chosen from module data that iOS's kernel supplies.
5. **Check the method.** It reproduced Orchard's two pinned iPhone 8 set-files (`5221_02`, `9251_02`) byte for
   byte.

An A/B test of all seven wide variants on the same scene looked alike, so `7521_01` is the default. Another can be
chosen with the kernel parameter `t8010_isp.t8020_rear_setfile`. All load with status 0.

## Android: the camera HAL

`android/camera` is the AOSP emulator camera provider (AIDL V1) with a new frame source, `V4l2Camera`:

- It opens `/dev/video0` and streams NV12 through `mmap`'d V4L2 buffers. The blocking dequeue paces the requests.
- Buffers are mapped straight from the A3 gralloc layout (`a3_map.h`), with no `libui`.
- FMQ and the emulator-only RAW paths were removed. JPEG and EXIF use the vendor image's `libjpeg` and `libexif`.
- It links only against C-ABI vendor libraries (`libbinder_ndk`, `libcamera_metadata`, `libjpeg`, `libyuv`,
  `libcutils`…), and is built with the NDK and a static libc++.
- At start-up it retries the probe for 10 s, so a restart at the wrong moment no longer leaves Android with zero
  cameras.

It is installed as `/vendor/bin/hw/android.hardware.camera.provider.ranchu`, so it inherits the emulator HAL's
SELinux label. `ueventd` rules give the camera group access to `/dev/video*`.

Status: preview at 30 fps, continuous AF, 12 MP JPEG photos from the stock Camera app.

Not done:
- **Telephoto:** the kernel side works; the HAL does not offer it yet.
- **Front camera:** needs the per-device `YonkersPatch.DAT`.
- **Flash:** the A12 has no torch path in this driver.
