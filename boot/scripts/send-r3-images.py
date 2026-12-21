#!/usr/bin/env python3
"""Send the R3 partition images to the provisioning /init (r3/provision.c)
over its USB ACM tty: "A3PVIMG1" name[16] len(u64 BE) sha256 data, then
"A3PVDONE".  system/system_ext/product are carved from the pinned SDK super
image (the same bytes the R1 VM disk holds); vendor is build/r1/vendor.img;
metadata is the empty ext4 from build-r3-metadata.sh.

usage: send-r3-images.py TTY
R3_ONLY=name[,name...] sends only those images (re-provisioning an A3 disk).
"""
import hashlib
import os
import sys
import termios
import time
import tty
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
SUPER = Path.home() / "Android/Sdk/system-images/android-35/google_apis_ps16k/arm64-v8a/system.img"
IMAGES = [  # name, source, offset, length, sha256 (build-r1-disk.py)
    ("system", SUPER, 3145728, 891793408, "719276bac0a3d1bf0852578ae8f9734402766e8040ab02409f654ac082892c60"),
    ("system_ext", SUPER, 902823936, 217522176, "6ef4ba430d5a62b679c80389c5f0e61980595d2dd50699c6cd229e0f6a59bc3c"),
    ("product", SUPER, 1120927744, 2284462080, "bcb4493e461ea5debce79fb0ac0c38d38ce7775359bf6a6a558aca6196ac254d"),
    ("vendor", HERE / "build/r1/vendor.img", 0, None, None),
    ("metadata", HERE / "build/r1/metadata.img", 0, None, None),
]
CHUNK = 4 << 20


def chunks(path, off, length):
    with open(path, "rb") as f:
        f.seek(off)
        left = length
        while left:
            b = f.read(min(CHUNK, left))
            if not b:
                raise SystemExit(f"short read {path}")
            left -= len(b)
            yield b


def write_all(fd, data):
    view = memoryview(data)
    while view:
        n = os.write(fd, view)
        view = view[n:]


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    only = set(filter(None, os.environ.get("R3_ONLY", "").split(",")))
    plan = []
    for name, path, off, length, pin in IMAGES:
        if only and name not in only:
            continue
        if length is None:
            length = path.stat().st_size
        h = hashlib.sha256()
        for b in chunks(path, off, length):
            h.update(b)
        if pin and h.hexdigest() != pin:
            raise SystemExit(f"{name}: sha256 {h.hexdigest()} != pinned {pin}")
        plan.append((name, path, off, length, h.digest()))
        print(f"PLAN {name} bytes={length} sha256={h.hexdigest()}", flush=True)
    fd = os.open(sys.argv[1], os.O_WRONLY | os.O_NOCTTY)
    try:
        tty.setraw(fd, termios.TCSANOW)
        for name, path, off, length, digest in plan:
            t0 = time.time()
            write_all(fd, b"A3PVIMG1" + name.encode().ljust(16, b"\0") + length.to_bytes(8, "big") + digest)
            for b in chunks(path, off, length):
                write_all(fd, b)
            dt = time.time() - t0
            print(f"SENT {name} bytes={length} secs={dt:.0f} MBps={length / dt / 1e6:.1f}", flush=True)
        write_all(fd, b"A3PVDONE")
    finally:
        os.close(fd)
    print("SENT ALL", flush=True)


if __name__ == "__main__":
    main()
