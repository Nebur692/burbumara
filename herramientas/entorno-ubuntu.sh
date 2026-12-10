#!/bin/sh
# Packages needed to build BurbuMara on Ubuntu 24.04 (a clean WSL or VM is best:
# Thingino needs coreutils >= 9, so Ubuntu 22.04 is too old).
#
#   sudo herramientas/entorno-ubuntu.sh
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -q
apt-get install -y -q --no-install-recommends ca-certificates locales tzdata \
	autoconf bc bison cpio cmake curl dialog file flex gawk git m4 make mtools nano parted patch perl \
	rsync swig unzip wget ripgrep shfmt nodejs npm build-essential ccache libcrypt-dev libgmp-dev \
	libncurses-dev libusb-1.0-0-dev u-boot-tools vim-tiny whiptail python3 python3-jsonschema \
	python3-gmpy2 python3-setuptools python3-dev python3-pyelftools libssl-dev libgnutls28-dev \
	xxd sudo openssl jq busybox-static \
	mosquitto mosquitto-clients libmbedtls-dev
# WSL: Windows paths have spaces, and Buildroot refuses a PATH with spaces.
if grep -qi microsoft /proc/version 2>/dev/null && ! grep -q appendWindowsPath /etc/wsl.conf 2>/dev/null; then
	printf '[interop]\nappendWindowsPath=false\n' >>/etc/wsl.conf
	echo "WSL: restart the distro (wsl --terminate <name>) to drop the Windows PATH"
fi
