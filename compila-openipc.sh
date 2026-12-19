#!/bin/bash
# Build BurbuMara for one HiSilicon camera, on top of OpenIPC.
#
#   ./compila-openipc.sh <camera>     (compila.sh calls it for capa/<camera>/plataforma = openipc)
#
# Environment:
#   BURBUMARA_WORK   work directory (OpenIPC checkout, downloads, output)
#                    default: ~/burbumara-work
#
# BurbuMara = OpenIPC at a fixed commit (openipc.ref) + the burbumara package +
# the settings layer in capa/<camera>. Nothing in the OpenIPC checkout is
# edited by hand: every change is made here, so a build can always be repeated.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -euo pipefail
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

REPO=$(cd "$(dirname "$0")" && pwd)
CAMERA=${1:?usage: $0 <camera>}
CAPA=$REPO/capa/$CAMERA
[ "$(cat "$CAPA/plataforma" 2>/dev/null)" = openipc ] || { echo "capa/$CAMERA is not an OpenIPC camera" >&2; exit 1; }
WORK=${BURBUMARA_WORK:-$HOME/burbumara-work}
OPENIPC_URL=https://github.com/OpenIPC/firmware.git

# Every source at a fixed commit, never a branch: the same tree gives the same
# firmware. OpenIPC itself follows branches for some packages.
ref() { sed -n "s/^$1=\([0-9a-f]\{40\}\)\$/\1/p" "$REPO/openipc.ref"; }
OPENIPC_REF=$(ref OPENIPC)
REALTEK_WLAN_REF=$(ref REALTEK_WLAN)
for v in OPENIPC_REF REALTEK_WLAN_REF; do
	[ -n "${!v}" ] || { echo "openipc.ref: no full commit for ${v%_REF}" >&2; exit 1; }
done

OI=$WORK/openipc
mkdir -p "$WORK"
if [ ! -d "$OI/.git" ]; then git clone -q "$OPENIPC_URL" "$OI"; fi
git -C "$OI" fetch -q origin "$OPENIPC_REF"
# A clean tree at the fixed commit: undo whatever the last build added.
git -C "$OI" reset -q --hard "$OPENIPC_REF"
git -C "$OI" clean -q -fdx -e output/ -e dl/

PKG=$OI/general/package
# Our packages, registered in OpenIPC's package menu: burbumara, and the
# streamer of the Thingino cameras on the HiSilicon MPI (burbumara-imp,
# burbumara-jct, burbumara-prudynt) with the board's pins and day/night
# (burbumara-placa).
for p in burbumara burbumara-imp burbumara-jct burbumara-prudynt burbumara-placa; do
	rm -rf "$PKG/$p"
	cp -r "$REPO/paquetes/$p" "$PKG/$p"
	echo "source \"\$BR2_EXTERNAL_GENERAL_PATH/package/$p/Config.in\"" >>"$PKG/Config.in"
done
rm -rf "$PKG/burbumara-imp/banco"
# prudynt: our patches (0100 and up; Thingino's 0001-0008 are downloaded by
# the package) and the camera's settings.
cp "$REPO"/parches/prudynt-t/01*.patch "$PKG/burbumara-prudynt/"
[ -f "$CAPA/prudynt.json" ] || { echo "capa/$CAMERA: no prudynt.json" >&2; exit 1; }
cp "$CAPA/prudynt.json" "$PKG/burbumara-prudynt/files/prudynt.camera.json"
# the camera's model, as the updates name it (OpenIPC's os-release has no IMAGE_ID)
echo "$CAMERA" >"$PKG/burbumara/files/modelo"
# the board's pins
[ -f "$CAPA/placa.conf" ] || { echo "capa/$CAMERA: no placa.conf" >&2; exit 1; }
cp "$CAPA/placa.conf" "$PKG/burbumara-placa/files/placa.conf"
# daynightd: the day/night decision of the Thingino cameras (0100; 0101 is
# for Thingino's daynight script, whose settings burbumara-daynight sends)
cp "$REPO"/parches/thingino-daynightd/0100-*.patch "$PKG/burbumara-placa/"

