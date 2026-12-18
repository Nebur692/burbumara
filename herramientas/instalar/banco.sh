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

# case <name> <expected OK|FAIL> <flashcp mode ok|bad-once|bad> <camera: soc/sensor> <image: good|corrupt|missing|nofor>
#      [mtd1 size, hex] [disarm: ok | stuck (rm does nothing either)] [the image is for: soc sensor]
case_() {
	local name=$1 want=$2 mode=$3 soc=${4%/*} sensor=${4#*/} img=$5 mtd=${6:-01000000} disarm=${7:-ok}
	local for=${8:-$soc $sensor}
	local d="$BASE/$name" n="prueba-burbumara-$$-$name"
	CASES=$((CASES + 1))
	mkdir -p "$d/r/sdcard" "$d/r/sbin" "$d/r/proc/jz/sinfo" "$d/r/tmp"
	head -c $SIZE /dev/urandom >"$d/r/mtd1"
	cp "$d/r/mtd1" "$d/original.bin"
	echo "sensor :$sensor" >"$d/r/proc/jz/sinfo/info"
	echo "mtd1: $mtd 00008000 \"all\"" >"$d/r/proc/mtd"
	printf '#!/bin/sh\necho %s\n' "$soc" >"$d/r/sbin/soc"; chmod +x "$d/r/sbin/soc"
	echo "flasher start" >"$d/r/tmp/flasher.log"
	: >"$d/r/sdcard/factory_t31_ZMC6tiIDQN"
	# What else the real card holds (read later by BurbuMara, never by this script).
	: >"$d/r/sdcard/burbumara.conf"; : >"$d/r/sdcard/LEEME.txt"
	head -c $SIZE /dev/urandom >"$d/image.bin"
	case $img in
		good) cp "$d/image.bin" "$d/r/sdcard/IMAGEN.BIN"
			echo "$(sha256sum "$d/image.bin" | cut -d" " -f1)  IMAGEN.BIN $for" >"$d/r/sdcard/IMAGEN.SHA" ;;
		corrupt) cp "$d/image.bin" "$d/r/sdcard/IMAGEN.BIN"
			echo "$(sha256sum "$d/image.bin" | cut -d" " -f1)  IMAGEN.BIN $for" >"$d/r/sdcard/IMAGEN.SHA"
			# Flip one byte (a fixed one could already hold that value: then nothing would be damaged).
			local byte; byte=$(od -An -tu1 -j1000 -N1 "$d/image.bin" | tr -d ' ')
			printf "\\$(printf %03o $(((byte + 1) % 256)))" | dd of="$d/r/sdcard/IMAGEN.BIN" bs=1 seek=1000 conv=notrunc 2>/dev/null
			cmp -s "$d/image.bin" "$d/r/sdcard/IMAGEN.BIN" && echo "  ! $name: the image was not damaged" ;;
		missing) ;;
		nofor) cp "$d/image.bin" "$d/r/sdcard/IMAGEN.BIN"
			echo "$(sha256sum "$d/image.bin" | cut -d" " -f1)  IMAGEN.BIN" >"$d/r/sdcard/IMAGEN.SHA" ;;
	esac
	echo "$mode" >"$d/flashcp-mode"
	sed -e "s#/sdcard#/b/r/sdcard#g" -e "s#/dev/mtd1#/b/r/mtd1#g" -e "s#/sbin/soc#/b/r/sbin/soc#g" \
		-e "s#/proc/jz/sinfo#/b/r/proc/jz/sinfo#g" -e "s#/proc/mtd#/b/r/proc/mtd#g" \
		-e "s#/tmp/flasher.log#/b/r/tmp/flasher.log#g" -e "s#/tmp/flashcp.txt#/b/r/tmp/flashcp.txt#g" \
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
	# The real card (measured 11-12-2026): the flasher's driver takes a new name that starts with an existing
	# one, case aside, for that same file. A rename like that does nothing and says nothing.
	printf '#!/bin/sh\na=$(/bin/busybox basename "$1" | /bin/busybox tr A-Z a-z); b=$(/bin/busybox basename "$2" | /bin/busybox tr A-Z a-z)\ncase "$b" in "$a"*) exit 0;; esac\nexec /bin/busybox mv "$@"\n' >"$d/mv-real"
	printf '#!/bin/sh\nfor a; do case "$a" in *factory_t31_ZMC6tiIDQN) exit 0;; esac; done\nexec /bin/busybox rm "$@"\n' >"$d/rm-noop"
	chmod +x "$d/mv-real" "$d/rm-noop"
	echo "$disarm" >"$d/disarm-mode"
	docker run -d --rm --name "$n" --label prueba=burbumara-banco --cpus 1 --memory 192m -v "$d:/b" "$IMAGE" \
		sh -c 'mkdir -p /cam/bin; while read a; do [ "$a" = flashcp ] || ln -s /bin/busybox /cam/bin/$a; done < /b/applets.txt;
		       cp /b/flashcp /cam/bin/flashcp; m=$(cat /b/disarm-mode);
		       rm /cam/bin/mv; cp /b/mv-real /cam/bin/mv;
		       [ "$m" = stuck ] && { rm /cam/bin/rm; cp /b/rm-noop /cam/bin/rm; };
		       PATH=/cam/bin; export PATH; sh /b/r/sdcard/exec.sh >> /b/r/tmp/flasher.log 2>&1' >/dev/null
	local t=0
	until [ -f "$d/r/reboot" ] || grep -q '^halted' "$d/r/tmp/flasher.log" 2>/dev/null || [ $t -ge 90 ]; do sleep 1; t=$((t + 1)); done
	docker stop -t 1 "$n" >/dev/null 2>&1
	local res; res=$(cat "$d/r/sdcard/BMARA/RESULT.TXT" 2>/dev/null)
	local ok=1 why=""
	[[ "$res" == "RESULT: $want"* ]] || { ok=0; why="$why result;"; }
	if [ "$disarm" = stuck ]; then
		# Could not disarm: it must stay still (a reboot would run the flasher again, in a loop).
		[ -f "$d/r/reboot" ] && { ok=0; why="$why rebooted into a loop;"; }
		grep -q '^halted' "$d/r/tmp/flasher.log" || { ok=0; why="$why did not halt;"; }
		grep -q 'disarm: rm rc=' "$d/r/sdcard/BMARA/LOG.TXT" || { ok=0; why="$why reason not logged;"; }
	else
		[ -f "$d/r/reboot" ] || { ok=0; why="$why no reboot;"; }
		[ -e "$d/r/sdcard/factory_t31_ZMC6tiIDQN" ] && { ok=0; why="$why not disarmed;"; }
	fi
	grep -q '^card: ' "$d/r/sdcard/BMARA/LOG.TXT" || { ok=0; why="$why card mount not logged;"; }
	if grep -q "not found" "$d/r/tmp/flasher.log"; then ok=0; why="$why missing applet;"; fi
	local backup="$d/r/sdcard/BMARA/COPIA.BIN"
	# The backup is made before the image is looked at: every case that gets that far leaves it.
	if [ "$mtd" = 01000000 ] && [ "$disarm" != stuck ]; then
		cmp -s "$d/original.bin" "$backup" || { ok=0; why="$why backup differs from the original flash;"; }
	fi
	if [ "$want" = OK ]; then
		cmp -s "$d/r/mtd1" "$d/image.bin" || { ok=0; why="$why flash is not the image;"; }
	elif [ "$mode" = bad ]; then
		grep -q "autoupdate-full.bin" "$d/r/sdcard/BMARA/RESULT.TXT" || { ok=0; why="$why no recovery hint;"; }
	else
		cmp -s "$d/r/mtd1" "$d/original.bin" || { ok=0; why="$why flash was touched;"; }
	fi
	# The real card's names (measured 11-12-2026): in each folder no name may start with another, case
	# aside, or the flasher's driver writes one over the other. And never a thingino-*.bin: if the script
	# dies, the flasher would write it to the flash with no checks.
	local clash; clash=$(find "$d/r/sdcard" -type d | while read -r dir; do
		ls -A "$dir" | tr A-Z a-z | sort | awk -v d="${dir#$d/r/}" 'NR > 1 && index($0, p) == 1 { print d ": " p " / " $0 } { p = $0 }'
	done)
	[ -n "$clash" ] && { ok=0; why="$why names clash on the card ($clash);"; }
	ls "$d/r/sdcard" | grep -qi '^thingino-' && { ok=0; why="$why thingino-*.bin on the card;"; }
	if [ $ok = 1 ]; then echo "  ✓ $name: $res"
	else echo "  ✗ $name: «$res» (wanted $want):$why"; sed 's/^/      /' "$d/r/tmp/flasher.log" | tail -8; FAILS=$((FAILS + 1)); fi
}

