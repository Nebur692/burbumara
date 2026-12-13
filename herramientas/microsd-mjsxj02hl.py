#!/usr/bin/env python3
"""Build the microSD card set that installs BurbuMara on a Xiaomi MJSXJ02HL.

    microsd-mjsxj02hl.py <usb-set-dir> <sd-dir>

<usb-set-dir> is what compila-openipc.sh leaves in output/images/usb:
u-boot-hi3518ev300-universal.bin, env.bin, uImage.hi3518ev300 and
rootfs.squashfs.hi3518ev300 (checked against its sha256sums.txt).

No cable, no opening the camera: two power-ups with Reset held.

1. Xiaomi's U-Boot (read from its disassembly, 2016.11 hl-boot) checks GPIO0_0
   -- the Reset button -- at power-up and, when it is held, looks on the card
   for demo_hlc6_sign.bin (signed firmware) and then demo_boot.bin. The latter
   is NOT signature-checked: a legacy uImage of type firmware, arch ARM, named
   "hlc6-boot", at most 256 KB, with good header and data CRCs, is written to
   flash offset 0. Then it blinks forever: that is the cue to power off.
   So demo_boot.bin here is OpenIPC's U-Boot, wrapped that way.

2. OpenIPC's U-Boot carries HiSilicon's SD auto-update, on the same button.
   With Reset held it reads "config" from the card, takes the partition names
   out of the mtdparts in its bootargs and, for each name that is also a file
   on the card, erases that partition and writes the file. It then resets.
   It saves its environment only when a partition named u-boot.bin was
   written, and none is, so the env file below is what stays.
   Only K/M-sized partitions are parsed, so config lists exactly the three
   that are written: env, kernel and rootfs. Nothing past 0xD50000 is touched
   (rootfs_data and Xiaomi's cfg/para).

BurbuMara (c) Nebur692 - GPL-2.0
"""
import hashlib
import os
import struct
import sys
import time
import zlib

SOC = "hi3518ev300"
FILES = {
    "uboot": f"u-boot-{SOC}-universal.bin",
    "env": "env.bin",
    "kernel": f"uImage.{SOC}",
    "rootfs": f"rootfs.squashfs.{SOC}",
}
# name -> (offset, size) as in capa/xiaomi_mjsxj02hl_.../uboot-env
LAYOUT = [("boot", 0, 256 << 10), ("env", 0x40000, 64 << 10),
          ("kernel", 0x50000, 3072 << 10), ("rootfs", 0x350000, 10240 << 10)]
IH_MAGIC = 0x27051956
IH_OS_LINUX, IH_ARCH_ARM, IH_TYPE_FIRMWARE, IH_COMP_NONE = 5, 2, 5, 0
XIAOMI_NAME = b"hlc6-boot"
XIAOMI_MAX_DATA = 0x40000  # it erases 256 KB at 0 and reads at most 0x40040


def fail(message):
    sys.exit(f"microsd-mjsxj02hl: {message}")


def sha256(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


def check_usb_set(src):
    sums = {}
    for line in open(os.path.join(src, "sha256sums.txt")):
        digest, name = line.split()
        sums[name.lstrip("*")] = digest
    for name in FILES.values():
        path = os.path.join(src, name)
        if not os.path.isfile(path):
            fail(f"missing {path}")
        if sums.get(name) != sha256(path):
            fail(f"{name} does not match sha256sums.txt")


def uimage(data, name):
    """Legacy uImage, as `mkimage -A arm -O linux -T firmware -C none -a 0 -e 0 -n NAME`."""
    if len(name) >= 32:
        fail("uImage name too long")
    dcrc = zlib.crc32(data) & 0xFFFFFFFF
    fields = [IH_MAGIC, 0, int(time.time()), len(data), 0, 0, dcrc,
              IH_OS_LINUX, IH_ARCH_ARM, IH_TYPE_FIRMWARE, IH_COMP_NONE,
              name.ljust(32, b"\0")]
    header = struct.pack(">7I4B32s", *fields)
    fields[1] = zlib.crc32(header) & 0xFFFFFFFF
    return struct.pack(">7I4B32s", *fields) + data


def check_like_xiaomi(image, payload):
    """Every check Xiaomi's hl-boot makes on demo_boot.bin, in its order."""
    if len(image) <= 64:
        fail("demo_boot.bin: no data")
    magic, hcrc, _, size, _, _, dcrc, _, arch, itype, _ = struct.unpack(">7I4B", image[:32])
    if magic != IH_MAGIC or arch != IH_ARCH_ARM:
        fail("demo_boot.bin: bad magic or arch")
    if itype != IH_TYPE_FIRMWARE:
        fail("demo_boot.bin: wrong type")
    if image[32:42] != XIAOMI_NAME + b"\0":  # strncmp(name, "hlc6-boot", 10)
        fail("demo_boot.bin: wrong name")
    if zlib.crc32(image[:4] + b"\0" * 4 + image[8:64]) & 0xFFFFFFFF != hcrc:
        fail("demo_boot.bin: bad header checksum")
    if size + 64 != len(image) or size > XIAOMI_MAX_DATA:
        fail("demo_boot.bin: bad total size")
    if zlib.crc32(image[64:]) & 0xFFFFFFFF != dcrc or image[64:] != payload:
        fail("demo_boot.bin: bad data checksum")


def main():
    if len(sys.argv) != 3:
        fail(__doc__.strip().splitlines()[2].strip())
    src, dest = sys.argv[1:3]
    check_usb_set(src)
    os.makedirs(dest, exist_ok=True)
    if os.listdir(dest):
        fail(f"{dest} is not empty")

    uboot = open(os.path.join(src, FILES["uboot"]), "rb").read()
    if len(uboot) > XIAOMI_MAX_DATA:
        fail("U-Boot is larger than 256 KB")
    demo = uimage(uboot, XIAOMI_NAME)
    check_like_xiaomi(demo, uboot)

    written = {"demo_boot.bin": demo}
    for part, off, size in LAYOUT[1:]:
        data = open(os.path.join(src, FILES[part]), "rb").read()
        if len(data) > size:
            fail(f"{part} is {len(data)} bytes, its partition {size}")
        written[part] = data
    if len(written["env"]) != 64 << 10:
        fail("env.bin is not 64 KB")
    if zlib.crc32(written["env"][4:]) & 0xFFFFFFFF != struct.unpack("<I", written["env"][:4])[0]:
        fail("env.bin CRC is wrong")
    if b"mtdparts=hi_sfc:256k(boot),64k(env),3072k(kernel),10240k(rootfs)," not in written["env"]:
        fail("env.bin does not carry the 16 MB layout")

    parts = ",".join(f"{size >> 10}k({name})" for name, _, size in LAYOUT)
    # bootargs comes first: the parser finds each key with strstr().
    written["config"] = (
        f"bootargs='mem=35M console=ttyAMA0,115200 mtdparts=hi_sfc:{parts}'\n"
        "bootcmd='sf probe 0; sf read 0x42000000 0x50000 0x300000; bootm 0x42000000'\n"
    ).encode()

    for name, data in written.items():
        with open(os.path.join(dest, name), "wb") as f:
            f.write(data)
    with open(os.path.join(dest, "sha256sums.txt"), "w") as f:
        for name in sorted(written):
            f.write(f"{hashlib.sha256(written[name]).hexdigest()}  {name}\n")
    for name in sorted(written):
        print(f"{name:14} {len(written[name]):9} bytes")


if __name__ == "__main__":
    main()
