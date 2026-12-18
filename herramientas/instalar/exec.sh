#!/bin/sh
# BurbuMara - install on the Mi Camera 2K (MJSXJ03HL: T31N or T31L, JX-Q03P or JX-Q03) from the microSD.
#
# The factory flasher (factory_t31_ZMC6tiIDQN) runs /sdcard/exec.sh first. This script never returns to
# it: it does the whole job and reboots.
#   1. disarm the flasher (it would run again on every boot) by deleting it; if that fails, stay still
#      instead of rebooting into it again;
#   2. read the model (SoC and sensor);
#   3. back up the whole flash, read the copy back from the card and compare with a second read: always,
#      also when the image turns out to be for another variant (then the trip still leaves the backup);
#   4. check the BurbuMara image: made for this camera's SoC and sensor (written in IMAGEN.SHA next to its
#      sha256: "<sha256>  IMAGEN.BIN <soc> <sensor>"), size and sha256;
#   5. write it straight from the card, read the whole flash back and compare;
#   6. unmount the card and reboot.
# Only applets present in the flasher's busybox are used (see ../solo-copia/applets-flasher.txt).
#
# What the real flasher is like (measured on the first camera, 11-12-2026, see sonda.sh):
#   - about 37 MB of memory, 25 MB free. Reading 16 MiB from the card keeps 16 MiB of cache that is not
#     given back by itself: two big reads in a row and the shell is killed. So the cache is dropped after
#     every big read, and the image is never copied to memory (that alone would not fit).
#   - the card is mounted with the flasher's exfat driver even when it is FAT32, and that driver takes a
#     new name that starts with an existing one for that same file: «x.sha256» overwrites «x», renaming
#     «x» to «x.hecho» does nothing. So every name this script uses is short (8.3) and none starts with
#     another, and the flasher is deleted, not renamed.
#   - if this script dies, the flasher carries on with its own job: it would write
#     thingino-<camera>.bin from the card. The card must never hold a file with that name.
#
# BurbuMara - instalar en la Mi Camera 2K desde la microSD.
# El flasheador de fábrica ejecuta /sdcard/exec.sh primero. Este guion no le devuelve el control: borra el
# flasheador, lee el modelo, copia la flash (siempre) y la relee desde la tarjeta, comprueba que la imagen es
# de la variante de esta cámara (IMAGEN.SHA la lleva junto a su huella) y que está entera, la graba
# desde la tarjeta, relee la flash entera, compara y reinicia. Nombres cortos y sin prefijos comunes, y la
# caché vaciada tras cada lectura grande: así es el flasheador real (ver arriba).
#
# BurbuMara (c) Nebur692 - GPL-2.0

SD=/sdcard
IMG="$SD/IMAGEN.BIN"
IMG_SHA="$SD/IMAGEN.SHA"
FLASH=/dev/mtd1
SIZE=16777216

# Run from RAM, so the card can be unmounted cleanly at the end.
if [ "$BURBUMARA_EN_RAM" != "1" ]; then
	cp "$SD/exec.sh" /tmp/inst.sh
	BURBUMARA_EN_RAM=1 exec sh /tmp/inst.sh
fi

# Everything the installer leaves goes in BMARA/, with short names that do not start with one another.
R="$SD/BMARA"
mkdir -p "$R"
LOG="$R/LOG.TXT"
log() { echo "$*"; echo "$*" >>"$LOG"; sync; }
result() { echo "$*" >"$R/RESULT.TXT"; log "$*"; }
# Give back the cache of a big card read (see above), and log what is free.
drop() { sync; echo 3 >/proc/sys/vm/drop_caches 2>/dev/null; log "mem $1: $(grep -E '^MemFree:' /proc/meminfo)"; }

# finish        reboot (the flasher is disarmed, so the camera boots its own firmware or BurbuMara)
# finish halt   stay still: the flasher could not be disarmed and a reboot would run it again, in a loop
finish() {
	cp /tmp/flasher.log "$R/FLASHER.TXT" 2>/dev/null
	sync
	if umount "$SD"; then echo "umount: OK"
	elif mount -o remount,ro "$SD"; then echo "umount: FAIL, remounted read-only"
	else echo "umount: FAIL"; fi
	if [ "$1" = halt ]; then
		echo "halted: unplug the camera and take the card out"
		while true; do sleep 60; done
	fi
	echo wdt >/proc/jz/reset/reset
	# If the reset did not happen, never fall through to the flasher's own flashcp.
	while true; do sleep 60; done
}

log "burbumara install start (from RAM)"
log "card: $(grep ' /sdcard ' /proc/mounts)"
drop start

