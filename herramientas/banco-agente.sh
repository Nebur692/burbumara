#!/bin/bash
# Test bench for burbumara-agente, end to end, the way Home Assistant uses it.
#
#   herramientas/banco-agente.sh <busybox> <jct>
#
# Builds the agent for this machine with every path moved into a throw-away
# camera root, starts a real mosquitto broker on localhost, and drives the
# agent through MQTT like Home Assistant does. Settings go through the REAL
# burbumara-conf (under busybox ash, as on the camera); the streamer, the
# updater and the reboot are stand-ins that only write down that they ran.
# Needs gcc, mosquitto, mosquitto_sub/pub, curl and python3.
# Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
BB=${1:?busybox binary}; JCT=${2:?jct binary}
REPO=$(cd "$(dirname "$0")/.." && pwd)
FILES=$REPO/paquetes/burbumara/files
SRC=$REPO/paquetes/burbumara/src/burbumara-agente.c
for t in gcc mosquitto mosquitto_sub mosquitto_pub curl python3; do
	command -v $t >/dev/null || { echo "missing: $t"; exit 2; }
done
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-agente.XXXXXX")
PORT=$((20000 + $$ % 20000))
PIDS=""
cleanup() { for p in $PIDS $(cat "$BASE"/*/daemons 2>/dev/null); do kill "$p" 2>/dev/null; done; wait 2>/dev/null; rm -r -- "${BASE:?}"; }
trap cleanup EXIT
. "$REPO/herramientas/raiz-falsa.sh"

broker() {
	mosquitto -p $PORT >"$BASE/broker.log" 2>&1 &
	BROKER=$!; PIDS="$PIDS $BROKER"
	for _ in $(seq 50); do mosquitto_sub -p $PORT -t x -W 1 -C 1 >/dev/null 2>&1; [ $? = 27 ] && return; sleep 0.1; done
}
get() { mosquitto_sub -p $PORT -t "$1" -C 1 -W 3 2>/dev/null; } # retained value
put() { mosquitto_pub -p $PORT -t "$1" -m "$2"; }
field() { get "$1" | python3 -c "import sys,json; v=json.load(sys.stdin).get('$2'); print('' if v is None else v)" 2>/dev/null; }
until_() { # until_ <seconds> <condition>: a condition, never a fixed wait
	for _ in $(seq $(($1 * 10))); do eval "$2" && return 0; sleep 0.1; done; return 1
}

# A camera root with the agent built for it. $1 = name, $2 = extra conf lines.
camera() {
	mkroot "$1"; R=$BASE/$1
	mkdir -p "$R/run/burbumara" "$R/run/thingino" "$R/usr"
	printf 'MQTT_HOST=127.0.0.1\nMQTT_PORT=%s\n%s' "$PORT" "$2" >"$R/etc/burbumara.conf"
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
	# The window camera's Realtek driver puts a percentage where the level
	# goes (48 when the signal was -52 dBm, 17-12-2026): not a dBm.
	printf 'Inter-| sta-|   Quality        |\n face | tus | link level noise |\n    lo: 0000   80.   48.    0.       0      0\n' >"$R/wireless"
	printf 'MemTotal:          33724 kB\nMemFree:           14880 kB\nBuffers:            1000 kB\nCached:             2796 kB\nSwapCached:        99999 kB\nShmem:               256 kB\n' >"$R/meminfo"
	gcc -Os -Wall -Wextra -Werror -Wformat-truncation=2 -o "$R/agente" "$SRC" \
		-DCONF_FILE="\"$R/etc/burbumara.conf\"" -DVERSION_FILE="\"$R/version\"" \
		-DOS_RELEASE="\"$R/os-release\"" -DCONF_TOOL="\"$R/conf-tool\"" -DOTA_TOOL="\"$R/ota\"" -DOTA_LAST="\"$R/ota.last\"" -DMEMINFO_FILE="\"$R/meminfo\"" \
		-DPRUDYNT_SOCK="\"$R/prudynt.sock\"" -DRUN_DIR="\"$R/run/burbumara\"" \
		-DMODE_FILE="\"$R/run/thingino/daynight_mode\"" -DWIFI_IF='"lo"' -DWIRELESS_FILE="\"$R/wireless\"" -DSD_BLOCK="\"$R/sdblock\"" \
		-DLATEST_URL="\"file://$R/latest.json\"" -DREBOOT_CMD="\"$R/reboot\"" -DFIRST_CHECK=1 \
		-DPLAY_FIFO="\"$R/play\"" -DPLAY_CTRL="\"$R/playctl\"" -DCHIME_FILE="\"$R/timbre.wav\"" \
		-DLATEST_TEST_URL="\"file://$R/latest-test.json\"" -DRELEASE_BASE="\"https://rel.test/v\"" \
		|| { echo "FAIL  build (gcc -Wall -Wextra -Werror)"; exit 1; }
}
agent() { "$R/agente" & AGENT=$!; PIDS="$PIDS $AGENT"; }

# The streamer's side of the speaker and the meter: its two player pipes
# (held open read-write, so a reader is always there) and its metrics socket,
# which answers with whatever $R/metrics says.
speaker() {
	mkfifo "$R/play" "$R/playctl"
	cat <>"$R/play" >>"$R/played" & echo $! >>"$R/daemons"
	cat <>"$R/playctl" >>"$R/played" & echo $! >>"$R/daemons"
	printf 'prudynt_stream_fps{stream="0"} 20\nburbumara_mic_level_dbfs -42.4\nburbumara_speaker_active 0\n' >"$R/metrics"
	python3 -c '
import socket, sys
s = socket.socket(socket.AF_UNIX); s.bind(sys.argv[1]); s.listen(4)
while True:
    c, _ = s.accept(); c.recv(64); c.sendall(open(sys.argv[2], "rb").read()); c.close()
' "$R/prudynt.sock" "$R/metrics" & echo $! >>"$R/daemons"
}

ID=burbumara_000000          # the MAC of "lo" is all zeros
T=burbumara/$ID
DISC=homeassistant/device/$ID/config

broker
camera en ""; speaker
check "build: no warnings with -Werror"  '[ -x "$R/agente" ]'
agent

# 1. Announcement.
check "online after connecting"         'until_ 10 "[ \"\$(get $T/availability)\" = online ]"'
get $DISC >"$BASE/disc.json"
check "discovery is valid JSON"         'python3 -c "import json; json.load(open(\"$BASE/disc.json\"))"'
n=$(python3 -c "import json; print(len(json.load(open('$BASE/disc.json'))['cmps']))" 2>/dev/null)
check "discovery: 31 entities"           '[ "$n" = 31 ]'
# A camera without the parts (no placa.conf): no brightness, no status LED.
check "discovery: no IR level, no LED"  'python3 -c "import json,sys; c=json.load(open(\"$BASE/disc.json\"))[\"cmps\"]; sys.exit(\"ir_level\" in c or \"status_led\" in c)"'
check "discovery: microSD sensor"       'python3 -c "import json,sys; c=json.load(open(\"$BASE/disc.json\"))[\"cmps\"][\"sd_card\"]; sys.exit(not (c[\"p\"]==\"binary_sensor\" and c[\"val_tpl\"]==\"{{value_json.sd_card}}\"))"'
check "discovery: English names"        'grep -q "\"Camera\"" "$BASE/disc.json" && grep -q "\"Day/night\"" "$BASE/disc.json"'
check "discovery: model and version"    'grep -q "Test camera (T31N)" "$BASE/disc.json" && grep -q "\"sw\":\"0.1.0\"" "$BASE/disc.json"'
# The root password box is the only "pass" allowed: write only, never a value.
check "discovery: no password in it"    'python3 -c "import json; d=json.load(open(\"$BASE/disc.json\")); d[\"cmps\"].pop(\"root_pass\"); print(json.dumps(d))" | grep -qvi pass'
check "discovery: root box, write only"  'python3 -c "import json,sys; c=json.load(open(\"$BASE/disc.json\"))[\"cmps\"][\"root_pass\"]; sys.exit(not (c[\"p\"]==\"text\" and c[\"mode\"]==\"password\" and \"stat_t\" not in c and c[\"min\"]==8))"'
check "discovery: IPv6 and check button" 'python3 -c "import json,sys; c=json.load(open(\"$BASE/disc.json\"))[\"cmps\"]; sys.exit(not (c[\"ipv6\"][\"p\"]==\"switch\" and c[\"check_update\"][\"p\"]==\"button\"))"'

# 2. State, from the real burbumara-conf and the image's prudynt.json.
check "state: camera ON"                '[ "$(field $T/state camera)" = ON ]'
check "state: day/night Auto"           '[ "$(field $T/state daynight)" = Auto ]'
check "state: codec H.265, 640x360"     '[ "$(field $T/state codec)" = H.265 ] && [ "$(field $T/state detect)" = 640x360 ]'
check "state: mic volume 80"            '[ "$(field $T/state mic_vol)" = 80 ]'
check "sensors: memory and mode"        '[ -n "$(field $T/sensors memory)" ] && [ "$(field $T/sensors mode)" = Day ]'
check "sensors: no microSD card"        '[ "$(field $T/sensors sd_card)" = OFF ]'
# free + buffers + cache - shared = 18420 kB = 18.0 MB (SwapCached not taken for Cached)
check "sensors: memory without MemAvailable" '[ "$(field $T/sensors memory)" = 18.0 ]'
# WiFi: "lo" is no WiFi to nl80211, so the wireless extensions are what is left.
check "sensors: no WiFi from a percentage" '[ -z "$(field $T/sensors wifi)" ] && [ "$("$R/agente" --wifi)" = unknown ]'
# A message without a key: the template says unknown, never a warning in Home Assistant.
check "discovery: templates take a missing key" 'python3 -c "import json,sys; c=json.load(open(\"$BASE/disc.json\"))[\"cmps\"]; sys.exit(not all(c[k][\"val_tpl\"]==\"{{value_json.%s|default(None)}}\" % k for k in (\"wifi\",\"fps_main\",\"fps_detect\",\"sound_level\",\"ip\",\"memory\",\"last_boot\")))"'
sed -i 's/  80\.   48\. /  80.  -56. /' "$R/wireless"

# 3. Commands, as Home Assistant sends them.
put $T/set/mic_vol 55.0
check "number: mic volume 55"           'until_ 10 "[ \"\$(field $T/state mic_vol)\" = 55 ]"'
check "sensors: WiFi -56 dBm"            'until_ 10 "[ \"\$(field $T/sensors wifi)\" = -56 ]" && [ "$("$R/agente" --wifi)" = "-56 dBm" ]'
check "number: kept in prudynt.user"    '[ "$(j "$R/etc/prudynt.user.json" audio.mic_vol)" = 55 ]'
put $T/set/mic_vol 500; put $T/set/mic_vol abc; sleep 1
check "number: out of range ignored"    '[ "$(field $T/state mic_vol)" = 55 ]'
put $T/set/daynight Night
check "select: night"                   'until_ 10 "[ \"\$(field $T/state daynight)\" = Night ]"'
check "select: daynight forced"         'grep -q "^daynight night$" "$R/calls"'
put $T/set/daynight Foo; sleep 1
check "select: unknown option ignored"  '[ "$(field $T/state daynight)" = Night ]'
put $T/set/flip ON
check "switch: flip ON"                 'until_ 10 "[ \"\$(field $T/state flip)\" = ON ]"'
put $T/set/nothing ON; put $T/set/flip maybe; sleep 1
check "unknown entity / payload ignored" '[ "$(field $T/state flip)" = ON ]'

# 3b. Access from Home Assistant: IPv6 and the root password (by stdin).
check "state: IPv6 OFF by default"      '[ "$(field $T/state ipv6)" = OFF ]'
put $T/set/ipv6 ON
check "switch: IPv6 ON"                 'until_ 10 "[ \"\$(field $T/state ipv6)\" = ON ]"'
put $T/set/ipv6 OFF
check "switch: IPv6 OFF again"          'until_ 10 "[ \"\$(field $T/state ipv6)\" = OFF ]"'
put $T/set/root_pass Desde.HA-123
check "root pass: set from HA"          'until_ 10 "[ \"\$(cat $R/etc/shadow 2>/dev/null)\" = root:Desde.HA-123 ]"'
put $T/set/root_pass corta; put $T/set/root_pass "con espacios dentro"; sleep 1
check "root pass: bad ones refused"     '[ "$(cat $R/etc/shadow)" = root:Desde.HA-123 ]'
check "root pass: never published"      '! mosquitto_sub -p $PORT -t "$T/#" -W 2 2>/dev/null | grep -q "Desde.HA"'

# 3c. The speaker and the microphone from Home Assistant.
check "discovery: speaker entities"     'python3 -c "import json,sys; c=json.load(open(\"$BASE/disc.json\"))[\"cmps\"]; sys.exit(not (c[\"play\"][\"p\"]==\"text\" and c[\"chime\"][\"p\"]==\"button\" and c[\"stop_sound\"][\"p\"]==\"button\" and c[\"talk\"][\"p\"]==\"binary_sensor\" and c[\"sound_level\"][\"unit_of_meas\"]==\"dBFS\"))"'
check "sensors: sound level -42 dBFS"   '[ "$(field $T/sensors sound_level)" = -42 ]'
put $T/cmd/play "https://ha.local/api/tts_proxy/hola.mp3"
check "play: URL to the player"         'until_ 5 "grep -qx \"PLAY url=https://ha.local/api/tts_proxy/hola.mp3\" \"$R/played\""'
put $T/cmd/play "http://ha.local/a.mp3 vol=100"; put $T/cmd/play "ftp://ha.local/a.mp3"
put $T/cmd/play "$(printf 'http://ha.local/a.mp3\nSTOP')"; sleep 1
check "play: spaces, newlines, non-http ignored" '[ $(wc -l <"$R/played") = 1 ]'
put $T/cmd/chime PRESS
check "chime: the chime file"           'until_ 5 "grep -qx \"PLAY path=$R/timbre.wav\" \"$R/played\""'
put $T/cmd/stop PRESS
check "stop: to the control pipe"       'until_ 5 "grep -qx STOP \"$R/played\""'
check "talk: OFF at first (retained)"   '[ "$(get $T/talk)" = OFF ]'
sed -i 's/speaker_active 0/speaker_active 1/' "$R/metrics"
check "talk: ON while the speaker plays" 'until_ 6 "[ \"\$(get $T/talk)\" = ON ]"'
sed -i 's/speaker_active 1/speaker_active 0/' "$R/metrics"
check "talk: OFF again"                 'until_ 6 "[ \"\$(get $T/talk)\" = OFF ]"'

# 4. The Camera switch: standby.
: >"$R/calls"
# The real init script leaves prudynt and daynightd running with the agent's
# pipe as their stdout (seen 12-12-2026: the agent hung reading it). The
# stand-in does the same: a daemon that outlives the script and keeps stdout.
printf '#!/bin/sh\necho "S31prudynt $*" >>"$ROOT/calls"\n[ "$1" = start ] && { sleep 600 & echo $! >>"$ROOT/daemons"; }\nexit 0\n' >"$R/etc/init.d/S31prudynt"
put $T/set/camera OFF
check "camera OFF: state"               'until_ 10 "[ \"\$(field $T/state camera)\" = OFF ]"'
check "camera OFF: video stopped"       'grep -q "^S31prudynt stop$" "$R/calls" && [ -e "$R/run/burbumara/standby" ]'
check "camera OFF: mode Standby"        'until_ 10 "[ \"\$(field $T/sensors mode)\" = Standby ]"'
n=$(wc -l <"$R/played"); put $T/cmd/chime PRESS; sleep 1
check "camera OFF: speaker ignored"     '[ $(wc -l <"$R/played") = $n ]'
put $T/set/camera ON
check "camera ON: video started"        'until_ 10 "grep -q \"^S31prudynt start$\" \"$R/calls\"" && [ ! -e "$R/run/burbumara/standby" ]'
check "camera ON: state, daemon left running" 'until_ 10 "[ \"\$(field $T/state camera)\" = ON ]"'
put $T/set/camera OFF
check "camera ON: agent still answers"  'until_ 10 "[ \"\$(field $T/state camera)\" = OFF ]"'
put $T/set/camera ON
check "camera ON: and back on"          'until_ 10 "[ \"\$(field $T/state camera)\" = ON ]"'

# 5. Firmware update and restart.
check "update: latest 0.2.0"            'until_ 10 "[ \"\$(field $T/update latest_version)\" = 0.2.0 ]" && [ "$(field $T/update installed_version)" = 0.1.0 ]'
check "update: no result yet, no summary" '[ -z "$(field $T/update release_summary)" ]'
put $T/cmd/update install
check "update: installer told the version" 'until_ 5 "grep -q \"^ota install https://rel.test/v0.2.0$\" \"$R/calls\""'
check "update: in progress shown"       '[ "$(field $T/update in_progress)" = True ]'
put $T/cmd/restart PRESS; put $T/set/mic_vol 33
check "update: restart and settings ignored meanwhile" 'until_ 10 "[ \"\$(field $T/update in_progress)\" = False ]" && ! grep -q "^reboot$" "$R/calls" && [ "$(field $T/state mic_vol)" = 55 ]'
check "update: failed one clears"       'until_ 10 "[ \"\$(field $T/update in_progress)\" = False ]"'
check "update: failure shown with code"  'until_ 10 "field $T/update release_summary | grep -q \"damaged.*042-001-141-065\""'
printf '{"tag_name": "v0.3.0", "name": "BurbuMara 0.3.0"}' >"$R/latest.json"
put $T/cmd/check PRESS
check "check button: new latest at once" 'until_ 10 "[ \"\$(field $T/update latest_version)\" = 0.3.0 ]"'
printf '{"tag_name": "v0.4.0", "name": "BurbuMara 0.4.0"}' >"$R/latest.json"
put $T/cmd/check PRESS; sleep 2
check "check button: once a minute"     '[ "$(field $T/update latest_version)" = 0.3.0 ]'
# Test versions: the user picks the channel; the switch re-checks at once.
check "test versions: OFF by default"    '[ "$(field $T/state test_versions)" = OFF ]'
put $T/set/test_versions ON
check "test versions ON: kept"           'until_ 10 "[ \"\$(field $T/state test_versions)\" = ON ]" && grep -q "^TEST_VERSIONS=on$" "$R/etc/burbumara.conf"'
check "test versions ON: offers 0.5.0"   'until_ 10 "[ \"\$(field $T/update latest_version)\" = 0.5.0 ]" && field $T/update release_url | grep -q "/releases/tag/v0.5.0$"'
put $T/set/test_versions OFF
check "test versions OFF: stable again"  'until_ 10 "[ \"\$(field $T/update latest_version)\" = 0.4.0 ]"'
put $T/cmd/restart PRESS
check "restart: reboot asked"           'until_ 5 "grep -q \"^reboot$\" \"$R/calls\""'

# 6. Home Assistant restarts: everything is sent again.
mosquitto_pub -p $PORT -t $DISC -r -n
put homeassistant/status online
check "HA online: discovery again"      'until_ 10 "[ -n \"\$(get $DISC)\" ]"'

# 7. The broker goes away and comes back.
kill $BROKER; wait $BROKER 2>/dev/null; broker
check "broker back: online again"       'until_ 30 "[ \"\$(get $T/availability)\" = online ]"'

# 8. The agent dies: the broker tells Home Assistant (last will).
kill -9 $AGENT; wait $AGENT 2>/dev/null
check "agent gone: offline (will)"      'until_ 120 "[ \"\$(get $T/availability)\" = offline ]"'

# 9. Spanish names; commands use the Spanish options.
mosquitto_pub -p $PORT -t $DISC -r -n
camera es "LANGUAGE=es
"
echo "2026-12-10T09:00:00Z ok 0.1.0 installed" >"$R/ota.last"
agent
check "es: online"                      'until_ 10 "[ \"\$(get $T/availability)\" = online ]"'
check "es: names in Spanish"            'until_ 5 "get $DISC | grep -q Cámara"'
put $T/set/daynight Noche
check "es: select by Spanish option"    'until_ 10 "[ \"\$(field $T/state daynight)\" = Noche ]"'
check "es: last good update shown"      '[ "$(field $T/update release_summary)" = "Última actualización: 0.1.0, el 2026-12-10." ]'
echo "2026-12-11T10:00:00Z error 042-001-141-999 something new" >"$R/ota.next"
put $T/cmd/update install
check "es: unknown code shown as 000"   'until_ 10 "field $T/update release_summary | grep -q \"sin catalogar.*042-001-141-000\""'
rss=$(awk '/VmRSS/ {print $2}' /proc/$AGENT/status)
echo "      (agent resident memory here: ${rss} kB)"


# 9b. A board with dimmable infrared LEDs and a status LED (HiSilicon's
# placa.conf), and a microSD card in: those entities appear and work.
kill $AGENT 2>/dev/null; wait $AGENT 2>/dev/null
mosquitto_pub -p $PORT -t $DISC -r -n
camera placa ""
mkdir -p "$R/etc/burbumara" "$R/sdblock"
printf 'IRLED_PIN=54\nIRLED_PWM=3\nIRLED_PWM_MUX="0x112C006C 2"\nLED_OK_PIN=53\nLED_FAIL_PIN=52\n' >"$R/etc/burbumara/placa.conf"
agent
check "placa: online"                   'until_ 10 "[ \"\$(get $T/availability)\" = online ]"'
check "placa: IR level and LED shown"   'until_ 5 "get $DISC | grep -q status_led" && get $DISC | grep -q "\"ir_level\":{\"p\":\"number\""'
check "placa: IR level 100, LED OFF"    '[ "$(field $T/state ir_level)" = 100 ] && [ "$(field $T/state status_led)" = OFF ]'
check "placa: microSD card in"          '[ "$(field $T/sensors sd_card)" = ON ]'
put $T/set/ir_level 40
check "placa: IR level 40"              'until_ 10 "[ \"\$(field $T/state ir_level)\" = 40 ]" && grep -q "^IR_LEVEL=40$" "$R/etc/burbumara.conf"'
put $T/set/ir_level 0; put $T/set/ir_level 101; sleep 1
check "placa: IR level out of range"    '[ "$(field $T/state ir_level)" = 40 ]'
put $T/set/status_led ON
check "placa: status LED ON"            'until_ 10 "[ \"\$(field $T/state status_led)\" = ON ]" && grep -q "^STATUS_LED=on$" "$R/etc/burbumara.conf"'
# 10. No MQTT_HOST: the agent exits on its own, quietly.
camera nomqtt ""; sed -i '/MQTT_HOST/d' "$R/etc/burbumara.conf"
"$R/agente"; rc=$?
check "no MQTT_HOST: exits 0"           '[ $rc = 0 ]'

echo "---"; [ $fails = 0 ] && echo "ALL OK" || echo "$fails FAILED"
[ $fails = 0 ]
