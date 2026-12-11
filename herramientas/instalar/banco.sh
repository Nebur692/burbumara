#!/bin/bash
# Bench for the install exec.sh: runs it in a throwaway busybox container whose PATH only holds the applets
# the camera's flasher really has (../solo-copia/applets-flasher.txt), against a fake 16 MiB flash.
# flashcp needs a real MTD device, so a stand-in writes the fake flash; it can be told to fail.
# Banco del exec.sh de instalar: contenedor busybox con solo las órdenes del flasheador y flash falsa.
#
#   herramientas/instalar/banco.sh [script]
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SCRIPT=${1:-$HERE/exec.sh}
BASE=${BANCO_DIR:-${TMPDIR:-/tmp}/burbumara-banco-instalar-$$}
IMAGE=busybox:1.36
SIZE=16777216
FAILS=0; CASES=0

# case <name> <expected OK|FAIL> <flashcp mode ok|bad-once|bad> <sensor> <image: good|corrupt|missing> [mtd1 size, hex]
case_() {
	local name=$1 want=$2 mode=$3 sensor=$4 img=$5 mtd=${6:-01000000}
	local d="$BASE/$name" n="prueba-burbumara-$$-$name"
	CASES=$((CASES + 1))
	mkdir -p "$d/r/sdcard" "$d/r/sbin" "$d/r/proc/jz/sinfo" "$d/r/tmp"
	head -c $SIZE /dev/urandom >"$d/r/mtd1"
	cp "$d/r/mtd1" "$d/original.bin"
	echo "sensor :$sensor" >"$d/r/proc/jz/sinfo/info"
	echo "mtd1: $mtd 00008000 \"all\"" >"$d/r/proc/mtd"
	printf '#!/bin/sh\necho t31n\n' >"$d/r/sbin/soc"; chmod +x "$d/r/sbin/soc"
	echo "flasher start" >"$d/r/tmp/flasher.log"
	: >"$d/r/sdcard/factory_t31_ZMC6tiIDQN"
	head -c $SIZE /dev/urandom >"$d/image.bin"
	case $img in
		good) cp "$d/image.bin" "$d/r/sdcard/burbumara-mi2k.bin"
			echo "$(sha256sum "$d/image.bin" | cut -d' ' -f1)  burbumara-mi2k.bin" >"$d/r/sdcard/burbumara-mi2k.bin.sha256" ;;
		corrupt) cp "$d/image.bin" "$d/r/sdcard/burbumara-mi2k.bin"
			echo "$(sha256sum "$d/image.bin" | cut -d' ' -f1)  burbumara-mi2k.bin" >"$d/r/sdcard/burbumara-mi2k.bin.sha256"
			printf 'X' | dd of="$d/r/sdcard/burbumara-mi2k.bin" bs=1 seek=1000 conv=notrunc 2>/dev/null ;;
		missing) ;;
	esac
	echo "$mode" >"$d/flashcp-mode"
	sed -e "s#/sdcard#/b/r/sdcard#g" -e "s#/dev/mtd1#/b/r/mtd1#g" -e "s#/sbin/soc#/b/r/sbin/soc#g" \
		-e "s#/proc/jz/sinfo#/b/r/proc/jz/sinfo#g" -e "s#/proc/mtd#/b/r/proc/mtd#g" \
		-e "s#/tmp/flasher.log#/b/r/tmp/flasher.log#g" -e "s#/tmp/burbumara#/b/r/tmp/burbumara#g" \
		-e "s#^\techo wdt >/proc/jz/reset/reset#\techo REBOOT >/b/r/reboot#" "$SCRIPT" >"$d/r/sdcard/exec.sh"
	grep -q '/b/r/reboot' "$d/r/sdcard/exec.sh" || { echo "  ✗ $name: the bench could not hook the reboot line"; FAILS=$((FAILS + 1)); return; }
	cp "$HERE/../solo-copia/applets-flasher.txt" "$d/applets.txt"
	# flashcp stand-in (the real one needs an MTD device): ok, bad-once (corrupts the first write), bad.
	cat >"$d/flashcp" <<-'EOF'
	#!/bin/sh
	src=$2; dst=$3; m=$(cat /b/flashcp-mode)
	if [ "$m" = bad ] || { [ "$m" = bad-once ] && [ ! -e /b/flashcp-done ]; }; then
		: >/b/flashcp-done
		dd if="$src" of="$dst" bs=4096 count=100 conv=notrunc 2>/dev/null
		echo "flashcp: verify failed"; exit 1
	fi
	dd if="$src" of="$dst" bs=4096 conv=notrunc 2>/dev/null; echo "flashcp: ok"
	EOF
	chmod +x "$d/flashcp"
	docker run -d --rm --name "$n" --label prueba=burbumara-banco --cpus 1 --memory 192m -v "$d:/b" "$IMAGE" \
		sh -c 'mkdir -p /cam/bin; while read a; do [ "$a" = flashcp ] || ln -s /bin/busybox /cam/bin/$a; done < /b/applets.txt;
		       cp /b/flashcp /cam/bin/flashcp; PATH=/cam/bin; export PATH; sh /b/r/sdcard/exec.sh >> /b/r/tmp/flasher.log 2>&1' >/dev/null
	local t=0
	until [ -f "$d/r/reboot" ] || [ $t -ge 90 ]; do sleep 1; t=$((t + 1)); done
	docker stop -t 1 "$n" >/dev/null 2>&1
	local res; res=$(cat "$d/r/sdcard/burbumara/resultado.txt" 2>/dev/null)
	local ok=1 why=""
	[[ "$res" == "RESULT: $want"* ]] || { ok=0; why="$why result;"; }
	[ -f "$d/r/reboot" ] || { ok=0; why="$why no reboot;"; }
	[ -e "$d/r/sdcard/factory_t31_ZMC6tiIDQN" ] && { ok=0; why="$why not disarmed;"; }
	if grep -q "not found" "$d/r/tmp/flasher.log"; then ok=0; why="$why missing applet;"; fi
	local backup="$d/r/sdcard/burbumara/xiaomi_mjsxj03hl_t31n_${sensor}.bin"
	if [ "$sensor" = jxq03p ] && [ "$mtd" = 01000000 ]; then
		cmp -s "$d/original.bin" "$backup" || { ok=0; why="$why backup differs from the original flash;"; }
	fi
	if [ "$want" = OK ]; then
		cmp -s "$d/r/mtd1" "$d/image.bin" || { ok=0; why="$why flash is not the image;"; }
	elif [ "$mode" = bad ]; then
		grep -q "autoupdate-full.bin" "$d/r/sdcard/burbumara/resultado.txt" || { ok=0; why="$why no recovery hint;"; }
	else
		cmp -s "$d/r/mtd1" "$d/original.bin" || { ok=0; why="$why flash was touched;"; }
	fi
	[ -e "$d/r/tmp/burbumara.bin" ] && [ "$want" = OK ] && { ok=0; why="$why image left in RAM;"; }
	if [ $ok = 1 ]; then echo "  ✓ $name: $res"
	else echo "  ✗ $name: «$res» (wanted $want):$why"; sed 's/^/      /' "$d/r/tmp/flasher.log" | tail -8; FAILS=$((FAILS + 1)); fi
}

echo "Bench: $(basename "$(dirname "$SCRIPT")")/$(basename "$SCRIPT")"
case_ ok              OK   ok       jxq03p good
case_ second-attempt  OK   bad-once jxq03p good
case_ write-fails     FAIL bad      jxq03p good
case_ wrong-sensor    FAIL ok       jxq03  good
case_ corrupt-image   FAIL ok       jxq03p corrupt
case_ no-image        FAIL ok       jxq03p missing
case_ small-flash     FAIL ok       jxq03p good    00800000
echo "$FAILS failure(s) in $CASES cases"
rm -r -- "${BASE:?}"
[ "$(docker ps -aq --filter label=prueba=burbumara-banco | wc -l)" = 0 ] || echo "  ! test containers left"
exit $FAILS
