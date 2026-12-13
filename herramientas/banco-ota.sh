#!/bin/bash
# Test bench for burbumara-ota (firmware updates) and burbumara-firma.
#
#   herramientas/banco-ota.sh <busybox> <jct>
#
# Runs the real updater under busybox ash in a throw-away root. The flash is
# faked: /proc/mtd lists two partitions whose /dev/mtdN are plain files, and
# flashcp/flash_eraseall are stand-ins on them. Releases are local files
# (file:// URLs) signed with a throw-away key; the checker is built for this
# machine with that key. Nothing touches a real partition, the real
# watchdog, or reboots this machine.
# Needs gcc, the mbedtls headers (libmbedtls-dev), openssl, curl and python3
# (a local web server: GitHub answers 404 for a model it has no update for).
# Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
BB=${1:?busybox binary}; JCT=${2:?jct binary}
REPO=$(cd "$(dirname "$0")/.." && pwd)
FILES=$REPO/paquetes/burbumara/files
for t in gcc openssl curl python3; do command -v $t >/dev/null || { echo "missing: $t"; exit 2; }; done
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-ota.XXXXXX")
WEB=""
trap '[ -n "$WEB" ] && kill "$WEB" 2>/dev/null; rm -r -- "${BASE:?}"' EXIT
. "$REPO/herramientas/raiz-falsa.sh"

MODEL=test_cam_t31
# Two keys: the one built into the checker, and a stranger's.
openssl ecparam -name prime256v1 -genkey -noout -out "$BASE/key" 2>/dev/null
openssl ec -in "$BASE/key" -pubout -out "$BASE/key.pub" 2>/dev/null
openssl ecparam -name prime256v1 -genkey -noout -out "$BASE/other" 2>/dev/null
sed 's/.*/"&\\n"/' "$BASE/key.pub" >"$BASE/burbumara-firma.pub.h"
gcc -Os -Wall -Wextra -Werror -I"$BASE" -o "$BASE/firma" "$REPO/paquetes/burbumara/src/burbumara-firma.c" -lmbedcrypto ||
	{ echo "FAIL  build of burbumara-firma"; exit 1; }

# A release: kernel, rootfs, manifest, signature. $1 = dir, $2 = version,
# $3 = model, $4 = signing key; KS/RS = sizes in bytes.
release() {
	d=$1; mkdir -p "$d"
	head -c "${KS:-100000}" /dev/urandom >"$d/$3.kernel"
	head -c "${RS:-300000}" /dev/urandom >"$d/$3.rootfs"
	{
		echo BURBUMARA_OTA=1; echo "IMAGE_ID=$3"; echo "VERSION=$2"
		echo "KERNEL_SIZE=$(wc -c <"$d/$3.kernel")"; echo "KERNEL_SHA256=$(sha256sum "$d/$3.kernel" | cut -d' ' -f1)"
		echo "ROOTFS_SIZE=$(wc -c <"$d/$3.rootfs")"; echo "ROOTFS_SHA256=$(sha256sum "$d/$3.rootfs" | cut -d' ' -f1)"
	} >"$d/$3.manifest"
	openssl dgst -sha256 -sign "$4" -out "$d/$3.manifest.sig" "$d/$3.manifest"
}

