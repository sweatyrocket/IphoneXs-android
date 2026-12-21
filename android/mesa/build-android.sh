#!/usr/bin/env bash
# Cross-builds Orchard's Mesa (asahi, the A12 GPU) as Android 15 EGL/GLES
# libraries, in the a3-mesa-build:trixie container.  Host tools (mesa_clc,
# asahi_clc) come from the native build in /out/host-install.
set -euo pipefail
export PATH=/out/host-install/bin:$PATH
rm -rf /out/android
meson setup /out/android /src --cross-file /cross/android-aarch64.cross \
    --prefix=/out/android-install -Dbuildtype=release -Db_ndebug=true \
    -Dplatforms=android -Dandroid-stub=true -Dplatform-sdk-version=35 \
    -Dandroid-libbacktrace=disabled -Dandroid-strict=false \
    -Dgallium-drivers=asahi -Dvulkan-drivers= -Degl=enabled -Dgles1=disabled -Dgles2=enabled \
    -Dopengl=true -Dglx=disabled -Dgbm=disabled -Dllvm=disabled -Dshared-llvm=disabled \
    -Dmesa-clc=system -Dprecomp-compiler=system -Dbuild-tests=false -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dzstd=disabled -Dexpat=disabled -Dxmlconfig=disabled \
    -Dallow-fallback-for=libdrm -Dgallium-va=disabled \
    -Dperfetto=false -Dtools= -Degl-lib-suffix=_mesa -Dgles-lib-suffix=_mesa -Dlibdrm:default_library=static
ninja -C /out/android
ninja -C /out/android install
