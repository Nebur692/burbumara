#!/bin/bash
# Test bench for burbumara-agente, end to end, the way Home Assistant uses it:
# through the ESPHome native API, with aioesphomeapi (Home Assistant's own
# library), and mDNS discovery with zeroconf.
#
#   herramientas/banco-agente.sh <busybox> <jct>
#
# Builds the agent for this machine once per test camera (en, es, placa),
# each with every path moved into a throw-away camera root. Settings go
# through the REAL burbumara-conf (under busybox ash, as on the camera); the
# streamer, the updater and the reboot are stand-ins that only write down
# that they ran. herramientas/banco-agente.py then drives the agents.
# Needs gcc, mbedtls (3.x), curl and python3 with aioesphomeapi.
# Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
BB=${1:?busybox binary}; JCT=${2:?jct binary}
REPO=$(cd "$(dirname "$0")/.." && pwd)
FILES=$REPO/paquetes/burbumara/files
SRC=$REPO/paquetes/burbumara/src
for t in gcc curl python3; do command -v $t >/dev/null || { echo "missing: $t"; exit 2; }; done
python3 -c "import aioesphomeapi, zeroconf" 2>/dev/null || { echo "missing: python3 aioesphomeapi"; exit 2; }
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-agente.XXXXXX")
trap 'rm -r -- "${BASE:?}"' EXIT
. "$REPO/herramientas/raiz-falsa.sh"

# A camera root with the agent built for it. $1 = name, $2 = extra conf lines.
camera() {
	mkroot "$1"; R=$BASE/$1
	mkdir -p "$R/run/burbumara" "$R/run/thingino" "$R/usr"
	printf '%s' "$2" >"$R/etc/burbumara.conf"
	echo "burbumara-$1" >"$R/etc/hostname"
	echo 0.1.0 >"$R/version"
	printf 'IMAGE_NAME="Test camera (T31N)"\n' >"$R/os-release"
	echo day >"$R/run/thingino/daynight_mode"
	printf '{"tag_name": "v0.2.0", "name": "BurbuMara 0.2.0"}' >"$R/latest.json"
	printf '[{"tag_name": "v0.5.0", "prerelease": true}]' >"$R/latest-test.json"
	printf '#!/bin/sh\nexec env -i ROOT=%s PATH=%s/bin %s/bin/sh %s/bin/burbumara-conf "$@"\n' \
		"$R" "$R" "$R" "$R" >"$R/conf-tool"
	# The updater stand-in fails like the real one: its result line, then exit 1.
	echo "2026-12-11T10:00:00Z error 042-001-141-065 the download is damaged (checksum)" >"$R/ota.next"
	printf '#!/bin/sh\necho "ota $*" >>%s/calls\ncat %s/ota.next >%s/ota.last\nsleep 3\nexit 1\n' "$R" "$R" "$R" >"$R/ota"
	printf '#!/bin/sh\necho reboot >>%s/calls\n' "$R" >"$R/reboot"
	chmod +x "$R/conf-tool" "$R/ota" "$R/reboot"
	# The camera's 3.10 kernel has no MemAvailable (measured 11-12-2026).
	printf 'MemTotal:          33724 kB\nMemFree:           14880 kB\nBuffers:            1000 kB\nCached:             2796 kB\nSwapCached:        99999 kB\nShmem:               256 kB\n' >"$R/meminfo"
	# The window camera's Realtek driver puts a percentage where the level
	# goes (48 when the signal was -52 dBm, 17-12-2026): not a dBm.
	printf 'Inter-| sta-|   Quality        |\n face | tus | link level noise |\n    lo: 0000   80.   48.    0.       0      0\n' >"$R/wireless"
	gcc -Os -Wall -Wextra -Werror -Wformat-truncation=2 -I"$SRC" -o "$R/agente" \
		"$SRC/burbumara-agente.c" "$SRC"/esphome/api.c "$SRC"/esphome/pb.c "$SRC"/esphome/noise.c "$SRC"/esphome/mdns.c "$SRC"/esphome/voz.c \
		-DCONF_FILE="\"$R/etc/burbumara.conf\"" -DVERSION_FILE="\"$R/version\"" -DHOSTNAME_FILE="\"$R/etc/hostname\"" \
		-DOS_RELEASE="\"$R/os-release\"" -DCONF_TOOL="\"$R/conf-tool\"" -DOTA_TOOL="\"$R/ota\"" -DOTA_LAST="\"$R/ota.last\"" -DMEMINFO_FILE="\"$R/meminfo\"" \
		-DPRUDYNT_SOCK="\"$R/prudynt.sock\"" -DRUN_DIR="\"$R/run/burbumara\"" \
		-DMODE_FILE="\"$R/run/thingino/daynight_mode\"" -DWIFI_IF='"lo"' -DMDNS_IF='"eth0"' -DMDNS_LOOP=1 \
		-DWIRELESS_FILE="\"$R/wireless\"" -DSD_BLOCK="\"$R/sdblock\"" \
		-DLATEST_URL="\"file://$R/latest.json\"" -DREBOOT_CMD="\"$R/reboot\"" -DFIRST_CHECK=1 \
		-DPLAY_FIFO="\"$R/play\"" -DPLAY_CTRL="\"$R/playctl\"" -DCHIME_FILE="\"$R/timbre.wav\"" -DDING_FILE="\"$R/ding.wav\"" -DPCM_TAP="\"$R/audio_mic.pcm\"" \
		-DLATEST_TEST_URL="\"file://$R/latest-test.json\"" -DRELEASE_BASE="\"https://rel.test/v\"" \
		-lmbedcrypto -lm || { echo "FAIL  build (gcc -Wall -Wextra -Werror)"; exit 1; }
}

camera en ""
camera es "LANGUAGE=es
"
echo "2026-12-10T09:00:00Z ok 0.1.0 installed" >"$BASE/es/ota.last"
camera placa ""
mkdir -p "$BASE/placa/etc/burbumara" "$BASE/placa/sdblock"
printf 'IRLED_PIN=54\nIRLED_PWM=3\nIRLED_PWM_MUX="0x112C006C 2"\nLED_OK_PIN=53\nLED_FAIL_PIN=52\n' >"$BASE/placa/etc/burbumara/placa.conf"
echo "OK    build: no warnings with -Werror"

# Another driver on the same test cameras (banco-ha.py, against a real Home
# Assistant): BANCO_EJECUTA names it.
python3 -I "${BANCO_EJECUTA:-$REPO/herramientas/banco-agente.py}" "$BASE"
