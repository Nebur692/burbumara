#!/bin/sh
# BurbuMara - "solo copia" (backup only) for the Mi Camera 2K (MJSXJ03HL).
# The factory flasher (factory_t31_ZMC6tiIDQN) runs /sdcard/exec.sh BEFORE its own dump and flashcp.
# This script reads the whole flash twice, keeps the copy on the card and reboots, so flashcp never runs:
# nothing is written to the camera.
# Only applets present in the flasher's busybox may be used (see applets-flasher.txt): no wc, no basename.
# BurbuMara - «solo copia» para la Mi Camera 2K (MJSXJ03HL).
# El flasheador de fábrica ejecuta /sdcard/exec.sh ANTES de su propia copia y de flashcp.
# Este guion lee la flash entera dos veces, deja la copia en la tarjeta y reinicia: flashcp no llega a
# ejecutarse y en la cámara no se escribe nada.
# Solo se pueden usar las órdenes del busybox del flasheador (ver applets-flasher.txt): ni wc ni basename.

SD=/sdcard

# Run from RAM: while the shell reads this file from the card, the card cannot be unmounted, and without
# a clean unmount the disarm below was lost (10-12-2026: the camera looped).
# Correr desde la RAM: mientras la shell lee este fichero de la tarjeta, no se puede desmontar, y sin un
# desmontaje limpio el desarme se perdía (10-12-2026: la cámara entró en bucle).
if [ "$BURBUMARA_EN_RAM" != "1" ]; then
	cp "$SD/exec.sh" /tmp/burbumara-exec.sh
	BURBUMARA_EN_RAM=1 exec sh /tmp/burbumara-exec.sh
fi

R="$SD/burbumara"
mkdir -p "$R"
echo "burbumara solo-copia start (desde la RAM)"

# Disarm first: the flasher runs on every boot while this file exists (its own mv is commented out).
# Primero desarmar: el flasheador se ejecuta en cada arranque mientras exista este fichero.
mv "$SD/factory_t31_ZMC6tiIDQN" "$SD/factory_t31_ZMC6tiIDQN.hecho"
sync
if [ -e "$SD/factory_t31_ZMC6tiIDQN" ]; then
	echo "desarme: FALLO (el fichero sigue)"
else
	echo "desarme: OK"
fi

SOC=$(/sbin/soc -m)
SENSOR=desconocido
if grep -q jxq03p /proc/jz/sinfo/info; then
	SENSOR=jxq03p
elif grep -q jxq03 /proc/jz/sinfo/info; then
	SENSOR=jxq03
fi
echo "soc=$SOC sensor=$SENSOR"
cat /proc/mtd > "$R/mtd.txt"
cat /proc/jz/sinfo/info > "$R/sensor.txt"

NOMBRE="xiaomi_mjsxj03hl_${SOC}_${SENSOR}.bin"
COPIA="$R/$NOMBRE"
dd if=/dev/mtd1 of="$COPIA" bs=4096 conv=fsync
echo "dd=$?"
sync
H1=$(sha256sum "$COPIA" | cut -d' ' -f1)
H2=$(dd if=/dev/mtd1 bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
TAM=$(ls -l "$COPIA" | awk '{print $5}')
echo "copia=$H1 segunda_lectura=$H2 bytes=$TAM"
if [ -n "$H1" ] && [ "$H1" = "$H2" ] && [ "$TAM" = "16777216" ]; then
	echo "$H1  $NOMBRE" > "$COPIA.sha256"
	echo "RESULTADO: OK" > "$R/resultado.txt"
else
	echo "RESULTADO: FALLO (lecturas distintas o tamano raro)" > "$R/resultado.txt"
fi

cp /tmp/flasher.log "$R/flasher.log"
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
