#!/usr/bin/env bash
# The A12 GPU's firmware for iBoot (build/r10/gfx.img4).
#
# Like SmartIO's (build-r7-sio.sh), the GPU coprocessor's firmware can only be
# started by iBoot: the boot route sends Apple's Firmware/agx/armfw_g11p.im4p
# (type gfxf) and runs iBoot's "firmware" command before m1n1, which then finds
# the firmware's segments (ADT /arm-io/gfx-asc segment-ranges) and enables the
# GPU nodes for the kernel's agx driver.  Orchard's d321 recipe takes it from
# iOS 16.6.1 (20G81), the build agx is written for; r10/armfw_g11p.im4p is that
# file (sha256 pinned in r10/SHA256SUMS, extracted with tools/ipsw from Apple's
# CDN).
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
im4m=$HOME/iphonexs/orchard-safe-boot/build/fw/im4m.der
out=$here/build/r10
mkdir -p "$out"
(cd "$here/r10" && sha256sum -c --quiet SHA256SUMS)
python3 - "$here/r10/armfw_g11p.im4p" "$im4m" "$out/gfx.img4" <<'E'
import sys, pyimg4
im4p = pyimg4.IM4P(open(sys.argv[1], 'rb').read())
assert im4p.fourcc == 'gfxf', im4p.fourcc
im4m = pyimg4.IM4M(open(sys.argv[2], 'rb').read())
open(sys.argv[3], 'wb').write(pyimg4.IMG4(im4p=im4p, im4m=im4m).output())
E
(cd "$out" && sha256sum gfx.img4)
