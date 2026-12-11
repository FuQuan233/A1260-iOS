#!/usr/bin/env python3
"""Host CLI for A1260 iOS 6.1.3 USB CDC-ACM debug console & /dev/ttyUSB0 shell.

Usage:
  usb_console.py [--dev /dev/ttyACM0]                  Interactive console (Ctrl-Q quits, Ctrl-] returns from sh to kdb>)
  usb_console.py [--dev /dev/ttyACM0] cmd "<kdb cmd>"  Run one kdb> command and print reply
  usb_console.py [--dev /dev/ttyACM0] put <local> <remote> [octal_mode]
                                                       Upload a file over High-Speed USB to iOS rootfs
  usb_console.py [--dev /dev/ttyACM0] sh "<sh cmd>"    Attach to /dev/ttyUSB0, run shell command, detach cleanly
"""

import argparse
import os
import select
import sys
import termios
import time
import tty


def open_raw(path: str) -> int:
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[4] = termios.B115200
    attrs[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


def drain(fd: int, timeout: float = 0.25) -> bytes:
    out = bytearray()
    deadline = time.time() + timeout
    while time.time() < deadline:
        r, _, _ = select.select([fd], [], [], max(0.01, deadline - time.time()))
        if not r:
            continue
        try:
            chunk = os.read(fd, 4096)
            if chunk:
                out.extend(chunk)
                deadline = min(deadline, time.time() + 0.08)
        except BlockingIOError:
            pass
    return bytes(out)


def read_until(fd: int, needles: list[bytes], timeout: float = 5.0) -> bytes:
    out = bytearray()
    deadline = time.time() + timeout
    while time.time() < deadline:
        r, _, _ = select.select([fd], [], [], min(0.1, max(0.01, deadline - time.time())))
        if not r:
            continue
        try:
            chunk = os.read(fd, 4096)
            if chunk:
                out.extend(chunk)
                if any(n in out for n in needles):
                    return bytes(out)
        except BlockingIOError:
            pass
    return bytes(out)


def write_all(fd: int, data: bytes) -> None:
    view = memoryview(data)
    off = 0
    while off < len(data):
        _, w, _ = select.select([], [fd], [], 2.0)
        if not w:
            raise TimeoutError("USB write timed out")
        n = os.write(fd, view[off:off + 4096])
        off += n


def ensure_kdb(fd: int) -> None:
    drain(fd, 0.2)
    write_all(fd, b"\x1d")  # Ctrl-] in case already in tty mode
    time.sleep(0.05)
    drain(fd, 0.15)
    write_all(fd, b"log off\n")
    read_until(fd, [b"> "], timeout=1.5)


def do_cmd(fd: int, cmd: str, wait: float = 1.0) -> int:
    ensure_kdb(fd)
    write_all(fd, (cmd + "\n").encode("utf-8"))
    resp = read_until(fd, [b"\n> "], timeout=wait)
    sys.stdout.write(resp.decode("utf-8", errors="replace"))
    sys.stdout.flush()
    return 0


def do_put(fd: int, local_path: str, remote_path: str, mode: str) -> int:
    with open(local_path, "rb") as f:
        payload = f.read()
    ensure_kdb(fd)
    hdr = f"put {remote_path} {len(payload)} {mode}\n".encode("ascii")
    write_all(fd, hdr)
    resp = read_until(fd, [b"READY ", b"PUT_ERR"], timeout=3.0)
    if b"READY " not in resp:
        sys.stderr.write(f"Upload rejected: {resp.decode('utf-8', errors='replace')}\n")
        return 1
    t0 = time.time()
    write_all(fd, payload)
    done = read_until(fd, [b"PUT_OK", b"PUT_ERR", b"PUT_TIMEOUT"], timeout=15.0)
    dt = time.time() - t0
    text = done.decode("utf-8", errors="replace").strip()
    print(f"{text} ({len(payload)} bytes in {dt:.3f}s)")
    return 0 if b"PUT_OK" in done else 1


def do_sh_cmd(fd: int, cmd: str, wait: float = 5.0) -> int:
    ensure_kdb(fd)
    write_all(fd, b"sh\n")
    read_until(fd, [b"# "], timeout=1.5)
    marker = "__A1260_DONE__"
    write_all(fd, f"{cmd}; echo {marker}\n".encode("utf-8"))
    resp = read_until(fd, [b"\n" + marker.encode("ascii"), b"\r\n" + marker.encode("ascii")], timeout=wait)
    write_all(fd, b"\x1d")
    drain(fd, 0.1)
    text = resp.decode("utf-8", errors="replace")
    # Strip echoed command line and trailing marker
    nl = text.find("\n")
    if nl >= 0:
        text = text[nl + 1:]
    idx = text.find(marker)
    if idx >= 0:
        text = text[:idx]
    sys.stdout.write(text)
    sys.stdout.flush()
    return 0


def do_interactive(fd: int) -> int:
    print("Connected to A1260 USB console. Ctrl-] returns from sh to kdb>, Ctrl-Q quits.", file=sys.stderr)
    stdin_fd = sys.stdin.fileno()
    old = termios.tcgetattr(stdin_fd)
    try:
        tty.setraw(stdin_fd)
        while True:
            r, _, _ = select.select([stdin_fd, fd], [], [], 0.2)
            if fd in r:
                try:
                    data = os.read(fd, 4096)
                    if data:
                        os.write(sys.stdout.fileno(), data)
                except BlockingIOError:
                    pass
            if stdin_fd in r:
                ch = os.read(stdin_fd, 64)
                if not ch or b"\x11" in ch:  # Ctrl-Q
                    break
                write_all(fd, ch)
    finally:
        termios.tcsetattr(stdin_fd, termios.TCSADRAIN, old)
        print("\n[disconnected]", file=sys.stderr)
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dev", default="/dev/ttyACM0")
    ap.add_argument("action", nargs="?", choices=["cmd", "put", "sh"])
    ap.add_argument("args", nargs="*")
    ns = ap.parse_args()

    fd = open_raw(ns.dev)
    try:
        if ns.action is None:
            return do_interactive(fd)
        if ns.action == "cmd":
            return do_cmd(fd, " ".join(ns.args))
        if ns.action == "put":
            if len(ns.args) < 2:
                ap.error("put requires <local> <remote> [octal_mode]")
            mode = ns.args[2] if len(ns.args) >= 3 else "755"
            return do_put(fd, ns.args[0], ns.args[1], mode)
        if ns.action == "sh":
            return do_sh_cmd(fd, " ".join(ns.args))
    finally:
        os.close(fd)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