# The camera's own WiFi profile, when OpenIPC has none that works on it: put
# into /etc/wireless/sdio before the closing «exit 1», which is where an
# unknown wlandev ends. The overlay is copied after the packages install, so
# a package could not do this.
if [ -f "$CAPA/wireless-sdio" ]; then
	SDIO=$OI/general/overlay/etc/wireless/sdio
	[ "$(tail -n1 "$SDIO")" = "exit 1" ] || { echo "$SDIO no longer ends in «exit 1»" >&2; exit 1; }
	{ sed '$d' "$SDIO"; cat "$CAPA/wireless-sdio"; echo; echo "exit 1"; } >"$SDIO.new"
	mv "$SDIO.new" "$SDIO"
	chmod 755 "$SDIO"
	sh -n "$SDIO"
	WLANDEV=$(sed -n 's/^WLANDEV=//p' "$CAPA/placa.conf")
	grep -qF "\"$WLANDEV\"" "$SDIO" || { echo "placa.conf: WLANDEV=$WLANDEV has no profile in /etc/wireless/sdio" >&2; exit 1; }
fi

# Fixed versions where OpenIPC follows a branch (the WiFi driver).
pin() { # package variable commit
	local mk=$PKG/$1/$1.mk
	grep -q "^$2 = " "$mk" || { echo "$1.mk: no $2 line" >&2; exit 1; }
	sed -i "s/^$2 = .*/$2 = $3/" "$mk"
}
pin rtl8189fs-openipc RTL8189FS_OPENIPC_VERSION "$REALTEK_WLAN_REF"

