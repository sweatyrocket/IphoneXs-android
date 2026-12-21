# Kernel

- `0001-iphone-xs-android-15.patch`: the whole kernel change set. It applies with `git apply` to
  [OrchardLinux/linux](https://github.com/OrchardLinux/linux) at `6f022a996b9d5a4696cd5aa183085788641af508`
  (7.3.0-rc1) and adds the defconfig `orchard_apple16k_a31r0_defconfig`. It also contains four open Orchard ISP pull
  requests (#369, #477, #481, #485), which are not split out. What each part does:
  [docs/architecture.md](../docs/architecture.md#kernel-changes).
- `dtb-diff-vs-a31r0.txt`: the reviewed device tree diff that `verify-r.sh` pins.
- `netfilter-case-restore.sha256`: nine netfilter files restored after a case-insensitive filesystem collision in
  the original workspace. A normal git checkout doesn't need it.

Build with Orchard's `kernel/build d321 --kernel-tree <tree>`, or as a plain arm64 kernel with that defconfig
(16K pages).
