# Hardware status

Labels: **PROVEN** means it was observed on the phone, by measurement or by the operator using it.
**BLOCKED** means it was tried, and the reason it stopped is known.

| What | Status | Evidence / notes |
|---|---|---|
| Boot from NVMe through Android's own `init`, adb | PROVEN | release kernel, stock first-stage ramdisk |
| Touchscreen | PROVEN | firmware in `/vendor/firmware/apple`, `init.d321.rc` re-binds `spi0.0` after `/vendor` mounts |
| Power and volume buttons | PROVEN | SMC events (`NTAP=1`), `getevent` |
| Battery %, voltage, temperature, health | PROVEN | `macsmc-power`, `/sys/class/power_supply/macsmc-battery` |
| USB charging | PROVEN | input limit 100 → 1000 mA via `D1AR/D1VR/D1IR/D1NO`: USB in 989 mA, battery +868 mA |
| Date and time | PROVEN | PMIC RTC, read-only (`rtc0` matched the host clock) |
| Brightness, screen off/on | PROVEN | composer → `apple_dsi_bl` backlight |
| Wi-Fi | PROVEN | BCM4377 on PCIe, firmware from iOS, `wpa_supplicant`, DHCP, validated internet, ping |
| Sleep (s2idle) and wake on the side button | PROVEN | `suspend_stats` success count rose |
| GPU: OpenGL ES 3.2 for all of Android | PROVEN | HWUI `Skia (OpenGL)`, SurfaceFlinger `GLES: Mesa, Apple A12 (G11P 11)`; home screen median frame 15–18 ms (53–73 ms on SwiftShader) |
| GPU-written images (icons, hardware bitmaps) | PROVEN after a fix | gralloc layout v2: pixels at offset 0, metadata after them; `android/tests/ahbtest.c` 0 bad pixels (was 100%) |
| GPU composition (default) / fast CPU composer | PROVEN | `vendor.a3.hwc.client_only=0` brings back the CPU composer (p90 65 ms vs 42 ms with the GPU) |
| zram swap | PROVEN | `/dev/block/zram0` 1.86 GB |
| Damage-only flush; cached framebuffer mapping | TRIED, DROPPED | both slower on the hardware (damage-only median 32 ms; cached framebuffer 30–32 ms vs 16–18 ms) |
| Rear wide camera (Apple ISP + V4L2 + camera HAL) | PROVEN | `/dev/video0` NV12 at 30.0 fps; Camera app preview and photos |
| Camera tuning, continuous autofocus, 12 MP stills | PROVEN | set-files `7521_01` (wide) and `4521_01` (tele) load with status 0; 3024×4032 photos, sharp |
| ISP power domain left on after rapid on/off | FIXED | the driver asks the power domain framework once more; seen and recovered twice in a stress test |
| Telephoto in apps | NOT YET | detected and tuned in the kernel, not offered by the HAL |
| Front camera | BLOCKED | needs the phone's own signed `YonkersPatch.DAT`, which lived in iOS Preboot (iOS is gone) |
| Audio | BLOCKED | SmartIO runs; the AOP crashes on the XS (`SCMErr:0x1,i2cm0,0`) with iOS 17.7 firmware, and the iOS 18 image format is not supported by the driver |
| Sensors (rotation, proximity) | NOT PORTED | behind the AOP |
| Bluetooth | NOT PORTED | same BCM4377 chip; firmware already extracted |
| Cellular | NOT PORTED | Intel baseband, no Linux driver |
| Face ID / Secure Enclave | OUT OF REACH | |
| Wi-Fi Direct | FAILS | `brcmf_p2p_set_firmware -52`; no vendor Wi-Fi HAL (the framework runs without one) |
| Alarms while asleep | NO | the RTC alarm is off (the PMIC is kept read-only), so only the side button and touch wake the phone |

## Limits for daily use

- **Tethered boot:** every boot, including after an empty battery or a crash, needs the computer, the RP2350 board
  and DFU mode.
- **Updates:** writing a new vendor image resets user data.
- **Security:** SELinux is permissive and the build is debuggable. Don't keep personal data on it.
