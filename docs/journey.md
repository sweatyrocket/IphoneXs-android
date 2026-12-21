# The journey

Every hardware step was one supervised run: freeze the payload offline with checksums, re-enter DFU, run once,
collect the evidence. Failed runs were never retried automatically. Claims below are marked PROVEN only when they
were observed on the phone.

## 1. A read-only Linux baseline

The phone started on stock iOS 18.7.12. Orchard Linux already booted A12 iPhones, but its installer repartitions
internal storage. So the first goal was a *preservation-first* Linux that runs only in RAM:

- **SafeBoot:** the Orchard kernel with storage, PCI, SMC/PMIC, the Secure Enclave, the watchdog and module
  loading left out. It booted on the XS: 6 CPUs, 3.72 GB RAM, a USB gadget.
- **Console:** a small USB console protocol (`PING`, `UNAME`, `MEMINFO`, `DMESG`…) proved the system was stable,
  and a force restart returned the phone to iOS.

## 2. Android in RAM (the "A" line)

Android was then brought up one dependency at a time, still entirely in RAM and still returning to iOS after every
run:

| Step | Result on the phone |
|---|---|
| A0 | static bionic probe built with NDK r30 |
| A1 | binderfs + a real Binder transaction, seccomp |
| A2 | Google's official Android 15 16K-page runtime: stock `linker64`, `libc`, dynamically linked programs |
| A3.1–A3.10 | SELinux policy load and contexts, property service, servicemanager, logd, APEX staging, linkerconfig, ART, a live Zygote |
| A3.11 | `system_server` running |
| A3.13 | the stock boot animation moving on the iPhone screen |
| A3.14 | `BOOT_COMPLETED`, the **Android home screen**, then the native touchscreen |
| A3.15 | the NVMe brought up read-only through Apple's RTKit coprocessor, and the disk layout mapped |

Each RAM boot uploaded a ~260 MB stage over USB through m1n1 and assembled the Android root in memory.

## 3. Installing to the NVMe (the "R" line)

With the owner's approval, the iOS container in namespace 1 was replaced by an Android GPT, and Android booted
through its **own** `init` from the stock first-stage ramdisk. Each fix exposed the next problem:

| Run | Symptom | Root cause | Fix |
|---|---|---|---|
| R4 | first-stage init: no `/dev/block/by-name` | `boot_devices` must name the NVMe platform device | `androidboot.boot_devices=soc/27acc0000.nvme,27acc0000.nvme` |
| R4.1–R4.3 | hang at `wait_for_coldboot_done`; every property set failed its SELinux check | **Linux 7.3 nullfs root:** when init's main thread unshares its mount namespace, the kernel reset pid 1's old `fs_struct` to the empty nullfs. Init's other threads still used it, so the property service saw an empty root, and `/sys/fs/selinux/access` failed with ENOENT. | `fs/fs_struct.c`: don't reset while other tasks still use it. A first guess (`setns()` in `fs/namespace.c`) changed nothing and was reverted. |
| R4.4 | vold aborts → reboot | no `binder`/`hwbinder`/`vndbinder` (the RAM boots had made their own) | `ANDROID_BINDER_DEVICES`, plus v1 cpuset/memcg, `USERFAULTFD`, dma-buf heaps |
| R4.5 | the home screen flashes, then the boot animation again | `system_server` died: `SharedMemory_create failed: ENOENT`. The stock `init.rc` turns memfd off, and mainline has no ashmem. | `init.d321.rc`: `setprop sys.use_memfd true` on `post-fs-data` |
| R4.6 | boots fully; touch does nothing | the touch firmware is not found (it was in the RAM initramfs) | ship it in `/vendor/firmware`, `firmware_class.path`, re-bind `spi0.0` |
| R4.8 | Setup wizard crash loop | the Wi-Fi feature XML had been removed | keep `android.hardware.wifi.xml` |

How the hard ones were found:

- **Debug channel:** a debug kernel with a USB serial gadget and a root shell started from early-init.
- **Property bug:**
  - a ptrace tracer on init caught one thread's `openat("/sys/fs/selinux/access") = -ENOENT`;
  - `stat -L /proc/1/task/*/root/` showed that thread's root was the kernel's nullfs;
  - the kernel log said `VFS: Pid 1 stopped sharing filesystem state`.

## 4. Hardware bring-up

- **R5:** buttons, battery, clock and brightness, through Orchard's SMC drivers. A kernel guard keeps the SMC
  read-only apart from button events.
- **R6:** Wi-Fi.
  - BCM4377 over PCIe, with the iOS firmware and NVRAM for this board.
  - The last missing piece was `CONFIG_PACKET` (packet sockets, which Android's DHCP client uses).
- **R7:** audio, parked.
  - SmartIO starts fine from iBoot.
  - The audio coprocessor (AOP) crashes on the XS with the iOS 17.7 firmware, and the driver rejects the iOS 18
    image.
- **R8:** s2idle sleep and wake. `macsmc-power` had to tolerate the SMC guard on suspend.
- **R9:** charging. The charger sat at 100 mA and the phone slowly drained. Allowing the four USB input-limit keys
  raised it to 1 A.

## 5. Making it fast

Android first ran on SwiftShader (software GL): SurfaceFlinger used ~255% CPU, and a home-screen frame took
53–73 ms.

1. **CPU composer:** the HWC3 composer blends simple layer stacks itself on 4 threads. SurfaceFlinger CPU dropped to
   under 8%, and frames to ~53 ms. The rest of the time was the copy into the write-combined framebuffer.
2. **GPU:** the real A12 GPU, through Orchard's work:
   - the GPU firmware (from iOS 16.6.1) is loaded by iBoot;
   - the kernel's `agx` driver reported `firmware up`;
   - Mesa `asahi` was cross-compiled for Android with a small gralloc backend (`u_gralloc_a3`).

   Result: frames of 15–18 ms.
3. **Icon corruption:** half-drawn, shifted icons. `ahbtest.c` found the cause: when the GPU writes a linear
   imported image, Mesa ignores the import offset. Moving the pixels to offset 0 (gralloc layout v2) fixed it.
4. **zram** enabled. Two ideas were measured and dropped because they were slower on this hardware: damage-only
   flushing, and a cached framebuffer with explicit cache cleaning.

## 6. The camera

See [camera.md](camera.md). In short:

- Orchard's `t8010_isp` driver plus four of its open pull requests, adapted to the A12's bigger ISP firmware;
- a V4L2 frame source in the AOSP emulator camera HAL;
- Apple's tuning files ("set-files"), dug out of iOS's `dyld_shared_cache`;
- a power-domain fix for rapid camera on/off.

The result: preview, continuous autofocus and 12 MP photos from the rear camera.

## What's next

Audio (understanding the AOP crash), the sensors behind the AOP, Bluetooth, the telephoto in apps, enforcing
SELinux, and a display controller driver to replace the framebuffer copy.
