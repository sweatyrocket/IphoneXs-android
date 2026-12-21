#!/usr/bin/env bash
# R3 provisioning payload: the R2 kernel, a DTB variant whose NVMe write gate
# opens all of namespace 1 (<1 0 0 0 0>; the running system's DTB opens only
# LBA 256-15624960), and a one-file initramfs with the static provisioning
# /init (r3/provision.c).  Packed for the safe-boot m1n1 like the A3 payloads.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
workspace=$(cd "$here/.." && pwd)
ndk=${ANDROID_NDK_ROOT:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}/ndk/30.0.16248370}
clang="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android35-clang"
strip="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
kernel=${R3_KERNEL:-"$here/build/r2k/run1/Image.gz"}
dtb_run=${R3_DTB:-"$here/build/r2k/run1/d321.dtb"}
loader="$workspace/orchard-safe-boot/build/m1n1/m1n1-idevice.macho"
im4m="$workspace/orchard-safe-boot/build/fw/im4m.der"
pack="$workspace/orchard-safe-boot/src/tools/target/release/examples/safeboot_pack"
out="$here/build/r3"
mkdir -p "$out"

cc -O1 -Wall -Wextra -Werror -o "$out/test-gpt-logic" "$here/r3/test_gpt_logic.c" "$here/r3/gpt_logic.c"
"$out/test-gpt-logic"

"$clang" --target=aarch64-linux-android35 -O2 -g0 -static -I "$here/r3" -I "$here/a3r140" \
    -fstack-protector-strong -D_FORTIFY_SOURCE=2 -Werror -Wall -Wextra -Wformat=2 \
    -Wno-format-nonliteral -Wl,-z,relro,-z,now,-z,noexecstack \
    "$here/r3/provision.c" "$here/r3/gpt_logic.c" "$here/a3r140/upload_logic.c" -o "$out/a3prov-init"
"$strip" --strip-debug "$out/a3prov-init"

# DTB variant: only apple,write-ranges differs from the running system's.
docker run --rm -v "$here/build:/b" localhost/orchard-hardware-kernel-toolchain:bookworm sh -c "
    cp /b/r2k/run1/d321.dtb /b/r3/d321-provision.dtb &&
    fdtput -t u /b/r3/d321-provision.dtb /soc/nvme@27acc0000 apple,write-ranges 1 0 0 0 0 &&
    dtc -q -I dtb -O dts /b/r2k/run1/d321.dtb > /tmp/a && dtc -q -I dtb -O dts /b/r3/d321-provision.dtb > /tmp/b &&
    diff /tmp/a /tmp/b | grep '^[<>]'" > "$out/dtb-variant.diff" || true
[[ $(cat "$out/dtb-variant.diff") == $'< \t\t\tapple,write-ranges = <0x01 0x00 0x100 0x00 0xee6a00>;\n> \t\t\tapple,write-ranges = <0x01 0x00 0x00 0x00 0x00>;' ]] || {
    echo "provisioning DTB differs beyond apple,write-ranges:" >&2; cat "$out/dtb-variant.diff" >&2; exit 1; }

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
install -m 0755 "$out/a3prov-init" "$root/init"
find "$root" -exec touch --no-dereference --date=@0 {} +
(cd "$root" && find . -print0 | sort -z | cpio --null -o -H newc --reproducible --owner=0:0 2>/dev/null | gzip -n) > "$out/initramfs.cpio.gz"

"$pack" --m1n1 "$loader" --kernel "$kernel" --dtb "$out/d321-provision.dtb" \
    --initramfs "$out/initramfs.cpio.gz" --im4m "$im4m" \
    --bootargs 'console=tty0 loglevel=7 rdinit=/init' \
    --packed-out "$out/linux.bin" --out "$out/m1n1-r3prov.img4"
(cd "$out" && sha256sum a3prov-init d321-provision.dtb initramfs.cpio.gz linux.bin m1n1-r3prov.img4 > SHA256SUMS)
cat "$out/SHA256SUMS"
