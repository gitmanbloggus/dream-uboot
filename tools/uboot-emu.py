#!/usr/bin/env python3
"""Boot HBOOT -> U-Boot in dreamyemu-qemu and run U-Boot commands on UART3.

usage: uboot-emu.py [--sd card.img] [--nand nand.img] [--keep] 'cmd' ...
Prints the console.  --keep writes the SD card (default snapshot=on).
"""
import os
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
WS = os.path.dirname(HERE)
EMU = os.path.join(WS, "dreamyemu-qemu")
QEMU = os.environ.get("QEMU") or os.path.join(EMU, "src/qemu/build/qemu-system-arm")


def main(argv):
    menu = None
    hmp = None
    sd, nand, keep, extra = None, os.path.join(WS, "out/dream_nand_uboot.img"), False, []
    cmds = []
    i = 1
    while i < len(argv):
        a = argv[i]
        if a == "--sd":
            sd = argv[i + 1]; i += 2
        elif a == "--nand":
            nand = argv[i + 1]; i += 2
        elif a == "--keep":
            keep = True; i += 1
        elif a == "--hmp":
            hmp = argv[i + 1].split(","); i += 2
        elif a == "--menu":
            menu = argv[i + 1].split(",") if argv[i + 1] else []; i += 2
        elif a == "--timeout":
            extra.append(float(argv[i + 1])); i += 2
        else:
            cmds.append(a); i += 1
    tmo = extra[0] if extra else 60
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    port = srv.getsockname()[1]
    srv.close()
    args = [QEMU]
    if sd:
        args += ["-drive", f"if=sd,format=raw,file={sd}" + ("" if keep else ",snapshot=on")]
    args += ["-M", "dream", "-bios", os.path.join(EMU, "images/spl.bin"),
            "-L", os.path.join(EMU, "src/qemu/pc-bios"),
            "-drive", f"if=mtd,format=raw,file={nand},snapshot=on",
            "-display", "none", "-serial", f"file:{WS}/out/uart1.log",
            "-serial", "null", "-serial", f"tcp:127.0.0.1:{port},server=on,wait=on",
            "-monitor", f"unix:{WS}/out/mon.sock,server=on,wait=off"]
    args += os.environ.get("QEMU_EXTRA", "").split()
    q = subprocess.Popen(args)
    for _ in range(100):
        try:
            s = socket.create_connection(("127.0.0.1", port))
            break
        except OSError:
            time.sleep(0.1)
    s.settimeout(0.2)
    buf = b""

    def until(pat, t):
        nonlocal buf
        end = time.time() + t
        while time.time() < end:
            if pat in buf:
                i = buf.index(pat) + len(pat)
                out, buf = buf[:i], buf[i:]
                return out
            try:
                d = s.recv(4096)
                if not d:
                    break
                buf += d
            except socket.timeout:
                pass
        out, buf = buf, b""
        return out + b"\n[timeout waiting for %r]\n" % pat

    try:
        if hmp is not None:
            sys.stdout.write(until(b"bootsel:", tmo).decode(errors="replace"))
            m = socket.socket(socket.AF_UNIX)
            m.connect(f"{WS}/out/mon.sock")
            for c in hmp:
                if c.startswith("sleep"):
                    time.sleep(float(c[5:]))
                    continue
                m.sendall(c.encode() + b"\n")
                time.sleep(0.3)
            sys.stdout.write(until(b"\xff\xff\xff\xff", tmo).decode(errors="replace"))
            return
        if menu is not None:
            # let autoboot run bootsel; then send raw keys (\e[B = down)
            sys.stdout.write(until(b"bootsel:", tmo).decode(errors="replace"))
            time.sleep(1.5)
            for k in menu:
                s.sendall(k.replace("ESC", "\x1b").replace("CR", "\r").encode())
                time.sleep(0.4)
            sys.stdout.write(until(b"\xff\xff\xff\xff", tmo).decode(errors="replace"))
            return
        sys.stdout.write(until(b"In:", tmo).decode(errors="replace"))
        out = b""
        for _ in range(100):
            s.sendall(b" ")
            out += until(b"dream# ", 0.1)
            if b"dream# " in out:
                break
        sys.stdout.write(out.decode(errors="replace"))
        for c in cmds:
            for ch in (c + "\n").encode():
                s.sendall(bytes([ch]))
                time.sleep(0.002)
            if c.startswith(("bootxnu", "boot", "bootm", "bootz", "bootflow boot", "run ")):
                sys.stdout.write(until(b"\xff\xff\xff\xff", tmo).decode(errors="replace"))
            else:
                sys.stdout.write(until(b"dream# ", tmo).decode(errors="replace"))
        sys.stdout.write("\n")
    finally:
        shot = os.environ.get("SHOT")
        if shot:
            # SHOT=file.ppm[:seconds]: wait, then dump the screen
            f, _, w = shot.partition(":")
            time.sleep(float(w or 0))
            m = socket.socket(socket.AF_UNIX)
            m.connect(f"{WS}/out/mon.sock")
            m.sendall(f"screendump {f}\n".encode())
            time.sleep(1)
        q.kill()
        q.wait()


if __name__ == "__main__":
    main(sys.argv)
