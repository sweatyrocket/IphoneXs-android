#!/usr/bin/env bash
# R3 provisioning runner: boots the one-shot provisioning payload, which
# replaces the iOS GPT on NVMe namespace 1 with the Android layout and writes
# the four partition images (iOS removed).
#
# Default is a no-send dry run.  A device is only contacted with:
#   R3_PROVISION_GO=1 ./scripts/run-r3-provision.sh --send --i-understand
#
# The runner never sends setenv/saveenv, never reboots the phone and never
# retries; storage is written only by the payload, behind the kernel's NVMe
# write gate (namespace 1 only).  Recovery is the physical force-restart
# sequence: volume up, volume down, hold side until the Apple logo.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
orch="$here/tools-a1/target/release/orchard"
usbliter8ctl=${USBLITER8CTL:-$HOME/iphonexs/usbliter8/usbliter8ctl}
irecovery=${IRECOVERY:-irecovery}
ibss=${A3_IBSS:-$HOME/iphonexs/orchard-safe-boot/build/fw/ibss.raw}
devicetree=${A3_DEVICETREE:-$HOME/iphonexs/orchard-safe-boot/build/fw/devicetree.img4}
trustcache=${A3_TRUSTCACHE:-$HOME/iphonexs/orchard-safe-boot/build/fw/trustcache.img4}
payload="$here/build/r3/m1n1-r3prov.img4"
manifest="$here/TRANSMIT-MANIFEST-R3PROV.txt"
upload_timeout=${A3_UPLOAD_TIMEOUT:-600}
expected_cpid=8020
expected_bdid=0e
# Refuse to talk to any phone but yours: export A3_EXPECTED_ECID=<your ECID, 16 lowercase hex digits>.
expected_ecid=${A3_EXPECTED_ECID:?set A3_EXPECTED_ECID to the target phone ECID}
expected_iboot=iboot-3865.0.0.4.7
enum_timeout=${A3_ENUM_TIMEOUT:-120}
ready_timeout=${A3_READY_TIMEOUT:-45}
transcript_timeout=${A3_TRANSCRIPT_TIMEOUT:-900}
stamp=$(date -u +%Y%m%dT%H%M%SZ)
runlog="$here/logs/r3prov-$stamp-run.log"
serialog="$here/logs/r3prov-$stamp-serial.log"
state=PREFLIGHT
sent=0
tty=

mkdir -p "$here/logs"
on_error() {
    local rc=$?
    trap - ERR
    echo
    echo "STOP — do not retry.  state=$state sent=$sent"
    if [[ $sent -eq 1 ]]; then
        echo "Physically force restart the phone now:"
        echo "  volume up, volume down, then hold the side button until the Apple logo."
        echo "If provisioning completed, the phone stops in recovery mode (iOS is removed)."
    else
        echo "Nothing was sent to the phone."
    fi
    echo "host log: $runlog"
    echo "serial log: $serialog"
    exit "$rc"
}
stop_now() {
    echo "STOP — do not retry.  state=$state sent=$sent"
    echo "  volume up, volume down, then hold the side button until the Apple logo."
    echo "If provisioning completed, the phone stops in recovery mode (iOS is removed)."
    echo "USB state:"
    lsusb 2>&1 || true
    exit "$1"
}
trap on_error ERR
exec > >(TZ=UTC awk '{ print strftime("%Y-%m-%dT%H:%M:%SZ"), $0; fflush() }' | tee -a "$runlog") 2>&1

usage() {
    cat >&2 <<'EOF'
usage: run-r3-provision.sh [--send --i-understand]
  default: verify artifacts and print the exact transmit plan; contact nothing
  --send --i-understand: perform exactly one supervised provisioning run
EOF
    exit 2
}

