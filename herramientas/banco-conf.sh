#!/bin/bash
# Test bench for burbumara-conf and S10burbumara.
#
#   herramientas/banco-conf.sh <busybox> <jct>
#
# Runs every case in a throw-away root: the scripts run under busybox ash
# with ONLY busybox applets and jct on the PATH (like the camera), with
# /etc, /mnt/mmcblk0p1 and /proc/mounts faked inside the root.
# Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
BB=${1:?busybox binary}; JCT=${2:?jct binary}
REPO=$(cd "$(dirname "$0")/.." && pwd)
FILES=$REPO/paquetes/burbumara/files
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-conf.XXXXXX")
trap 'rm -r -- "${BASE:?}"' EXIT
fails=0

# A fake root: bin/ with busybox applets + jct, and the scripts patched to
# use paths inside the root.
mkroot() {
	R=$BASE/$1; mkdir -p "$R/bin" "$R/etc/modules.d" "$R/etc/default" "$R/sd" "$R/proc"
	# The applets link to a COPY of busybox inside the root: writing through
	# one of those links must never reach the system's busybox (10-12: the
	# logger stand-in, written over its applet link, overwrote /bin/busybox).
	cp "$BB" "$R/bin/busybox"
	for a in $("$BB" --list); do [ "$a" = busybox ] || ln -s busybox "$R/bin/$a"; done
	# Stand-ins replace applet links: remove the link, then write a new file.
	rm -f "$R/bin/jct" "$R/bin/wlan" "$R/bin/logger"
	cp "$JCT" "$R/bin/jct"
	# wlan stand-in: records what it was asked, rejects short WPA passwords.
	cat >"$R/bin/wlan" <<-'EOF'
	#!/bin/sh
	[ "$1" = configure ] || exit 2
	[ ${#3} -ge 8 ] || exit 1
	printf '%s\n%s\n' "$2" "$3" >"$ROOT/etc/wlan.called"
	EOF
	printf '#!/bin/sh\necho "$*" >>"$ROOT/log"\n' >"$R/bin/logger"
	chmod +x "$R/bin/wlan" "$R/bin/logger"
	# Both scripts run under the root's busybox ash, like on the camera.
	sed -e "1s|^#!/bin/sh|#!$R/bin/sh|" -e "s|/etc/|$R/etc/|g" \
		"$FILES/burbumara-conf" >"$R/bin/burbumara-conf"
	sed -e "1s|^#!/bin/sh|#!$R/bin/sh|" \
		-e "s|SD=/mnt/mmcblk0p1|SD=$R/sd|" -e "s|/proc/mounts|$R/proc/mounts|g" \
		-e 's|echo -c [0-9]* -e |echo |; s|echo -c [0-9]* |echo |' \
		"$FILES/S10burbumara" >"$R/bin/S10burbumara"
	chmod +x "$R/bin/burbumara-conf" "$R/bin/S10burbumara"

	echo '{}' >"$R/etc/thingino.json"
	echo "/dev/mmcblk0p1 $R/sd vfat rw 0 0" >"$R/proc/mounts"
}
run() { # run <root> <cmd...>: busybox ash, only the root's bin on PATH
	R=$1; shift
	# Output kept in $R/out: this busybox may run its own logger applet
	# instead of the stand-in, so the messages are checked on stderr.
	env -i ROOT="$R" PATH="$R/bin" "$R/bin/sh" -c "$*" >>"$R/out" 2>&1
}
check() { # check <name> <condition (bash)>
	if eval "$2"; then echo "OK    $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi
}
j() { "$JCT" "$1" get "$2" 2>/dev/null; }

# 1. Full file, Windows line endings and quotes; then the card is redacted.
mkroot full; R=$BASE/full
printf 'WIFI_SSID="Mi red con espacios"\r\nWIFI_PASS=una clave=con igual\r\nCOUNTRY=es\r\nHOSTNAME=cam-door\r\nTZ=Europe/Madrid\r\nNTP=a.example,b.example\r\nRTSP_USER=frigate\r\nRTSP_PASS=secreto123\r\nMAINS_HZ=50\r\nCODEC_CH0=H264\r\nDETECT_RES=1280x720\r\nIR_MODE=off\r\nMQTT_HOST=10.0.0.2\r\nMQTT_PASS=mqttpass\r\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "full: wifi ssid with spaces"      '[ "$(sed -n 1p "$R/etc/wlan.called")" = "Mi red con espacios" ]'
check "full: wifi pass with ="           '[ "$(sed -n 2p "$R/etc/wlan.called")" = "una clave=con igual" ]'
check "full: country upper-cased"        'grep -q "^COUNTRY=ES$" "$R/etc/burbumara.conf"'
check "full: country in modprobe.d"     '[ "$(cat "$R/etc/modprobe.d/burbumara-wifi.conf")" = "options 8189fs rtw_country_code=ES" ]'
check "full: hostname"                   '[ "$(cat "$R/etc/hostname")" = cam-door ]'
check "full: timezone"                   '[ "$(cat "$R/etc/timezone")" = Europe/Madrid ]'
check "full: two NTP servers"            '[ "$(grep -c "^server .* iburst$" "$R/etc/default/ntp.conf")" = 2 ]'
check "full: rtsp user"                  '[ "$(j "$R/etc/prudynt.user.json" rtsp.username)" = frigate ]'
check "full: rtsp pass"                  '[ "$(j "$R/etc/prudynt.user.json" rtsp.password)" = secreto123 ]'
check "full: anti-flicker 50 Hz = 1"     '[ "$(j "$R/etc/prudynt.user.json" image.anti_flicker)" = 1 ]'
check "full: codec h264"                 '[ "$(j "$R/etc/prudynt.user.json" stream0.format)" = H264 ]'
check "full: detect 1280x720"            '[ "$(j "$R/etc/prudynt.user.json" stream1.height)" = 720 ]'
check "full: IR off"                     '[ "$(j "$R/etc/thingino.json" daynight.controls.ir850)" = false ]'
check "full: mqtt pass saved, mode 600"  'grep -q "^MQTT_PASS=mqttpass$" "$R/etc/burbumara.conf" && [ "$(stat -c %a "$R/etc/burbumara.conf")" = 600 ]'
check "full: no wifi/rtsp pass saved"    '! grep -q "WIFI_PASS\|RTSP_PASS=" "$R/etc/burbumara.conf"'
check "full: card file removed"          '[ ! -e "$R/sd/burbumara.conf" ]'
check "full: card copy has no password"  '! grep -q "secreto123\|una clave\|mqttpass" "$R/sd/burbumara.conf.applied"'
check "full: no random rtsp file"        '[ ! -e "$R/sd/burbumara-rtsp.txt" ]'

# 2. Second boot without the card file: nothing changes, country stays once.
run "$R" S10burbumara start
check "reboot: country written once"     '[ "$(grep -c rtw_country_code "$R/etc/modprobe.d/burbumara-wifi.conf")" = 1 ]'
check "reboot: rtsp pass kept"           '[ "$(j "$R/etc/prudynt.user.json" rtsp.password)" = secreto123 ]'

# 3. Country changed later: the old one is replaced, not added.
printf 'COUNTRY=FR\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
check "change: country replaced"         '[ "$(cat "$R/etc/modprobe.d/burbumara-wifi.conf")" = "options 8189fs rtw_country_code=FR" ]'

# 4. Minimal file: only WiFi. RTSP gets a random password written to the card.
mkroot min; R=$BASE/min
printf 'WIFI_SSID=casa\nWIFI_PASS=12345678\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
p=$(j "$R/etc/prudynt.user.json" rtsp.password)
check "min: random rtsp pass, 16 chars"  '[ ${#p} = 16 ] && [ "$p" != thingino ]'
check "min: random pass on the card"     'grep -q "RTSP_PASS=$p" "$R/sd/burbumara-rtsp.txt"'
check "min: no country file"             '[ ! -e "$R/etc/modprobe.d/burbumara-wifi.conf" ]'
run "$R" S10burbumara start
check "min: random pass made only once"  '[ "$(j "$R/etc/prudynt.user.json" rtsp.password)" = "$p" ]'

# 5. Bad values are refused, one by one; good ones in the same file still apply.
mkroot bad; R=$BASE/bad
printf 'WIFI_SSID=casa\nWIFI_PASS=corta\nCOUNTRY=ESP\nHOSTNAME=mal nombre\nMAINS_HZ=55\nCODEC_CH0=mjpeg\nDETECT_RES=800x600\nIR_MODE=maybe\nTZ=Europe/Paris\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "bad: short WPA password logged"   'grep -q "E-wifi" "$R/out"'
check "bad: 3-letter country refused"    '! grep -q COUNTRY "$R/etc/burbumara.conf"'
check "bad: hostname with space refused" '[ ! -e "$R/etc/hostname" ]'
check "bad: 6 bad values logged"         '[ "$(grep -c "E-ajuste" "$R/out")" = 6 ]'
check "bad: good TZ still applied"       '[ "$(cat "$R/etc/timezone")" = Europe/Paris ]'

# 6. No SD card at all: boots, random RTSP password, no crash.
mkroot nosd; R=$BASE/nosd; : >"$R/proc/mounts"; rmdir "$R/sd"
run "$R" S10burbumara start
check "no card: random rtsp pass set"    '[ "$(j "$R/etc/prudynt.user.json" rtsp.password | wc -c)" = 17 ]'

# 7. The file is data, not code: a command in a value is never run.
mkroot inject; R=$BASE/inject
printf 'HOSTNAME=$(touch %s/pwned)\nTZ=`touch %s/pwned2`\n' "$R" "$R" >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "inject: nothing executed"         '[ ! -e "$R/pwned" ] && [ ! -e "$R/pwned2" ]'

echo "---"; [ $fails = 0 ] && echo "ALL OK" || echo "$fails FAILED"
[ $fails = 0 ]
