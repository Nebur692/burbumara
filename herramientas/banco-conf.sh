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
. "$REPO/herramientas/raiz-falsa.sh"

# 1. Full file, Windows line endings and quotes; then the card is redacted.
mkroot full; R=$BASE/full
printf 'WIFI_SSID="Mi red con espacios"\r\nWIFI_PASS=una clave=con #igual\r\nCOUNTRY=es\r\nHOSTNAME=cam-door\r\nTZ=Europe/Madrid\r\nNTP=a.example,b.example\r\nRTSP_USER=frigate\r\nRTSP_PASS=secreto123\r\nMAINS_HZ=50\r\nCODEC_CH0=H264\r\nDETECT_RES=1280x720\r\nIR_LEDS=off\r\nAPI_KEY=q5AxRZ7hb3uS8gqOxBrd0ZWGJr3HrD6TB0cOFnB5xWc=\r\nFRIENDLY_NAME=Cámara puerta\r\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "full: wifi ssid with spaces"      '[ "$(sed -n 1p "$R/etc/wlan.called")" = "Mi red con espacios" ]'
check "full: wifi pass with = and #"     '[ "$(sed -n 2p "$R/etc/wlan.called")" = "una clave=con #igual" ]'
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
check "full: api key saved, mode 600"    'grep -q "^API_KEY=q5AxRZ7hb3uS8gqOxBrd0ZWGJr3HrD6TB0cOFnB5xWc=$" "$R/etc/burbumara.conf" && [ "$(stat -c %a "$R/etc/burbumara.conf")" = 600 ]'
check "full: friendly name saved"        'grep -q "^FRIENDLY_NAME=Cámara puerta$" "$R/etc/burbumara.conf"'
check "full: no wifi/rtsp pass saved"    '! grep -q "WIFI_PASS\|RTSP_PASS=" "$R/etc/burbumara.conf"'
check "full: card file removed"          '[ ! -e "$R/sd/burbumara.conf" ]'
check "full: card copy has no secret"    '! grep -q "secreto123\|una clave\|q5AxRZ7hb3" "$R/sd/burbumara.conf.applied"'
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
rp=$(sed -n 's/^root://p' "$R/etc/shadow")
check "min: random root pass, 16 chars"  '[ ${#rp} = 16 ] && grep -q "ROOT_PASS=$rp" "$R/sd/burbumara-root.txt"'
check "min: root pass made only once"    '[ "$(grep -c "^chpasswd$" "$R/calls")" = 1 ]'
check "min: root pass not kept in conf"  '! grep -q "$rp" "$R/etc/burbumara.conf" && grep -q "^ROOT_PASS_SET=1$" "$R/etc/burbumara.conf"'
check "min: IPv6 off on every interface" '[ "$(cat "$R"/proc/ipv6/*/disable_ipv6 | tr -d "\n")" = 111 ]'
check "min: state IPV6=off"              'run "$R" burbumara-conf state; grep -q "^IPV6=off$" "$R/out"'

# 5. Bad values are refused, one by one; good ones in the same file still apply.
mkroot bad; R=$BASE/bad
printf 'WIFI_SSID=casa\nWIFI_PASS=corta\nCOUNTRY=ESP\nHOSTNAME=mal nombre\nMAINS_HZ=55\nCODEC_CH0=mjpeg\nDETECT_RES=800x600\nIR_LEDS=maybe\nTZ=Europe/Paris\n' >"$R/sd/burbumara.conf"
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
check "no card: no root pass nobody sees" '! grep -q chpasswd "$R/calls" && grep -q "no root password set yet" "$R/out"'

