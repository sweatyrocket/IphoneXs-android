#!/usr/bin/env python3
"""Serve an Android console shell on a serial tty (the phone's USB serial
gadget in the R4 debug boot) like vm-r1d.py serves the VM's: logs everything
the tty prints, and runs one command per connection on a unix socket for
scripts/vm-r1-cmd.py (R1_SOCK=<socket>).

usage: serial-shelld.py TTY SOCKET LOG
"""
import os
import re
import select
import socket
import sys
import termios
import time
import tty


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    path, sock, logpath = sys.argv[1:]
    # O_NONBLOCK: a modem-control tty open waits for carrier otherwise.
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    tty.setraw(fd)
    attrs = termios.tcgetattr(fd)
    attrs[2] |= termios.CLOCAL
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    os.set_blocking(fd, True)
    log = open(logpath, "ab")
    if os.path.exists(sock):
        os.unlink(sock)
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(sock)
    srv.listen(1)
    buf = bytearray()
    print(f"SERIAL SHELL READY {path} -> {sock}", flush=True)

    def take(d):
        log.write(d)
        log.flush()
        buf.extend(d)
        del buf[:-4 * 1024 * 1024]

    try:
        while True:
            r, _, _ = select.select([fd, srv], [], [], 1)
            if fd in r:
                try:
                    d = os.read(fd, 65536)
                except OSError:
                    print("tty gone", flush=True)
                    return
                if not d:
                    print("tty closed", flush=True)
                    return
                take(d)
            if srv in r:
                c, _ = srv.accept()
                timeout, cmd = c.recv(65536).decode().split("\n", 1)
                tag = f"Q{int(time.time() * 1000) % 10**9}"
                start = len(buf)
                os.write(fd, f"echo {tag}S; {cmd}; echo; echo {tag}E\n".encode())
                end = time.time() + float(timeout)
                out = None
                while time.time() < end:
                    rr, _, _ = select.select([fd], [], [], 0.5)
                    if rr:
                        take(os.read(fd, 65536))
                    seg = bytes(buf[start:]).replace(b"\r", b"")
                    m = re.search(rb"(?m)^" + tag.encode() + rb"S\n(.*?)^" + tag.encode() + rb"E$", seg, re.S)
                    if m:
                        out = m.group(1)
                        break
                c.sendall(out if out is not None else b"(timeout)\n")
                c.close()
    finally:
        os.unlink(sock)


if __name__ == "__main__":
    main()
