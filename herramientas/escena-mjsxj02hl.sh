#!/bin/bash
# escena-mjsxj02hl.sh: the stock image tuning of the MJSXJ02HL, from your own
# flash copy to your own camera running BurbuMara.
#
#   herramientas/escena-mjsxj02hl.sh <flash-copy.bin> <camera-ip>
#   herramientas/escena-mjsxj02hl.sh --quitar <camera-ip>
#
# Xiaomi tuned the sensor in this housing with HiSilicon's scene_auto: one
# profile for day and one for infrared (exposure, white balance, colour
# matrix, gamma, sharpening, noise reduction per ISO, DRC, dehaze). Neither
# the library nor the profiles are BurbuMara's to publish, so they are not
# in this repository or in its releases: this script takes them from the
# 16 MB copy of the camera's own flash (made before installing; hisiburn's
# backup) and puts them in /etc/burbumara/escena, which survives updates.
# burbumara-imp loads them when it finds them, and switches profile with
# day and night.
#
# Every module that would touch the encoder is switched off in both
# profiles (frame rate, GOP, bit rate by ISO, the static encoder settings):
# the streams stay exactly as Frigate expects them. The stock infrared
# profile changes the frame rate at night; here it does not.
#
# Needs: unsquashfs (squashfs-tools), ssh. The root password is asked by
# ssh (or taken from SSHPASS, with sshpass installed).
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -euo pipefail

DIR=/etc/burbumara/escena
APP_OFFSET=$((0x600000))   # Xiaomi's "app" partition (squashfs)
APP_SIZE=$((0x3D0000))
# the encoder modules, as scene_auto's [module_state] names them
VENC_MODULES="bDynamicFps bStaticVenc bDynamicIsoVenc bDynamicVencBitrate"

die() { echo "escena: $*" >&2; exit 1; }
cam() {
	local host=root@$1; shift
	local o=(-o ConnectTimeout=10 -o StrictHostKeyChecking=accept-new)
	if [ -n "${SSHPASS:-}" ] && command -v sshpass >/dev/null; then
		sshpass -e ssh "${o[@]}" "$host" "$@"
	else
		ssh "${o[@]}" "$host" "$@"
	fi
}

if [ "${1:-}" = --quitar ]; then
	ip=${2:?usage: $0 --quitar <camera-ip>}
	cam "$ip" "rm -rf $DIR && /etc/init.d/S95prudynt restart"
	echo "escena: removed from $ip; the sensor profile's values apply again"
	exit 0
fi

copy=${1:?usage: $0 <flash-copy.bin> <camera-ip>}
ip=${2:?usage: $0 <flash-copy.bin> <camera-ip>}
[ "$(stat -c %s "$copy")" = $((16 * 1024 * 1024)) ] || die "$copy is not a 16 MB flash copy"
command -v unsquashfs >/dev/null || die "unsquashfs is missing (squashfs-tools)"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
chmod 700 "$work"
dd if="$copy" of="$work/app.sqfs" bs=64k skip=$((APP_OFFSET / 65536)) count=$((APP_SIZE / 65536)) status=none
[ "$(head -c 4 "$work/app.sqfs")" = hsqs ] || die "no squashfs where the stock app partition should be: not a stock MJSXJ02HL copy?"
unsquashfs -q -no-xattrs -d "$work/app" "$work/app.sqfs" lib/libsceneauto.so local/sensor.ini >/dev/null
ini=$work/app/local/sensor.ini
[ -f "$work/app/lib/libsceneauto.so" ] && [ -f "$ini/config_cfgaccess_hd.ini" ] ||
	die "the copy has no scene_auto (lib/libsceneauto.so, local/sensor.ini)"

mkdir "$work/escena"
cp "$work/app/lib/libsceneauto.so" "$ini"/*.ini "$work/escena/"
# every profile the access file names must be there
for f in $(sed -n 's/^cfg_filename *= *"\([^"]*\)".*/\1/p' "$ini/config_cfgaccess_hd.ini"); do
	[ -f "$work/escena/$f" ] || die "config_cfgaccess_hd.ini names $f, which the copy does not have"
done

# the encoder stays Frigate's: switch those modules off and check it
for f in "$work"/escena/config_product_scene_*.ini; do
	for m in $VENC_MODULES; do
		sed -i -E "s/^([[:space:]]*$m[[:space:]]*=[[:space:]]*)\"[0-9]+\"/\1\"0\"/" "$f"
		! grep -qE "^[[:space:]]*$m[[:space:]]*=[[:space:]]*\"[1-9]" "$f" || die "$(basename "$f"): $m is still on"
	done
done

echo "escena: copying to $ip:$DIR"
tar -C "$work/escena" -cf - . | cam "$ip" "rm -rf $DIR && mkdir -p $DIR && tar -xf - -C $DIR && /etc/init.d/S95prudynt restart"
echo "escena: done; the camera's log says «image tuning: $DIR» once the video is up"
