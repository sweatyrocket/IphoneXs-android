#!/usr/bin/env bash
# SmartIO firmware for iBoot (build/r7/sio.img4).
#
# The A12's SmartIO (audio/SPI/UART DMA coprocessor) can only be started by
# iBoot (Orchard n841 bring-up notes): the boot route sends Apple's
# Firmware/SmartIOFirmware_ASCv2.im4p (type siof) as an IMG4 with the route's
# manifest and runs iBoot's "firmware" command before m1n1; m1n1 then finds
# the resident firmware (ADT /arm-io/sio segment-ranges) and enables the
# node.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
# Pinned copy of Firmware/SmartIOFirmware_ASCv2.im4p from
# iPhone11,2_18.7.12_22H390_Restore.ipsw (sha256 52b81bed…c9f68f); the IPSW
# itself was deleted to save disk space.
src=$here/r7/SmartIOFirmware_ASCv2.im4p
im4m=$HOME/iphonexs/orchard-safe-boot/build/fw/im4m.der
out=$here/build/r7
mkdir -p "$out"
echo "237f3ffd3973fdb5eef07fc46543ff30646099062ca183f764afcef2618dc622  $src" | sha256sum -c --quiet
cp "$src" "$out/sio.im4p"
python3 - "$out/sio.im4p" "$im4m" "$out/sio.img4" <<'E'
import sys, pyimg4
im4p = pyimg4.IM4P(open(sys.argv[1], 'rb').read())
assert im4p.fourcc == 'siof', im4p.fourcc
im4m = pyimg4.IM4M(open(sys.argv[2], 'rb').read())
open(sys.argv[3], 'wb').write(pyimg4.IMG4(im4p=im4p, im4m=im4m).output())
E
(cd "$out" && sha256sum sio.im4p sio.img4)
