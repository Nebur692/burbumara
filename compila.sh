#!/bin/bash
# Build BurbuMara for one camera.
#
#   ./compila.sh [camera]        default: xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv
#
# Environment:
#   BURBUMARA_WORK   work directory (Thingino checkout, downloads, output)
#                    default: ~/burbumara-work
#
# BurbuMara = Thingino at a fixed commit + the burbumara package + the
# settings layer in capa/. Nothing in the Thingino checkout is edited by hand:
# every change is made here, so a build can always be repeated.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -euo pipefail
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

REPO=$(cd "$(dirname "$0")" && pwd)
CAMERA=${1:-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv}
[ -d "$REPO/capa/$CAMERA" ] || { echo "capa/$CAMERA: unknown camera" >&2; exit 1; }
# The HiSilicon cameras are built on OpenIPC, not Thingino.
if [ "$(cat "$REPO/capa/$CAMERA/plataforma" 2>/dev/null)" = openipc ]; then
	exec "$REPO/compila-openipc.sh" "$CAMERA"
fi
WORK=${BURBUMARA_WORK:-$HOME/burbumara-work}
THINGINO_URL=https://github.com/themactep/thingino-firmware.git
THINGINO_REF=$(tr -d ' \n' <"$REPO/thingino.ref")
# The kernel commit, per camera. Thingino pins Thingino, not the Ingenic
# kernel: unless told, it takes whatever the kernel branch has that day
# (git ls-remote), and the same Thingino commit built another kernel on
# 17-12-2026 than on 14-12 (one of its own patches no longer applied).
KERNEL_REF="$REPO/capa/$CAMERA/kernel.ref"
KERNEL_HASH=$(tr -d ' \n' <"$KERNEL_REF" 2>/dev/null)
[[ $KERNEL_HASH =~ ^[0-9a-f]{40}$ ]] ||
	{ echo "capa/$CAMERA/kernel.ref: no kernel commit (40 hex digits)" >&2; exit 1; }
TH=$WORK/thingino

mkdir -p "$WORK"
if [ ! -d "$TH/.git" ]; then git clone -q "$THINGINO_URL" "$TH"; fi
git -C "$TH" fetch -q origin
# A clean tree at the fixed commit: undo whatever the last build added.
git -C "$TH" reset -q --hard "$THINGINO_REF"
git -C "$TH" clean -q -fd -e user/
git -C "$TH" submodule update -q --init --recursive

# The burbumara package, registered in Thingino's package menu.
rm -rf "$TH/package/burbumara"
cp -r "$REPO/paquetes/burbumara" "$TH/package/burbumara"
echo 'source "$BR2_EXTERNAL_THINGINO_PATH/package/burbumara/Config.in"' >>"$TH/Config.in"

# Our patches to Thingino's packages (applied by Buildroot after Thingino's own,
# in name order: ours are numbered from 0100). Buildroot never patches a
# package whose source lives in the tree (SITE_METHOD = local): those are
# patched here, in place, with paths relative to the package directory.
for d in "$REPO"/parches/*/; do
	pkg=$(basename "$d")
	[ -d "$TH/package/$pkg" ] || { echo "parches/$pkg: no such Thingino package" >&2; exit 1; }
	if grep -q '_SITE_METHOD = local' "$TH/package/$pkg/$pkg.mk"; then
		for p in "$d"*.patch; do
			patch -s -p1 --forward -d "$TH/package/$pkg" <"$p" || { echo "$p: does not apply" >&2; exit 1; }
		done
	else
		cp "$d"*.patch "$TH/package/$pkg/"
	fi
done

# 20 MHz channel width (crowded 2.4 GHz band). The country is a per-camera
# setting (burbumara.conf), never built in: the image is used worldwide.
sed -i 's/^RTL8189FS_MODULE_OPTS =.*/RTL8189FS_MODULE_OPTS = rtw_bw_mode=0 rtw_tx_bw_mode=0/' \
	"$TH/package/wifi-rtl8189fs/wifi-rtl8189fs.mk"
grep -q '^RTL8189FS_MODULE_OPTS = rtw_bw_mode=0' "$TH/package/wifi-rtl8189fs/wifi-rtl8189fs.mk"

