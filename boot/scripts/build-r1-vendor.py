#!/usr/bin/env python3
"""R1 vendor image: the Android 15 16K emulator vendor partition (SDK
google_apis_ps16k r5), with the emulator-only HALs removed and the A3 HALs
proven in the RAM boots added.  Edited in place with debugfs, so every stock
file keeps its SELinux label; new files get the label vendor_file_contexts
gives them (or the explicit one below).  No root needed.

usage: build-r1-vendor.py OUT_IMAGE
"""
import hashlib
import os
import re
import subprocess
import sys
import tempfile
os.environ["E2FSPROGS_FAKE_TIME"] = "1230768000"
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
SDK = Path.home() / "Android/Sdk/system-images/android-35/google_apis_ps16k/arm64-v8a"
VENDOR_IMG_SHA = "966beabfa21a6ac8a3d3d45c78c062f055a433f6d4222dd05c888ec86f14e90e"
PART_OFF, PART_LEN = 1 << 20, 106954752
SIZE = "400M"
EPOCH = 1230768000  # 2009-01-01, the AOSP build timestamp convention

RM = [
    # emulator-only services (goldfish pipe, ranchu devices, radio, Wi-Fi, BT)
    "etc/init/android.hardware.camera.provider.ranchu.rc",
    "etc/init/android.hardware.camera.provider@2.7-service-google.rc",
    "etc/init/android.hardware.gnss-service.ranchu.rc",
    "etc/init/android.hardware.biometrics.fingerprint-service.ranchu.rc",
    "etc/init/rild_goldfish.rc",
    "etc/init/android.hardware.media.c2@1.0-service-goldfish.rc",
    "etc/init/android.hardware.sensors-service-multihal.rc",
    "etc/init/android.hardware.wifi-service.rc",
    "etc/init/hostapd.android.rc",
    "etc/init/bluetooth-service-default.rc",
    "etc/init/android.hardware.audio.service.rc",
    "etc/init/hwc3.rc",
    "etc/init/android.hardware.graphics.allocator@3.0-service.ranchu.rc",
    "etc/vintf/manifest/android.hardware.audio@7.1-impl.ranchu.xml",
    "etc/vintf/manifest/android.hardware.biometrics.fingerprint-service.ranchu.xml",
    "etc/vintf/manifest/android.hardware.camera.provider.ranchu.xml",
    "etc/vintf/manifest/android.hardware.camera.provider@2.7-service-google.xml",
    "etc/vintf/manifest/android.hardware.gnss-service.ranchu.xml",
    "etc/vintf/manifest/android.hardware.graphics.gralloc3.ranchu.xml",
    "etc/vintf/manifest/android.hardware.media.c2@1.0-service-goldfish.xml",
    "etc/vintf/manifest/android.hardware.sensors-multihal.xml",
    "etc/vintf/manifest/android.hardware.wifi-service.xml",
    "etc/vintf/manifest/android.hardware.wifi.hostapd.xml",
    "etc/vintf/manifest/bluetooth-service-default.xml",
    "etc/vintf/manifest/bluetooth_audio.xml",
    "etc/vintf/manifest/hwc3.xml",
    # hardware features whose HALs are gone (Bluetooth crash-looped in R4.5)
    "etc/permissions/android.hardware.bluetooth.xml",
    "etc/permissions/android.hardware.bluetooth_le.xml",
    "etc/permissions/android.hardware.camera.concurrent.xml",
    "etc/permissions/android.hardware.camera.flash-autofocus.xml",
    "etc/permissions/android.hardware.camera.front.xml",
    "etc/permissions/android.hardware.camera.full.xml",
    "etc/permissions/android.hardware.camera.raw.xml",
    "etc/permissions/android.hardware.wifi.direct.xml",
    "etc/permissions/android.hardware.wifi.passpoint.xml",
    # android.hardware.wifi.xml stays: without it WifiManager is null and the
    # SDK image's setup app (googlesdksetup, the first-boot HOME) calls
    # setWifiEnabled() on it and crash-loops; WifiService itself runs
    # fine with no HAL.
    # needs tracefs, which the phone kernel does not build (aborts every 5 s)
    "etc/init/android.hardware.atrace@1.0-service.rc",
    "etc/vintf/manifest/android.hardware.atrace@1.0-service.xml",
]

