#!/usr/bin/env bash
# Generates NDK AIDL C++ for the frozen interface versions shipped by the
# Android 15 16K system image (composer3 V3, graphics.common V5, allocator V2,
# android.hardware.common V2, health V3) from AOSP android15-release aidl_api snapshots.
# Offline after the sources are fetched; deterministic.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=${AOSP_SRC:-$HOME/iphonexs/aosp-src}
aidl=${AIDL:-$HOME/Android/Sdk/build-tools/34.0.0/aidl}
out="$here/gen"
rm -rf "$out"
mkdir -p "$out/src" "$out/include"
hi="$src/hi"
common="$hi/common/aidl/aidl_api/android.hardware.common/2"
gcommon="$hi/graphics/common/aidl/aidl_api/android.hardware.graphics.common/5"
alloc="$hi/graphics/allocator/aidl/aidl_api/android.hardware.graphics.allocator/2"
comp="$hi/graphics/composer/aidl/aidl_api/android.hardware.graphics.composer3/3"
health="$hi/health/aidl/aidl_api/android.hardware.health/3"
gen() { # root version
    local root=$1 ver=$2 hash
    hash=$(grep -v '^#' "$root/.hash" | tail -1)
    find "$root" -name '*.aidl' | sort | while read -r f; do
        "$aidl" --lang=ndk --structured --stability=vintf --min_sdk_version=34 \
            --version="$ver" --hash="$hash" \
            -I "$common" -I "$gcommon" -I "$alloc" -I "$comp" -I "$health" \
            -h "$out/include" -o "$out/src" "$f"
    done
}
gen "$common" 2
gen "$gcommon" 5
gen "$alloc" 2
gen "$comp" 3
gen "$health" 3
find "$out/src" -name '*.cpp' | wc -l
