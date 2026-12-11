#!/bin/sh
# BurbuMara - probe for the factory flasher: measures, writes NOTHING to the flash, reboots into the
# camera's own firmware. Put it on the card as exec.sh, next to factory_t31_ZMC6tiIDQN and IMAGEN.BIN.
# Everything it prints lands in the flasher's own /tmp/flasher.log, which the flasher copies to the
# card even if this script is killed; it also leaves SONDA.TXT.
#
# BurbuMara - sonda para el flasheador de fábrica: mide, NO escribe en la flash y reinicia con el
# firmware de la cámara. Va en la tarjeta como exec.sh, junto al flasheador e IMAGEN.BIN.
#
# BurbuMara (c) Nebur692 - GPL-2.0

SD=/sdcard
if [ "$SONDA_EN_RAM" != "1" ]; then
	cp "$SD/exec.sh" /tmp/sonda.sh
	SONDA_EN_RAM=1 exec sh /tmp/sonda.sh
fi

mem() { echo "== mem $1"; grep -E '^(MemTotal|MemFree|MemAvailable|Buffers|Cached|Shmem|Slab|Committed_AS):' /proc/meminfo; }

echo "== probe start"
# Disarm first (delete: on this card a rename did nothing), so the reboot goes to the camera's firmware.
rm -f "$SD/factory_t31_ZMC6tiIDQN"; sync
if [ -e "$SD/factory_t31_ZMC6tiIDQN" ]; then echo "disarm: FAIL"; else echo "disarm: OK"; fi

mem start
echo "== cmdline"; cat /proc/cmdline
echo "== mounts"; cat /proc/mounts
echo "== filesystems"; cat /proc/filesystems
echo "== tmp"; df /tmp 2>&1
echo "== processes"; ps
echo "== card"; ls -la "$SD"

# Names: does this mount tell apart names that share their first 8 characters?
echo "== names"
mkdir -p "$SD/PRUEBA"
echo uno >"$SD/PRUEBA/nombre-largo-1.txt"
echo dos >"$SD/PRUEBA/nombre-largo-1.txt.sha256"
echo tres >"$SD/PRUEBA/nombre-largo-2.txt"
echo cuatro >"$SD/PRUEBA/CORTO.TXT"
echo cinco >"$SD/PRUEBA/CORTO.SHA"
sync
ls -la "$SD/PRUEBA"
for f in nombre-largo-1.txt nombre-largo-1.txt.sha256 nombre-largo-2.txt CORTO.TXT CORTO.SHA; do
	echo "$f -> $(cat "$SD/PRUEBA/$f" 2>&1)"
done
mv "$SD/PRUEBA/CORTO.TXT" "$SD/PRUEBA/OTRO.TXT"; echo "mv short rc=$?"
mv "$SD/PRUEBA/nombre-largo-2.txt" "$SD/PRUEBA/nombre-largo-2.txt.hecho"; echo "mv long rc=$?"
sync; ls -la "$SD/PRUEBA"

# Memory while reading 16 MiB from the card and from the flash.
mem before-card-hash
echo "card image: $(sha256sum "$SD/IMAGEN.BIN" 2>&1)"
mem after-card-hash
echo 3 >/proc/sys/vm/drop_caches; echo "drop_caches rc=$?"
mem after-drop
echo "flash: $(dd if=/dev/mtd1 bs=4096 2>/dev/null | sha256sum)"
mem after-flash-hash

echo "== probe end"
cp /tmp/flasher.log "$SD/SONDA.TXT" 2>&1
sync
umount "$SD" 2>&1 || mount -o remount,ro "$SD" 2>&1
echo wdt >/proc/jz/reset/reset
while true; do sleep 60; done
