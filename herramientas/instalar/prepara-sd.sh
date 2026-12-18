#!/bin/bash
# Fill a folder with what the install microSD of a Mi Camera 2K (MJSXJ03HL) holds, from a built image.
# The variant (SoC and sensor) is read from the image name and written into IMAGEN.SHA, where exec.sh checks
# it against the camera before writing anything. burbumara.conf is not made here: it holds passwords, so it
# is written by hand from paquetes/burbumara/files/burbumara.conf.example.
#
#   herramientas/instalar/prepara-sd.sh <burbumara-xiaomi_mjsxj03hl_<soc>_<sensor>_<wifi>-<version>.bin>
#                                       <factory_t31_ZMC6tiIDQN> <empty or new folder> [camera name]
#
# Rellena una carpeta con lo que lleva la microSD de instalación de una Mi Camera 2K a partir de una imagen
# compilada. La variante sale del nombre de la imagen y va en IMAGEN.SHA, que exec.sh compara con la cámara
# antes de escribir nada. burbumara.conf no se hace aquí (lleva contraseñas): se escribe a mano.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
FLASHER_SHA=77ee458d01e75a3d9134bf9ef39c79126085e40b49d6b9fc03191530213f4fb8
SIZE=16777216

[ $# -ge 3 ] || { sed -n '7,8p' "$0" | sed 's/^#   //' >&2; exit 2; }
IMG=$1 FLASHER=$2 OUT=$3 NAME=${4:-}

die() { echo "prepara-sd: $*" >&2; exit 1; }
[[ $(basename "$IMG") =~ ^burbumara-xiaomi_mjsxj03hl_(t31[a-z]+)_(jxq03p?)_[a-z0-9]+-[0-9.]+\.bin$ ]] ||
	die "$(basename "$IMG"): not a BurbuMara image for the MJSXJ03HL"
SOC=${BASH_REMATCH[1]} SENSOR=${BASH_REMATCH[2]}
[ "$(stat -c %s "$IMG")" = $SIZE ] || die "$IMG is not a full 16 MiB image"
SHA=$(sha256sum "$IMG" | cut -d' ' -f1)
# The published image comes with its .sha256: the copy must be the one that was published.
if [ -f "$IMG.sha256" ]; then
	[ "$(cut -d' ' -f1 "$IMG.sha256")" = "$SHA" ] || die "$IMG does not match its .sha256"
fi
[ "$(sha256sum "$FLASHER" | cut -d' ' -f1)" = $FLASHER_SHA ] || die "$FLASHER is not the known factory flasher"
if [ -e "$OUT" ] && [ -n "$(ls -A "$OUT")" ]; then die "$OUT is not empty"; fi

mkdir -p "$OUT"
cp "$FLASHER" "$OUT/factory_t31_ZMC6tiIDQN"
cp "$HERE/exec.sh" "$OUT/exec.sh"
cp "$IMG" "$OUT/IMAGEN.BIN"
echo "$SHA  IMAGEN.BIN $SOC $SENSOR" >"$OUT/IMAGEN.SHA"
SOC_UP=$(tr a-z A-Z <<<"$SOC") SENSOR_UP=$(tr a-z A-Z <<<"$SENSOR" | sed 's/^JXQ/JX-Q/')
cat >"$OUT/LEEME.txt" <<EOF
BurbuMara - tarjeta de INSTALACIÓN${NAME:+ de la cámara $NAME} (Mi 2K, $SOC_UP + $SENSOR_UP)
$(printf '=%.0s' {1..72})

Tarjeta: microSD de 32 GB o menos, formateada en FAT32 con tabla MBR (formato
rápido) y vacía. Copia en su RAÍZ (no dentro de una carpeta) estos ficheros,
con estos nombres exactos:

  factory_t31_ZMC6tiIDQN   flasheador de fábrica (${FLASHER_SHA:0:8}…)
  exec.sh                  instalador de BurbuMara
  IMAGEN.BIN               imagen completa, 16 MiB (${SHA:0:8}…)
  IMAGEN.SHA               su huella y su variante: el instalador las comprueba
  burbumara.conf           WiFi, RTSP, Home Assistant… (lleva contraseñas)
  LEEME.txt                esto

Nombres cortos a propósito: el flasheador de la cámara confunde un nombre que
empieza igual que otro. Nunca pongas en la tarjeta un fichero «thingino-…».

Pasos:
  1. Cámara DESENCHUFADA. Mete la tarjeta y enchúfala.
  2. Déjala 10 minutos sin tocarla ni desenchufarla. Hace sola, por este orden:
     - borra el flasheador de la tarjeta (para que no se repita);
     - copia la flash entera, la relee desde la tarjeta y la compara con una
       segunda lectura (sin copia buena, no escribe nada);
     - comprueba que la imagen es para una $SOC_UP con sensor $SENSOR_UP (si la
       cámara es de otra variante, se queda solo con la copia y no escribe nada)
       y que está entera; la graba; relee la flash entera y compara;
     - reinicia ya con BurbuMara, que aplica burbumara.conf y lo borra.
  3. Avisa a NAS-Firmware. Si no se ve en la red, desenchúfala, saca la tarjeta
     y llévala al PC: el resultado está en BMARA/RESULT.TXT y la copia de la
     flash en BMARA/COPIA.BIN (guárdala: es la vuelta al firmware de fábrica).
  Si no pudiera borrar el flasheador, se queda quieta (sin bucle) y sin escribir
  nada: desenchúfala y lleva la tarjeta al PC.
EOF
echo "$OUT: $SOC $SENSOR, image ${SHA:0:12}. Missing: burbumara.conf (by hand, it holds passwords)."
