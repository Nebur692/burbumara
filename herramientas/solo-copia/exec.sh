#!/bin/sh
# BurbuMara - "solo copia" (backup only) for the Mi Camera 2K (MJSXJ03HL).
# The factory flasher (factory_t31_ZMC6tiIDQN) runs /sdcard/exec.sh BEFORE its own dump and flashcp.
# This script deletes the flasher (so it does not run again), reads the whole flash, reads the copy back
# from the card and compares it with a second read of the flash, and reboots: flashcp never runs and
# nothing is written to the camera.
# What the real flasher is like (measured 11-12-2026, see ../instalar/exec.sh): only the applets in
# applets-flasher.txt; little memory, so the cache is dropped after each big read; and its card driver takes
# a new name that starts with an existing one for that same file, so the names here are short and none
# starts with another, and the flasher is deleted, not renamed (a rename did nothing: that was the loop of
# 10-12-2026).
#
# BurbuMara - «solo copia» para la Mi Camera 2K (MJSXJ03HL).
# El flasheador de fábrica ejecuta /sdcard/exec.sh ANTES de su propia copia y de flashcp. Este guion borra
# el flasheador (para que no vuelva a correr), lee la flash entera, relee la copia desde la tarjeta, la
# compara con una segunda lectura y reinicia: flashcp no llega a ejecutarse y no se escribe nada en la
# cámara. Nombres cortos y sin prefijos comunes, borrar en vez de renombrar y la caché vaciada tras cada
# lectura grande: así es el flasheador real (medido el 11-12-2026).
#
# BurbuMara (c) Nebur692 - GPL-2.0

SD=/sdcard

# Run from RAM, so the card can be unmounted cleanly at the end.
if [ "$BURBUMARA_EN_RAM" != "1" ]; then
	cp "$SD/exec.sh" /tmp/copia.sh
	BURBUMARA_EN_RAM=1 exec sh /tmp/copia.sh
fi

R="$SD/BMARA"
mkdir -p "$R"
echo "burbumara solo-copia start (desde la RAM)"
drop() { sync; echo 3 >/proc/sys/vm/drop_caches 2>/dev/null; }

# Disarm first: the flasher runs on every boot while this file exists.
rm -f "$SD/factory_t31_ZMC6tiIDQN"
sync
if [ -e "$SD/factory_t31_ZMC6tiIDQN" ]; then
	echo "desarme: FALLO (el fichero sigue)"
	echo "RESULTADO: FALLO (no se pudo desarmar el flasheador; la cámara se queda quieta en vez de entrar en bucle)" >"$R/RESULT.TXT"
	cp /tmp/flasher.log "$R/FLASHER.TXT"
	sync
	umount "$SD" || mount -o remount,ro "$SD"
	echo "parada: desenchufa la cámara y saca la tarjeta"
	while true; do sleep 60; done
fi
echo "desarme: OK"

SOC=$(/sbin/soc -m)
SENSOR=desconocido
if grep -q jxq03p /proc/jz/sinfo/info; then
	SENSOR=jxq03p
elif grep -q jxq03 /proc/jz/sinfo/info; then
	SENSOR=jxq03
fi
echo "soc=$SOC sensor=$SENSOR"
cat /proc/mtd >"$R/MTD.TXT"
cat /proc/jz/sinfo/info >"$R/SENSOR.TXT"

COPIA="$R/COPIA.BIN"
dd if=/dev/mtd1 of="$COPIA" bs=4096 conv=fsync
echo "dd=$?"
drop
H1=$(sha256sum "$COPIA" | cut -d' ' -f1)
drop
H2=$(dd if=/dev/mtd1 bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
TAM=$(ls -l "$COPIA" | awk '{print $5}')
echo "copia=$H1 segunda_lectura=$H2 bytes=$TAM soc=$SOC sensor=$SENSOR"
if [ -n "$H1" ] && [ "$H1" = "$H2" ] && [ "$TAM" = "16777216" ]; then
	echo "$H1  COPIA.BIN (xiaomi_mjsxj03hl_${SOC}_${SENSOR})" >"$R/COPIA.SHA"
	echo "RESULTADO: OK" >"$R/RESULT.TXT"
else
	echo "RESULTADO: FALLO (lecturas distintas o tamaño raro)" >"$R/RESULT.TXT"
fi

cp /tmp/flasher.log "$R/FLASHER.TXT"
sync
if umount "$SD"; then
	echo "umount: OK"
elif mount -o remount,ro "$SD"; then
	echo "umount: FALLO, remontada en solo lectura"
else
	echo "umount: FALLO"
fi
echo wdt > /proc/jz/reset/reset
# If the watchdog reset did not happen, never fall through to flashcp: wait here forever.
# Si el reinicio no ocurre, no seguir hacia flashcp: esperar aquí.
while true; do sleep 60; done