# 6b. Access: a root password and IPv6 on from the card; then from Home
# Assistant, with the password by stdin; bad passwords refused.
mkroot access; R=$BASE/access
printf 'WIFI_SSID=casa\nWIFI_PASS=12345678\nROOT_PASS=Raiz.Segura-9\nIPV6=on\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "access: root pass from the card"  '[ "$(cat "$R/etc/shadow")" = "root:Raiz.Segura-9" ] && [ ! -e "$R/sd/burbumara-root.txt" ]'
check "access: root pass nowhere else"   '! grep -rq "Raiz.Segura" "$R/etc/burbumara.conf" "$R/sd/burbumara.conf.applied"'
check "access: IPv6 on kept and applied" 'grep -q "^IPV6=on$" "$R/etc/burbumara.conf" && [ "$(cat "$R"/proc/ipv6/*/disable_ipv6 | tr -d "\n")" = 000 ]'
run "$R" "echo Otra.Clave-22 | burbumara-conf set ROOT_PASS -"
check "access: set by stdin"             '[ "$(cat "$R/etc/shadow")" = "root:Otra.Clave-22" ]'
: >"$R/out"
for bad in corta "con espacios aqui" "dos:puntos-123" 'comilla"doble1' '$(touch x)abc'; do
	run "$R" "printf '%s\n' '$bad' | burbumara-conf set ROOT_PASS -"
done
check "access: 5 bad passwords refused"  '[ "$(grep -c "E-ajuste" "$R/out")" = 5 ] && [ "$(cat "$R/etc/shadow")" = "root:Otra.Clave-22" ] && [ ! -e "$R/x" ]'
run "$R" burbumara-conf set IPV6 off
check "access: IPv6 off now"             '[ "$(cat "$R"/proc/ipv6/*/disable_ipv6 | tr -d "\n")" = 111 ] && grep -q "^killall odhcp6c$" "$R/calls"'
# The ESPHome API key: Home Assistant hands it over (by stdin); only the
# base64 of 32 bytes is taken; it is never logged; empty clears it.
K=$(head -c 32 /dev/urandom | base64)
run "$R" "printf '%s\n' '$K' | burbumara-conf set API_KEY -"
check "api key: kept"                    'grep -qx "API_KEY=$K" "$R/etc/burbumara.conf"'
check "api key: never logged"            '! grep -rqF "$K" "$R/log" "$R/out"'
: >"$R/out"
for bad in corta "$(head -c 31 /dev/urandom | base64)" "$(head -c 33 /dev/urandom | base64)" 'AAAA AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=' '$(touch x)AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA='; do
	run "$R" "printf '%s\n' '$bad' | burbumara-conf set API_KEY -"
done
check "api key: 5 bad keys refused"      '[ "$(grep -c "E-ajuste" "$R/out")" = 5 ] && grep -qx "API_KEY=$K" "$R/etc/burbumara.conf" && [ ! -e "$R/x" ]'
check "api key: hidden when redacted"    'run "$R" burbumara-conf redacted "$R/etc/burbumara.conf"; grep -q "^API_KEY=(saved in the camera)" "$R/out" && ! grep -qF "$K" "$R/out"'
run "$R" "printf '\n' | burbumara-conf set API_KEY -"
check "api key: cleared"                 '! grep -q "^API_KEY=" "$R/etc/burbumara.conf"'
# The assistant's noise reduction: 0 to 4, nothing else.
run "$R" burbumara-conf set VOICE_NS 3
check "voice ns: 3 kept"                 'grep -qx "VOICE_NS=3" "$R/etc/burbumara.conf"'
: >"$R/out"; run "$R" burbumara-conf set VOICE_NS 5; run "$R" burbumara-conf set VOICE_NS alta
check "voice ns: 5 and alta refused"     '[ "$(grep -c "E-ajuste" "$R/out")" = 2 ] && grep -qx "VOICE_NS=3" "$R/etc/burbumara.conf"'
# The wake sound: off unless set, on or off only.
check "wake sound: off by default"       'run "$R" burbumara-conf state; grep -qx "WAKE_SOUND=off" "$R/out"'
run "$R" burbumara-conf set WAKE_SOUND on
check "wake sound: on kept and shown"    'grep -qx "WAKE_SOUND=on" "$R/etc/burbumara.conf" && run "$R" burbumara-conf state && grep -qx "WAKE_SOUND=on" "$R/out"'
: >"$R/out"; run "$R" burbumara-conf set WAKE_SOUND si
check "wake sound: si refused"           'grep -q "E-ajuste" "$R/out" && grep -qx "WAKE_SOUND=on" "$R/etc/burbumara.conf"'
run "$R" burbumara-conf set WAKE_SOUND off
check "wake sound: off again"            'grep -qx "WAKE_SOUND=off" "$R/etc/burbumara.conf"'
# The pause after the wake word: 0 to 2000 ms, 0 by default.
check "wake pause: 0 by default"         'run "$R" burbumara-conf state; grep -qx "WAKE_PAUSE=0" "$R/out"'
run "$R" burbumara-conf set WAKE_PAUSE 500
check "wake pause: 500 kept and shown"   'grep -qx "WAKE_PAUSE=500" "$R/etc/burbumara.conf" && run "$R" burbumara-conf state && grep -qx "WAKE_PAUSE=500" "$R/out"'
: >"$R/out"; run "$R" burbumara-conf set WAKE_PAUSE 2001; run "$R" burbumara-conf set WAKE_PAUSE -5; run "$R" burbumara-conf set WAKE_PAUSE 1.5
check "wake pause: 2001, -5 and 1.5 refused" '[ "$(grep -c "E-ajuste" "$R/out")" = 3 ] && grep -qx "WAKE_PAUSE=500" "$R/etc/burbumara.conf"'
run "$R" burbumara-conf set WAKE_PAUSE 0
check "wake pause: back to 0"            'grep -qx "WAKE_PAUSE=0" "$R/etc/burbumara.conf"'

