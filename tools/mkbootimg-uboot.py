#!/usr/bin/env python3
"""Wrap u-boot.bin as the kernel of an Android (v0) boot image for HBOOT.

HBOOT loads the kernel to 0x10008000 and jumps there with r2 = 0x10000100
(ATAGs), which is U-Boot's CONFIG_TEXT_BASE.

usage: mkbootimg-uboot.py u-boot.bin out.img [cmdline]
"""
import hashlib
import struct
import sys

PAGE = 2048
BASE = 0x10000000


def pad(b):
    return b + b"\0" * (-len(b) % PAGE)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    kernel = open(argv[1], "rb").read()
    cmdline = (argv[3] if len(argv) > 3 else "").encode()
    ramdisk = b""
    second = b""

    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, second):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))

    hdr = struct.pack("<8s10I16s512s32s", b"ANDROID!",
                      len(kernel), BASE + 0x8000,
                      len(ramdisk), BASE + 0x01000000,
                      len(second), BASE + 0x00f00000,
                      BASE + 0x100, PAGE, 0, 0,
                      b"u-boot", cmdline, sha.digest())
    img = pad(hdr) + pad(kernel)
    open(argv[2], "wb").write(img)
    print(f"{argv[2]}: {len(img)} bytes (kernel {len(kernel)})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