# Our patches to OpenIPC's packages, applied by Buildroot in name order
# (ours are numbered from 0100).
for d in "$REPO"/parches-openipc/*/; do
	[ -d "$d" ] || continue
	pkg=$(basename "$d")
	[ -d "$PKG/$pkg" ] || { echo "parches-openipc/$pkg: no such OpenIPC package" >&2; exit 1; }
	cp "$d"*.patch "$PKG/$pkg/"
done

# The camera profile: OpenIPC's board file for the SoC + capa/<camera>/perfil.fragment.
BASE=$(cat "$CAPA/base")
SRC="$OI/br-ext-chip-hisilicon/configs/${BASE}_defconfig"
[ -f "$SRC" ] || { echo "capa/$CAMERA/base: no OpenIPC board $BASE" >&2; exit 1; }
BOARD=burbumara_$CAMERA
DEFCONFIG="$OI/br-ext-chip-hisilicon/configs/${BOARD}_defconfig"
cp "$SRC" "$DEFCONFIG"
while IFS= read -r line; do
	case "$line" in "" | "#"*) continue ;; esac
	key=${line%%=*}
	sed -i "/^$key=/d; /^# $key is not set/d" "$DEFCONFIG"
	echo "$line" >>"$DEFCONFIG"
done <"$CAPA/perfil.fragment"
sed -n 's/^# \(BR2_[A-Z0-9_]*\) is not set$/\1/p' "$CAPA/perfil.fragment" | while read -r key; do
	sed -i "/^$key=/d" "$DEFCONFIG"
	echo "# $key is not set" >>"$DEFCONFIG"
done

VERSION=$(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo dev)
echo "BurbuMara $VERSION on OpenIPC $OPENIPC_REF for $CAMERA"

# The kernel at a fixed commit (capa/<camera>/kernel.ref). OpenIPC takes it
# from a GitHub archive of a branch of openipc/linux (<vendor>-<family>), and a
# branch moves: on 18-12-2026 the archive in the cache was 081d511 and the
# branch a2327cf, so a build from a clean cache would have taken another
# kernel. A GitHub archive carries its commit (git get-tar-commit-id): the
# cached one is used only when it is that commit; else that commit is fetched,
# checked, and kept under the name OpenIPC looks for.
KERNEL_REF=$(tr -d " \n" <"$CAPA/kernel.ref" 2>/dev/null)
[[ $KERNEL_REF =~ ^[0-9a-f]{40}$ ]] || { echo "capa/$CAMERA/kernel.ref: no kernel commit (40 hex digits)" >&2; exit 1; }
kv=$(sed -n 's/^BR2_OPENIPC_SOC_VENDOR="\(.*\)"$/\1/p' "$DEFCONFIG")
kf=$(sed -n 's/^BR2_OPENIPC_SOC_FAMILY="\(.*\)"$/\1/p' "$DEFCONFIG")
[ -n "$kv" ] && [ -n "$kf" ] || { echo "$DEFCONFIG: no SoC vendor or family" >&2; exit 1; }
KTAR="$WORK/dl/linux/$kv-$kf.tar.gz"
if [ "$(gzip -dc "$KTAR" 2>/dev/null | git get-tar-commit-id 2>/dev/null)" != "$KERNEL_REF" ]; then
	mkdir -p "$WORK/dl/linux"
	curl -sSfL --retry 3 -o "$KTAR.part" "https://github.com/openipc/linux/archive/$KERNEL_REF.tar.gz"
	[ "$(gzip -dc "$KTAR.part" | git get-tar-commit-id)" = "$KERNEL_REF" ] ||
		{ echo "the kernel archive is not commit $KERNEL_REF" >&2; rm -f "$KTAR.part"; exit 1; }
	mv "$KTAR.part" "$KTAR"
fi
echo "kernel: openipc/linux $KERNEL_REF"

# Always from a clean output, like the Thingino build; the download cache
# keeps a clean build to a few minutes. Buildroot's configure scripts refuse
# root unless told (the build container runs as root).
export BR2_DL_DIR="$WORK/dl"
export FORCE_UNSAFE_CONFIGURE=1
rm -rf "$OI/output"
# OpenIPC's Makefile works out its paths from $PWD, which make -C does not change.
(cd "$OI" && nice -n 5 make BOARD="$BOARD" all </dev/null)

# Buildroot drops a symbol whose dependencies are not met without a word:
# check that every line of the fragment is really in the final configuration.
CONF=$OI/output/.config
while IFS= read -r line; do
	case "$line" in "" | "#"*) continue ;; esac
	grep -qxF "$line" "$CONF" || { echo "perfil.fragment: «$line» did not stick" >&2; exit 1; }
done <"$CAPA/perfil.fragment"
sed -n 's/^# \(BR2_[A-Z0-9_]*\) is not set$/\1/p' "$CAPA/perfil.fragment" | while read -r key; do
	! grep -q "^$key=" "$CONF" || { echo "perfil.fragment: $key is still set" >&2; exit 1; }
done
# Every library a program on the image needs must be on the image: OpenIPC
# prunes libraries after the packages are installed (libstdc++ on musl, for
# one), and a missing one only shows on the camera, when the program will not
# start.
T=$OI/output/target
READELF=$(ls "$OI"/output/host/bin/*-readelf | head -n 1)
missing=$(find "$T" -type f \( -perm -u+x -o -name '*.so*' \) | while read -r f; do
	"$READELF" -d "$f" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | while read -r lib; do
		# musl's loader answers these names itself, with any version: the
		# vendor's libraries, built on uClibc, ask for libc.so.0
		case "$lib" in lib[cm].so* | libdl.so* | libpthread.so* | librt.so* | libutil.so* | libxnet.so*) continue ;; esac
		[ -e "$T/lib/$lib" ] || [ -e "$T/usr/lib/$lib" ] || echo "${f#"$T"} needs $lib"
	done
done)
[ -z "$missing" ] || { echo "libraries missing from the image:" >&2; echo "$missing" >&2; exit 1; }

# What the camera's first boot needs from the image, checked here where a
# missing piece costs a build and not a camera without network or video.
if [ -f "$CAPA/wireless-sdio" ]; then
	# the WiFi profile runs devmem, a busybox applet, then loads 8189fs
	grep -qx 'CONFIG_DEVMEM=y' "$OI"/output/build/busybox-*/.config || { echo "busybox without devmem: the WiFi profile cannot run" >&2; exit 1; }
	find "$T/lib/modules" -name 8189fs.ko | grep -q . || { echo "no 8189fs.ko on the image" >&2; exit 1; }
	[ "$(cat "$T/etc/wlandev")" = "$(sed -n 's/^WLANDEV=//p' "$CAPA/placa.conf")" ] || { echo "/etc/wlandev is not placa.conf's WLANDEV" >&2; exit 1; }
	grep -qF "\"$(cat "$T/etc/wlandev")\"" "$T/etc/wireless/sdio" || { echo "/etc/wireless/sdio has no profile for $(cat "$T/etc/wlandev")" >&2; exit 1; }