# 7. The file is data, not code: a command in a value is never run.
mkroot inject; R=$BASE/inject
printf 'HOSTNAME=$(touch %s/pwned)\nTZ=`touch %s/pwned2`\n' "$R" "$R" >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "inject: nothing executed"         '[ ! -e "$R/pwned" ] && [ ! -e "$R/pwned2" ]'

# 8. Home Assistant: "set" changes one setting now; "state" reads them back.
mkroot set; R=$BASE/set
st() { env -i ROOT="$R" PATH="$R/bin" "$R/bin/sh" -c "burbumara-conf state" 2>/dev/null | grep "^$1=" | cut -d= -f2; }
rc() { env -i ROOT="$R" PATH="$R/bin" "$R/bin/sh" -c "burbumara-conf set $1 '$2'" >>"$R/out" 2>&1; echo $?; }
check "state: defaults from the image"   '[ "$(st DETECT_RES)" = 640x360 ] && [ "$(st CODEC_CH0)" = h265 ] && [ "$(st STANDBY)" = 0 ] && [ "$(st DAYNIGHT)" = auto ] && [ "$(st IR_LEDS)" = on ] && [ "$(st MIC_VOL)" = 80 ]'
check "set: mic volume accepted (0)"     '[ "$(rc MIC_VOL 50)" = 0 ]'
check "set: mic volume kept and shown"   '[ "$(j "$R/etc/prudynt.user.json" audio.mic_vol)" = 50 ] && [ "$(st MIC_VOL)" = 50 ]'
check "set: mic volume sent live"        'grep -q "^prudyntctl json {\"audio\":{\"mic_vol\":50}}$" "$R/calls"'
check "set: volume 500 refused (1)"      '[ "$(rc MIC_VOL 500)" = 1 ] && [ "$(st MIC_VOL)" = 50 ]'
check "set: command in value refused"    '[ "$(rc MIC_VOL "\$(touch $R/pwned3)")" = 1 ] && [ ! -e "$R/pwned3" ]'
check "set: WiFi not settable (2)"       '[ "$(rc WIFI_PASS x)" = 2 ] && [ "$(rc HOSTNAME x)" = 2 ]'
check "set: speaker off, live"           '[ "$(rc SPEAKER OFF)" = 0 ] && [ "$(st SPEAKER)" = off ] && grep -q "spk_enabled\":false" "$R/calls"'
check "set: flip on"                     '[ "$(rc FLIP ON)" = 0 ] && [ "$(st FLIP)" = on ] && [ "$(j "$R/etc/prudynt.user.json" image.hflip)" = true ]'
check "set: mains 60 Hz"                 '[ "$(rc MAINS_HZ 60)" = 0 ] && [ "$(st MAINS_HZ)" = 60 ]'
check "set: test versions off by default" '[ "$(st TEST_VERSIONS)" = off ]'
check "set: test versions on, kept"      '[ "$(rc TEST_VERSIONS on)" = 0 ] && [ "$(st TEST_VERSIONS)" = on ] && grep -q "^TEST_VERSIONS=on$" "$R/etc/burbumara.conf"'
check "set: test versions, bad refused"  '[ "$(rc TEST_VERSIONS maybe)" = 1 ] && [ "$(st TEST_VERSIONS)" = on ]'
: >"$R/calls"
check "set: night forced"                '[ "$(rc DAYNIGHT night)" = 0 ] && [ "$(st DAYNIGHT)" = night ] && grep -q "^daynight night$" "$R/calls"'
check "set: back to auto"                '[ "$(rc DAYNIGHT auto)" = 0 ] && [ "$(st DAYNIGHT)" = auto ]'
echo night >"$R/mode"; sed -i "s|MODE_FILE=.*|MODE_FILE=$R/mode|" "$R/bin/burbumara-conf"; : >"$R/calls"
check "set: IR off at night: LEDs off"   '[ "$(rc IR_LEDS off)" = 0 ] && [ "$(st IR_LEDS)" = off ] && grep -q "^light ir850 off$" "$R/calls"'
: >"$R/calls"
check "set: codec restarts the video"    '[ "$(rc CODEC_CH0 h264)" = 0 ] && [ "$(st CODEC_CH0)" = h264 ] && grep -q "^S31prudynt restart$" "$R/calls"'
: >"$R/calls"
echo night >"$R/mode"       # MODE_FILE points here since the IR case
check "standby on: stops video and IR"   '[ "$(rc STANDBY ON)" = 0 ] && [ -e "$R/run/burbumara/standby" ] && grep -q "^S31prudynt stop$" "$R/calls" && grep -q "^S10daynightd stop$" "$R/calls" && grep -q "^light ir850 off$" "$R/calls" && [ "$(st STANDBY)" = 1 ]'
check "standby on: mode forgotten (12-12)" '[ ! -e "$R/mode" ]'
: >"$R/calls"
check "standby: changes kept, not live"  '[ "$(rc DETECT_RES 1280x720)" = 0 ] && [ "$(st DETECT_RES)" = 1280x720 ] && [ ! -s "$R/calls" ]'
rm -f "$R/run/burbumara/standby"; run "$R" burbumara-conf early
check "standby: survives a power cut"    '[ -e "$R/run/burbumara/standby" ]'
check "standby off: starts both"         '[ "$(rc STANDBY OFF)" = 0 ] && [ ! -e "$R/run/burbumara/standby" ] && grep -q "^S31prudynt start$" "$R/calls" && grep -q "^S10daynightd start$" "$R/calls"'
run "$R" burbumara-conf early
check "standby off: stays off at boot"   '[ ! -e "$R/run/burbumara/standby" ]'
# 0.2.0: Home Assistant over the ESPHome API; the MQTT broker's address and
# password an older camera kept go at the first boot, the rest stays.
printf 'MQTT_HOST=10.0.0.2\nMQTT_PORT=1883\nMQTT_USER=camara\nMQTT_PASS=viejaclave\nLANGUAGE=es\n' >>"$R/etc/burbumara.conf"
run "$R" burbumara-conf early
check "0.2.0: MQTT settings gone, rest kept" '! grep -q "^MQTT_\|viejaclave" "$R/etc/burbumara.conf" && grep -q "^LANGUAGE=es$" "$R/etc/burbumara.conf" && [ "$(stat -c %a "$R/etc/burbumara.conf")" = 600 ]'