# Thingino bug at this commit: the camera profile names the old SPL boot
# loader file, while the T31 U-Boot now builds u-boot-with-tpl-lzma.bin (the
# SoC default, soc/ingenic/t31.mk). Name the file the T31 U-Boot really builds.
DEFCONFIG="$TH/configs/cameras/$CAMERA/${CAMERA}_defconfig"
sed -i 's/^BR2_TARGET_UBOOT_FORMAT_CUSTOM_NAME="u-boot-with-spl-lzma.bin"/BR2_TARGET_UBOOT_FORMAT_CUSTOM_NAME="u-boot-with-tpl-lzma.bin"/' "$DEFCONFIG"

# Default camera name: "burbumara" (Thingino would use ing-<brand>-<model>).
# On first boot Thingino adds a unique suffix (burbumara-a1b2); HOSTNAME= in
# burbumara.conf sets your own. Thingino writes it in its post-build script,
# which runs after every package, so it can only be changed there.
ROOTFS_SCRIPT="$TH/scripts/rootfs_script.sh"
grep -q '^HOSTNAME=ing-' "$ROOTFS_SCRIPT" || { echo "rootfs_script.sh: default name line not found" >&2; exit 1; }
sed -i 's/^HOSTNAME=ing-.*/HOSTNAME=burbumara/' "$ROOTFS_SCRIPT"

# Camera profile options (memory, encoder clock, ISP). They must go into the
# profile itself: Thingino derives the boot arguments and module parameters
# (rmem, avpu_clk, isp_ch0_pre_dequeue_*) from the camera defconfig only, so a
# user local.fragment changes .config but not what the camera really gets.
PERFIL="$REPO/capa/$CAMERA/perfil.fragment"
if [ -f "$PERFIL" ]; then
	while IFS= read -r line; do
		case "$line" in "" | "#"*) continue ;; esac
		key=${line%%=*}
		sed -i "/^$key=/d; /^# $key is not set/d" "$DEFCONFIG"
		echo "$line" >>"$DEFCONFIG"
	done <"$PERFIL"
	# "is not set" lines of the fragment: remove the option from the profile.
	sed -n 's/^# \(BR2_[A-Z0-9_]*\) is not set$/\1/p' "$PERFIL" | while read -r key; do
		sed -i "/^$key=/d" "$DEFCONFIG"
	done
fi

# Thingino's root overlay is copied last, over every package: files of the
# overlay are changed here. Neutral NTP pool (the image is used worldwide),
# and our settings file kept by Thingino's config backup.
echo "server pool.ntp.org iburst" >"$TH/overlay/etc/default/ntp.conf"
grep -qx '/etc/burbumara.conf' "$TH/overlay/etc/cfg-backup.list" ||
	echo '/etc/burbumara.conf' >>"$TH/overlay/etc/cfg-backup.list"
# mdnsd is taken out with the other unused services (burbumara.mk), but its
# start script comes from this overlay, after the package hooks.
rm -f "$TH/overlay/etc/init.d/S50mdnsd"

VERSION=$(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo dev)
echo "BurbuMara $VERSION on Thingino $THINGINO_REF for $CAMERA"

export THINGINO_USER_DIR="$REPO/capa"
export THINGINO_OUTPUT_DIR="$WORK/out-$CAMERA"
# Always from a clean output: Thingino does not run Buildroot again while
# images/rootfs.squashfs exists, so an incremental build only re-packs the
# old system (10-12: two builds shipped without the changes). ccache and the
# download cache keep a clean build to a few minutes.
rm -rf "${THINGINO_OUTPUT_DIR:?}"
export BR2_DL_DIR="$WORK/dl"
# Fixed rootfs partition: the layout never changes between versions, so an
# update that writes only kernel + rootfs always fits and data never moves.
nice -n 5 make -C "$TH" CAMERA="$CAMERA" ROOTFS_PARTITION_KB=7168 KERNEL_HASH="$KERNEL_HASH" all </dev/null
ls -la "$THINGINO_OUTPUT_DIR/images"