camera() { # camera <name> [openipc]
	mkroot "$1" "${2:-thingino}"; R=$BASE/$1
	mkdir -p "$R/dev" "$R/proc" "$R/usr/share/burbumara" "$R/tmp" "$R/run/burbumara"
	printf 'mtd0: 00050000 00010000 "boot"\nmtd3: 00190000 00010000 "kernel"\nmtd4: 00700000 00010000 "rootfs"\nmtd5: 00700000 00010000 "data"\n' >"$R/proc/mtd"
	for m in mtd0 mtd3 mtd4 mtd5; do printf 'OLD %s\n' $m >"$R/dev/$m"; done
	# Like the camera's 3.10 kernel: no MemAvailable (measured 11-12-2026).
	printf 'MemTotal:          33724 kB\nMemFree:           14880 kB\nBuffers:            1000 kB\nCached:             2796 kB\n' >"$R/proc/meminfo"
	# OpenIPC: no IMAGE_ID in os-release; the model is a file of the package
	if [ "${2:-}" = openipc ]; then printf 'NAME=Buildroot\n' >"$R/etc/os-release"; echo "$MODEL" >"$R/usr/share/burbumara/modelo"
	else printf 'IMAGE_ID=%s\n' "$MODEL" >"$R/etc/os-release"; fi
	[ "${2:-}" = openipc ] && echo openipc >"$R/usr/share/burbumara/plataforma"
	echo 0.1.0 >"$R/usr/share/burbumara/version"
	cp "$BASE/firma" "$R/bin/burbumara-firma"; cp "$BB" "$R/bin/busybox.copy"
	ln -sf "$(command -v curl)" "$R/bin/curl"
	rm -f "$R/bin/flashcp" "$R/bin/flash_eraseall" "$R/bin/reboot"
	# flashcp writes the file; $ROOT/flashmode: fail = always fails,
	# corrupt-once = the first write is damaged (read back must catch it).
	cat >"$R/bin/flashcp" <<-'EOF'
	#!/bin/sh
	echo "flashcp ${2##*/}" >>"$ROOT/calls"
	case "$(cat "$ROOT/flashmode" 2>/dev/null)" in
	fail) exit 1 ;;
	corrupt-once) /bin/rm -f "$ROOT/flashmode"; /usr/bin/head -c 4096 /dev/urandom >"$2"; exit 0 ;;
	esac
	cat "$1" >"$2"
	EOF
	printf '#!/bin/sh\necho "flash_eraseall ${1##*/}" >>"$ROOT/calls"\n: >"$1"\n' >"$R/bin/flash_eraseall"
	printf '#!/bin/sh\necho reboot >>"$ROOT/calls"\n' >"$R/bin/reboot"
	# The services of a real image: the ones the updater stops and others that
	# must never be stopped (on the camera, stopping all of them lost the WiFi).
	if [ "${2:-}" = openipc ]; then
		SERVICES="S01syslogd S38mdev S40network S49ntpd S50dropbear S60crond S70vendor S92burbumara-agente S95prudynt S96burbumara-placa S97burbumara-vigia"
	else
		SERVICES="S01syslogd S30dropbear S31prudynt S33burbumara-vigia S36wireless S37cfg-autorestore S38wpa_supplicant S40network S50mdnsd S52netwatch S92burbumara-agente S98recorder"
	fi
	for s in $SERVICES; do
		printf '#!/bin/sh\necho "%s $1" >>"$ROOT/calls"\n' "$s" >"$R/etc/init.d/$s"
	done
	rm -f "$R/etc/init.d/S10daynightd"
	# Stage 2 runs with a clean environment (no $ROOT): these three must
	# carry the root's path, or they would write outside it.
	sed -i "s|\$ROOT|$R|g" "$R/bin/flashcp" "$R/bin/flash_eraseall" "$R/bin/reboot"
	chmod +x "$R"/bin/flashcp "$R"/bin/flash_eraseall "$R"/bin/reboot "$R"/etc/init.d/*
	: >"$R/calls"
	sed -e "1s|^#!/bin/sh|#!$R/bin/sh|" \
		-e "s|^W=/tmp/bm-ota$|W=$R/tmp/bm-ota|" -e "s|^LOCK=/run/|LOCK=$R/run/|" \
		-e "s|^LAST=/etc/|LAST=$R/etc/|" -e "s|^REPO_FILE=/usr/|REPO_FILE=$R/usr/|" \
		-e "s|^VERSION_FILE=/usr/|VERSION_FILE=$R/usr/|" -e "s|^OS_RELEASE=/etc/|OS_RELEASE=$R/etc/|" \
		-e "s|^PROC_MTD=/proc/mtd$|PROC_MTD=$R/proc/mtd|" -e "s|^DEV=/dev$|DEV=$R/dev|" \
		-e "s|^MEMINFO=/proc/meminfo$|MEMINFO=$R/proc/meminfo|" -e "s|^INITD=/etc/init.d$|INITD=$R/etc/init.d|" \
		-e "s|^BUSYBOX=/bin/busybox$|BUSYBOX=$R/bin/busybox.copy|" \
		-e "s|^FIRMA=/usr/sbin/burbumara-firma$|FIRMA=$R/bin/burbumara-firma|" \
		-e "s|^PLATFORM_FILE=/usr/share/|PLATFORM_FILE=$R/usr/share/|" -e "s|^MODEL_FILE=/usr/share/|MODEL_FILE=$R/usr/share/|" \
		-e "s|/proc/sys/vm/drop_caches|$R/drop_caches|" -e "s|/proc/jz/reset/reset|$R/jz_reset|" \
		"$FILES/burbumara-ota" >"$R/bin/burbumara-ota"
	chmod +x "$R/bin/burbumara-ota"
	# Every system path must have been moved into the root.
	if grep -E '^(W|LOCK|LAST|REPO_FILE|VERSION_FILE|OS_RELEASE|PROC_MTD|DEV|MEMINFO|INITD|BUSYBOX|FIRMA|PLATFORM_FILE|MODEL_FILE)=/' "$R/bin/burbumara-ota" |
		grep -qv "^[A-Z_]*=$R/" || grep -qE '"?/proc/(sys|jz)' "$R/bin/burbumara-ota" ||
		[ "$(grep -cE "^(W|LOCK|LAST|REPO_FILE|VERSION_FILE|OS_RELEASE|PROC_MTD|DEV|MEMINFO|INITD|BUSYBOX|FIRMA|PLATFORM_FILE|MODEL_FILE)=$R/" "$R/bin/burbumara-ota")" != 14 ]; then
		echo "STOP: a real system path is left in the updater under test"; exit 3
	fi
}
ota() { # ota <release dir | http URL> [older]: run the update; returns its exit code
	case $1 in http*) u=$1 ;; *) u=file://$1 ;; esac
	env -i ROOT="$R" PATH="$R/bin" OTA_REBOOT="$R/bin/reboot" "$R/bin/sh" -c "burbumara-ota install $u ${2:-}" >>"$R/out" 2>&1
}
# The stage 2 runs detached from stage 1's exec: wait for its result.
until_() { for _ in $(seq $(($1 * 10))); do eval "$2" && return 0; sleep 0.1; done; return 1; }
same() { cmp -s "$1" "$2"; }
untouched() { [ "$(cat "$R/dev/mtd3")" = "OLD mtd3" ] && [ "$(cat "$R/dev/mtd4")" = "OLD mtd4" ]; }
# code NNN: the result line carries burburito code 042-001-141-NNN (what HA shows).
code() { grep -q "^[^ ]* error 042-001-141-$1 " "$R/etc/burbumara-ota.last"; }

# 1. A good update: both parts written and read back, data and boot untouched.
camera good; REL=$BASE/rel-good; release "$REL" 0.2.0 $MODEL "$BASE/key"
ota "$REL"
check "good: restart asked"              'until_ 10 "grep -q ^reboot\$ \"$R/calls\""'
check "good: kernel written"             'same "$R/dev/mtd3" "$REL/$MODEL.kernel"'
check "good: rootfs written"             'same "$R/dev/mtd4" "$REL/$MODEL.rootfs"'
check "good: boot and data untouched"    '[ "$(cat "$R/dev/mtd0")" = "OLD mtd0" ] && [ "$(cat "$R/dev/mtd5")" = "OLD mtd5" ]'
check "good: result ok 0.2.0"            'grep -q " ok 0.2.0 installed$" "$R/etc/burbumara-ota.last"'
check "good: watchdogs, then video stopped" '[ "$(grep " stop$" "$R/calls" | tr "\n" " ")" = "S33burbumara-vigia stop S52netwatch stop S98recorder stop S31prudynt stop " ]'
check "good: nothing else stopped"       '! grep " stop$" "$R/calls" | grep -qvE "^(S33burbumara-vigia|S52netwatch|S98recorder|S31prudynt) stop$"'

# 2. Signed by someone else: refused before anything is stopped or written.
camera badsig; REL=$BASE/rel-badsig; release "$REL" 0.2.0 $MODEL "$BASE/other"
ota "$REL"; rc=$?
check "bad signature: refused (1)"       '[ $rc = 1 ] && grep -q "NOT signed" "$R/out" && code 041'
check "bad signature: nothing done"      'untouched && [ ! -s "$R/calls" ]'

# 3. Another model.
camera model; REL=$BASE/rel-model; release "$REL" 0.2.0 $MODEL "$BASE/key"
sed -i "s/^IMAGE_ID=.*/IMAGE_ID=other_cam/" "$REL/$MODEL.manifest"
openssl dgst -sha256 -sign "$BASE/key" -out "$REL/$MODEL.manifest.sig" "$REL/$MODEL.manifest"
ota "$REL"; rc=$?
check "other model: refused"             '[ $rc = 1 ] && grep -q "another model" "$R/out" && code 102 && untouched && [ ! -s "$R/calls" ]'

