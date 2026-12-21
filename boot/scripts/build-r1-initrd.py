#!/usr/bin/env python3
"""R1 initrd: Android 15's generic first-stage ramdisk (SDK google_apis_ps16k
r5 ramdisk.img, unchanged) followed by the A3 vendor ramdisk: fstab.d321 for
first-stage mount; on the phone the firmware drivers load at boot, before
/vendor is mounted: the BCM4377 Wi-Fi's in /lib/firmware/brcm (r6/firmware,
from iOS 22H390), the AOP's and the CS42L75 CLP's in /lib/firmware/apple
(r7/firmware, Orchard's d321 recipe from iOS 17.7); for the VM rehearsal only, the GKI
virtio/vkms modules with modules.load/modules.dep.  The kernel unpacks the
two gzip members in order.  Deterministic (fixed mtimes, uid 0).

usage: build-r1-initrd.py [--vm] OUT
"""
import gzip
import hashlib
import io
import struct
import sys
from pathlib import Path

import lz4.block

HERE = Path(__file__).resolve().parent.parent
SDK = Path.home() / "Android/Sdk/system-images/android-35/google_apis_ps16k/arm64-v8a"
RAMDISK_SHA = "5c5bd7b9577fe26df5f8b531dd8e0c7cbd432b7943e85a2cb84663fdb53a2e24"
VM_MODULES = ["virtio_pci_modern_dev.ko", "virtio_pci.ko", "virtio_blk.ko", "vkms.ko"]
VM_DEPS = {"virtio_pci.ko": ["virtio_pci_modern_dev.ko"]}


def sha(b):
    return hashlib.sha256(b).hexdigest()


def legacy_lz4(data):
    """Linux legacy LZ4 format (magic 0x184C2102, 8 MiB blocks)."""
    if data[:4] != b"\x02\x21\x4c\x18":
        raise SystemExit("ramdisk.img is not legacy LZ4")
    out, i = bytearray(), 4
    while i + 4 <= len(data):
        (n,) = struct.unpack_from("<I", data, i)
        if n == 0x184C2102:
            i += 4
            continue
        if n == 0 or i + 4 + n > len(data):
            break
        out += lz4.block.decompress(data[i + 4:i + 4 + n], uncompressed_size=8 << 20)
        i += 4 + n
    return bytes(out)


def newc(entries):
    """entries: (path, mode, data) with dirs before their contents."""
    out = io.BytesIO()

    def rec(name, mode, data, ino):
        nb = name.encode() + b"\0"
        hdr = "070701" + "".join(f"{v:08x}" for v in (
            ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nb), 0))
        out.write(hdr.encode() + nb)
        out.write(b"\0" * (-(110 + len(nb)) % 4))
        out.write(data)
        out.write(b"\0" * (-len(data) % 4))

    for ino, (name, mode, data) in enumerate(entries, 1):
        rec(name, mode, data, ino)
    rec("TRAILER!!!", 0, b"", 0)
    return out.getvalue()


def gz(data):
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", compresslevel=9, mtime=0) as f:
        f.write(data)
    return buf.getvalue()


def main():
    args = sys.argv[1:]
    vm = "--vm" in args
    args = [a for a in args if a != "--vm"]
    if len(args) != 1:
        raise SystemExit(__doc__)
    rd = (SDK / "ramdisk.img").read_bytes()
    if sha(rd) != RAMDISK_SHA:
        raise SystemExit("SDK ramdisk.img hash mismatch")
    generic = legacy_lz4(rd)

    fstab = (HERE / "r1/vendor/etc/fstab.d321").read_bytes()
    entries = [
        ("first_stage_ramdisk", 0o040755, b""),
        ("first_stage_ramdisk/fstab.d321", 0o100644, fstab),
        ("fstab.d321", 0o100644, fstab),
    ]
    if not vm:
        entries += [("lib", 0o040755, b""), ("lib/firmware", 0o040755, b"")]
        for fw, sub in ((HERE / "r6/firmware", "brcm"), (HERE / "r7/firmware", "apple")):
            sums = dict(reversed(l.split("  ")) for l in (fw / "SHA256SUMS").read_text().splitlines())
            entries.append((f"lib/firmware/{sub}", 0o040755, b""))
            for name in sorted(sums):
                data = (fw / sub / name).read_bytes()
                if sha(data) != sums[name]:
                    raise SystemExit(f"{name} hash mismatch")
                entries.append((f"lib/firmware/{sub}/{name}", 0o100644, data))
    if vm:
        mods = HERE / "a3display/vm-modules"
        sums = dict(reversed(l.split("  ")) for l in (mods / "SHA256SUMS").read_text().splitlines())
        entries += [("lib", 0o040755, b""), ("lib/modules", 0o040755, b"")]
        for m in VM_MODULES:
            data = (mods / m).read_bytes()
            if sha(data) != sums[m]:
                raise SystemExit(f"{m} hash mismatch")
            entries.append((f"lib/modules/{m}", 0o100644, data))
        dep = "".join(f"{m}:{''.join(' ' + d for d in VM_DEPS.get(m, []))}\n" for m in VM_MODULES)
        entries += [
            ("lib/modules/modules.load", 0o100644, "".join(m + "\n" for m in VM_MODULES).encode()),
            ("lib/modules/modules.dep", 0o100644, dep.encode()),
        ]
    out = Path(args[0])
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(gz(generic) + gz(newc(entries)))
    print(f"{sha(out.read_bytes())}  {out}")


if __name__ == "__main__":
    main()
