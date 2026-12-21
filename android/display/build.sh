#!/usr/bin/env bash
# Builds the A3 display stack (offline): libaidlgen.a from generated NDK AIDL,
# a3-allocator, mapper.a3.so, a3-composer, a3-health, kms smoke.  NDK r30, API 35,
# static libc++; links only C-ABI platform libs (libbinder_ndk, liblog, libc)
# taken from the pinned Android 15 16K stage fixture.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
orch=$(cd "$here/.." && pwd)
src=${AOSP_SRC:-$HOME/iphonexs/aosp-src}
ndk=${ANDROID_NDK_ROOT:-$HOME/Android/Sdk/ndk/30.0.16248370}
bin="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin"
cc="$bin/aarch64-linux-android35-clang"
cxx="$bin/aarch64-linux-android35-clang++"
ar="$bin/llvm-ar"
out=${A3DISPLAY_OUT:-"$here/out"}
mkdir -p "$out/obj" "$out/syslib"
# Real platform libs (for platform-only binder APIs) from the stage fixture.
for l in libbinder_ndk.so liblog.so; do
    [[ -s $out/syslib/$l ]] || tar -xOf "$orch/a3r110r3/stage-fixture.tar" "system/lib64/$l" > "$out/syslib/$l"
done
inc=(-I "$here/gen/include" -I "$src/fn/binder/include_cpp" -I "$src/fn/binder/include_platform"
     -I "$src/fn/binder/include_ndk" -I "$src/sc/libcutils/include" -I "$src/sl/libbase/include"
     -I "$src/sl/liblog/include" -I "$src/hi/graphics/mapper/stable-c/include"
     -I "$src/hi/graphics/mapper/stable-c/implutils/include" -I "$src/bionic-extra" -I "$here")
cxxflags=(-std=c++20 -O2 -g0 -fPIC -Wall -Wextra -Wno-unused-parameter -DBINDER_STABILITY_SUPPORT
          -fno-exceptions -ffunction-sections -fdata-sections "${inc[@]}")
ldflags=(-static-libstdc++ -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,-z,relro,-z,now
         -L "$out/syslib" -lbinder_ndk -llog)

# 1. Generated AIDL (only rebuild when missing).
if [[ ! -s $out/libaidlgen.a ]]; then
    objs=()
    while read -r f; do
        o="$out/obj/gen-$(echo "${f#$here/gen/src/}" | tr '/' '_').o"
        "$cxx" "${cxxflags[@]}" -w -c "$f" -o "$o" &
        objs+=("$o")
        (( $(jobs -r | wc -l) >= $(nproc) )) && wait -n
    done < <(find "$here/gen/src" -name '*.cpp' | sort)
    wait
    "$ar" rcsD "$out/libaidlgen.a" "${objs[@]}"
fi
echo "libaidlgen.a $(stat -c %s "$out/libaidlgen.a") bytes"

build_bin() { # name sources...
    local name=$1; shift
    "$cxx" "${cxxflags[@]}" -fPIE -pie "$@" "$out/libaidlgen.a" "${ldflags[@]}" -o "$out/$name"
    echo "built $name"
}
export -f build_bin 2>/dev/null || true
for t in "$@"; do
    case $t in
        allocator) build_bin a3-allocator "$here/gralloc/allocator.cpp" ;;
        mapper)
            "$cxx" "${cxxflags[@]}" -shared "$here/gralloc/mapper.cpp" "$out/libaidlgen.a" \
                -static-libstdc++ -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,-z,relro,-z,now \
                -L "$out/syslib" -llog -Wl,-soname,mapper.a3.so -o "$out/mapper.a3.so"
            echo "built mapper.a3.so" ;;
        health) build_bin a3-health "$here/health/health.cpp" ;;
        composer)
            "$cc" -std=gnu11 -O2 -fPIC -Wall -Wextra -Werror -c "$here/kms.c" -o "$out/obj/kms.o"
            build_bin a3-composer "$here/hwc/composer.cpp" "$out/obj/kms.o" ;;
        *) echo "unknown target $t" >&2; exit 2 ;;
    esac
done
