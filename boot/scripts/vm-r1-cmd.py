#!/usr/bin/env python3
"""Run one shell command in the R1 VM (scripts/vm-r1d.py), or on the phone's
serial console (scripts/serial-shelld.py, R1_SOCK=<socket>), and print its output.

usage: vm-r1-cmd.py [-t SECONDS] COMMAND...
       vm-r1-cmd.py --screenshot OUT.png
"""
import base64
import os
import re
import socket
import sys


def run(cmd, timeout=60.0):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(os.environ.get("R1_SOCK", "/tmp/r1vm.sock"))
    s.sendall(f"{timeout}\n{cmd}".encode())
    out = bytearray()
    while True:
        d = s.recv(1 << 20)
        if not d:
            break
        out += d
    return out.decode(errors="replace")


def main():
    a = sys.argv[1:]
    if a[:1] == ["--screenshot"]:
        out = run("screencap -p /data/local/tmp/s.png && base64 -w0 /data/local/tmp/s.png; echo", 600)
        m = re.search(r"(iVBORw0KGgo[A-Za-z0-9+/=\s]+)", out)
        if not m:
            raise SystemExit("no PNG: " + out[:500])
        open(a[1], "wb").write(base64.b64decode(re.sub(r"\s", "", m.group(1))))
        print(a[1])
        return
    t = 60.0
    if a[:1] == ["-t"]:
        t, a = float(a[1]), a[2:]
    sys.stdout.write(run(" ".join(a), t))


if __name__ == "__main__":
    main()
