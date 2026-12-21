# Android 15 on the iPhone XS

Stock Android 15 (Google's arm64 16K-page system image, with Play Store, Chrome and Gmail) installed on the
internal NVMe of an **iPhone XS** (`iPhone11,2`, board D321, Apple A12 / T8020). It boots through Android's
own `init` on a Linux 7.3 kernel, with GPU acceleration, touch, Wi-Fi, charging, sleep and the rear camera.

<p align="center">
  <img src="docs/images/android-home-screen.jpg" alt="The iPhone XS showing the Android 15 home screen" width="320">
  &nbsp;&nbsp;
  <img src="docs/images/iphone-xs-back.jpg" alt="The back of the iPhone XS" width="320">
</p>

It builds on [Orchard Linux](https://github.com/OrchardLinux), which already boots Linux on A-series iPhones. The
phone is booted tethered from a computer through the [usbliter8](https://github.com/Elcomsoft/usbliter8) A12
bootrom exploit. This repository holds the kernel patch, the Android hardware layers written for this port, the
boot and install scripts, and the write-up of how it was done.

> **Warning:** installing Android here **erases iOS** from the phone, and every boot needs a computer and the
> exploit board. Read [SAFETY.md](SAFETY.md) first.

## What works

| Area | Status |
|---|---|
| Boot to the home screen from internal storage, adb | Works |
| Touchscreen | Works |
| Display, brightness, screen off | Works |
| **GPU** (A12 G11P, OpenGL ES 3.2 through Mesa `asahi`) | Works: home screen median frame 15–18 ms (53–73 ms with software rendering) |
| Wi-Fi (BCM4377 on PCIe) | Works, with internet |
| Power and volume buttons | Work |
| Battery level, health, temperature; USB charging (~1 A) | Work |
| Clock (PMIC RTC, read-only) | Works |
| Sleep (s2idle) and wake on the side button | Works |
| zram swap | Works |
| **Rear wide camera**: preview, autofocus, Apple colour tuning, 12 MP photos | Works |
| Audio | Blocked: the audio coprocessor (AOP) firmware crashes on the XS |
| Telephoto in apps, front camera | Not yet / blocked (front needs a per-phone file from iOS) |
| Bluetooth, cellular, sensors, Face ID | Not ported |
| SELinux | Permissive |

Details: [docs/hardware-status.md](docs/hardware-status.md).

## How it boots

![Boot chain: RP2350 board, pwned DFU, Apple iBSS/iBoot, m1n1, Linux 7.3, Android init, the iPhone's NVMe, Android 15](docs/images/boot-chain.svg)

- **System, system_ext, product:** byte-for-byte the partitions from Google's SDK image
  `system-images;android-35;google_apis_ps16k;arm64-v8a`.
- **Vendor:** the SDK's vendor image, rebuilt with the emulator HALs removed and this port's HALs added: display,
  gralloc, GPU driver, camera, Wi-Fi supplicant, firmware and board init files.
- **Disk:** a GPT in NVMe namespace 1. The kernel's NVMe write gate only allows the Android LBA range; Apple's
  other namespaces are never touched.

More: [docs/architecture.md](docs/architecture.md).

### The exploit board

The bootrom exploit runs on a Waveshare RP2350-USB-A board:

1. Put the phone in DFU mode while it's connected to the computer.
2. Plug it into the board for a few seconds, until the LED turns green.
3. Plug it back into the computer, which sends the boot files.

<p align="center">
  <img src="docs/images/rp2350-board-front.jpg" alt="Waveshare RP2350-USB-A board, top side with the RP2350 chip" width="240">
  &nbsp;&nbsp;
  <img src="docs/images/rp2350-board-back.jpg" alt="Waveshare RP2350-USB-A board, bottom side" width="240">
</p>

## The journey

The project went from a read-only Linux console, to Android running entirely in RAM, to a full install. Each step
was one supervised hardware run. Some of the problems along the way:

- Linux 7.3's new *nullfs* root broke Android `init`'s threads: the property service saw an empty root. Fixed in
  `fs/fs_struct.c`.
- Android 15 needs things mainline Linux removed or hides (ashmem → memfd, v1 cgroups, binder devices).
- The GPU driver writes linear images at offset 0, ignoring the import offset. The gralloc buffer layout had to
  change before icons drew correctly.
- Apple's camera tuning files live inside iOS's `dyld_shared_cache`. They were found by disassembling the camera
  plugin's selector function.

Full story: [docs/journey.md](docs/journey.md). Camera details: [docs/camera.md](docs/camera.md).

## Repository layout

```text
kernel/                    patch against OrchardLinux/linux 6f022a99 (+ defconfig), DTB review diff
android/vendor-overlay/    vendor files: fstab, init.d321.rc, HAL services, VINTF, permissions
android/display/           gralloc allocator + mapper, KMS composer (HWC3), health HAL
android/camera/            camera provider HAL (AOSP emulator HAL + a V4L2 source for the Apple ISP)
android/mesa/              Mesa (OrchardLinux/mesa) Android cross-build + gralloc patch
android/tests/             on-device GL, buffer-sharing and V4L2 test programs
boot/provision/            on-phone installer: writes the GPT and images, verifies by read-back
boot/scripts/              build the vendor image and boot payloads; send them to the phone; safety gate
firmware/README.md         which Apple / Broadcom firmware is needed and where to get it (not included)
docs/                      journey, architecture, hardware status, camera, reproduction
```

## What is not included

No Apple or Broadcom firmware, iOS files, Google system images, built kernels or vendor images, device
identifiers, signing tickets, or hardware logs. [firmware/README.md](firmware/README.md) explains how to extract the
firmware yourself from Apple's IPSWs, with SHA-256 checksums to check the results against.

## Reproducing

It is not a one-click install. The scripts were written for one workspace and depend on Orchard's tooling and on
files you extract yourself. [docs/reproduction.md](docs/reproduction.md) lists every input and the order of the
steps.

## Credits

- [Orchard Linux](https://github.com/OrchardLinux): the kernel, m1n1, Mesa and tooling for A-series devices that
  this port is built on. That includes the A12 `agx` GPU driver, the `t8010_isp` camera driver and the SMC, PMIC
  and touch drivers.
- [Asahi Linux](https://asahilinux.org/): the original Apple GPU driver and Mesa `asahi` work, and m1n1.
- [Elcomsoft usbliter8](https://github.com/Elcomsoft/usbliter8): the A12 bootrom exploit.
- The Android Open Source Project: the emulator camera HAL that `android/camera` is based on.

See [NOTICE.md](NOTICE.md) for licences.
