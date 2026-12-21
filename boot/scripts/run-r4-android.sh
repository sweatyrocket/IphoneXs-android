#!/usr/bin/env bash
# R4 runner: boots stock Android 15 from the phone's NVMe (provisioned by R3)
# through Android's own init, then follows the boot over adb (USB) and saves
# a screenshot and logs.
#
# Default is a no-send dry run.  A device is only contacted with:
#   R4_HARDWARE_GO=1 ./scripts/run-r4-android.sh --send --i-understand
#
# The runner never sends setenv/saveenv, never reboots the phone and never
# retries; the running system writes only NVMe namespace 1, LBA 256-15624960
# (kernel write gate).  Recovery is the physical force-restart
# sequence: volume up, volume down, hold side until the Apple logo.
set -Eeuo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
orch="$here/tools-a1/target/release/orchard"
usbliter8ctl=${USBLITER8CTL:-$HOME/iphonexs/usbliter8/usbliter8ctl}
irecovery=${IRECOVERY:-irecovery}
ibss=${A3_IBSS:-$HOME/iphonexs/orchard-safe-boot/build/fw/ibss.raw}
devicetree=${A3_DEVICETREE:-$HOME/iphonexs/orchard-safe-boot/build/fw/devicetree.img4}
trustcache=${A3_TRUSTCACHE:-$HOME/iphonexs/orchard-safe-boot/build/fw/trustcache.img4}
debug=${R4_DEBUG:-0}
payload="$here/build/r4/m1n1-r4.img4"
manifest="$here/TRANSMIT-MANIFEST-R4.txt"
if [[ $debug == 1 ]]; then
    payload="$here/build/r4-dbg/m1n1-r4.img4"
    manifest="$here/TRANSMIT-MANIFEST-R4DBG.txt"
fi
adb=${ADB:-$HOME/Android/Sdk/platform-tools/adb}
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
runlog="$here/logs/r4-$stamp-run.log"
serialog="$here/logs/r4-$stamp-adb.log"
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
        echo "Without iOS the phone stops in recovery mode after the restart; enter DFU for the next run."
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
    echo "Without iOS the phone stops in recovery mode after the restart; enter DFU for the next run."
    echo "USB state:"
    lsusb 2>&1 || true
    exit "$1"
}
trap on_error ERR
exec > >(TZ=UTC awk '{ print strftime("%Y-%m-%dT%H:%M:%SZ"), $0; fflush() }' | tee -a "$runlog") 2>&1

