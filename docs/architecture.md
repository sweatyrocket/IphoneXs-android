# Architecture

## Boot chain

1. **Exploit:** a Waveshare RP2350 USB-A board running [usbliter8](https://github.com/Elcomsoft/usbliter8) exploits
   the A12 bootrom over Lightning while the phone is in DFU mode. This leaves the phone in "pwned DFU".
2. **Apple stages:** the host sends Apple's iBSS, then iBoot with a device tree and trust cache (Orchard's boot
   route). Before m1n1, iBoot's `firmware` command loads two coprocessor firmwares that only iBoot can start:
   - SmartIO (`siof`, `boot/scripts/build-r7-sio.sh`);
   - the GPU firmware (`gfx`, `boot/scripts/build-r10-gfx.sh`).
3. **m1n1** (OrchardLinux fork) boots Linux with the D321 device tree and the Android initrd.
4. **Linux 7.3-rc1:** OrchardLinux/linux plus [`kernel/0001-iphone-xs-android-15.patch`](../kernel). Bootargs:

   ```
   console=tty0 loglevel=4 printk.devkmsg=on androidboot.hardware=d321
   androidboot.boot_devices=soc/27acc0000.nvme,27acc0000.nvme androidboot.selinux=permissive
   androidboot.serialno=a3d321 firmware_class.path=/vendor/firmware
   ```

5. **Android first-stage init** (the SDK's stock ramdisk, plus the Wi-Fi firmware for the early probe) mounts
   the dynamic partitions from the NVMe GPT by name, then hands over to the stock second-stage `init`.

The runner scripts (`boot/scripts/run-r3-provision.sh`, `run-r4-android.sh`) never send `setenv`/`saveenv`, never
reboot the phone, and never retry. A force restart (volume up, volume down, hold side) ends a session. Without
iOS, the phone then lands in recovery mode; that is expected.

## Disk layout

NVMe namespace 1, GPT, 4 KiB LBAs:

| Partition | LBAs |
|---|---|
| system | 256–262399 |
| system_ext | 262400–327935 |
| product | 327936–917759 |
| vendor | 917760–1048831 |
| metadata | 1048832–1052927 |
| userdata | 1052928–15624959 |

The device tree property `apple,write-ranges = <1 0 256 0 15624704>` makes Orchard's NVMe driver refuse any write
outside namespace 1, LBA 256–15624959. Namespaces 2–8 belong to Apple and are never written.

The install is done by a small static program that runs on the phone, `boot/provision/provision.c`. It receives
the images over a USB FunctionFS endpoint, writes the GPT and the images, then reads everything back and compares
it. GPT construction is in `gpt_logic.c`, and `test_gpt_logic.c` tests it on the host.

## Vendor image

`boot/scripts/build-r1-vendor.py` edits the SDK `vendor.img` with `debugfs`. The result is reproducible
byte for byte.

- **Removed:** the emulator HALs (ranchu/goldfish, radio, Wi-Fi, Bluetooth, atrace, the emulator composer) and
  their feature XMLs.
- **Added:**
  - the display stack and Mesa (below);
  - the camera HAL and ISP firmware;
  - the touch, Wi-Fi and ISP firmware, plus the camera set-files;
  - the files from `android/vendor-overlay`: fstab, `init.d321.rc`, USB init, HAL services, VINTF fragments,
    permissions, `ueventd` rules for `/dev/video*`.
- **Labels:** SELinux labels come from the platform and vendor `file_contexts`.

## Display and GPU

```text
 apps / HWUI ─────GLES──────┐
                            ▼
 SurfaceFlinger ──GLES──► Mesa asahi ──► agx driver ──► A12 GPU
       │                    ▲           (renderD128)
       │ HWC3               │ dma-buf
       ▼                    │
 a3-composer ◄─dma-buf── a3-allocator + mapper.a3.so
       │
       └─dumb buffer + dirtyfb─► simpledrm (/dev/dri/card0) ─► panel
```

- **Panel:** the framebuffer m1n1 sets up, driven by `simpledrm` (1125×2436, `x2r10g10b10`). There is no display
  controller driver yet, so every frame is a CPU copy into write-combined memory (~15 ms for a full frame).
- **Gralloc** (`android/display/gralloc`):
  - an AIDL allocator plus a stable-C mapper;
  - one dma-buf per buffer: linear pixel planes at offset 0, followed by a 4 KiB shared metadata block
    (`a3_buffer.h`);
  - Mesa imports these buffers through its own backend, `u_gralloc_a3` (in `android/mesa/orchard-mesa-a3.patch`).
- **GPU:**
  - OrchardLinux/mesa `01c4f6e7`, cross-built with the NDK (`android/mesa/build-android.sh`; the LLVM-based host
    tools run natively in Docker);
  - installed as `libEGL_mesa.so`, `libGLESv2_mesa.so`, `libgallium_dri.so`, with `ro.hardware.egl=mesa`;
  - fallback without reflashing: `setprop persist.graphics.egl angle`.
- **Composer** (`android/display/hwc`, HWC3):
  - default: SurfaceFlinger composes on the GPU, and the composer copies the client target into the KMS dumb
    buffer;
  - with `vendor.a3.hwc.client_only=0`: when all layers are simple, the composer blends them itself on 4 CPU
    threads (`compose.h`);
  - also drives the backlight (`apple_dsi_bl`).

## Camera

```text
 Camera app ──► cameraserver ──AIDL──► a3-camera-provider (V4l2Camera)
                                              │ V4L2, NV12
                                              ▼
                                  t8010_isp driver (/dev/video0)
                                              │
                                              ▼
                         ISP coprocessor (Apple firmware + set-files)
                                              │
                                              ▼
                                  wide + telephoto sensors
```

See [camera.md](camera.md).

## Kernel changes

[`kernel/0001-iphone-xs-android-15.patch`](../kernel) applies to OrchardLinux/linux `6f022a99`:

- **`fs/fs_struct.c`:** keep pid 1's shared `fs_struct` while other tasks still use it. Without this, Linux 7.3's
  nullfs root breaks Android `init`'s property-service thread and kernel firmware loading.
- **`drivers/mfd/macsmc.c`:** a write guard, so the SMC stays read-only except for a short allow-list:
  - button events (`NTAP`);
  - Wi-Fi power (`gP0e`);
  - the USB input limit (`D1AR/D1VR/D1IR/D1NO`).
- **`drivers/power/supply/macsmc-power.c`:** tolerate the guard during suspend.
- **PMIC RTC and nvmem:** read-only.
- **`drivers/mfd/simple-mfd-i2c.c`:** the PMIC write guard allows only the touch rail register.
- **ISP:**
  - Orchard's open camera pull requests (#369, #477, #481, #485) plus this port's A12 changes:
    - firmware memory sized from the image header;
    - A12 set-file selection and autofocus;
    - the ISP_SYS power-off retry.
  - D321 device-tree nodes and pins.
- **Device tree:** touchscreen enabled, NVMe write ranges, ISP.
- **defconfig** (`orchard_apple16k_a31r0_defconfig`), what Android needs:
  - binder devices, v1 cpuset and memcg, `USERFAULTFD`, dma-buf heaps;
  - netfilter / xtables, BPF, FUSE, FunctionFS, zram;
  - Wi-Fi (PCIe, brcmfmac), the SMC drivers, `DRM_AGX`, the ISP.