send=0
if [[ ${1:-} == --send ]]; then
    [[ ${2:-} == --i-understand && $# -eq 2 ]] || usage
    send=1
elif [[ $# -ne 0 ]]; then
    usage
fi

    echo "R3 provisioning runner start"
    if [[ $send -eq 1 && ${R3_PROVISION_GO:-0} != 1 ]]; then
        echo "R3 HARDWARE NO-GO: provisioning has not been authorized for this run." >&2
    echo "No bytes were sent." >&2
    exit 2
fi

echo "host $(uname -srm)  stamp $stamp  mode=$([[ $send -eq 1 ]] && echo SEND || echo DRY-RUN)"
echo "enum_timeout=${enum_timeout}s ready_timeout=${ready_timeout}s transcript_timeout=${transcript_timeout}s"

# Artifacts and manifests are checked before any device action.
for f in "$ibss" "$devicetree" "$trustcache" "$payload" "$manifest" "$here/scripts/send-r3-images.py" "$here/build/r1/vendor.img" "$here/build/r1/metadata.img"; do
    [[ -s $f ]] || { echo "missing artifact: $f" >&2; exit 1; }
done
[[ -f $here/build/r3/SHA256SUMS ]] || { echo "missing build/r3/SHA256SUMS" >&2; exit 1; }
(cd "$here" && sha256sum -c "$manifest")
(cd "$here/build/r3" && sha256sum -c SHA256SUMS)
"$here/build/r3/test-gpt-logic"
[[ $(xxd -p -l 1 "$payload") == 30 ]] || { echo "payload is not an IMG4 DER wrapper" >&2; exit 1; }
grep -aq 'rkrn' "$payload" || { echo "payload has no rkrn IMG4 type" >&2; exit 1; }
echo "TRANSMIT-MANIFEST:"
cat "$manifest"

if [[ $send -eq 0 ]]; then
    echo "DRY RUN complete: no device was contacted."
    echo "To authorize one run: R3_PROVISION_GO=1 ./scripts/run-r3-provision.sh --send --i-understand"
    exit 0
fi

[[ -x $orch ]] || { echo "missing Orchard lister: $orch" >&2; exit 1; }
[[ -x $usbliter8ctl ]] || { echo "missing usbliter8ctl: $usbliter8ctl" >&2; exit 1; }
command -v "$irecovery" >/dev/null || { echo "missing irecovery" >&2; exit 1; }

# Exactly one Apple device in pwned DFU with the known identity.
devices=$("$orch" --json --data "$here/data-a1" --cache "$here/.orchard-cache" devices)
if ! jq -e --arg c "$expected_cpid" --arg b "$expected_bdid" --arg e "$expected_ecid" --arg i "$expected_iboot" '
    (.devices | length) == 1 and
    .devices[0].mode == "dfu" and
    .devices[0].chip == $c and
    .devices[0].board_id == $b and
    .devices[0].ecid == $e and
    .devices[0].iboot == $i and
    .devices[0].pwned == "usbliter8"
' >/dev/null <<<"$devices"; then
    echo "identity preflight failed; expected exactly one device:" >&2
    echo "  CPID $expected_cpid  BDID $expected_bdid  ECID $expected_ecid" >&2
    echo "  SecureROM $expected_iboot  PWND usbliter8" >&2
    echo "$devices" >&2
    exit 2
fi
echo "identity preflight: $(jq -c '.devices[0] | {mode,chip,board_id,ecid,iboot,pwned}' <<<"$devices")"

recovery_identity() {
    local mode query field
    mode=$("$irecovery" -m 2>/dev/null || true)
    [[ $mode == *Recovery* ]] || { echo "not in recovery mode: $mode" >&2; return 1; }
    query=$("$irecovery" -q 2>/dev/null) || { echo "irecovery -q failed" >&2; return 1; }
    field() { sed -n "s/^$1:[[:space:]]*//p" <<<"$query" | head -n1 | tr -d '[]\r'; }
    local cpid bdid ecid srtg
    cpid=$(field CPID | tr 'A-Z' 'a-z' | sed 's/^0x//')
    bdid=$(field BDID | tr 'A-Z' 'a-z' | sed 's/^0x//')
    ecid=$(field ECID | tr 'A-Z' 'a-z' | sed 's/^0x//')
    srtg=$(field SRTG | tr 'A-Z' 'a-z')
    echo "recovery identity: CPID=$cpid BDID=$bdid ECID=$ecid SRTG=$srtg"
    [[ $cpid == "$expected_cpid" ]] &&
        [[ $bdid == "$expected_bdid" ]] &&
        [[ $ecid == "$expected_ecid" ]] &&
        [[ $srtg == *"$expected_iboot"* || $srtg == n/a ]]
}

usb_identity() {
    local t=$1 dir attr
    dir=$(readlink -f "/sys/class/tty/$t/device" 2>/dev/null) || return 1
    while [[ -n $dir && $dir != / ]]; do
        if [[ -f $dir/idVendor && -f $dir/idProduct ]]; then
            printf 'idVendor=%s\nidProduct=%s\nproduct=%s\n' \
                "$(cat "$dir/idVendor" 2>/dev/null)" \
                "$(cat "$dir/idProduct" 2>/dev/null)" \
                "$(cat "$dir/product" 2>/dev/null)"
            return 0
        fi
        dir=$(dirname "$dir")
    done
    return 1
}

find_a3_tty() {
    local candidate found=0 ident product
    for candidate in /dev/ttyACM*; do
        [[ -e $candidate ]] || continue
        t=${candidate##*/}
        ident=$(usb_identity "$t" 2>/dev/null) || continue
        product=$(sed -n 's/^product=//p' <<<"$ident")
        [[ -n $product ]] || product=$(udevadm info -q property -n "$candidate" 2>/dev/null | sed -n 's/^ID_MODEL=//p')
            [[ $product == "Orchard Android A3 provision d321" || $product == Orchard_Android_A3_provision_d321 ]] || continue
        grep -qix 'idVendor=05ac' <<<"$ident" || continue
            grep -qix 'idProduct=4173' <<<"$ident" || continue
        echo "$candidate"
        found=$((found + 1))
    done
    [[ $found -eq 1 ]]
}

# Send.  The known usbliter8 final DFU_ABORT/ENODEV race is accepted only if
# Recovery appears and its exact identity is verified; every other error is
# fatal at the next gate.
state=IBSS_SENT
sent=1
echo "Sending patched iBSS with usbliter8ctl"
# The known final DFU_ABORT/ENODEV race can make usbliter8ctl exit nonzero
# after the transfer completed.  It must not trip the ERR trap before we can
# classify it, so disable the trap only for this command.
trap - ERR
set +e
usbliter8_out=$("$usbliter8ctl" boot "$ibss" 2>&1)
usbliter8_rc=$?
set -e
trap on_error ERR
printf '%s\n' "$usbliter8_out"
echo "usbliter8ctl rc=$usbliter8_rc"
if [[ $usbliter8_rc -ne 0 ]]; then
    echo "usbliter8ctl reported an error; requiring Recovery and exact identity next"
fi

echo "Waiting for Recovery"
for _ in $(seq 1 $((enum_timeout * 2))); do
    if "$irecovery" -m 2>/dev/null | grep -qi 'recovery'; then
        break
    fi
    sleep 0.5
done
if ! "$irecovery" -m 2>/dev/null | grep -qi 'recovery'; then
    echo "iBoot did not appear in recovery mode" >&2
    stop_now 3
fi
state=RECOVERY
if ! recovery_identity; then
    echo "recovery identity mismatch; refusing to send further images" >&2
    stop_now 3
fi

send_image() {
    echo "Sending $1"
    "$irecovery" -f "$1"
    sleep 0.5
    "$irecovery" -c "$2"
    sleep 0.5
}
send_image "$devicetree" devicetree
send_image "$trustcache" firmware
state=COMPONENTS_SENT
echo "Sending R3 provisioning payload"
"$irecovery" -f "$payload"
sleep 0.5
state=BOOTX
echo "Starting m1n1/Linux (bootx)"
"$irecovery" -c bootx

echo "Waiting up to ${enum_timeout}s for exact 05ac:4173 Orchard Android A3 provision d321"
for _ in $(seq 1 $((enum_timeout * 4))); do
    if tty=$(find_a3_tty 2>/dev/null); then
        break
    fi
    tty=
    sleep 0.25
done
if [[ -z $tty ]]; then
    echo "provisioning USB serial did not appear" >&2
    stop_now 4
fi
state=CONSOLE_ENUMERATED
echo "provisioning tty: $tty"
usb_identity "${tty##*/}" || true
if ! stty -F "$tty" raw -echo; then
    echo "cannot put $tty in raw no-echo mode" >&2
    stop_now 8
fi
: > "$serialog"
cat "$tty" > "$serialog" &
cat_pid=$!
cleanup_cat() { kill "$cat_pid" 2>/dev/null || true; wait "$cat_pid" 2>/dev/null || true; }
trap 'cleanup_cat; on_error' ERR
ready=0
for _ in $(seq 1 $((120 * 4))); do
    if grep -qF 'A3PROV SEND' "$serialog"; then ready=1; break; fi
    if grep -qF 'A3PROV IDLE' "$serialog"; then break; fi
    sleep 0.25
done
grep -a 'A3PROV' "$serialog" || true
if [[ $ready -ne 1 ]]; then
    echo "provisioning did not reach SEND (see A3PROV lines above)" >&2
    cleanup_cat
    stop_now 8
fi
state=WRITING
if ! python3 "$here/scripts/send-r3-images.py" "$tty"; then
    echo "image sender failed" >&2
    cleanup_cat
    stop_now 8
fi
for _ in $(seq 1 $((1800 * 4))); do
    grep -qF 'A3PROV IDLE' "$serialog" && break
    sleep 0.25
done
cleanup_cat
sed 's/\r$//' "$serialog" > "$serialog.clean"
grep -a 'A3PROV' "$serialog.clean" | grep -v ' [0-9]*/[0-9]*$' || true
if ! grep -qx 'A3PROV RESULT PASS' "$serialog.clean"; then
    echo "PROVISIONING DID NOT PASS" >&2
    stop_now 7
fi
state=PROVISIONED
echo "R3 PROVISIONING PASS: Android partitions written and verified by read-back."
echo "Force restart the phone (volume up, volume down, hold side); it will stop in recovery mode."
echo "Do not retry in this session."
