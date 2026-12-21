#!/usr/bin/env bash
# Build build/r1/metadata.img: an empty ext4 filling the metadata partition
# (LBA 1048832-1052927, 4096 x 4 KiB = 16 MiB).  The stock first-stage ramdisk
# has no mke2fs, so fstab's "formattable" cannot create it on the phone; R3
# provisioning writes this image instead.  init.rc restorecon_recursive's
# /metadata and creates its subdirectories, so the image stays empty.
# Reproducible: fixed UUID, hash seed and timestamps.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
out=$here/build/r1/metadata.img
rm -f "$out"
E2FSPROGS_FAKE_TIME=1230768000 mke2fs -q -t ext4 -b 4096 -L metadata \
    -U 5a3d3210-0000-4000-8000-00000000a3d0 \
    -E hash_seed=5a3d3210-0000-4000-8000-00000000a3d1,lazy_itable_init=0,lazy_journal_init=0,root_owner=0:0 \
    "$out" 4096
e2fsck -fn "$out" >/dev/null
sha256sum "$out"
