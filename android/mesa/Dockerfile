# Build environment for Orchard's Mesa on Android: the host tools
# (mesa_clc, asahi's precompiler) need LLVM/Clang/libclc/SPIRV; the Android
# libraries are cross-built with the NDK mounted at /ndk.
FROM debian:trixie
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential meson ninja-build pkg-config python3 python3-mako python3-yaml \
        python3-packaging python3-ply bison flex glslang-tools \
        llvm-19-dev libclang-19-dev clang-19 libclc-19-dev libclc-19 \
        libllvmspirvlib-19-dev spirv-tools libzstd-dev zlib1g-dev libexpat1-dev \
        libdrm-dev git ca-certificates \
    && rm -rf /var/lib/apt/lists/*
