# Notice

## Licences by directory

| Path | Licence | Origin |
|---|---|---|
| `kernel/` | GPL-2.0 (Linux kernel) | patch against [OrchardLinux/linux](https://github.com/OrchardLinux/linux) `6f022a996b9d5a4696cd5aa183085788641af508`; it includes four of Orchard's open camera pull requests (#369, #477, #481, #485, by their authors) and this project's changes |
| `android/mesa/orchard-mesa-a3.patch` | MIT (Mesa) | patch against [OrchardLinux/mesa](https://github.com/OrchardLinux/mesa) `01c4f6e791f517f2e6c6f7ea239e2a2e94c33692` |
| `android/camera/src/` | Apache-2.0 | based on the AOSP emulator camera provider (`device/generic/goldfish/camera`, © The Android Open Source Project); `V4l2Camera.*`, `a3_map.h`, `main.cpp` and the edits are this project's |
| everything else | Apache-2.0 ([LICENSE](LICENSE)) | this project |

## Not included

- Apple firmware, iOS files and IMG4 manifests.
- Broadcom Wi-Fi firmware.
- Google's Android system images and the binaries taken from them (SwiftShader, display libraries).
- Built kernels, vendor images and Mesa libraries.

[firmware/README.md](firmware/README.md) explains how to obtain them.

## Third-party projects used

- [Orchard Linux](https://github.com/OrchardLinux): kernel, m1n1, Mesa, boot route and build tooling.
- [Asahi Linux](https://asahilinux.org/): the Apple GPU driver and the Mesa `asahi` driver Orchard's work derives
  from; m1n1.
- [Elcomsoft usbliter8](https://github.com/Elcomsoft/usbliter8): the A12 bootrom exploit, used unmodified.
- [blacktop/ipsw](https://github.com/blacktop/ipsw): IPSW and dyld cache tooling.
- The Android Open Source Project and the Android NDK.

"iPhone" is a trademark of Apple Inc. "Android" is a trademark of Google LLC. This project is not affiliated with
either.