# 9. WIFI_MAC: the factory address is kept; bad ones are refused.
mkroot mac; R=$BASE/mac
echo '{"wlan":{"mac":"02:11:22:33:44:55"}}' >"$R/etc/thingino.json"
printf 'WIFI_MAC=E4-AA-EC-12-34-56\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
check "mac: factory address set"         '[ "$(j "$R/etc/thingino.json" wlan.mac)" = e4:aa:ec:12:34:56 ]'
printf 'WIFI_MAC=E5:AA:EC:12:34:56\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
check "mac: multicast refused"           '[ "$(j "$R/etc/thingino.json" wlan.mac)" = e4:aa:ec:12:34:56 ] && grep -q "E-ajuste: WIFI_MAC" "$R/out"'
check "mac: not settable from HA"        '[ "$(env -i ROOT="$R" PATH="$R/bin" "$R/bin/sh" -c "burbumara-conf set WIFI_MAC e4:aa:ec:00:00:01" >/dev/null 2>&1; echo $?)" = 2 ]'

# 10. The clock and the name, the Thingino way: timectl as the user's choice
# (DHCP may not replace it), the name in effect at once; numbers as text.
mkroot clock; R=$BASE/clock
printf 'HOSTNAME=cam-door\nTZ=Europe/Madrid\nNTP=a.example\nRTSP_USER=0042\nRTSP_PASS=012345\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "clock: timezone via timectl, user" 'grep -q "^timectl set-timezone Europe/Madrid --source user$" "$R/calls" && [ "$(cat "$R/etc/timezone")" = Europe/Madrid ]'
printf 'TZ=Mars/Base\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
check "clock: unknown timezone refused"  'grep -q "E-ajuste: TZ Mars/Base is not a known time zone" "$R/out" && grep -q "^TZ=Europe/Madrid$" "$R/etc/burbumara.conf"'
check "clock: ntp via timectl, user"     'grep -q "^timectl set-ntp a.example --source user$" "$R/calls"'
check "name: in effect at once"          'grep -q "^hostname -F $R/etc/hostname$" "$R/calls"'
check "rtsp: digits kept as text"        'grep -q "\"password\": \"012345\"" "$R/etc/prudynt.user.json" && grep -q "\"username\": \"0042\"" "$R/etc/prudynt.user.json"'