SAME_PROCESS = "u:object_r:same_process_hal_file:s0"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def add_files():
    """dest (relative to /vendor) -> (bytes, mode, gid, label or None)."""
    disp = HERE / "a3display"
    r1 = HERE / "r1/vendor"
    audio = HERE / "a3r140/audio/vendor"
    # SwiftShader needs a newer libc++ than the emulator vendor's (one symbol,
    # std::__hash_memory); swapping the vendor-wide libc++ would drop 16
    # symbols other vendor HALs may use.  So SwiftShader gets a private copy:
    # the same-length strings libc++.so -> libcxx.so in its DT_NEEDED and in
    # the copy's DT_SONAME (no ELF layout change).  Its other three libraries
    # are covered by the vendor's (checked symbol by symbol).
    pastel = patch_once((disp / "swiftshader/lib64/hw/vulkan.pastel.so").read_bytes(), b"libc++.so\0", b"libcxx.so\0")
    cxx = patch_once((disp / "swiftshader/lib64/libc++.so").read_bytes(), b"libc++.so\0", b"libcxx.so\0")
    out = {
        "bin/hw/android.hardware.graphics.allocator-service": ((disp / "out/a3-allocator").read_bytes(), 0o755, 2000, None),
        "bin/hw/android.hardware.graphics.composer3-service.example": ((disp / "out/a3-composer").read_bytes(), 0o755, 2000, None),
        "lib64/hw/mapper.a3.so": ((disp / "out/mapper.a3.so").read_bytes(), 0o644, 0, SAME_PROCESS),
        # The camera provider (a3camera/) at the emulator HAL's path, so
        # it keeps hal_camera_default_exec; started by etc/init/a3-camera.rc.
        "bin/hw/android.hardware.camera.provider.ranchu": ((HERE / "a3camera/out/a3-camera-provider").read_bytes(), 0o755, 2000, None),
        "lib64/hw/vulkan.pastel.so": (pastel, 0o644, 0, SAME_PROCESS),
        "lib64/hw/libcxx.so": (cxx, 0o644, 0, SAME_PROCESS),
    }
    for p in sorted((audio / "bin/hw").iterdir()):
        out[f"bin/hw/{p.name}"] = (p.read_bytes(), 0o755, 2000, None)
    for p in sorted((audio / "lib64").iterdir()):
        out[f"lib64/a3audio/{p.name}"] = (p.read_bytes(), 0o644, 0, "u:object_r:vendor_file:s0")
    for p in sorted((audio / "etc").iterdir()):
        out[f"etc/{p.name}"] = (p.read_bytes(), 0o644, 0, None)
    for p in sorted(r1.rglob("*")):
        if p.is_file():
            out[str(p.relative_to(r1))] = (p.read_bytes(), 0o644, 0, None)
    # Touchscreen firmware, loaded by the kernel from
    # firmware_class.path=/vendor/firmware as apple/<name>.
    for p in sorted((HERE / "a3r140/touch").glob("*.bin")):
        out[f"firmware/apple/{p.name}"] = (p.read_bytes(), 0o644, 0, None)
    # BCM4377 Wi-Fi firmware, also in the initrd for the probe at boot;
    # this copy serves later loads (firmware restart, re-bind).
    for p in sorted((HERE / "r6/firmware/brcm").iterdir()):
        out[f"firmware/brcm/{p.name}"] = (p.read_bytes(), 0o644, 0, None)
    # Camera ISP firmware (iOS 17.7 Firmware/isp_bni/adc-petra-d3x.im4p,
    # payload), loaded by t8010_isp when a camera is first opened.
    isp_fw = (HERE / "r11/firmware/apple/isp-t8020-d3x.bin").read_bytes()
    if sha(isp_fw) != "f68e99d73a016debabd349c9d0ec83e28e09a298fa4f8e7e2b0c329b5fb238a1":
        raise SystemExit("isp-t8020-d3x.bin hash mismatch")
    out["firmware/apple/isp-t8020-d3x.bin"] = (isp_fw, 0o644, 0, None)
    # The cameras' tuning set-files, from iOS 15.6.1's dyld shared cache
    # (H10ISP.mediacapture __DATA, sizes from its selector), the rear wide's
    # 7521 variants and the telephoto's 4521_01; pinned in r11/setfiles/SHA256SUMS.
    setfiles = HERE / "r11/setfiles"
    pins = dict(reversed(l.split("  ")) for l in (setfiles / "SHA256SUMS").read_text().splitlines())
    for name, digest in sorted(pins.items()):
        data = (setfiles / name).read_bytes()
        if sha(data) != digest:
            raise SystemExit(f"{name} hash mismatch")
        out[f"firmware/apple/{name}"] = (data, 0o644, 0, None)
    # Orchard's Mesa (asahi, the A12 GPU) as Android's EGL/GLES driver
    # (ro.hardware.egl=mesa), cross-built by r10/mesa-build; loaded into every
    # app's sphal namespace, hence same_process_hal_file.
    mesa = HERE / "r10/mesa"
    sums = dict(reversed(l.split("  ")) for l in (mesa / "SHA256SUMS").read_text().splitlines())
    for name, dest in (("libEGL_mesa.so", "lib64/egl/libEGL_mesa.so"),
                       ("libGLESv2_mesa.so", "lib64/egl/libGLESv2_mesa.so"),
                       ("libgallium_dri.so", "lib64/libgallium_dri.so")):
        data = (mesa / name).read_bytes()
        if sha(data) != sums[name]:
            raise SystemExit(f"{name} hash mismatch")
        out[dest] = (data, 0o644, 0, SAME_PROCESS)
    return out


