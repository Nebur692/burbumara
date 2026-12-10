#!/bin/bash
# Prepare the files of a BurbuMara release for one camera model.
#
#   herramientas/prepara-publicacion.sh <images dir> <IMAGE_ID> <signing key> <out dir>
#
# <images dir> is Thingino's output images/ (uImage, rootfs.squashfs and the
# full .bin). Writes to <out dir>, ready to attach to the GitHub release
# v<version> (the version comes from paquetes/burbumara/burbumara.mk):
#   <IMAGE_ID>.kernel, <IMAGE_ID>.rootfs       what the cameras flash (OTA)
#   <IMAGE_ID>.manifest, <IMAGE_ID>.manifest.sig  what they check first
#   burbumara-<IMAGE_ID>-<version>.bin (+ .sha256)  full image, SD install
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
for f in uImage rootfs.squashfs "thingino-$ID.bin"; do [ -s "$IMG/$f" ] || { echo "missing $IMG/$f"; exit 1; }; done
# The key must be the one whose public half is built into the firmware.
cmp -s <(openssl ec -in "$KEY" -pubout 2>/dev/null) "$PUB" ||
	{ echo "this key does not match $PUB: the cameras would refuse the update"; exit 1; }

mkdir -p "$OUT"
cp "$IMG/uImage" "$OUT/$ID.kernel"
cp "$IMG/rootfs.squashfs" "$OUT/$ID.rootfs"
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
cp "$IMG/thingino-$ID.bin" "$OUT/burbumara-$ID-$VER.bin"
(cd "$OUT" && sha256sum "burbumara-$ID-$VER.bin" >"burbumara-$ID-$VER.bin.sha256")
echo "v$VER for $ID ready in $OUT:"; ls -l "$OUT"