# 1. Disarm: delete the flasher (the PC keeps a copy).
F="$SD/factory_t31_ZMC6tiIDQN"
OUT=$(rm -f "$F" 2>&1); RC=$?
sync
if [ -e "$F" ]; then
	log "disarm: rm rc=$RC $OUT"
	ls -la "$SD" >>"$LOG" 2>&1
	result "RESULT: FAIL (could not disarm the flasher; nothing written; the camera stays still instead of looping)"
	finish halt
fi
log "disarm: OK"

# 2. Model.
SOC=$(/sbin/soc -m)
SENSOR=unknown
if grep -q jxq03p /proc/jz/sinfo/info; then SENSOR=jxq03p
elif grep -q jxq03 /proc/jz/sinfo/info; then SENSOR=jxq03; fi
log "soc=$SOC sensor=$SENSOR"
cat /proc/mtd >"$R/MTD.TXT"
cat /proc/jz/sinfo/info >"$R/SENSOR.TXT"
# The whole flash must be ONE device of 16 MiB: the image is written from byte 0.
if ! grep -q '^mtd1: 01000000 ' /proc/mtd; then
	result "RESULT: FAIL (mtd1 is not the whole 16 MiB flash on this flasher; nothing written)"
	finish
fi

# 3. Backup: write it, read it back from the card itself (cache dropped) and compare with a second read.
COPY="$R/COPIA.BIN"
dd if=$FLASH of="$COPY" bs=4096 conv=fsync
drop backup-written
H1=$(sha256sum "$COPY" | cut -d' ' -f1)
drop backup-read
H2=$(dd if=$FLASH bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
T=$(ls -l "$COPY" | awk '{print $5}')
log "backup=$H1 second_read=$H2 bytes=$T"
if [ -z "$H1" ] || [ "$H1" != "$H2" ] || [ "$T" != "$SIZE" ]; then
	result "RESULT: FAIL (the backup is not reliable; nothing written)"
	finish
fi
echo "$H1  COPIA.BIN" >"$R/COPIA.SHA"
log "backup: OK"

# 4. The image.
if [ ! -f "$IMG" ] || [ ! -f "$IMG_SHA" ]; then
	result "RESULT: FAIL (IMAGEN.BIN or IMAGEN.SHA missing; backup done, nothing written)"
	finish
fi
FOR=$(awk 'NR == 1 && NF == 4 { print $3, $4 }' "$IMG_SHA")
log "image for: $FOR"
if [ "$FOR" != "$SOC $SENSOR" ]; then
	result "RESULT: FAIL (the image is for ${FOR:-an unknown variant}, this camera is $SOC $SENSOR; backup done, nothing written)"
	finish
fi
WANT=$(awk 'NR == 1 { print $1 }' "$IMG_SHA")
GOT=$(sha256sum "$IMG" | cut -d' ' -f1)
drop image-read
T=$(ls -l "$IMG" | awk '{print $5}')
log "image=$GOT expected=$WANT bytes=$T"
if [ -z "$WANT" ] || [ "$GOT" != "$WANT" ] || [ "$T" != "$SIZE" ]; then
	result "RESULT: FAIL (the image on the card is damaged; backup done, nothing written)"
	finish
fi

# 5. Write straight from the card (a copy in memory would not fit) and verify.
log "writing flash..."
flashcp -v "$IMG" $FLASH >/tmp/flashcp.txt 2>&1
RC=$?
drop written
H3=$(dd if=$FLASH bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
log "flashcp=$RC readback=$H3"
if [ "$RC" = "0" ] && [ "$H3" = "$WANT" ]; then
	result "RESULT: OK (BurbuMara installed and verified; you can remove the card after the reboot)"
else
	# The flash holds something else than the image: write it once more before giving up.
	log "readback differs: second attempt"
	flashcp -v "$IMG" $FLASH >>/tmp/flashcp.txt 2>&1
	drop written-again
	H3=$(dd if=$FLASH bs=4096 2>/dev/null | sha256sum | cut -d' ' -f1)
	if [ "$H3" = "$WANT" ]; then
		result "RESULT: OK (installed on the second attempt and verified)"
	else
		# The boot loader is written first, so it is most likely Thingino's now, and it flashes
		# autoupdate-full.bin from the card on boot: the way back is the backup under that name.
		result "RESULT: FAIL (flash does not match the image after two attempts. To recover: copy BMARA/COPIA.BIN to the card root as autoupdate-full.bin and power on)"
	fi
fi
cp /tmp/flashcp.txt "$R/FLASHCP.TXT" 2>/dev/null
finish
