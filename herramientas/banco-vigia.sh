#!/bin/bash
# Test bench for burbumara-vigia (the video watchdog).
#
#   herramientas/banco-vigia.sh <busybox> <jct>
#
# Runs the real watchdog under busybox ash in a throw-away root, every 0.1 s
# instead of 10 s. prudynt is faked by two files the bench writes: "pid"
# (empty = not running) and "metrics" (what prudyntctl metrics prints).
# Restarting the video, the day/night script and the reboot only write down
# that they ran. Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
BB=${1:?busybox binary}; JCT=${2:?jct binary}
REPO=$(cd "$(dirname "$0")/.." && pwd)
FILES=$REPO/paquetes/burbumara/files
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-vigia.XXXXXX")
VIGIA=""
cleanup() { [ -n "$VIGIA" ] && kill "$VIGIA" 2>/dev/null; wait 2>/dev/null; rm -r -- "${BASE:?}"; }
trap cleanup EXIT
. "$REPO/herramientas/raiz-falsa.sh"

until_() { for _ in $(seq $(($1 * 10))); do eval "$2" && return 0; sleep 0.1; done; return 1; }
calls() { grep -c "^$1\$" "$R/calls"; }

# A camera root with the watchdog and prudynt's stand-ins.
camera() { # camera <name> [openipc]
	mkroot "$1" "${2:-thingino}"; R=$BASE/$1
	[ "${2:-}" = openipc ] && V=S95prudynt || V=S31prudynt
	mkdir -p "$R/run/burbumara" "$R/run/thingino"
	echo "1000.00 900.00" >"$R/proc/uptime"
	echo 101 >"$R/pid"; : >"$R/metrics"; echo day >"$R/run/thingino/daynight_mode"
	rm -f "$R/bin/pidof" "$R/bin/reboot" "$R/bin/prudyntctl"
	printf '#!/bin/sh\n[ -s "$ROOT/pid" ] && cat "$ROOT/pid"\n' >"$R/bin/pidof"
	printf '#!/bin/sh\n[ "$1" = metrics ] && cat "$ROOT/metrics"\n' >"$R/bin/prudyntctl"
	printf '#!/bin/sh\necho reboot >>"$ROOT/calls"\n' >"$R/bin/reboot"
	# Restarting the video gives prudynt a new PID, like the real one.
	printf '#!/bin/sh\necho "%s $*" >>"$ROOT/calls"\necho $(( $(cat "$ROOT/pid" 2>/dev/null || echo 500) + 1 )) >"$ROOT/pid"\n' "$V" \
		>"$R/etc/init.d/$V"
	chmod +x "$R/bin/pidof" "$R/bin/prudyntctl" "$R/bin/reboot" "$R/etc/init.d/$V"
	# This busybox may run its OWN applet before a stand-in on the PATH (it
	# did with logger): reboot, pidof and logger are called by full path, or
	# the bench would reboot the machine it runs on.
	sed -e "1s|^#!/bin/sh|#!$R/bin/sh|" -e "s|/etc/|$R/etc/|g" -e "s|/run/|$R/run/|g" \
		-e "s|/proc/uptime|$R/proc/uptime|g" -e "s|^\([[:space:]]*\)reboot$|\1$R/bin/reboot|" \
		-e "s|pidof prudynt|$R/bin/pidof prudynt|g" -e "s|logger -t|$R/bin/logger -t|g" \
		-e "s|^PLATFORM_FILE=/usr/share/burbumara/plataforma$|PLATFORM_FILE=$R/plataforma|" \
		"$FILES/burbumara-vigia" >"$R/bin/burbumara-vigia"
	if grep -qE '(^|[^/])\b(reboot|pidof|logger)\b' <(grep -v '^[[:space:]]*#' "$R/bin/burbumara-vigia" | sed 's/[[:space:]]#.*//' |
		sed "s|$R/bin/[a-z]*||g; s|\"[^\"]*\"||g"); then
		echo "STOP: a bare reboot/pidof/logger is left in the watchdog under test"; exit 3
	fi
	chmod +x "$R/bin/burbumara-vigia"
}
start() {
	env -i ROOT="$R" PATH="$R/bin" VIGIA_INTERVAL=0.1 VIGIA_BRAKED_RETRY=1 \
		"$R/bin/burbumara-vigia" >>"$R/out" 2>&1 &
	VIGIA=$!
}
stop() { kill "$VIGIA" 2>/dev/null; wait "$VIGIA" 2>/dev/null; VIGIA=""; }
metrics() { # metrics <active0> <age0> <active1> <age1>
	printf 'burbumara_stream_active{stream="0"} %s\nburbumara_stream_age_ms{stream="0"} %s\nburbumara_stream_active{stream="1"} %s\nburbumara_stream_age_ms{stream="1"} %s\n' \
		"$1" "$2" "$3" "$4" >"$R/metrics"
}

# 1. Healthy video, and no viewers (age -1 while nobody watches): nothing.
camera healthy; metrics 1 120 1 300; start; sleep 1.5
check "healthy: no restart"              '[ "$(calls "S31prudynt restart")" = 0 ]'
metrics 0 -1 0 -1; sleep 1.5
check "no viewers: no restart"           '[ "$(calls "S31prudynt restart")" = 0 ]'
check "by day: night not set"            '[ "$(calls "daynight night")" = 0 ]'
stop