# 11. A card that is mounted late: S10 waits for it while the device is there.
mkroot late; R=$BASE/late; : >"$R/proc/mounts"; : >"$R/dev/mmcblk0"
printf 'HOSTNAME=cam-late\n' >"$R/sd/burbumara.conf"
( sleep 2; echo "/dev/mmcblk0p1 $R/sd vfat rw 0 0" >"$R/proc/mounts" ) &
run "$R" S10burbumara start; wait
check "late mount: S10 waited, applied"  '[ "$(cat "$R/etc/hostname")" = cam-late ] && [ ! -e "$R/sd/burbumara.conf" ]'
check "late mount: no restart at S10"    '! grep -q "^reboot" "$R/calls"'

# 12. Missed by S10 (no card device yet): S89 applies it and restarts ONCE.
mkroot second; R=$BASE/second; : >"$R/proc/mounts"
printf 'HOSTNAME=cam-second\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "missed: nothing applied at S10"   '[ ! -e "$R/etc/hostname" ] && [ -e "$R/sd/burbumara.conf" ]'
check "missed: random rtsp, not shown"   'grep -q "^RTSP_PASS_SHOWN=0$" "$R/etc/burbumara.conf" && [ ! -e "$R/sd/burbumara-rtsp.txt" ]'
: >"$R/dev/mmcblk0"; echo "/dev/mmcblk0p1 $R/sd vfat rw 0 0" >"$R/proc/mounts"
run "$R" burbumara-conf sd late
check "second look: applied"             '[ "$(cat "$R/etc/hostname")" = cam-second ] && [ ! -e "$R/sd/burbumara.conf" ]'
check "second look: restarted once"      '[ "$(grep -c "^reboot" "$R/calls")" = 1 ]'
p=$(j "$R/etc/prudynt.user.json" rtsp.password)
check "second look: rtsp pass handed"    '[ ${#p} = 16 ] && grep -q "RTSP_PASS=$p" "$R/sd/burbumara-rtsp.txt" && grep -q "^RTSP_PASS_SHOWN=1$" "$R/etc/burbumara.conf"'
run "$R" burbumara-conf sd late
check "second look: no more restarts"    '[ "$(grep -c "^reboot" "$R/calls")" = 1 ]'

# 13. A card that cannot be written: applied, restarted once, never in a loop.
mkroot ro; R=$BASE/ro; : >"$R/proc/mounts"
printf 'HOSTNAME=cam-ro\n' >"$R/sd/burbumara.conf"
mkdir "$R/sd/burbumara.conf.applied"    # the redacted copy cannot be written: the file stays
run "$R" S10burbumara start             # no card device yet: missed
: >"$R/dev/mmcblk0"; echo "/dev/mmcblk0p1 $R/sd vfat rw 0 0" >"$R/proc/mounts"
run "$R" burbumara-conf sd late; run "$R" burbumara-conf sd late; run "$R" burbumara-conf sd early
check "read-only: applied"               '[ "$(cat "$R/etc/hostname")" = cam-ro ]'
check "read-only: restarted only once"   '[ "$(grep -c "^reboot" "$R/calls")" = 1 ]'
check "read-only: logged with E-sd"      'grep -q "E-sd: burbumara.conf was already applied" "$R/out"'
printf 'HOSTNAME=cam-ro2\n' >"$R/sd/burbumara.conf"   # a NEW file is applied again
run "$R" burbumara-conf sd early
check "read-only: a new file applies"    '[ "$(cat "$R/etc/hostname")" = cam-ro2 ]'

