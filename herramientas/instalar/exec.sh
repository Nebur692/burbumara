#!/bin/sh
# BurbuMara - install on the Mi Camera 2K (MJSXJ03HL, T31N + JX-Q03P) from the microSD.
#
# The factory flasher (factory_t31_ZMC6tiIDQN) runs /sdcard/exec.sh first. This script never returns to
# it: it does the whole job and reboots.
#   1. disarm the flasher (it would run again on every boot);
#   2. check the camera is the right model;
#   3. back up the whole flash twice and compare: no good backup, no install;
#   4. check the BurbuMara image (size and sha256);
#   5. write it, read the whole flash back and compare;
#   6. unmount the card and reboot.
# Only applets present in the flasher's busybox are used (see ../solo-copia/applets-flasher.txt).
#
# BurbuMara - instalar en la Mi Camera 2K desde la microSD.
# El flasheador de fábrica ejecuta /sdcard/exec.sh primero. Este guion no le devuelve el control: hace todo
# el trabajo y reinicia: desarma el flasheador, comprueba el modelo, copia la flash dos veces y compara (sin
# copia buena no se instala), comprueba la imagen, la graba, relee la flash entera, compara y reinicia.
#
# BurbuMara (c) Nebur692 - GPL-2.0

SD=/sdcard
IMG="$SD/burbumara-mi2k.bin"
FLASH=/dev/mtd1
SIZE=16777216

# Run from RAM, so the card can be unmounted cleanly at the end.
if [ "$BURBUMARA_EN_RAM" != "1" ]; then
	cp "$SD/exec.sh" /tmp/burbumara-exec.sh
	BURBUMARA_EN_RAM=1 exec sh /tmp/burbumara-exec.sh
fi

R="$SD/burbumara"
mkdir -p "$R"
LOG="$R/instalar.log"
log() { echo "$*"; echo "$*" >>"$LOG"; sync; }
result() { echo "$*" >"$R/resultado.txt"; log "$*"; }

finish() {
	cp /tmp/flasher.log "$R/flasher.log" 2>/dev/null
	sync
	if umount "$SD"; then echo "umount: OK"
	elif mount -o remount,ro "$SD"; then echo "umount: FAIL, remounted read-only"
	else echo "umount: FAIL"; fi
	echo wdt >/proc/jz/reset/reset
	# If the reset did not happen, never fall through to the flasher's own flashcp.
	while true; do sleep 60; done
}

log "burbumara install start (from RAM)"

# 1. Disarm.
mv "$SD/factory_t31_ZMC6tiIDQN" "$SD/factory_t31_ZMC6tiIDQN.hecho"
sync
if [ -e "$SD/factory_t31_ZMC6tiIDQN" ]; then
	result "RESULT: FAIL (could not disarm the flasher; nothing written)"
	finish
fi
log "disarm: OK"

# 2. Model.
SOC=$(/sbin/soc -m)
SENSOR=unknown
if grep -q jxq03p /proc/jz/sinfo/info; then SENSOR=jxq03p
elif grep -q jxq03 /proc/jz/sinfo/info; then SENSOR=jxq03; fi
log "soc=$SOC sensor=$SENSOR"
cat /proc/mtd >"$R/mtd.txt"
cat /proc/jz/sinfo/info >"$R/sensor.txt"
if [ "$SOC" != "t31n" ] || [ "$SENSOR" != "jxq03p" ]; then
	result "RESULT: FAIL (this image is for T31N + JX-Q03P, this camera is $SOC + $SENSOR; nothing written)"
	finish
fi

# The whole flash must be ONE device of 16 MiB: the image is written from byte 0.
if ! grep -q '^mtd1: 01000000 ' /proc/mtd; then
	result "RESULT: FAIL (mtd1 is not the whole 16 MiB flash on this flasher; nothing written)"
	finish
fi

# 3. Backup, read twice.
NAME="xiaomi_mjsxj03hl_${SOC}_${SENSOR}.bin"
COPY="$R/$NAME"
dd if=$FLASH of="$COPY" bs=4096 conv=fsync
sync
H1=$(sha256sum "$COPY" | cut -d' ' -f1)
H2=$(dd if=$FLASH bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
T=$(ls -l "$COPY" | awk '{print $5}')
log "backup=$H1 second_read=$H2 bytes=$T"
if [ -z "$H1" ] || [ "$H1" != "$H2" ] || [ "$T" != "$SIZE" ]; then
	result "RESULT: FAIL (the backup is not reliable; nothing written)"
	finish
fi
echo "$H1  $NAME" >"$COPY.sha256"
log "backup: OK"

# 4. The image.
if [ ! -f "$IMG" ] || [ ! -f "$IMG.sha256" ]; then
	result "RESULT: FAIL (burbumara-mi2k.bin or its .sha256 missing; backup done, nothing written)"
	finish
fi
WANT=$(cut -d' ' -f1 "$IMG.sha256")
GOT=$(sha256sum "$IMG" | cut -d' ' -f1)
T=$(ls -l "$IMG" | awk '{print $5}')
log "image=$GOT expected=$WANT bytes=$T"
if [ -z "$WANT" ] || [ "$GOT" != "$WANT" ] || [ "$T" != "$SIZE" ]; then
	result "RESULT: FAIL (the image on the card is damaged; backup done, nothing written)"
	finish
fi
# Copy to RAM first: no card reads while the flash is being written.
cp "$IMG" /tmp/burbumara.bin
GOT=$(sha256sum /tmp/burbumara.bin | cut -d' ' -f1)
if [ "$GOT" != "$WANT" ]; then
	result "RESULT: FAIL (image changed while copying to RAM; backup done, nothing written)"
	finish
fi

# 5. Write and verify.
log "writing flash..."
flashcp -v /tmp/burbumara.bin $FLASH >>"$LOG" 2>&1
RC=$?
sync
H3=$(dd if=$FLASH bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
log "flashcp=$RC readback=$H3"
if [ "$RC" = "0" ] && [ "$H3" = "$WANT" ]; then
	result "RESULT: OK (BurbuMara installed and verified; you can remove the card after the reboot)"
else
	# The flash holds something else than the image: write it once more before giving up.
	log "readback differs: second attempt"
	flashcp -v /tmp/burbumara.bin $FLASH >>"$LOG" 2>&1
	H3=$(dd if=$FLASH bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
	if [ "$H3" = "$WANT" ]; then
		result "RESULT: OK (installed on the second attempt and verified)"
	else
		# The boot loader is written first, so it is most likely Thingino's now, and it flashes
		# autoupdate-full.bin from the card on boot: the way back is the backup under that name.
		result "RESULT: FAIL (flash does not match the image after two attempts. To recover: copy burbumara/$NAME to the card root as autoupdate-full.bin and power on)"
	fi
fi
rm -f /tmp/burbumara.bin
finish
