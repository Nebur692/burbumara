#!/bin/bash
# Bench for exec.sh: runs it in a throwaway busybox container whose PATH only holds the applets that the
# camera's flasher really has (applets-flasher.txt), against a fake flash. Run on any Linux host with Docker.
# Banco de exec.sh: lo corre en un contenedor de busybox de usar y tirar cuyo PATH solo tiene las órdenes que
# trae de verdad el flasheador de la cámara (applets-flasher.txt), contra una flash falsa. Se corre en cualquier Linux con Docker.
# Uso: banco.sh [guion]   (por defecto, el exec.sh de al lado)
set -u
AQUI=$(cd "$(dirname "$0")" && pwd)
GUION=${1:-$AQUI/exec.sh}
BASE=${BANCO_DIR:-${TMPDIR:-/tmp}/burbumara-banco-$$}
IMAGEN=busybox:1.36
FALLOS=0

caso() { # $1 = nombre, $2 = bytes de la flash falsa, $3 = resultado esperado (OK|FALLO)
	local nombre=$1 bytes=$2 espera=$3 d="$BASE/$1" n="prueba-burbumara-$$-$1"
	mkdir -p "$d/r/sdcard" "$d/r/sbin" "$d/r/proc/jz/sinfo" "$d/r/tmp"
	head -c "$bytes" /dev/urandom > "$d/r/mtd1"
	echo "sensor :jxq03p" > "$d/r/proc/jz/sinfo/info"
	echo 'mtd1: 01000000 00008000 "all"' > "$d/r/proc/mtd"
	printf '#!/bin/sh\necho t31n\n' > "$d/r/sbin/soc"; chmod +x "$d/r/sbin/soc"
	echo "flasher start" > "$d/r/tmp/flasher.log"
	: > "$d/r/sdcard/factory_t31_ZMC6tiIDQN"
	sed -e "s#/sdcard#/b/r/sdcard#g" -e "s#/dev/mtd1#/b/r/mtd1#g" -e "s#/sbin/soc#/b/r/sbin/soc#g" \
	    -e "s#/proc/jz/sinfo#/b/r/proc/jz/sinfo#g" -e "s#/proc/mtd#/b/r/proc/mtd#g" \
	    -e "s#/tmp/flasher.log#/b/r/tmp/flasher.log#g" \
	    -e "s#^echo wdt > .*#echo REINICIO > /b/r/reinicio#" "$GUION" > "$d/r/sdcard/exec.sh"
	cp "$AQUI/applets-flasher.txt" "$d/applets.txt"
	# Como la tarjeta real (medido el 11-12-2026): un nombre nuevo que empieza por uno que ya existe es ese
	# mismo fichero, así que renombrar «x» a «x.algo» no hace nada y no da error.
	printf '#!/bin/sh\na=$(/bin/busybox basename "$1" | /bin/busybox tr A-Z a-z); b=$(/bin/busybox basename "$2" | /bin/busybox tr A-Z a-z)\ncase "$b" in "$a"*) exit 0;; esac\nexec /bin/busybox mv "$@"\n' > "$d/mv-real"
	chmod +x "$d/mv-real"
	docker run -d --rm --name "$n" --label prueba=burbumara-banco --cpus 1 --memory 128m -v "$d:/b" "$IMAGEN" \
	  sh -c 'mkdir -p /cam/bin; while read a; do ln -s /bin/busybox /cam/bin/$a; done < /b/applets.txt;
	         rm /cam/bin/mv; cp /b/mv-real /cam/bin/mv;
	         PATH=/cam/bin; export PATH; sh /b/r/sdcard/exec.sh >> /b/r/tmp/flasher.log 2>&1' > /dev/null
	local t=0
	until [ -f "$d/r/reinicio" ] || [ $t -ge 60 ]; do sleep 1; t=$((t+1)); done
	docker stop -t 1 "$n" > /dev/null 2>&1
	local res; res=$(cat "$d/r/sdcard/BMARA/RESULT.TXT" 2>/dev/null)
	local ok=1
	[[ "$res" == "RESULTADO: $espera"* ]] || ok=0
	[ -f "$d/r/reinicio" ] || ok=0
	[ -e "$d/r/sdcard/factory_t31_ZMC6tiIDQN" ] && ok=0
	cmp -s "$d/r/mtd1" "$d/r/sdcard/BMARA/COPIA.BIN" || ok=0
	if [ "$espera" = OK ]; then grep -q "^$(sha256sum "$d/r/mtd1" | cut -d" " -f1)  COPIA.BIN" "$d/r/sdcard/BMARA/COPIA.SHA" || ok=0; fi
	if grep -q "not found" "$d/r/tmp/flasher.log"; then ok=0; grep "not found" "$d/r/tmp/flasher.log" | sed 's/^/    /'; fi
	# En cada carpeta, ningún nombre puede empezar por otro (sin mirar mayúsculas): el driver real los confunde.
	local choque; choque=$(find "$d/r/sdcard" -type d | while read -r dir; do
		ls -A "$dir" | tr A-Z a-z | sort | awk 'NR > 1 && index($0, p) == 1 { print p " / " $0 } { p = $0 }'
	done)
	[ -n "$choque" ] && { ok=0; echo "    nombres que chocan: $choque"; }
	if [ $ok = 1 ]; then echo "  ✓ $nombre: $res, desarmado, reinicio pedido, copia idéntica"
	else echo "  ✗ $nombre: «$res» (esperaba $espera)"; FALLOS=$((FALLOS+1)); fi
}

echo "Banco de $(basename "$GUION")"
caso flash16 16777216 OK
caso flash1 1048576 FALLO
echo "$FALLOS fallo(s) de 2 casos"
rm -r "$BASE"
[ "$(docker ps -aq --filter label=prueba=burbumara-banco | wc -l)" = 0 ] || echo "  ! quedan contenedores de prueba"
exit $FALLOS
