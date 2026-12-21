#!/usr/bin/env bash
# Offline gate for the R line (stock Android 15 on internal storage, real
# init).  No hardware contact.  Preservation for this line is kernel-side:
# no modules, no SMC/PMIC/watchdog/pstore/EFI/PCI drivers, no suspend, and
# Orchard's NVMe write gate opening namespace 1 only (run: LBA 256-15624960).
set -euo pipefail
# The pinned lists below assume byte-order sorting and comparisons, whatever the
# user's locale (en_US sorts "gP0e" before "NTAP").
export LC_ALL=C
here=$(cd "$(dirname "$0")/.." && pwd)
k="$here/build/r2k"
cfg="$k/run1/config"
pass=0
ok() { pass=$((pass + 1)); printf 'PASS %s\n' "$1"; }
die() { printf 'FAIL %s\n' "$1" >&2; exit 1; }
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT

for f in Image.gz d321.dtb config; do
    cmp -s "$k/run1/$f" "$k/run2/$f" || die "kernel-$f-run1-run2"
done
ok kernel-reproducible

for o in NVME_APPLE TOUCHSCREEN_APPLE_HIDSPI REGULATOR_APPLE_PMIC_TOUCH BLK_DEV_LOOP BLK_DEV_DM \
         DM_VERITY FUSE_FS USB_CONFIGFS_F_FS IPV6 NETFILTER IP_NF_IPTABLES IP_NF_FILTER \
         IP_NF_MANGLE IP_NF_RAW IP6_NF_IPTABLES IP6_NF_FILTER IP6_NF_MANGLE IP6_NF_RAW \
         NETFILTER_XT_MATCH_OWNER NET_CLS_BPF NET_SCH_INGRESS CGROUP_BPF CPUSETS CGROUP_FREEZER \
         BPF_SYSCALL ZRAM ANDROID_BINDER_IPC ANDROID_BINDERFS SECURITY_SELINUX TMPFS_XATTR \
         EXT4_FS EXT4_FS_SECURITY EFI_PARTITION CPUSETS_V1 MEMCG_V1 USERFAULTFD \
         DMABUF_HEAPS_SYSTEM MFD_MACSMC INPUT_MACSMC MACSMC_POWER RTC_DRV_APPLE_PMIC \
         GPIO_MACSMC PCIE_APPLE PCI_PWRCTRL_APPLE_WIFI BRCMFMAC BRCMFMAC_PCIE CFG80211 PACKET \
         SND_SOC_APPLE_MCA SND_SOC_APPLE_T8020_SPEAKERS APPLE_SIO_RTKIT_DMA APPLE_AOP_T8010 \
         COMMON_CLK_APPLE_NCO SUSPEND PM_WAKELOCKS DRM_AGX; do
    grep -qx "CONFIG_$o=y" "$cfg" || die "kernel-config-missing-$o"
done
for o in MODULES APPLE_SMC POWER_RESET_MACSMC REGULATOR_MACSMC RTC_DRV_MACSMC APPLE_AOP_SMC \
         APPLE_WDT PSTORE EFI_VARS BLK_DEV_NVME HIBERNATION SECURITY_SELINUX_DEBUG; do
    ! grep -qx "CONFIG_$o=y" "$cfg" || die "kernel-config-forbidden-$o"
done
# Android's init.rc mounts binderfs and links /dev/{binder,hwbinder,vndbinder}
# to it; binderfs creates exactly these devices on mount.
grep -qx 'CONFIG_ANDROID_BINDER_DEVICES="binder,hwbinder,vndbinder"' "$cfg" ||
    die kernel-config-binder-devices
# SMC and PMIC clock read-only
k=$here/kernel-a314
awk '/^static int apple_smc_rw_locked/{p=1} p&&/^}/{exit} p' "$k/drivers/mfd/macsmc.c" |
    grep -q 'refused write of key' || die smc-write-guard
# the guard's only exceptions: NTAP=1 (button events),
# gP0e (SMC GPIO 14, Wi-Fi power), D1AR/D1VR/D1IR/D1NO (USB input limit)
[[ $(grep -o 'SMC_KEY([A-Za-z0-9]*)' <(awk '/^static int apple_smc_rw_locked/{p=1} p&&/^}/{exit} p' "$k/drivers/mfd/macsmc.c") | sort | tr '\n' ' ') == \
   'SMC_KEY(D1AR) SMC_KEY(D1IR) SMC_KEY(D1NO) SMC_KEY(D1VR) SMC_KEY(NTAP) SMC_KEY(gP0e) ' ]] &&
    grep -q 'if (wsize && !(key == SMC_KEY(NTAP) && wsize == 1 && !rsize &&' "$k/drivers/mfd/macsmc.c" ||
    die smc-write-exception
awk '/^static int macsmc_power_suspend/{p=1} p&&/^}/{exit} p' "$k/drivers/power/supply/macsmc-power.c" |
    grep -q 'return ret == -EPERM ? 0 : ret;' || die smc-power-suspend
awk '/^int apple_smc_write_atomic/{p=1} p&&/^}/{exit} p' "$k/drivers/mfd/macsmc.c" |
    grep -q 'refused atomic write' || die smc-atomic-write-guard
grep -q 'ops = &apple_pmic_rtc_ro_ops;' "$k/drivers/rtc/rtc-apple-pmic.c" &&
    ! grep -q 'ops = &apple_pmic_rtc_\(alarm_\)\?ops;' "$k/drivers/rtc/rtc-apple-pmic.c" || die rtc-read-only
grep -q '\.read_only = true' "$k/drivers/nvmem/simple-mfd-nvmem.c" &&
    ! grep -q '\.reg_write = ' "$k/drivers/nvmem/simple-mfd-nvmem.c" || die pmic-nvmem-read-only
