#!/usr/bin/env bash
# R4 boot payload: stock Android 15 from the phone's NVMe (provisioned by R3),
# started by Android's own first-stage init.  Kernel: R2 (build/r2k/run1);
# DTB: its NVMe write gate opens namespace 1 from LBA 256 to the end of
# userdata only; initrd: the generic first-stage ramdisk + the A3 vendor
# ramdisk (fstab.d321).  Packed for the safe-boot m1n1.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
workspace=$(cd "$here/.." && pwd)
# R4_DEBUG=1: the debug kernel (build/r2k-dbg: + built-in legacy serial gadget
# and its console) and Android's console shell on it; no adb in that boot.
debug=${R4_DEBUG:-0}
kernel="$here/build/r2k/run1/Image.gz"
dtb="$here/build/r2k/run1/d321.dtb"
loader="$workspace/orchard-safe-boot/build/m1n1/m1n1-idevice.macho"
im4m="$workspace/orchard-safe-boot/build/fw/im4m.der"
pack="$workspace/orchard-safe-boot/src/tools/target/release/examples/safeboot_pack"
out="$here/build/r4"
mkdir -p "$out"
cmp -s "$here/build/r2k/run1/Image.gz" "$here/build/r2k/run2/Image.gz" &&
    cmp -s "$here/build/r2k/run1/d321.dtb" "$here/build/r2k/run2/d321.dtb" || {
    echo "R2 kernel run1/run2 differ" >&2; exit 1; }
bootargs='console=tty0 loglevel=4 printk.devkmsg=on androidboot.hardware=d321 androidboot.boot_devices=soc/27acc0000.nvme,27acc0000.nvme androidboot.selinux=permissive androidboot.serialno=a3d321 firmware_class.path=/vendor/firmware'
if [[ $debug == 1 ]]; then
    out="$here/build/r4-dbg"
    mkdir -p "$out"
    kernel="$here/build/r2k-dbg/Image.gz"
    cmp -s "$here/build/r2k-dbg/d321.dtb" "$dtb" || { echo "debug DTB differs" >&2; exit 1; }
    # The kernel console only: androidboot.console would start Android's own
    # console shell on ttyGS0 too, and two shells split every typed line.
    # androidboot.a3debug=1 turns on the vendor's a3-debug.rc hooks.
    bootargs="console=ttyGS0 ${bootargs/loglevel=4/loglevel=7} androidboot.a3debug=1"
fi
python3 "$here/scripts/build-r1-initrd.py" "$out/initrd.img"
"$pack" --m1n1 "$loader" --kernel "$kernel" --dtb "$dtb" \
    --initramfs "$out/initrd.img" --im4m "$im4m" --bootargs "$bootargs" \
    --packed-out "$out/linux.bin" --out "$out/m1n1-r4.img4"
echo "$bootargs" > "$out/bootargs.txt"
(cd "$out" && sha256sum initrd.img bootargs.txt linux.bin m1n1-r4.img4 > SHA256SUMS)
cat "$out/SHA256SUMS"