# 4. The version already installed.
camera same; REL=$BASE/rel-same; release "$REL" 0.1.0 $MODEL "$BASE/key"
ota "$REL"; rc=$?
check "same version: nothing to do (0)"  '[ $rc = 0 ] && untouched && [ ! -s "$R/calls" ]'

# 4b. An older version (12-12-2026: GitHub's "latest" was older than the
# camera's): refused before anything is stopped; numbers compare as numbers.
camera older; REL=$BASE/rel-older; release "$REL" 0.0.10 $MODEL "$BASE/key"
ota "$REL"; rc=$?
check "older version: refused (1)"       '[ $rc = 1 ] && grep -q "older than the installed 0.1.0" "$R/out" && code 140'
check "older version: nothing done"      'untouched && [ ! -s "$R/calls" ]'
camera newer; echo 0.1.9 >"$R/usr/share/burbumara/version"; REL=$BASE/rel-newer; release "$REL" 0.1.10 $MODEL "$BASE/key"
ota "$REL"; rc=$?
check "0.1.10 after 0.1.9: not older"    'grep -q "updating 0.1.9 -> 0.1.10" "$R/out"'
camera back; REL=$BASE/rel-back; release "$REL" 0.0.9 $MODEL "$BASE/key"
ota "$REL" older; rc=$?
check "older on purpose: goes ahead"     'grep -q "updating 0.1.0 -> 0.0.9" "$R/out" && until_ 10 "grep -q ^reboot\$ \"$R/calls\""'

