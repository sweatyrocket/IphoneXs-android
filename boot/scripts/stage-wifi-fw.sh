#!/usr/bin/env bash
# Stage the iPhone XS BCM4377 Wi-Fi firmware under the names brcmfmac asks for.
#
# Source: iOS 22H390 (iPhone11,2) AppleBCMWLAN.dext/Firmware/C-4377__s-<REV>/,
# extracted by tools/ipsw (scratch/fw-wifi2).  brcmfmac (BRCMF_FW_CLM_DEF
# 4377B3) loads brcmfmac4377b3-pcie.<board>.{bin,txt,clm_blob,txcap_blob} for
# board "apple,aladdink" plus the OTP's module/vendor/version; iOS names them
# <board>.trx, .clmb, .txcb and P-<board>_M-<module>_V-<vendor>__m-<version>.txt.
#
# usage: stage-wifi-fw.sh REV MODULE VENDOR VERSION OUTDIR
#   e.g. stage-wifi-fw.sh B2 DTCK m 5.1 build/r6/firmware/brcm
set -euo pipefail
[[ $# == 5 ]] || { sed -n 2,13p "$0" >&2; exit 2; }
rev=$1 module=$2 vendor=$3 version=$4 out=$5
here=$(cd "$(dirname "$0")/../.." && pwd)
src=$(find "$here/scratch/fw-wifi2" -type d -path "*/Firmware/C-4377__s-$rev" | head -1)
[[ -d $src ]] || { echo "no firmware for chip revision $rev" >&2; exit 1; }
nvram=$src/P-aladdink_M-${module}_V-${vendor}__m-${version}.txt
[[ -f $nvram ]] || { echo "no NVRAM $nvram" >&2; ls "$src" >&2; exit 1; }
mkdir -p "$out"
base=$out/brcmfmac4377b3-pcie.apple,aladdink
# The most specific name brcmfmac tries (board-module-vendor-version) for the
# NVRAM, the board name for the firmware, CLM and TX-cap blobs.
cp "$src/aladdink.trx" "$base.bin"
cp "$src/aladdink.clmb" "$base.clm_blob"
cp "$src/aladdink.txcb" "$base.txcap_blob"
cp "$nvram" "$base-$module-$vendor-$version.txt"
(cd "$out" && sha256sum brcmfmac4377b3-pcie.apple,aladdink*)