ok kernel-config

docker run --rm -v "$here/build:/b:ro" localhost/orchard-hardware-kernel-toolchain:bookworm \
    sh -c 'dtc -q -I dtb -O dts /b/a3.1r0/run1/d321.dtb' > "$scratch/old.dts" || die dtc-old
docker run --rm -v "$here/build:/b:ro" localhost/orchard-hardware-kernel-toolchain:bookworm \
    sh -c 'dtc -q -I dtb -O dts /b/r2k/run1/d321.dtb' > "$scratch/run.dts" || die dtc-run
# touchscreen on; PMIC rtc@1400 and nvmem@6000 on (read-only drivers); the
# runtime NVMe write range; wifi@0,0 on (bluetooth@0,1 and the AOP stay off);
# The camera ISP, its three DARTs, the ISP_SYS bus and power domains and
# the sensor clock pins (OrchardLinux/linux#369/#477/#481/#485 + t8020-d321.dts).
# The reviewed diff, phandle renumbering included, is pinned in
# r11/dtb-diff-vs-a31r0.txt.
diff "$scratch/old.dts" "$scratch/run.dts" | grep '^[<>]' > "$scratch/dtb.diff" || true
cmp -s "$scratch/dtb.diff" "$here/r11/dtb-diff-vs-a31r0.txt" ||
    die "dtb-diff-vs-a31r0 $(diff "$here/r11/dtb-diff-vs-a31r0.txt" "$scratch/dtb.diff" | head -20)"
! grep -A8 'wifi@0,0 {' "$scratch/run.dts" | grep -q 'status = "disabled"' &&
    grep -A6 'bluetooth@0,1 {' "$scratch/run.dts" | grep -q 'status = "disabled"' || die dtb-wifi-only
grep -A3 'rtc@1400 {' "$scratch/run.dts" | grep -q 'status = "okay"' &&
    grep -A3 'nvmem@6000 {' "$scratch/run.dts" | grep -q 'status = "okay"' || die dtb-pmic-nodes
ok dtb-touch-pmic-on-and-run-write-range

if [[ -f $here/build/r3/d321-provision.dtb ]]; then
    docker run --rm -v "$here/build:/b:ro" localhost/orchard-hardware-kernel-toolchain:bookworm \
        sh -c 'dtc -q -I dtb -O dts /b/r3/d321-provision.dtb' > "$scratch/prov.dts" || die dtc-prov
    d=$(diff "$scratch/run.dts" "$scratch/prov.dts" | grep '^[<>]' || true)
    [[ $d == $'< \t\t\tapple,write-ranges = <0x01 0x00 0x100 0x00 0xee6a00>;\n> \t\t\tapple,write-ranges = <0x01 0x00 0x00 0x00 0x00>;' ]] ||
        die "provision-dtb-diff $d"
    ok provision-dtb-only-write-range
fi

cmp -s "$here/kernel-a314/drivers/nvme/host/apple.c" "$here/kernel-a31r0/drivers/nvme/host/apple.c" || die nvme-driver-modified
# PID 1's shared fs_struct is not reverted to nullfs while init's other threads
# still use it (Android init's property service thread needs /sys/fs/selinux).
cmp -s "$here/kernel-a314/fs/namespace.c" "$here/kernel-a31r0/fs/namespace.c" || die namespace-modified
awk '/^static inline void validate_fs_switch/{p=1} p&&/^}/{exit} p' "$here/kernel-a314/fs/fs_struct.c" |
    grep -q 'if (READ_ONCE(userspace_init_fs->users) > 1)' || die fs-switch-still-shared
grep -A3 '^static bool apple_acorn_writeable_reg' "$here/kernel-a314/drivers/mfd/simple-mfd-i2c.c" |
    grep -qx $'\treturn reg == 0x05;' || die acorn-guard
while read -r h n; do
    case $n in
        include_uapi_linux_netfilter_ipv4_*) p="include/uapi/linux/netfilter_ipv4/${n#include_uapi_linux_netfilter_ipv4_}";;
        include_uapi_linux_netfilter_ipv6_*) p="include/uapi/linux/netfilter_ipv6/${n#include_uapi_linux_netfilter_ipv6_}";;
        include_uapi_linux_netfilter_*) p="include/uapi/linux/netfilter/${n#include_uapi_linux_netfilter_}";;
        net_netfilter_*) p="net/netfilter/${n#net_netfilter_}";;
        *) die "netfilter-restore-unknown $n";;
    esac
    [[ $(sha256sum "$here/kernel-a314/$p" | awk '{print $1}') == "$h" ]] || die "netfilter-restore $p"
done < "$here/r2/netfilter-case-restore.sha256"
ok kernel-sources

python3 "$here/scripts/build-r1-vendor.py" "$scratch/vendor.img" > /dev/null
cmp -s "$scratch/vendor.img" "$here/build/r1/vendor.img" || die vendor-image-not-reproducible
ok vendor-image-reproducible

cc -O1 -Wall -Wextra -Werror -o "$scratch/test-gpt" "$here/r3/test_gpt_logic.c" "$here/r3/gpt_logic.c"
"$scratch/test-gpt" > /dev/null || die gpt-logic-tests
ok gpt-logic

if [[ -f $here/build/r4/bootargs.txt ]]; then
    b=$(cat "$here/build/r4/bootargs.txt")
    [[ $b == *androidboot.boot_devices=soc/27acc0000.nvme,* && $b == *androidboot.hardware=d321* ]] || die bootargs
    ok r4-bootargs
fi
printf 'R VERIFY OK: %d checks\n' "$pass"