usage() {
    cat >&2 <<'EOF'
usage: run-r4-android.sh [--send --i-understand]
  default: verify artifacts and print the exact transmit plan; contact nothing
  --send --i-understand: perform exactly one supervised Android boot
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

    echo "R4 runner start"
    if [[ $send -eq 1 && ${R4_HARDWARE_GO:-0} != 1 ]]; then
        echo "R4 HARDWARE NO-GO: this boot has not been authorized." >&2
    echo "No bytes were sent." >&2
    exit 2
fi

echo "host $(uname -srm)  stamp $stamp  mode=$([[ $send -eq 1 ]] && echo SEND || echo DRY-RUN)"
echo "enum_timeout=${enum_timeout}s ready_timeout=${ready_timeout}s transcript_timeout=${transcript_timeout}s"

# Artifacts and manifests are checked before any device action.
for f in "$ibss" "$devicetree" "$trustcache" "$payload" "$manifest" "$adb"; do
    [[ -s $f ]] || { echo "missing artifact: $f" >&2; exit 1; }
done
r4dir=$(dirname "$payload")
[[ -f $r4dir/SHA256SUMS ]] || { echo "missing $r4dir/SHA256SUMS" >&2; exit 1; }
(cd "$here" && sha256sum -c "$manifest")
(cd "$r4dir" && sha256sum -c SHA256SUMS)
"$here/scripts/verify-r.sh"
[[ $(xxd -p -l 1 "$payload") == 30 ]] || { echo "payload is not an IMG4 DER wrapper" >&2; exit 1; }
grep -aq 'rkrn' "$payload" || { echo "payload has no rkrn IMG4 type" >&2; exit 1; }
echo "TRANSMIT-MANIFEST:"
cat "$manifest"

if [[ $send -eq 0 ]]; then
    echo "DRY RUN complete: no device was contacted."
    echo "To authorize one run: R4_HARDWARE_GO=1 ./scripts/run-r4-android.sh --send --i-understand"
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
# SmartIO's firmware, which only iBoot can start (scripts/build-r7-sio.sh),
# when the transmit manifest lists it.
if grep -q ' build/r7/sio.img4$' "$manifest"; then
    send_image "$here/build/r7/sio.img4" firmware
fi
# The GPU's firmware (scripts/build-r10-gfx.sh), likewise.
if grep -q ' build/r10/gfx.img4$' "$manifest"; then
    send_image "$here/build/r10/gfx.img4" firmware
fi
state=COMPONENTS_SENT
echo "Sending R4 Android boot payload"
"$irecovery" -f "$payload"
sleep 0.5
state=BOOTX
echo "Starting m1n1/Linux (bootx)"
"$irecovery" -c bootx

state=BOOTED
outdir="$here/logs/r4-$stamp"
mkdir -p "$outdir"
if [[ $debug == 1 ]]; then
    echo "DEBUG boot: waiting up to 120s for the phone's USB serial gadget (0525:a4a7)"
    dtty=
    for _ in $(seq 1 480); do
        for c in /dev/ttyACM*; do
            [[ -e $c ]] || continue
            if udevadm info -q property -n "$c" 2>/dev/null | grep -qx 'ID_VENDOR_ID=0525'; then dtty=$c; break 2; fi
        done
        sleep 0.25
    done
    [[ -n $dtty ]] || { echo "serial gadget did not appear" >&2; stop_now 4; }
    echo "$dtty" > "$here/logs/r4-debug-tty"
    echo "$outdir" > "$here/logs/r4-debug-outdir"
    echo "DEBUG SERIAL UP: $dtty (serve it with scripts/serial-shelld.py $dtty /tmp/r4phone.sock $outdir/console.log)"
    exit 0
fi
"$adb" start-server >/dev/null 2>&1 || true
echo "Waiting up to 600s for adb device a3d321 (Android's own init brings up the USB gadget)"
found=0
for _ in $(seq 1 600); do
    if "$adb" devices 2>/dev/null | grep -qE '^a3d321\s+device'; then found=1; break; fi
    sleep 1
done
"$adb" devices -l | tee -a "$serialog"
if [[ $found -ne 1 ]]; then
    echo "adb did not appear: look at the phone's screen (kernel/init messages on tty0) and photograph it" >&2
    stop_now 4
fi
state=ADB
A() { timeout 120 "$adb" -s a3d321 "$@"; }
echo "Waiting up to 1200s for sys.boot_completed"
booted=0
for i in $(seq 1 240); do
    v=$(A shell getprop sys.boot_completed 2>/dev/null | tr -d '\r\n ')
    [[ $v == 1 ]] && { booted=1; echo "BOOT_COMPLETED after ~$((i * 5))s of adb"; break; }
    (( i % 12 == 0 )) && echo "  $((i * 5))s: sf=$(A shell getprop init.svc.surfaceflinger | tr -d '\r') zygote=$(A shell getprop init.svc.zygote | tr -d '\r')"
    sleep 5
done
A shell getprop > "$outdir/getprop.txt" || true
A logcat -d -b all > "$outdir/logcat.txt" || true
A shell dmesg > "$outdir/dmesg.txt" 2>/dev/null || A shell su 0 dmesg > "$outdir/dmesg.txt" || true
A shell cat /proc/partitions /proc/mounts > "$outdir/storage.txt" || true
A shell pm list packages > "$outdir/packages.txt" || true
A exec-out screencap -p > "$outdir/screen.png" || true
grep -aE 'write gate|nvme|a3-touch-rail|hidspi' "$outdir/dmesg.txt" | head -40 || true
echo "packages: $(grep -c . "$outdir/packages.txt" 2>/dev/null || echo 0)"
echo "artifacts: $outdir"
if [[ $booted -ne 1 ]]; then
    echo "R4: Android did not report boot_completed in time (adb still up for inspection)" >&2
    exit 6
fi
echo "R4 BOOT PASS: stock Android 15 booted from internal storage by its own init."
echo "The phone stays on Android; restart it (volume up, volume down, hold side) when done."
