#!/bin/bash
# Bench for prepara-sd.sh: every way it must refuse, the three MJSXJ03HL variants, and a card that the
# install exec.sh accepts (variant written in IMAGEN.SHA, no name starting with another one).
# Banco de prepara-sd.sh: cada rechazo, las tres variantes y una tarjeta que el instalador acepta.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
B=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-sd-XXXXXX")
FAILS=0 CASES=0
FL="$B/factory_t31_ZMC6tiIDQN"
# The bench cannot ship the real flasher: it stands in with a file and the script's hash is pointed at it.
head -c 1000 /dev/urandom >"$FL"
sed "s/^FLASHER_SHA=.*/FLASHER_SHA=$(sha256sum "$FL" | cut -d' ' -f1)/" "$HERE/prepara-sd.sh" >"$B/prepara-sd.sh"
cp "$HERE/exec.sh" "$B/exec.sh"

img() { # name size [bad-sha256]
	head -c "$2" /dev/urandom >"$B/$1"
	if [ "${3:-}" = bad ]; then echo "0000  $1" >"$B/$1.sha256"; else (cd "$B" && sha256sum "$1" >"$1.sha256"); fi
}
check() { # name want(OK|FAIL) out image [soc sensor]
	local name=$1 want=$2 out=$3 im=$4 soc=${5:-} sensor=${6:-} got why=""
	CASES=$((CASES + 1))
	if bash "$B/prepara-sd.sh" "$B/$im" "$FL" "$out" Prueba >"$B/log" 2>&1; then got=OK; else got=FAIL; fi
	[ "$got" = "$want" ] || why="$why got $got;"
	if [ "$want" = OK ] && [ "$got" = OK ]; then
		local sha; sha=$(sha256sum "$B/$im" | cut -d' ' -f1)
		[ "$(cat "$out/IMAGEN.SHA")" = "$sha  IMAGEN.BIN $soc $sensor" ] || why="$why IMAGEN.SHA;"
		cmp -s "$out/IMAGEN.BIN" "$B/$im" || why="$why IMAGEN.BIN;"
		cmp -s "$out/exec.sh" "$HERE/exec.sh" || why="$why exec.sh;"
		cmp -s "$out/factory_t31_ZMC6tiIDQN" "$FL" || why="$why flasher;"
		grep -q "$(tr a-z A-Z <<<"$soc")" "$out/LEEME.txt" || why="$why LEEME;"
		# What the install exec.sh reads: field 3 and 4, and only with four fields.
		[ "$(awk 'NR == 1 && NF == 4 { print $3, $4 }' "$out/IMAGEN.SHA")" = "$soc $sensor" ] || why="$why exec.sh would not read the variant;"
		local clash; clash=$(ls -A "$out" | tr A-Z a-z | sort | awk 'NR > 1 && index($0, p) == 1 { print p " / " $0 } { p = $0 }')
		[ -z "$clash" ] || why="$why names clash ($clash);"
		ls "$out" | grep -qi '^thingino-' && why="$why thingino-* on the card;"
	fi
	if [ "$want" = FAIL ] && [ "$out" != "$B/lleno" ] && [ -e "$out" ]; then why="$why left a folder behind;"; fi
	if [ -z "$why" ]; then echo "  ✓ $name: $got"; else echo "  ✗ $name:$why"; sed 's/^/      /' "$B/log"; FAILS=$((FAILS + 1)); fi
}

echo "Bench: instalar/prepara-sd.sh"
img burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.0.bin 16777216
img burbumara-xiaomi_mjsxj03hl_t31l_jxq03p_rtl8189ftv-0.9.0.bin 16777216
img burbumara-xiaomi_mjsxj03hl_t31n_jxq03_rtl8189ftv-0.9.0.bin 16777216
img burbumara-xiaomi_mjsxj02hl_hi3518ev300_rtl8189fs-0.9.0.bin 16777216
img burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.1.bin 8388608
img burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.2.bin 16777216 bad
check t31n-jxq03p   OK   "$B/a" burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.0.bin t31n jxq03p
check t31l-jxq03p   OK   "$B/b" burbumara-xiaomi_mjsxj03hl_t31l_jxq03p_rtl8189ftv-0.9.0.bin t31l jxq03p
check t31n-jxq03    OK   "$B/c" burbumara-xiaomi_mjsxj03hl_t31n_jxq03_rtl8189ftv-0.9.0.bin t31n jxq03
check other-model   FAIL "$B/d" burbumara-xiaomi_mjsxj02hl_hi3518ev300_rtl8189fs-0.9.0.bin
check short-image   FAIL "$B/e" burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.1.bin
check bad-sha256    FAIL "$B/f" burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.2.bin
mkdir -p "$B/lleno"; : >"$B/lleno/algo"
check not-empty     FAIL "$B/lleno" burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.0.bin
head -c 10 /dev/urandom >>"$FL"
check wrong-flasher FAIL "$B/g" burbumara-xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv-0.9.0.bin
echo "$FAILS failure(s) in $CASES cases"
rm -r -- "${B:?}"
exit $FAILS