def patch_once(data, old, new):
    if len(old) != len(new) or data.count(old) != 1:
        raise SystemExit(f"cannot patch {old!r}: {data.count(old)} occurrences")
    return data.replace(old, new)


def dbg(img, cmds, write=False):
    with tempfile.NamedTemporaryFile("w", delete=False) as f:
        f.write("\n".join(cmds) + "\n")
        name = f.name
    try:
        r = subprocess.run(["debugfs"] + (["-w"] if write else []) + ["-f", name, img],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    finally:
        os.unlink(name)
    # debugfs echoes each command as "debugfs: CMD"; anything else is an error.
    last, errs = None, []
    for l in r.stdout.splitlines():
        if l.startswith("debugfs: "):
            last = l
        elif l.strip() and not l.startswith("debugfs ") and "Allocated inode" not in l:
            errs.append(f"{last}\n    {l}")
    if r.returncode or errs:
        raise SystemExit("debugfs failed:\n" + "\n".join(errs or [r.stdout[-2000:]]))
    return r.stdout


def rm_cmds(path):
    """debugfs resolves the parent of a root-level path ('') as the cwd."""
    d, b = os.path.split(path)
    return [f"cd /{d}", f"rm {b}"]


def cat(img, path):
    r = subprocess.run(["debugfs", "-R", f"cat /{path}", img], capture_output=True)
    return r.stdout


def exists(img, path):
    r = subprocess.run(["debugfs", "-R", f"stat /{path}", img], capture_output=True, text=True)
    return "Inode:" in r.stdout


def label_of(img, path):
    r = subprocess.run(["debugfs", "-R", f"ea_get /{path} security.selinux", img],
                       capture_output=True, text=True)
    m = re.search(r'(u:object_r:[^\\"\s]+:s0)', r.stdout)
    return m.group(1) if m else None


def file_contexts(img):
    """plat_file_contexts (pinned A35 system copy) then vendor_file_contexts."""
    specs = []
    text = (HERE / "a3-selinux/system/plat_file_contexts").read_text() + "\n" + \
        cat(img, "etc/selinux/vendor_file_contexts").decode()
    for line in text.splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        regex, ctx = parts[0], parts[-1]
        if len(parts) == 3 and parts[1] not in ("--",):
            continue  # typed entries (-d, -c, ...): not regular files
        specs.append((re.compile("^" + regex + "$"), ctx, not re.search(r"[.*+?\[\](){}|\\^$]", regex.replace("\\.", ""))))
    def lookup(path):
        best = None
        for rx, ctx, exact in specs:
            if rx.match(path):
                if exact:
                    return ctx
                best = ctx
        return best
    return lookup


def zero_backup_sb_times(path):
    """Backup superblocks keep the wall-clock times of resize2fs/e2fsck runs;
    zero mtime/wtime/lastcheck in each (the primary is set by ssv above)."""
    import struct
    with open(path, "r+b") as f:
        f.seek(1024)
        sb = f.read(1024)
        (blocks,) = struct.unpack_from("<I", sb, 0x04)
        first, log_bs = struct.unpack_from("<II", sb, 0x14)
        (bpg,) = struct.unpack_from("<I", sb, 0x20)
        bs = 1024 << log_bs
        groups = (blocks - first + bpg - 1) // bpg
        sparse = {1}
        for b in (3, 5, 7):
            p = b
            while p < groups:
                sparse.add(p)
                p *= b
        for g in sorted(sparse):
            off = (g * bpg + first) * bs + (1024 if bs == 1024 else 0)
            f.seek(off + 0x38)
            if f.read(2) != b"\x53\xef":
                raise SystemExit(f"no backup superblock in group {g}")
            for field in (0x2C, 0x30, 0x40):
                f.seek(off + field)
                f.write(b"\0\0\0\0")


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    out = Path(sys.argv[1])
    src = (SDK / "vendor.img").read_bytes()
    if sha(src) != VENDOR_IMG_SHA:
        raise SystemExit("SDK vendor.img hash mismatch")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(src[PART_OFF:PART_OFF + PART_LEN])
    img = str(out)
    subprocess.run(["e2fsck", "-fy", img], check=True, capture_output=True)
    subprocess.run(["resize2fs", img, SIZE], check=True, capture_output=True)
    # The stock image is deduplicated (ro-compat shared_blocks): deleting or
    # rewriting a file could free blocks another file still uses.  Give every
    # file its own blocks first (clears the feature).
    r = subprocess.run(["e2fsck", "-fy", "-E", "unshare_blocks", img], capture_output=True)
    if r.returncode not in (0, 1):
        raise SystemExit(f"e2fsck unshare_blocks failed: {r.returncode}")
    if "shared_blocks" in subprocess.run(["tune2fs", "-l", img], capture_output=True, text=True).stdout:
        raise SystemExit("shared_blocks still set")
    # debugfs cannot unlink from hashed (dir_index) directories: make them linear.
    subprocess.run(["tune2fs", "-O", "^dir_index", img], check=True, capture_output=True)
    r = subprocess.run(["e2fsck", "-fyD", img], capture_output=True)
    if r.returncode not in (0, 1):
        raise SystemExit(f"e2fsck -D failed: {r.returncode}")
    lookup = file_contexts(img)

    cmds = []
    for p in RM:
        if not exists(img, p):
            raise SystemExit(f"expected vendor file missing: {p}")
        cmds += rm_cmds(p)

    # Main VINTF manifest: drop the goldfish radio and the HIDL audio effects
    # (no services provide them on this device).
    man = cat(img, "etc/vintf/manifest.xml").decode()
    man = re.sub(r'\s*<hal format="[^"]+">\s*<name>android\.hardware\.(radio[.\w]*|audio\.effect)</name>.*?</hal>',
                 "", man, flags=re.S)
    if "<name>android.hardware.radio" in man or "<name>android.hardware.audio.effect" in man:
        raise SystemExit("manifest.xml edit failed")

    # Vendor build.prop: off the emulator, onto Mesa (the A12 GPU; R10), the
    # SwiftShader Vulkan and the A3 mapper.  persist.graphics.egl=angle goes
    # back to ANGLE/SwiftShader without rebuilding.
    prop = cat(img, "build.prop").decode().splitlines()
    drop = ("ro.kernel.qemu=", "ro.hardware.power=", "ro.hardware.gralloc=", "vendor.rild.libpath=")
    prop = [l for l in prop if not l.startswith(drop)]
    prop += [
        "# R1 (A3 vendor on the iPhone XS)",
        "ro.hardware.egl=mesa",
        "ro.hardware.vulkan=pastel",
        # R10.1 measurement: GPU composition (SurfaceFlinger on Mesa) beat the
        # CPU composer (launcher p90 42 vs 65 ms); 0 brings the CPU composer back.
        "vendor.a3.hwc.client_only=1",
        "ro.opengles.version=196610",
        "ro.sf.lcd_density=458",
        "ro.zygote.disable_gl_preload=true",
        "ro.vendor.build.security_patch=2024-09-05",
        # Software rendering (SwiftShader) on the phone and TCG in the VM:
        # scale the stock watchdog/ANR timeouts (AOSP knob).
        "ro.hw_timeout_multiplier=8",
    ]

    # Vendor ueventd.rc: the camera ISP's nodes for the camera provider (user
    # system, group camera); the kernel makes them root 0600.
    uev = cat(img, "etc/ueventd.rc").decode().rstrip("\n") + "\n" + \
        "# R11 (A3): t8010_isp, the camera provider\n" \
        "/dev/video* 0660 system camera\n" \
        "/dev/media* 0660 system camera\n"

    files = add_files()
    files["etc/ueventd.rc"] = (uev.encode(), 0o644, 0, label_of(img, "etc/ueventd.rc"))
    files["etc/vintf/manifest.xml"] = (man.encode(), 0o644, 0, label_of(img, "etc/vintf/manifest.xml"))
    files["build.prop"] = ("\n".join(prop).encode() + b"\n", 0o644, 0, label_of(img, "build.prop"))

    tmp = tempfile.mkdtemp(prefix="r1vendor.")
    dirs = set()
    report = []
    for i, (dest, (data, mode, gid, label)) in enumerate(sorted(files.items())):
        d = os.path.dirname(dest)
        parts = d.split("/") if d else []
        for j in range(1, len(parts) + 1):
            a = "/".join(parts[:j])
            if a in dirs or exists(img, a):
                continue
            # "cd /" first: debugfs makes a root-level "/x" in the cwd
            cmds += ["cd /", f"mkdir /{a}", f"sif /{a} mode 040755", f"sif /{a} gid 2000"]
            lab = lookup("/vendor/" + a) or "u:object_r:vendor_file:s0"
            lf = os.path.join(tmp, f"d{i}-{j}.lab")
            Path(lf).write_bytes(lab.encode() + b"\0")
            cmds.append(f"ea_set -f {lf} /{a} security.selinux")
            dirs.add(a)
        if exists(img, dest):
            if label is None:
                label = label_of(img, dest)
            cmds += rm_cmds(dest)
        if label is None:
            label = lookup("/vendor/" + dest)
        if label is None:
            raise SystemExit(f"no label for /vendor/{dest}")
        hp = os.path.join(tmp, f"f{i}")
        Path(hp).write_bytes(data)
        lf = hp + ".lab"
        Path(lf).write_bytes(label.encode() + b"\0")
        cmds += [
            f"cd /{d}" if d else "cd /",
            f"write {hp} {os.path.basename(dest)}",
            f"sif /{dest} mode 0100{mode:03o}",
            "sif /%s uid 0" % dest,
            f"sif /{dest} gid {gid}",
            f"ea_set -f {lf} /{dest} security.selinux",
        ]
        for f in ("atime", "mtime", "ctime", "crtime"):
            cmds.append(f"sif /{dest} {f} @{EPOCH}")
        report.append(f"{sha(data)}  {mode:04o} 0:{gid}  {label}  /vendor/{dest}")
    for d in sorted(dirs):
        for f in ("atime", "mtime", "ctime", "crtime"):
            cmds.append(f"sif /{d} {f} @{EPOCH}")
    cmds += ["ssv mtime 0", "ssv wtime 0", "ssv lastcheck 0"]
    dbg(img, cmds, write=True)
    subprocess.run(["e2fsck", "-fn", img], check=True, capture_output=True)
    # A fresh e2fsck run sets lastcheck; pin it again for reproducibility.
    dbg(img, ["ssv mtime 0", "ssv wtime 0", "ssv lastcheck 0"], write=True)
    zero_backup_sb_times(out)
    (out.parent / (out.name + ".files")).write_text("\n".join(report) + "\n")
    print(f"{sha(out.read_bytes())}  {out}")


if __name__ == "__main__":
    main()