echo "Bench: $(basename "$(dirname "$SCRIPT")")/$(basename "$SCRIPT")"
case_ ok              OK   ok       t31n/jxq03p good
case_ ok-t31l         OK   ok       t31l/jxq03p good
case_ ok-jxq03        OK   ok       t31n/jxq03  good
case_ second-attempt  OK   bad-once t31n/jxq03p good
case_ write-fails     FAIL bad      t31n/jxq03p good
case_ wrong-sensor    FAIL ok       t31n/jxq03  good    01000000 ok "t31n jxq03p"
case_ wrong-soc       FAIL ok       t31l/jxq03p good    01000000 ok "t31n jxq03p"
case_ image-says-not  FAIL ok       t31n/jxq03p nofor
case_ corrupt-image   FAIL ok       t31n/jxq03p corrupt
case_ no-image        FAIL ok       t31n/jxq03p missing
case_ small-flash     FAIL ok       t31n/jxq03p good    00800000
case_ cannot-disarm   FAIL ok       t31n/jxq03p good    01000000 stuck
echo "$FAILS failure(s) in $CASES cases"
rm -r -- "${BASE:?}"
[ "$(docker ps -aq --filter label=prueba=burbumara-banco | wc -l)" = 0 ] || echo "  ! test containers left"
exit $FAILS