# 14. The same file put back on purpose, after the first was removed: applied.
mkroot again; R=$BASE/again
printf 'HOSTNAME=cam-again\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
echo other >"$R/etc/hostname"
printf 'HOSTNAME=cam-again\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
check "same file again: applied again"   '[ "$(cat "$R/etc/hostname")" = cam-again ]'

# 15. The same script on an OpenIPC (HiSilicon) camera: the WiFi and its MAC
# in the bootloader's environment, the clock in /etc/TZ and /etc/ntp.conf,
# day/night through burbumara-daynight, and OpenIPC's init scripts.
mkroot oi openipc; R=$BASE/oi
printf 'WIFI_SSID=Mi red\r\nWIFI_PASS=una clave=con #igual\r\nWIFI_MAC=E4:AA:EC:12:34:56\r\nCOUNTRY=es\r\nHOSTNAME=cam-rack\r\nTZ=Europe/Madrid\r\nNTP=a.example,b.example\r\nIR_LEDS=off\r\nRTSP_PASS=secreto123\r\n' >"$R/sd/burbumara.conf"
run "$R" S10burbumara start
check "oi: wifi name in the environment" 'grep -qx "wlanssid=Mi red" "$R/env"'
check "oi: wifi pass in the environment" 'grep -qx "wlanpass=una clave=con #igual" "$R/env"'
check "oi: wifi pass never in calls/log" '! grep -q "una clave" "$R/calls" "$R/out" "$R/etc/burbumara.conf"'
check "oi: factory MAC in the environment" 'grep -qx "wlanmac=e4:aa:ec:12:34:56" "$R/env" && [ -z "$(j "$R/etc/thingino.json" wlan.mac)" ]'
check "oi: country in modprobe.d"        '[ "$(cat "$R/etc/modprobe.d/burbumara-wifi.conf")" = "options 8189fs rtw_country_code=ES" ]'
check "oi: hostname, OpenIPC's script"   '[ "$(cat "$R/etc/hostname")" = cam-rack ] && grep -q "^S31hostname start$" "$R/calls"'
check "oi: time zone as a POSIX rule"    '[ "$(cat "$R/etc/TZ")" = CET-1CEST,M3.5.0,M10.5.0/3 ] && [ "$(cat "$R/etc/timezone")" = Europe/Madrid ] && ! grep -q timectl "$R/calls"'
check "oi: two NTP servers, nothing else" '[ "$(cat "$R/etc/ntp.conf" | tr "\n" " ")" = "server a.example iburst server b.example iburst " ]'
check "oi: IR off in daynightd settings" '[ "$(j "$R/etc/burbumara/daynight.json" daynight.controls.ir850)" = false ] && [ "$(j "$R/etc/burbumara/daynight.json" daynight.controls.color)" = true ]'
check "oi: rtsp pass in prudynt's layer" '[ "$(j "$R/etc/prudynt.user.json" rtsp.password)" = secreto123 ]'
printf 'WIFI_SSID=otra\nWIFI_PASS=corta\nTZ=Mars/Base\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
check "oi: short WPA password refused"   'grep -q "E-wifi" "$R/out" && grep -qx "wlanssid=Mi red" "$R/env" && grep -qx "wlanpass=una clave=con #igual" "$R/env"'
check "oi: unknown zone refused, kept"   'grep -q "E-ajuste: TZ Mars/Base is not a known time zone" "$R/out" && [ "$(cat "$R/etc/TZ")" = CET-1CEST,M3.5.0,M10.5.0/3 ]'
printf 'TZ=America/New_York\n' >"$R/sd/burbumara.conf"; run "$R" S10burbumara start
check "oi: zone changed"                 '[ "$(cat "$R/etc/TZ")" = EST5EDT,M3.2.0,M11.1.0 ] && [ "$(cat "$R/etc/timezone")" = America/New_York ]'
# Home Assistant on OpenIPC
: >"$R/calls"
check "oi: state reads daynightd's file" '[ "$(st IR_LEDS)" = off ] && [ "$(st DAYNIGHT)" = auto ]'
check "oi: night forced"                 '[ "$(rc DAYNIGHT night)" = 0 ] && [ "$(st DAYNIGHT)" = night ] && grep -q "^burbumara-daynight night$" "$R/calls" && ! grep -q "^daynight" "$R/calls"'
echo night >"$R/mode"; sed -i "s|MODE_FILE=.*|MODE_FILE=$R/mode|" "$R/bin/burbumara-conf"; : >"$R/calls"
check "oi: IR on at night: LEDs on"      '[ "$(rc IR_LEDS on)" = 0 ] && grep -q "^burbumara-daynight ir on$" "$R/calls" && ! grep -q "^light" "$R/calls"'
: >"$R/calls"
check "oi: codec restarts S95prudynt"    '[ "$(rc CODEC_CH0 h264)" = 0 ] && grep -q "^S95prudynt restart$" "$R/calls"'
: >"$R/calls"
check "oi: standby stops video and board" '[ "$(rc STANDBY ON)" = 0 ] && grep -q "^S95prudynt stop$" "$R/calls" && grep -q "^S96burbumara-placa stop$" "$R/calls" && grep -q "^burbumara-daynight ir off$" "$R/calls"'
: >"$R/calls"
check "oi: standby off starts both"      '[ "$(rc STANDBY OFF)" = 0 ] && grep -q "^S96burbumara-placa start$" "$R/calls" && grep -q "^S95prudynt start$" "$R/calls" && ! grep -q "S31prudynt\|S10daynightd" "$R/calls"'
# 16. A board whose sensor is mounted upside down (the MJSXJ02HL, its real capa
# files): FLIP is counted from the camera standing upright, so off is the flipped
# sensor. A camera that had FLIP on before (the sensor flipped, upright picture)
# keeps its picture and now reads FLIP off.
mkroot ud openipc; R=$BASE/ud
CAPA_UD=$REPO/capa/xiaomi_mjsxj02hl_hi3518ev300_rtl8189fs
cp "$CAPA_UD/placa.conf" "$R/etc/burbumara/placa.conf"; cp "$CAPA_UD/prudynt.json" "$R/etc/prudynt.json"
check "ud: fresh camera reads FLIP off"     '[ "$(st FLIP)" = off ] && [ "$(j "$R/etc/prudynt.json" image.vflip)" = true ]'
: >"$R/calls"
check "ud: FLIP on unflips the sensor"      '[ "$(rc FLIP on)" = 0 ] && [ "$(st FLIP)" = on ] && [ "$(j "$R/etc/prudynt.user.json" image.vflip)" = false ] && [ "$(j "$R/etc/prudynt.user.json" image.hflip)" = false ]'
check "ud: live change sends the sensor's"  'grep -q "^prudyntctl json {\"image\":{\"vflip\":false,\"hflip\":false}}$" "$R/calls"'
check "ud: FLIP off flips it back"          '[ "$(rc FLIP off)" = 0 ] && [ "$(st FLIP)" = off ] && [ "$(j "$R/etc/prudynt.user.json" image.vflip)" = true ]'
"$JCT" "$R/etc/prudynt.user.json" set image.vflip true >/dev/null; "$JCT" "$R/etc/prudynt.user.json" set image.hflip true >/dev/null
check "ud: old FLIP on keeps its picture"   '[ "$(st FLIP)" = off ] && [ "$(j "$R/etc/prudynt.user.json" image.vflip)" = true ]'
mkroot un openipc; R=$BASE/un
check "un: other boards unchanged"          '[ "$(st FLIP)" = off ] && [ "$(rc FLIP on)" = 0 ] && [ "$(j "$R/etc/prudynt.user.json" image.vflip)" = true ] && [ "$(st FLIP)" = on ]'
echo "---"; [ $fails = 0 ] && echo "ALL OK" || echo "$fails FAILED"
[ $fails = 0 ]
