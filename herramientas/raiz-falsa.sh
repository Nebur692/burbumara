# Shared by the test benches: a throw-away camera root.
#
# Source it after setting BB (busybox), JCT, REPO, FILES and BASE. Gives
# mkroot <name>, run <root> <cmd...>, check <name> <condition> and j <file> <key>.
#
# BurbuMara (c) Nebur692 - GPL-2.0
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
	# What "set" drives on the camera: each stand-in writes one line to
	# $ROOT/calls with its name and arguments.
	mkdir -p "$R/etc/init.d" "$R/run"
	rm -f "$R/bin/prudyntctl" "$R/bin/light" "$R/bin/daynight"
	for c in bin/prudyntctl bin/light bin/daynight etc/init.d/S31prudynt etc/init.d/S10daynightd; do
		printf '#!/bin/sh\necho "%s $*" >>"$ROOT/calls"\n' "${c##*/}" >"$R/$c"; chmod +x "$R/$c"
	done
	: >"$R/calls"
	# The image's own prudynt settings, under the user layer.
	cp "$REPO/capa/xiaomi_mjsxj03hl_t31n_jxq03p_rtl8189ftv/prudynt.json" "$R/etc/prudynt.json"
	# timectl stand-in, as strict as Thingino's: a time zone it does not know
	# is refused; it records the call and writes what the real one writes.
	cat >"$R/bin/timectl" <<-'EOF'
	#!/bin/sh
	echo "timectl $*" >>"$ROOT/calls"
	cmd=$1; shift
	case "$cmd" in
	set-timezone)
		case "$1" in Europe/Madrid | Europe/Paris | Etc/UTC) ;; *) exit 1 ;; esac
		echo "$1" >"$ROOT/etc/timezone" ;;
	set-ntp)
		: >"$ROOT/etc/default/ntp.conf"
		for s in "$@"; do case "$s" in --source | user) ;; *) echo "server $s iburst" >>"$ROOT/etc/default/ntp.conf" ;; esac; done ;;
	*) exit 1 ;;
	esac
	EOF
	# hostname and reboot are busybox applets that would act on THIS machine:
	# the script under test gets stand-ins that only write down the call.
	# chpasswd would change THIS machine's root password: its stand-in reads
	# "user:password" like the real one and keeps it in the root's etc/shadow.
	printf '#!/bin/sh\nIFS= read -r l || exit 1\necho "chpasswd" >>"$ROOT/calls"\necho "$l" >"$ROOT/etc/shadow"\n' >"$R/bin/chpasswd-stand-in"
	# killall would reach THIS machine's processes.
	printf '#!/bin/sh\necho "killall $*" >>"$ROOT/calls"\n' >"$R/bin/killall-stand-in"
	# IPv6 switches of two interfaces (the real ones are in /proc/sys).
	for i in all default wlan0; do mkdir -p "$R/proc/ipv6/$i"; echo 0 >"$R/proc/ipv6/$i/disable_ipv6"; done
	chmod +x "$R/bin/chpasswd-stand-in" "$R/bin/killall-stand-in"
	for c in hostname-stand-in reboot-stand-in; do
		printf '#!/bin/sh\necho "%s $*" >>"$ROOT/calls"\n' "${c%-stand-in}" >"$R/bin/$c"
	done
	chmod +x "$R/bin/timectl" "$R/bin/hostname-stand-in" "$R/bin/reboot-stand-in"
	mkdir -p "$R/dev"
	# Both scripts run under the root's busybox ash, like on the camera.
	sed -e "1s|^#!/bin/sh|#!$R/bin/sh|" -e "s|/etc/|$R/etc/|g" -e "s|/run/|$R/run/|g" \
		-e "s|^SD=/mnt/mmcblk0p1$|SD=$R/sd|" -e "s|^SD_DEV=/dev/mmcblk0$|SD_DEV=$R/dev/mmcblk0|" \
		-e "s|^MOUNTS=/proc/mounts$|MOUNTS=$R/proc/mounts|" \
		-e "s|^REBOOT=/sbin/reboot$|REBOOT=$R/bin/reboot-stand-in|" \
		-e "s|^HOSTNAME_CMD=/bin/hostname$|HOSTNAME_CMD=$R/bin/hostname-stand-in|" \
		-e "s|^CHPASSWD=/usr/sbin/chpasswd$|CHPASSWD=$R/bin/chpasswd-stand-in|" \
		-e "s|^IPV6_CONF=/proc/sys/net/ipv6/conf$|IPV6_CONF=$R/proc/ipv6|" \
		-e "s|killall odhcp6c|$R/bin/killall-stand-in odhcp6c|" \
		-e "s|^PLATFORM_FILE=/usr/share/burbumara/plataforma$|PLATFORM_FILE=$R/plataforma|" \
		-e "s|^ZONES=/usr/share/burbumara/zonas$|ZONES=$R/zonas|" \
		"$FILES/burbumara-conf" >"$R/bin/burbumara-conf"
	if grep -n -E '=/(usr/)?(sbin|bin|proc|mnt|dev|share)/|killall odhcp6c' "$R/bin/burbumara-conf"; then
		echo "STOP: a real system path is left in burbumara-conf under test"; exit 3
	fi
	sed -e "1s|^#!/bin/sh|#!$R/bin/sh|" \
		-e "s|SD=/mnt/mmcblk0p1|SD=$R/sd|" -e "s|/proc/mounts|$R/proc/mounts|g" \
		-e 's|echo -c [0-9]* -e |echo |; s|echo -c [0-9]* |echo |' \
		"$FILES/S10burbumara" >"$R/bin/S10burbumara"
	chmod +x "$R/bin/burbumara-conf" "$R/bin/S10burbumara"

	echo '{}' >"$R/etc/thingino.json"
	echo "/dev/mmcblk0p1 $R/sd vfat rw 0 0" >"$R/proc/mounts"
	[ "${2:-thingino}" = openipc ] && openipc_root "$R"
}
# The same root as an OpenIPC (HiSilicon) camera: the platform file, its
# daynightd settings, and stand-ins for what the scripts drive there.
openipc_root() {
	R=$1
	echo openipc >"$R/plataforma"
	mkdir -p "$R/etc/burbumara"
	echo '{"daynight":{"controls":{"color":true,"ircut":true,"ir850":true}}}' >"$R/etc/burbumara/daynight.json"
	rm -f "$R/bin/fw_setenv"
	for c in bin/burbumara-daynight etc/init.d/S95prudynt etc/init.d/S96burbumara-placa etc/init.d/S31hostname; do
		printf '#!/bin/sh\necho "%s $*" >>"$ROOT/calls"\n' "${c##*/}" >"$R/$c"; chmod +x "$R/$c"
	done
	# fw_setenv: the bootloader's environment, kept in $ROOT/env as name=value
	cat >"$R/bin/fw_setenv" <<-'EOF'
	#!/bin/sh
	echo "fw_setenv $1" >>"$ROOT/calls"
	touch "$ROOT/env"; grep -v "^$1=" "$ROOT/env" >"$ROOT/env.tmp"; echo "$1=$2" >>"$ROOT/env.tmp"; mv "$ROOT/env.tmp" "$ROOT/env"
	EOF
	chmod +x "$R/bin/fw_setenv"
	# What the package builds from the zone database, for three zones (the
	# rules are tzdata's: the last line of each zone file)
	printf '%s\n' 'Europe/Madrid CET-1CEST,M3.5.0,M10.5.0/3' 'America/New_York EST5EDT,M3.2.0,M11.1.0' 'Etc/UTC UTC0' >"$R/zonas"
	echo 'server pool.ntp.org iburst' >"$R/etc/ntp.conf"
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
