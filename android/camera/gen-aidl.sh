#!/usr/bin/env bash
# Generates NDK AIDL C++ for the camera provider HAL: camera.provider V1,
# camera.device V1, camera.common V1, camera.metadata V1, plus the parcelables
# they use (android.hardware.common V2, common.fmq V1, graphics.common V5), from
# AOSP android15-release aidl_api snapshots.  Offline after the sources are
# fetched; deterministic.  Same scheme as a3display/gen-aidl.sh.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=${AOSP_SRC:-$HOME/iphonexs/aosp-src}
aidl=${AIDL:-$HOME/Android/Sdk/build-tools/34.0.0/aidl}
out="$here/gen"
rm -rf "$out"
mkdir -p "$out/src" "$out/include"
hi="$src/hi"
common="$hi/common/aidl/aidl_api/android.hardware.common/2"
fmq="$hi/common/fmq/aidl/aidl_api/android.hardware.common.fmq/1"
gcommon="$hi/graphics/common/aidl/aidl_api/android.hardware.graphics.common/5"
ccommon="$hi/camera/common/aidl/aidl_api/android.hardware.camera.common/1"
cmeta="$hi/camera/metadata/aidl/aidl_api/android.hardware.camera.metadata/1"
cdev="$hi/camera/device/aidl/aidl_api/android.hardware.camera.device/1"
cprov="$hi/camera/provider/aidl/aidl_api/android.hardware.camera.provider/1"
gen() { # root version
    local root=$1 ver=$2 hash
    hash=$(grep -v '^#' "$root/.hash" | tail -1)
    find "$root" -name '*.aidl' | sort | while read -r f; do
        "$aidl" --lang=ndk --structured --stability=vintf --min_sdk_version=34 \
            --version="$ver" --hash="$hash" \
            -I "$common" -I "$fmq" -I "$gcommon" -I "$ccommon" -I "$cmeta" -I "$cdev" -I "$cprov" \
            -h "$out/include" -o "$out/src" "$f"
    done
}
gen "$common" 2
gen "$fmq" 1
gen "$gcommon" 5
gen "$ccommon" 1
gen "$cmeta" 1
gen "$cdev" 1
gen "$cprov" 1
find "$out/src" -name '*.cpp' | wc -l
