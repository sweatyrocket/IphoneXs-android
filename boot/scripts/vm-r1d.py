#!/usr/bin/env python3
"""R1 VM rehearsal as a service: boots the R1 disk (stock Android 15, real
init, A3 vendor) on qemu virt (TCG, 16K GKI emulator kernel; disk attached
snapshot=on, nothing written to it), logs the serial console, and serves
shell commands on a unix socket for scripts/vm-r1-cmd.py.  Never contacts
the phone.

usage: vm-r1d.py   (stop with SIGTERM; qemu dies with it)
"""
import os
import re
import select
import signal
import socket
import subprocess
import sys
import time
import tty
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
QEMU = os.environ.get("A3_QEMU", os.path.expanduser("~/iphonexs/.tools/qemu-a64"))
KERNEL = Path.home() / "Android/Sdk/system-images/android-35/google_apis_ps16k/arm64-v8a/kernel-ranchu"
DISK = HERE / "build/r1/disk-vm.img"
INITRD = HERE / "build/r1/initrd-vm.img"
SOCK = "/tmp/r1vm.sock"
CMDLINE = ("console=ttyAMA0 loglevel=1 printk.devkmsg=on "
           "androidboot.console=ttyAMA0 androidboot.hardware=d321 "
           "androidboot.boot_devices=4010000000.pcie androidboot.selinux=permissive")


def main():
    avail = int(re.search(r"MemAvailable:\s+(\d+)", Path("/proc/meminfo").read_text()).group(1))
    if avail < (6144 + 2048) * 1024:
        raise SystemExit(f"refusing: MemAvailable {avail} kB < 8 GiB (guest 6 GiB + TCG)")
    stamp = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    logdir = HERE / "logs/vm"
    logdir.mkdir(parents=True, exist_ok=True)
    serial = open(logdir / f"r1-vm-{stamp}-serial.log", "wb")
    qlog = logdir / f"r1-vm-{stamp}-qemu.log"
    q = subprocess.Popen([
        QEMU, "-accel", "tcg,thread=multi,tb-size=512", "-M", "virt", "-cpu", "max",
        "-smp", "6", "-m", "6144",
        "-drive", f"if=none,id=d,format=raw,file={DISK},snapshot=on",
        "-device", "virtio-blk-pci,drive=d",
        "-nic", "none", "-display", "none", "-monitor", "none", "-no-reboot",
        "-serial", "pty", "-kernel", str(KERNEL), "-initrd", str(INITRD),
        "-append", CMDLINE], stdout=open(qlog, "wb"), stderr=subprocess.STDOUT)
    signal.signal(signal.SIGTERM, lambda *_: (q.kill(), sys.exit(0)))
    print(f"serial log: {serial.name}", flush=True)
    pty = None
    for _ in range(100):
        m = re.search(rb"redirected to (/dev/pts/\d+)", qlog.read_bytes())
        if m:
            pty = m.group(1).decode()
            break
        time.sleep(0.1)
    if not pty:
        q.kill()
        raise SystemExit("no qemu pty")
    fd = os.open(pty, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(fd)
    if os.path.exists(SOCK):
        os.unlink(SOCK)
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(SOCK)
    srv.listen(1)
    buf = bytearray()
    t0 = time.time()
    print("VM STARTED", flush=True)
    try:
        while q.poll() is None:
            r, _, _ = select.select([fd, srv], [], [], 1)
            if fd in r:
                d = os.read(fd, 65536)
                serial.write(d)
                serial.flush()
                buf.extend(d)
                del buf[:-4 * 1024 * 1024]
            if srv in r:
                c, _ = srv.accept()
                req = c.recv(65536).decode()
                timeout, cmd = req.split("\n", 1)
                tag = f"Q{int(time.time() * 1000) % 10**9}"
                start = len(buf)
                os.write(fd, f"echo {tag}S; {cmd}; echo; echo {tag}E\n".encode())
                end = time.time() + float(timeout)
                out = None
                while time.time() < end and q.poll() is None:
                    rr, _, _ = select.select([fd], [], [], 0.5)
                    if rr:
                        d = os.read(fd, 65536)
                        serial.write(d)
                        serial.flush()
                        buf.extend(d)
                    seg = bytes(buf[start:]).replace(b"\r", b"")
                    m = re.search(rb"(?m)^" + tag.encode() + rb"S\n(.*?)^" + tag.encode() + rb"E$", seg, re.S)
                    if m:
                        out = m.group(1)
                        break
                c.sendall(out if out is not None else f"(timeout; {time.time() - t0:.0f}s since start)\n".encode())
                c.close()
        print(f"qemu exited rc={q.returncode}", flush=True)
    finally:
        q.kill()
        os.unlink(SOCK)


if __name__ == "__main__":
    main()
