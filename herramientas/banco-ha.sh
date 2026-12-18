#!/bin/bash
# The agent against a real Home Assistant: a throw-away Home Assistant and a
# test camera on their own Docker network, nothing published, nothing kept.
#
#   herramientas/banco-ha.sh <bench image> [<home assistant image>]
#
# <bench image>: the one banco-agente.sh runs in (gcc, mbedtls, busybox, jct,
# aioesphomeapi). Every container and the network carry the label
# $LABEL (default prueba=burbumara) and go away at the end.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
BENCH=${1:?bench image}; HAIMG=${2:-homeassistant/home-assistant:latest}
REPO=$(cd "$(dirname "$0")/.." && pwd)
N=burbumara-banco-ha-$$
LABEL=${LABEL:-prueba=burbumara}
CFG=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-ha.XXXXXX")
cleanup() {
	# What Home Assistant said about the camera (to read a failure by).
	echo "--- Home Assistant (esphome, zeroconf)"
	docker logs "$N-ha" 2>&1 | sed "s/\x1b\[[0-9;]*m//g" | grep -iE "esphome|zeroconf|burbumara" | grep -iE "esphomelib|burbumara|error|warning|flow" | tail -40
	docker stop "$N-ha" >/dev/null 2>&1
	docker network rm "$N" >/dev/null 2>&1
	# Home Assistant writes as root inside its container.
	docker run --rm --label "$LABEL" -v "$CFG:/c" "$BENCH" sh -c 'rm -rf /c/* /c/.[!.]*' >/dev/null 2>&1
	rmdir "$CFG"
}
trap cleanup EXIT
docker network create --label "$LABEL" "$N" >/dev/null
# Home Assistant tells what it does with the camera (read on a failure).
printf "default_config:\nlogger:\n  default: warning\n  logs:\n    homeassistant.components.esphome: debug\n    homeassistant.components.zeroconf: debug\n" >"$CFG/configuration.yaml"
docker run -d --rm --label "$LABEL" --name "$N-ha" --network "$N" --cpus 2 --memory 1536m \
	-v "$CFG:/config" "$HAIMG" >/dev/null
docker run --rm --label "$LABEL" --name "$N-cam" --network "$N" --cpus 2 --memory 1g \
	-v "$REPO:/repo:ro" -e HA_URL="http://$N-ha:8123" -e BANCO_EJECUTA=/repo/herramientas/banco-ha.py \
	"$BENCH" bash /repo/herramientas/banco-agente.sh /bin/busybox /usr/local/bin/jct
