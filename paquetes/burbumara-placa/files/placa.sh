# The board's pins, for the BurbuMara scripts: sourced, not run.
# /etc/burbumara/placa.conf names them (it comes from the camera's capa).
#
# BurbuMara (c) Nebur692 - GPL-2.0

[ -r /etc/burbumara/placa.conf ] && . /etc/burbumara/placa.conf
# the sysfs GPIO root; the test bench points it at a directory of its own
GPIO=${BURBUMARA_GPIO:-/sys/class/gpio}

# pin_set <pin> <0|1>: drives a sysfs GPIO; an empty pin is a part the
# board does not have, and nothing happens.
pin_set() {
	[ -n "$1" ] || return 0
	d=$GPIO/gpio$1
	[ -d "$d" ] || echo "$1" >"$GPIO/export" 2>/dev/null
	[ -d "$d" ] || { logger -t burbumara "GPIO $1 cannot be exported"; return 1; }
	echo out >"$d/direction" && echo "$2" >"$d/value" || return 1
	# the test bench checks the order of the writes, not only the end
	[ -z "$BURBUMARA_GPIO_TRAZA" ] || echo "$1=$2" >>"$BURBUMARA_GPIO_TRAZA"
}

# the opposite level of an "on" value
pin_off() { [ "$1" = 1 ] && echo 0 || echo 1; }
