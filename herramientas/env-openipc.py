#!/usr/bin/env python3
"""Build the U-Boot environment (env.bin) a USB install writes for an OpenIPC camera.

    env-openipc.py <u-boot.bin> <capa/<camera>/uboot-env> <env.bin> [<env.txt>]

OpenIPC's U-Boot starts with an 8 MB layout (rootfs at 0x250000). A camera
installed with the 16 MB layout needs its environment written beside it, or
the kernel mounts whatever lies at 0x250000 and the camera reboots forever.

Nothing is invented: the start is the bootloader's OWN default environment,
read from the gzip payload inside the u-boot image that is installed with it.
capa/<camera>/uboot-env lists the only changes (KEY=VALUE lines, # comments),
each with its reason. Secrets never go here: WiFi comes from the SD card.

The result is checked before it is written: size, CRC, that every change is
in it, that the default variables are all still there and that bootargs reads
the layout through ${mtdparts}.

BurbuMara (c) Nebur692 - GPL-2.0
"""
import re
import sys
import zlib

ENV_SIZE = 0x10000  # CONFIG_ENV_SIZE of OpenIPC's hi3516ev200 U-Boot (hi-common.h)


def fail(message):
    sys.exit(f"env-openipc: {message}")


def default_env(uboot):
    raw = open(uboot, "rb").read()
    found = None
    start = 0
    # Several gzip streams may be in the image: take the one with the environment.
    while True:
        off = raw.find(b"\x1f\x8b\x08", start)
        if off < 0:
            break
        try:
            blob = zlib.decompressobj(16 + zlib.MAX_WBITS).decompress(raw[off:])
        except zlib.error:
            blob = b""
        if b"bootargs=mem=" in blob:
            found = blob
            break
        start = off + 1
    if found is None:
        found = raw if b"bootargs=mem=" in raw else None
    if found is None:
        fail(f"{uboot}: no default environment found")
    # The environment is a run of NUL-terminated KEY=VALUE strings around bootargs.
    i = found.find(b"bootargs=mem=")
    begin = found.rfind(b"\x00\x00", 0, i)
    begin = 0 if begin < 0 else begin + 2
    end = found.find(b"\x00\x00", i)
    if end < 0:
        fail("default environment does not end")
    env, order = {}, []
    for item in found[begin:end].split(b"\x00"):
        text = item.decode("latin1")
        if not re.match(r"^[A-Za-z_][A-Za-z0-9_.]*=", text):
            continue
        key, value = text.split("=", 1)
        if key not in env:
            order.append(key)
        env[key] = value
    for need in ("bootargs", "bootcmd", "mtdparts", "baseaddr", "soc"):
        if need not in env:
            fail(f"default environment has no {need} (found: {' '.join(order)})")
    return env, order


def changes(path):
    out = []
    for n, line in enumerate(open(path, encoding="utf-8"), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            fail(f"{path}:{n}: not KEY=VALUE")
        key, value = line.split("=", 1)
        if re.search(r"(?i)pass|psk|key|token|secret", key):
            fail(f"{path}:{n}: {key} looks like a secret; it does not belong in the flash image")
        out.append((key, value))
    return out


def main():
    if len(sys.argv) not in (4, 5):
        fail(__doc__.strip().splitlines()[2].strip())
    uboot, capa, dest = sys.argv[1:4]
    env, order = default_env(uboot)
    defaults = dict(env)
    for key, value in changes(capa):
        if key not in env:
            order.append(key)
        env[key] = value
    if "${mtdparts}" not in env["bootargs"]:
        fail("bootargs does not take the layout from ${mtdparts}")
    text = b"".join(f"{k}={env[k]}".encode("latin1") + b"\x00" for k in order) + b"\x00"
    if len(text) > ENV_SIZE - 4:
        fail(f"environment too big: {len(text)} bytes")
    body = text + b"\x00" * (ENV_SIZE - 4 - len(text))
    image = (zlib.crc32(body) & 0xFFFFFFFF).to_bytes(4, "little") + body
    # Check what will be written, read back from the bytes themselves.
    assert len(image) == ENV_SIZE
    assert int.from_bytes(image[:4], "little") == zlib.crc32(image[4:]) & 0xFFFFFFFF
    back = dict(x.decode("latin1").split("=", 1) for x in image[4:].split(b"\x00\x00")[0].split(b"\x00"))
    for key, value in changes(capa):
        assert back[key] == value, key
    for key in defaults:
        assert key in back, key
    open(dest, "wb").write(image)
    if len(sys.argv) == 5:
        open(sys.argv[4], "w").write("".join(f"{k}={env[k]}\n" for k in order))
    print(f"env.bin: {len(order)} variables ({len(order) - len(defaults)} new, "
          f"{sum(1 for k, _ in changes(capa) if k in defaults)} changed), {len(text)} of {ENV_SIZE} bytes, CRC ok")


main()