# 2. Night: a new prudynt gets night mode again, once per process.
camera night; echo night >"$R/run/thingino/daynight_mode"; : >"$R/metrics"; start; sleep 1
check "night: not before prudynt answers" '[ "$(calls "daynight night")" = 0 ]'
metrics 1 100 0 -1
check "night: set once it answers"       'until_ 5 "[ \"\$(calls \"daynight night\")\" = 1 ]"'
sleep 1
check "night: only once per process"     '[ "$(calls "daynight night")" = 1 ]'
echo 202 >"$R/pid"
check "night: again for a new process"   'until_ 5 "[ \"\$(calls \"daynight night\")\" = 2 ]"'
stop

# 3. A stalled channel: restart after 3 bad checks, not before.
camera stall; metrics 1 100 1 20000; start
check "stall ch1: video restarted"       'until_ 5 "[ \"\$(calls \"S31prudynt restart\")\" -ge 1 ]"'
check "stall: logged with E-video"       'grep -q "E-video: no frames" "$R/log" "$R/out" 2>/dev/null'
stop

# 4. prudynt dead.
camera dead; : >"$R/pid"; start
check "dead: video restarted"            'until_ 5 "[ \"\$(calls \"S31prudynt restart\")\" -ge 1 ]"'
stop

# 5. Three restarts in 10 min: reboot, written to the brake log.
camera loop; metrics 1 99999 0 -1; start
check "3 restarts: camera rebooted"      'until_ 10 "[ \"\$(calls reboot)\" = 1 ]"'
check "3 restarts: in the brake log"     '[ "$(grep -c . "$R/etc/burbumara-vigia.reboots")" = 1 ]'
stop

# 6. The brake: 3 reboots already: no more reboots, the video keeps retrying.
camera brake; metrics 1 99999 0 -1; printf '1\n2\n3\n' >"$R/etc/burbumara-vigia.reboots"; start
check "brake: video keeps restarting"    'until_ 15 "[ \"\$(calls \"S31prudynt restart\")\" -ge 5 ]"'
check "brake: no reboot"                 '[ "$(calls reboot)" = 0 ]'
stop

# 7. Standby: nothing at all, even with prudynt dead at night.
camera standby; : >"$R/pid"; echo night >"$R/run/thingino/daynight_mode"; : >"$R/run/burbumara/standby"; start; sleep 1.5
check "standby: nothing done"            '[ ! -s "$R/calls" ]'
stop

# 8. The Home Assistant link died: started again once, in standby too; not
# during a firmware update, nor when there is no MQTT_HOST.
agent_root() { # agent_root <name> <conf line>: the link's PID file holds a dead PID
	camera "$1"; metrics 1 100 1 100; : >"$R/run/burbumara/standby"
	printf '%s\n' "$2" >"$R/etc/burbumara.conf"
	echo 999999 >"$R/run/burbumara-agente.pid"
	# Started again, it is alive: its PID file then holds init's PID (1).
	printf '#!/bin/sh\necho "S92burbumara-agente $*" >>"$ROOT/calls"\necho 1 >"$ROOT/run/burbumara-agente.pid"\n' \
		>"$R/etc/init.d/S92burbumara-agente"
	chmod +x "$R/etc/init.d/S92burbumara-agente"
}
agent_root agent "MQTT_HOST=10.0.0.2"; start
check "link dead: started again"         'until_ 5 "[ \"\$(calls \"S92burbumara-agente restart\")\" = 1 ]"'
sleep 1.5
check "link alive: left alone"           '[ "$(calls "S92burbumara-agente restart")" = 1 ]'
check "link: logged with E-mqtt"         'grep -q "E-mqtt: the Home Assistant link" "$R/log" "$R/out" 2>/dev/null'
stop
agent_root agentota "MQTT_HOST=10.0.0.2"; mkdir -p "$R/run/burbumara/ota.lock"; start; sleep 1.5
check "link dead during update: no"      '[ "$(calls "S92burbumara-agente restart")" = 0 ]'
stop
agent_root agentoff "MQTT_PORT=1883"; start; sleep 1.5
check "no MQTT_HOST: link left off"      '[ "$(calls "S92burbumara-agente restart")" = 0 ]'
stop

# 9. On OpenIPC: the video is S95prudynt, and a new prudynt at night is
# brought back with burbumara-daynight (Thingino's daynight is not there).
camera oinight openipc; echo night >"$R/run/thingino/daynight_mode"; metrics 1 100 0 -1; start
check "oi night: resync once it answers" 'until_ 5 "[ \"\$(calls \"burbumara-daynight resync\")\" = 1 ]"'
check "oi night: not Thingino's command" '[ "$(calls "daynight night")" = 0 ]'
stop
camera oidead openipc; : >"$R/pid"; start
check "oi dead: S95prudynt restarted"    'until_ 5 "[ \"\$(calls \"S95prudynt restart\")\" -ge 1 ]" && [ "$(calls "S31prudynt restart")" = 0 ]'
stop

echo "---"; [ $fails = 0 ] && echo "ALL OK" || echo "$fails FAILED"
[ $fails = 0 ]
