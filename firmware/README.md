# Firmware and other inputs (not included)

Nothing in this list is redistributed here. Extract each item yourself from Apple's IPSWs for `iPhone11,2` (or
from Google's SDK image), then check it against the SHA-256 listed. [blacktop/ipsw](https://github.com/blacktop/ipsw)
can download single files out of an IPSW without fetching the whole archive.

## Apple coprocessor firmware

| File used by the build | Source | SHA-256 |
|---|---|---|
| `SmartIOFirmware_ASCv2.im4p` (SmartIO, sent to iBoot) | iOS 18.7.12 (22H390) `Firmware/SmartIOFirmware_ASCv2.im4p` | `237f3ffd3973fdb5eef07fc46543ff30646099062ca183f764afcef2618dc622` |
| `armfw_g11p.im4p` (GPU, sent to iBoot) | iOS 16.6.1 (20G81) `Firmware/agx/armfw_g11p.im4p`, the build the `agx` driver is written for | `91e17c9165ac861d032ca911694fbea7840e09fb53bb9ef31fe6cee3bd1bfe7f` |
| `/vendor/firmware/apple/isp-t8020-d3x.bin` (camera ISP) | payload of iOS 17.7 (21H16) `Firmware/isp_bni/adc-petra-d3x.im4p` | `f68e99d73a016debabd349c9d0ec83e28e09a298fa4f8e7e2b0c329b5fb238a1` |
| `/vendor/firmware/apple/d321-touch-C1R1FC0,2.bin` | `D321_Multitouch.im4p`, converted by Orchard's touch firmware tool | `cfba68d8d2f1acb803e64a97225d053df299d5d87597a87e10b2e5b94c8e394f` |
| `/vendor/firmware/apple/d321-touch-C1R1FC0,3.bin` | same, second panel personality | `2acc0a20a2e97168a9a1d69aebba85378a939de74055b52438bc5b68483214c8` |
| `aop-iphone11.bin` (audio coprocessor, **not used**: crashes) | payload of iOS 17.7 `Firmware/AOP/aopfw-iphone11aop.RELEASE.im4p` | `c0ac94eb26f1e48f79c37e648cd6e3cfad64fc51a96e464818f03c294afbdf43` |

## Camera set-files

They come from iOS 15.6.1's `dyld_shared_cache` (`H10ISP.mediacapture`, `__DATA.__data`); see
[docs/camera.md](../docs/camera.md). They are installed as `/vendor/firmware/apple/isp-t8020-set-<id>.bin`.

| Set-file | SHA-256 |
|---|---|
| `4521_01` (telephoto) | `b95dba2d9b2f23c47e39bf089e5d8a3bee194a532f8c89c9a3f77044fcd8dc97` |
| `7521_01` (wide, default) | `1a16e514af4f21b4e7c0ba37c46bc6db3315e2df0b0d8eaef2274fa4d1bc4a7c` |
| `7521_02` | `cba3edd9da62e94a2d774c5d5cef08f2479956db9fc4fc46f9881c20d75419f1` |
| `7521_03` | `921c14edb4217e2352e277d868775feefba349d5fd694030597096f60a70580b` |
| `7521_05` | `10f5ec7e3a4cf8ae7a71444afad163fb3249ead24c89b15ca638f8a3ebb5054b` |
| `7521_07` | `f7ebe966b1bd63d8ae669e8b2a7fd2a07b41e3ed8c28ab60e934dfd5e233a7d4` |
| `7521_08` | `365c9a44044f4ab3a8b7955588e5bd7c0679e6f9d4fa527fba9fa802bc260bd0` |
| `7521_09` | `3454949c7e5d47bda1ce20f331218b9e57893e88405cef5f6a243228c4f0669f` |

## Wi-Fi (BCM4377)

`AppleBCMWLAN.dext/Firmware/C-4377__s-<rev>/` from the iOS root filesystem, renamed to the names `brcmfmac` asks
for by `boot/scripts/stage-wifi-fw.sh`:

| File | SHA-256 |
|---|---|
| `brcmfmac4377b3-pcie.apple,aladdink.bin` | `a073e3f33b85913ec26b62ad7852215be70ee3b4371fa6c79f0ca842daa967b9` |
| `brcmfmac4377b3-pcie.apple,aladdink.clm_blob` | `ee2979287a48510b5f058dcf6101d900033990e5b60e15682ff9ebb988ee976a` |
| `brcmfmac4377b3-pcie.apple,aladdink.txcap_blob` | `373e8dbebc4119232466f2ee126d9d399b49a8f0e05035227e969f00e377d02f` |
| `brcmfmac4377b3-pcie.apple,aladdink-DTCK-u-5.3.txt` (NVRAM for this phone's module) | `3f5dff8fb740a79bd030b1c2344946bc756b419155ece265d85c6df48743d866` |

The NVRAM to use depends on the module in your phone. The kernel log names it when `brcmfmac` asks for the file.

## Boot route files (Orchard)

`ibss.raw`, `devicetree.img4`, `trustcache.img4`, `m1n1-idevice.macho`, and the IMG4 manifest `im4m.der` come from
Orchard's boot route for D321.

> **Never publish your `im4m.der`.** It is personalized to one phone (it contains its ECID).

## Android

Google's `system-images;android-35;google_apis_ps16k;arm64-v8a` from the Android SDK:

| File | SHA-256 starts with |
|---|---|
| `system.img` | `f5404619` |
| `vendor.img` | `966beabf` |
| `ramdisk.img` | `5c5bd7b9` |

The vendor build also uses SwiftShader and a few display libraries from the same image, the Cuttlefish audio HAL,
and NDK r30 (`30.0.16248370`).
