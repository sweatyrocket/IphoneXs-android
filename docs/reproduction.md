# Reproduction

This port was built in one workspace with Orchard's tooling, so it is not a turnkey installer. These notes list
what the scripts expect, so someone with the same phone can follow the same path. Expect to adapt paths.

> **Warning:** step 4 erases iOS. Read [SAFETY.md](../SAFETY.md).

## Hardware

- An iPhone XS (`iPhone11,2`). Other A12 phones need their own device tree and firmware.
- A Waveshare RP2350 USB-A board flashed with [usbliter8](https://github.com/Elcomsoft/usbliter8), and a Lightning
  cable.
- A Linux host (tested: Kali in a VM, with USB passed through), with Docker or Podman.

## Workspace layout the scripts expect

The scripts resolve paths relative to a workspace directory (originally `~/iphonexs/android-orchard`) and its
parent. Place this repository's files like this:

| This repository | Workspace path |
|---|---|
| `boot/scripts/*` | `scripts/` |
| `boot/provision/*` | `r3/` |
| `android/vendor-overlay/vendor` | `r1/vendor` |
| `android/display/*` | `a3display/` |
| `android/camera/*` | `a3camera/` |
| `android/mesa/*` | `r10/mesa-build/` |
| `kernel/dtb-diff-vs-a31r0.txt` | `r11/` |
| `kernel/netfilter-case-restore.sha256` | `r2/` |

Other inputs:

| Input | Workspace path |
|---|---|
| OrchardLinux/linux `6f022a99` + `kernel/0001-iphone-xs-android-15.patch` | `kernel-a314/` |
| [Orchard](https://github.com/OrchardLinux/orchard) kernel build helper (`kernel/build`) | `data-a3/` |
| Orchard CLI, used by the runners to find the phone in pwned DFU, with its data directory | `tools-a1/target/release/orchard`, `data-a1/` |
| Orchard boot route files and `safeboot_pack` (see `firmware/README.md`) | `../orchard-safe-boot/build/{fw,m1n1}`, `../orchard-safe-boot/src/tools/` |
| SmartIO / GPU firmware | `r7/SmartIOFirmware_ASCv2.im4p`, `r10/armfw_g11p.im4p` |
| Wi-Fi firmware | `r6/firmware/brcm/` |
| ISP firmware, set-files | `r11/firmware/apple/`, `r11/setfiles/` |
| Touch firmware, audio HAL, SwiftShader | `a3r140/touch`, `a3r140/audio`, `a3display/swiftshader`, `a3display/a35-display` |
| Built Mesa libraries | `r10/mesa/` |
| Android SDK system image, NDK r30 | `~/Android/Sdk/` |
| usbliter8 control tool | `$USBLITER8CTL` |
| Gate baselines for `verify-r.sh`: the tree before this port, and its DTB | `kernel-a31r0/`, `build/a3.1r0/run1/d321.dtb` (with another baseline, such as an unpatched OrchardLinux checkout, review and regenerate `r11/dtb-diff-vs-a31r0.txt`) |

## Steps

```sh
# 0. Kernel tree ($REPO = this repository's checkout)
git clone https://github.com/OrchardLinux/linux kernel-a314
git -C kernel-a314 checkout 6f022a996b9d5a4696cd5aa183085788641af508
git -C kernel-a314 apply "$REPO/kernel/0001-iphone-xs-android-15.patch"

# 1. Kernels: release twice (the two builds must be identical), then a debug build
#    with CONFIG_USB_G_SERIAL=y and CONFIG_U_SERIAL_CONSOLE=y added temporarily.
data-a3/kernel/build d321 --kernel-tree kernel-a314 --output build/r2k/run1
data-a3/kernel/build d321 --kernel-tree kernel-a314 --output build/r2k/run2

# 2. Mesa, display and camera HALs
docker build -t a3-mesa-build:trixie r10/mesa-build
docker run --rm -v "$MESA_SRC":/src -v "$MESA_OUT":/out -v "$NDK":/ndk:ro \
  -v "$PWD/r10/mesa-build":/cross:ro a3-mesa-build:trixie bash /cross/build-android.sh
./a3display/build.sh && ./a3camera/build.sh

# 3. Images and payloads
python3 scripts/build-r1-vendor.py build/r1/vendor.img
./scripts/build-r3-metadata.sh
./scripts/build-r3-provision.sh
./scripts/build-r7-sio.sh && ./scripts/build-r10-gfx.sh
./scripts/build-r4-boot.sh && R4_DEBUG=1 ./scripts/build-r4-boot.sh
./scripts/verify-r.sh          # safety and reproducibility gate (8 checks)

# 4. Install (ERASES iOS). The phone must be in pwned DFU, and A3_EXPECTED_ECID set to its ECID.
R3_PROVISION_GO=1 ./scripts/run-r3-provision.sh --send --i-understand

# 5. Boot (every time)
R4_HARDWARE_GO=1 ./scripts/run-r4-android.sh --send --i-understand
```

- `R3_ONLY=vendor` rewrites only the vendor partition. That resets user data.
- A kernel-only change needs only step 5 and keeps user data.
- The first boot formats `/data`, which takes a few minutes.

## Offline rehearsal

`boot/scripts/build-r1-disk.py` and `vm-r1d.py` boot the same disk layout in QEMU with an emulator kernel. That
catches vendor image and init mistakes, but not bugs specific to the Linux 7.3 kernel.
