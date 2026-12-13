#!/bin/bash
# Prepare the files of a BurbuMara release for one camera model.
#
#   herramientas/prepara-publicacion.sh <images dir> <IMAGE_ID> <signing key> <out dir>
#
# <images dir> is the build's output images/: Thingino's (uImage, rootfs.squashfs and
# the full thingino-<IMAGE_ID>.bin) or OpenIPC's (uImage, rootfs.squashfs and
# firmware.bin, which is the two together and not a full flash image: how a
# HiSilicon camera is first installed is not settled yet). Writes
# to <out dir>, ready to attach to the GitHub release v<version> (the version
# comes from paquetes/burbumara/burbumara.mk):
#   <IMAGE_ID>.kernel, <IMAGE_ID>.rootfs       what the cameras flash (OTA)
#   <IMAGE_ID>.manifest, <IMAGE_ID>.manifest.sig  what they check first
#   burbumara-<IMAGE_ID>-<version>.bin (+ .sha256)  full image, SD install (Thingino)
# The signing key never leaves the machine that runs this: only the
# signature goes into the release.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -euo pipefail
IMG=${1:?images dir}; ID=${2:?IMAGE_ID}; KEY=${3:?signing key}; OUT=${4:?out dir}
REPO=$(cd "$(dirname "$0")/.." && pwd)
PUB=$REPO/paquetes/burbumara/files/burbumara-firma.pub
VER=$(sed -n 's/^BURBUMARA_VERSION = //p' "$REPO/paquetes/burbumara/burbumara.mk")
[[ $VER =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "bad version in burbumara.mk: $VER"; exit 1; }
# the same names on both (also taken with the SoC added: uImage.<soc>)
one() { for f in "$@"; do [ -s "$f" ] && { echo "$f"; return 0; }; done; return 0; }
KERNEL=$(one "$IMG/uImage" "$IMG"/uImage.*)
ROOTFS=$(one "$IMG/rootfs.squashfs" "$IMG"/rootfs.squashfs.*)
FULL=$(one "$IMG/thingino-$ID.bin")
[ -n "$KERNEL" ] && [ -n "$ROOTFS" ] || { echo "missing the kernel or the rootfs in $IMG"; exit 1; }
# a Thingino build (no OpenIPC firmware.bin) without its full image is incomplete
[ -n "$FULL" ] || [ -s "$IMG/firmware.bin" ] || { echo "missing $IMG/thingino-$ID.bin"; exit 1; }
# The key must be the one whose public half is built into the firmware.
cmp -s <(openssl ec -in "$KEY" -pubout 2>/dev/null) "$PUB" ||
	{ echo "this key does not match $PUB: the cameras would refuse the update"; exit 1; }

mkdir -p "$OUT"
cp "$KERNEL" "$OUT/$ID.kernel"
cp "$ROOTFS" "$OUT/$ID.rootfs"
{
	echo BURBUMARA_OTA=1
	echo "IMAGE_ID=$ID"
	echo "VERSION=$VER"
	echo "KERNEL_SIZE=$(stat -c %s "$OUT/$ID.kernel")"
	echo "KERNEL_SHA256=$(sha256sum "$OUT/$ID.kernel" | cut -d' ' -f1)"
	echo "ROOTFS_SIZE=$(stat -c %s "$OUT/$ID.rootfs")"
	echo "ROOTFS_SHA256=$(sha256sum "$OUT/$ID.rootfs" | cut -d' ' -f1)"
} >"$OUT/$ID.manifest"
openssl dgst -sha256 -sign "$KEY" -out "$OUT/$ID.manifest.sig" "$OUT/$ID.manifest"
openssl dgst -sha256 -verify "$PUB" -signature "$OUT/$ID.manifest.sig" "$OUT/$ID.manifest" >/dev/null
if [ -n "$FULL" ]; then
	cp "$FULL" "$OUT/burbumara-$ID-$VER.bin"
	(cd "$OUT" && sha256sum "burbumara-$ID-$VER.bin" >"burbumara-$ID-$VER.bin.sha256")
fi
echo "v$VER for $ID ready in $OUT:"; ls -l "$OUT"