fi
# the microphone's noise reduction: libupvqe.so dlopen()s its stages, so no
# NEEDED shows they are missing; without them the camera says it on every start
if [ "$(sed -n 's/^MIC_NR=//p' "$CAPA/placa.conf")" = hisi ]; then
	for l in libupvqe.so libhive_common.so libhive_HPF.so libhive_ANR.so libhive_AGC.so; do
		[ -e "$T/usr/lib/$l" ] || { echo "MIC_NR=hisi and no $l on the image" >&2; exit 1; }
	done
fi
# the sensor profiles the streamer picks from (S95prudynt: /etc/sensors/<sensor>*.ini)
for s in $(sed 's/#.*//' "$CAPA/sensores" 2>/dev/null); do
	ls "$T/etc/sensors/$s"*.ini >/dev/null 2>&1 || { echo "no /etc/sensors/$s*.ini on the image" >&2; exit 1; }
done

# The USB install (capa/<camera>/uboot-env): OpenIPC's own U-Boot at a fixed
# SHA-256, the environment for the 16 MB layout (herramientas/env-openipc.py)
# and the images under the names hisiburn's layout gives them, with their
# checksums. hisiburn checks them all before it erases anything.
if [ -f "$CAPA/uboot-env" ]; then
	SOC=$(cat "$CAPA/soc")
	UB=u-boot-$SOC-universal.bin
	UB_SHA=$(sed -n "s/^UBOOT_$SOC=\([0-9a-f]\{64\}\)\$/\1/p" "$REPO/openipc.ref")
	[ -n "$UB_SHA" ] || { echo "openipc.ref: no UBOOT_$SOC sha256" >&2; exit 1; }
	command -v python3 >/dev/null || { echo "python3 is needed for env.bin" >&2; exit 1; }
	[ -s "$WORK/dl/$UB" ] && echo "$UB_SHA  $WORK/dl/$UB" | sha256sum -c --status ||
		curl -sSfL --retry 3 -o "$WORK/dl/$UB" "https://github.com/OpenIPC/firmware/releases/download/latest/$UB"
	echo "$UB_SHA  $WORK/dl/$UB" | sha256sum -c --status || { echo "$UB: not the U-Boot of openipc.ref (OpenIPC published another; check and update the sha256)" >&2; exit 1; }
	USB=$OI/output/images/usb
	rm -rf "$USB"; mkdir -p "$USB"
	cp "$WORK/dl/$UB" "$USB/$UB"
	python3 "$REPO/herramientas/env-openipc.py" "$WORK/dl/$UB" "$CAPA/uboot-env" "$USB/env.bin" "$USB/env.txt"
	cp "$OI/output/images/uImage" "$USB/uImage.$SOC"
	cp "$OI/output/images/rootfs.squashfs" "$USB/rootfs.squashfs.$SOC"
	# the 16 MB layout: 3 MB for the kernel, 10 MB for the system
	[ "$(stat -c %s "$USB/uImage.$SOC")" -le $((3072 * 1024)) ] || { echo "uImage does not fit its 3 MB" >&2; exit 1; }
	[ "$(stat -c %s "$USB/rootfs.squashfs.$SOC")" -le $((10240 * 1024)) ] || { echo "rootfs does not fit its 10 MB" >&2; exit 1; }
	(cd "$USB" && sha256sum "$UB" env.bin "uImage.$SOC" "rootfs.squashfs.$SOC" >sha256sums.txt)
	cat "$USB/sha256sums.txt"
fi

ls -la "$OI/output/images"
