#!/usr/bin/env python3
"""R1 disk: a GPT disk with Android's partitions by name, as first-stage init
finds them (androidboot.boot_devices + /dev/block/by-name):

  system, system_ext, product   stock, carved from the SDK super image
  vendor                        build/r1/vendor.img (build-r1-vendor.py)
  metadata, userdata            zeroed; Android formats them (fstab formattable)

The VM rehearsal boots this file as its virtio disk; the phone gets the same
layout on NVMe namespace 1.  Sparse output.

usage: build-r1-disk.py OUT --userdata-mib N
"""
import hashlib
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
SDK = Path.home() / "Android/Sdk/system-images/android-35/google_apis_ps16k/arm64-v8a"
SYSTEM_IMG_SHA = "f540461938c431f81bc00d07d3e8f7154811133193282615984424cca1ed77a5"
MIB = 1 << 20
# name, size MiB, source: ("super", offset, length) | ("file", path) | None
LAYOUT = [
    ("system", 1024, ("super", 3145728, 891793408)),
    ("system_ext", 256, ("super", 902823936, 217522176)),
    ("product", 2304, ("super", 1120927744, 2284462080)),
    ("vendor", 512, ("file", HERE / "build/r1/vendor.img")),
    ("metadata", 16, None),
]

def main():
    a = sys.argv[1:]
    if len(a) != 3 or a[1] != "--userdata-mib":
        raise SystemExit(__doc__)
    out, userdata = Path(a[0]), int(a[2])
    sup = SDK / "system.img"
    h = hashlib.sha256()
    with open(sup, "rb") as f:
        for chunk in iter(lambda: f.read(16 * MIB), b""):
            h.update(chunk)
    if h.hexdigest() != SYSTEM_IMG_SHA:
        raise SystemExit("SDK system.img hash mismatch")

    total = 1 + sum(s for _, s, _ in LAYOUT) + userdata + 1
    out.parent.mkdir(parents=True, exist_ok=True)
    out.unlink(missing_ok=True)
    with open(out, "wb") as f:
        f.truncate(total * MIB)
    args = ["sgdisk", "-Z", "-U", "5A3D3210-0000-4000-8000-000000000321"]
    for i, (name, size, _) in enumerate(LAYOUT, 1):
        args += [f"-n{i}:0:+{size}M", f"-c{i}:{name}", f"-t{i}:8300",
                 f"-u{i}:5A3D3210-0000-4000-8000-0000000003{i:02x}"]
    n = len(LAYOUT) + 1
    args += [f"-n{n}:0:+{userdata}M", f"-c{n}:userdata", f"-t{n}:8300",
             f"-u{n}:5A3D3210-0000-4000-8000-0000000003{n:02x}", str(out)]
    subprocess.run(args, check=True, capture_output=True)

    info = subprocess.run(["sgdisk", "-p", str(out)], check=True, capture_output=True, text=True).stdout
    starts = {}
    for line in info.splitlines():
        p = line.split()
        if len(p) >= 7 and p[0].isdigit():
            starts[p[-1]] = int(p[1]) * 512
    with open(out, "r+b") as f, open(sup, "rb") as s:
        for name, size, src in LAYOUT:
            if src is None:
                continue
            ph = hashlib.sha256()
            f.seek(starts[name])
            if src[0] == "super":
                s.seek(src[1])
                left = src[2]
                while left:
                    b = s.read(min(left, 16 * MIB))
                    ph.update(b)
                    f.write(b)
                    left -= len(b)
            else:
                b = Path(src[1]).read_bytes()
                if len(b) > size * MIB:
                    raise SystemExit(f"{name} image larger than its partition")
                ph.update(b)
                f.write(b)
            print(f"{ph.hexdigest()}  {name}  at {starts[name]}")
    print(info)


if __name__ == "__main__":
    main()
