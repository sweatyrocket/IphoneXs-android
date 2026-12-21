#!/usr/bin/env bash
# Builds the A3 camera provider offline: goldfish's AIDL camera HAL with
# a V4L2 camera (src/V4l2Camera.cpp) for the iPhone XS ISP.  NDK r30, API 35,
# static libc++, like a3display/build.sh.  Links only C-ABI libraries:
# libbinder_ndk and liblog from the stage fixture; libcamera_metadata, libexif,
# libjpeg, libyuv (extern "C") and libcutils from our own vendor image.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
orch=$(cd "$here/.." && pwd)
src=${AOSP_SRC:-$HOME/iphonexs/aosp-src}
ndk=${ANDROID_NDK_ROOT:-$HOME/Android/Sdk/ndk/30.0.16248370}
bin="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin"
cxx="$bin/aarch64-linux-android35-clang++"
ar="$bin/llvm-ar"
out=${A3CAMERA_OUT:-"$here/out"}
mkdir -p "$out/obj" "$out/syslib"

for l in libbinder_ndk.so liblog.so; do
    [[ -s $out/syslib/$l ]] || tar -xOf "$orch/a3r110r3/stage-fixture.tar" "system/lib64/$l" > "$out/syslib/$l"
done
for l in libcamera_metadata.so libexif.so libjpeg.so libyuv.so libcutils.so; do
    [[ -s $out/syslib/$l ]] ||
        debugfs -R "dump /lib64/$l $out/syslib/$l" "$orch/build/r1/vendor.img" 2>/dev/null
    [[ -s $out/syslib/$l ]] || { echo "missing vendor $l" >&2; exit 1; }
done

inc=(-I "$here/gen/include" -I "$here/src" -I "$orch/a3display" -I "$src/fn/binder/include_cpp"
     -I "$src/fn/binder/include_ndk" -I "$src/fn/binder/include_platform"
     -I "$src/sc/libcutils/include" -I "$src/sl/libbase/include" -I "$src/sl/liblog/include"
     -I "$src/sc/libsystem" -I "$src/media/camera/include" -I "$src/libexif-inc"
     -I "$src/libjpeg" -I "$src/libyuv" -I "$src/bionic-extra")
cxxflags=(-std=c++20 -O2 -g0 -fPIC -Wall -Wextra -Wno-unused-parameter -DBINDER_STABILITY_SUPPORT
          -DLOG_TAG='"a3-camera"' -fno-exceptions -ffunction-sections -fdata-sections "${inc[@]}")

# 1. Generated AIDL (only rebuild when missing).
if [[ ! -s $out/libaidlgen.a ]]; then
    objs=()
    while read -r f; do
        o="$out/obj/gen-$(echo "${f#$here/gen/src/}" | tr '/' '_').o"
        "$cxx" "${cxxflags[@]}" -w -c "$f" -o "$o" &
        objs+=("$o")
        (( $(jobs -r | wc -l) >= $(nproc) )) && wait -n
    done < <(find "$here/gen/src" -name '*.cpp' | sort)
    fail=0
    for j in $(jobs -p); do wait "$j" || fail=1; done
    (( fail == 0 )) || { echo "AIDL compile failed" >&2; exit 1; }
    "$ar" rcsD "$out/libaidlgen.a" "${objs[@]}"
fi

# 2. The provider.
objs=()
for f in "$here"/src/*.cpp; do
    o="$out/obj/$(basename "${f%.cpp}").o"
    "$cxx" "${cxxflags[@]}" -c "$f" -o "$o" &
    objs+=("$o")
    (( $(jobs -r | wc -l) >= $(nproc) )) && wait -n
done
fail=0
for j in $(jobs -p); do wait "$j" || fail=1; done
(( fail == 0 )) || { echo "compile failed" >&2; exit 1; }
"$cxx" -fPIE -pie "${objs[@]}" "$out/libaidlgen.a" -static-libstdc++ -Wl,--gc-sections \
    -Wl,-z,max-page-size=16384 -Wl,-z,relro,-z,now -L "$out/syslib" \
    -lbinder_ndk -llog -lcamera_metadata -lexif -ljpeg -lyuv -lcutils \
    -o "$out/a3-camera-provider"
echo "built a3-camera-provider $(stat -c %s "$out/a3-camera-provider") bytes"