# 5. A part damaged on the way: services back, nothing written.
camera damaged; REL=$BASE/rel-damaged; release "$REL" 0.2.0 $MODEL "$BASE/key"
printf 'X' | dd of="$REL/$MODEL.rootfs" bs=1 seek=1000 conv=notrunc 2>/dev/null
ota "$REL"; rc=$?
check "damaged: refused (checksum)"      '[ $rc = 1 ] && grep -q "damaged" "$R/out" && code 065 && untouched'
check "damaged: services started again"  'grep -q "^S31prudynt start$" "$R/calls"'

# 6. Not enough RAM for both parts.
camera ram; REL=$BASE/rel-ram; release "$REL" 0.2.0 $MODEL "$BASE/key"
printf 'MemTotal:          33724 kB\nMemFree:            3000 kB\n' >"$R/proc/meminfo"
ota "$REL"; rc=$?
check "low RAM: refused, services back"  '[ $rc = 1 ] && grep -q "not enough free memory (3000 kB" "$R/out" && code 084 && untouched && grep -q "^S31prudynt start$" "$R/calls"'
check "low RAM: restarted in reverse"    '[ "$(grep " start$" "$R/calls" | tr "\n" " ")" = "S31prudynt start S98recorder start S52netwatch start S33burbumara-vigia start " ]'
camera ram2; REL=$BASE/rel-ram2; release "$REL" 0.2.0 $MODEL "$BASE/key"
printf 'MemTotal: 65536 kB\nMemFree: 30000 kB\nMemAvailable: 3000 kB\n' >"$R/proc/meminfo"
ota "$REL"; rc=$?
check "low RAM: MemAvailable wins if there" '[ $rc = 1 ] && grep -q "not enough free memory (3000 kB" "$R/out" && untouched'

# 7. Larger than its partition.
camera big; REL=$BASE/rel-big; KS=1700000 release "$REL" 0.2.0 $MODEL "$BASE/key"
ota "$REL"; rc=$?
check "too big: refused before stopping" '[ $rc = 1 ] && grep -q "does not fit" "$R/out" && code 066 && untouched && [ ! -s "$R/calls" ]'

# 8. Writing fails 3 times: no restart, error kept, a retry is allowed.
camera wfail; REL=$BASE/rel-wfail; release "$REL" 0.2.0 $MODEL "$BASE/key"; echo fail >"$R/flashmode"
ota "$REL"
check "write fails: error recorded"      'until_ 30 "grep -q \"error 042-001-141-500 flash write failed\" \"$R/etc/burbumara-ota.last\""'
check "write fails: 3 tries, no restart" '[ "$(grep -c "^flashcp mtd3$" "$R/calls")" = 3 ] && ! grep -q "^reboot$" "$R/calls"'
check "write fails: lock released"       '[ ! -e "$R/run/burbumara/ota.lock" ]'

# 9. The first write comes out wrong: the read back catches it, try 2 is good.
camera reread; REL=$BASE/rel-reread; release "$REL" 0.2.0 $MODEL "$BASE/key"; echo corrupt-once >"$R/flashmode"
ota "$REL"
check "bad write: caught and retried"    'until_ 15 "grep -q ^reboot\$ \"$R/calls\"" && same "$R/dev/mtd3" "$REL/$MODEL.kernel" && grep -q "read back differs (try 1)" "$R/tmp/bm-ota/ota.log"'

# 10. Two updates at once: the second is refused.
camera lock; REL=$BASE/rel-lock; release "$REL" 0.2.0 $MODEL "$BASE/key"; mkdir -p "$R/run/burbumara/ota.lock"
ota "$REL"; rc=$?
check "already running: refused"         '[ $rc = 1 ] && untouched && [ ! -s "$R/calls" ]'

# 11. A command hidden in the manifest is never run (it is signed, but checked).
camera inject; REL=$BASE/rel-inject; release "$REL" '0.2.0;touch$IFS'"$BASE"'/pwned' $MODEL "$BASE/key"
ota "$REL"; rc=$?
check "injected version: refused"        '[ $rc = 1 ] && grep -q "bad version" "$R/out" && [ ! -e "$BASE/pwned" ] && untouched'

# 12. Over HTTP, like GitHub: a release without this model (404), then no server.
PORT=$((20000 + $$ % 20000))
python3 -m http.server -b 127.0.0.1 -d "$BASE" $PORT >/dev/null 2>&1 & WEB=$!
until_ 5 "curl -fs -o /dev/null http://127.0.0.1:$PORT/"
camera nomodel
ota "http://127.0.0.1:$PORT/rel-none"; rc=$?
check "not published for it: 062"        '[ $rc = 1 ] && code 062 && untouched && [ ! -s "$R/calls" ]'
kill "$WEB"; wait "$WEB" 2>/dev/null; WEB=""
camera noserver
ota "http://127.0.0.1:$PORT/rel-good"; rc=$?
check "no server: 001"                   '[ $rc = 1 ] && code 001 && untouched && [ ! -s "$R/calls" ]'

# 13. The checker on its own: a changed manifest no longer matches.
REL=$BASE/rel-good; cp "$REL/$MODEL.manifest" "$BASE/m2"; echo "VERSION=9.9.9" >>"$BASE/m2"
"$BASE/firma" "$BASE/m2" "$REL/$MODEL.manifest.sig" 2>/dev/null; rc=$?
check "checker: changed manifest = 1"    '[ $rc = 1 ]'

# 13. On OpenIPC: the model from the package's file (its os-release has no
# IMAGE_ID), and OpenIPC's services: the watchdog, cron, the board and the
# video stopped; the network, ntpd, dropbear and the vendor's modules never.
camera oigood openipc; REL=$BASE/rel-oigood; release "$REL" 0.2.0 $MODEL "$BASE/key"
ota "$REL"
check "oi good: restart asked"           'until_ 10 "grep -q ^reboot\$ \"$R/calls\""'
check "oi good: both parts written"      'same "$R/dev/mtd3" "$REL/$MODEL.kernel" && same "$R/dev/mtd4" "$REL/$MODEL.rootfs"'
check "oi good: its services, in order"  '[ "$(grep " stop$" "$R/calls" | tr "\n" " ")" = "S97burbumara-vigia stop S60crond stop S96burbumara-placa stop S95prudynt stop " ]'
camera oiram openipc; REL=$BASE/rel-oiram; release "$REL" 0.2.0 $MODEL "$BASE/key"
printf 'MemTotal:          59000 kB\nMemFree:            3000 kB\n' >"$R/proc/meminfo"
ota "$REL"; rc=$?
check "oi low RAM: started in reverse"   '[ $rc = 1 ] && untouched && [ "$(grep " start$" "$R/calls" | tr "\n" " ")" = "S95prudynt start S96burbumara-placa start S60crond start S97burbumara-vigia start " ]'
camera oinomodel openipc; rm "$R/usr/share/burbumara/modelo"; REL=$BASE/rel-oinomodel; release "$REL" 0.2.0 $MODEL "$BASE/key"
ota "$REL"; rc=$?
check "oi no model file: refused"      '[ $rc = 1 ] && grep -q "cannot tell this camera.s model" "$R/out" && untouched && [ ! -s "$R/calls" ]'

echo "---"; [ $fails = 0 ] && echo "ALL OK" || echo "$fails FAILED"
[ $fails = 0 ]
