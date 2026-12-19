################################################################################
#
# burbumara
#
################################################################################

BURBUMARA_VERSION = 0.2.7
BURBUMARA_SITE_METHOD = local
BURBUMARA_LICENSE = GPL-2.0
# Where the firmware looks for its updates.
BURBUMARA_REPO = Nebur692/burbumara

# Two bases: Thingino for the Ingenic cameras, OpenIPC for the HiSilicon ones.
# compila.sh copies this package into the base's own package tree.
ifneq ($(BR2_EXTERNAL_THINGINO_PATH),)
BURBUMARA_PLATFORM = thingino
BURBUMARA_SITE = $(BR2_EXTERNAL_THINGINO_PATH)/package/burbumara
BURBUMARA_DEPENDENCIES = mbedtls
else
BURBUMARA_PLATFORM = openipc
BURBUMARA_SITE = $(BR2_EXTERNAL_GENERAL_PATH)/package/burbumara
BURBUMARA_DEPENDENCIES = mbedtls-openipc
endif

# The Home Assistant agent: the ESPHome native API (src/esphome/: protobuf,
# Noise encryption on mbedtls, the API server, mDNS), no other library.
# The update signature checker: the release public key built in, mbedtls.
BURBUMARA_AGENT_SRC = burbumara-agente.c esphome/api.c esphome/pb.c esphome/noise.c esphome/mdns.c esphome/voz.c
define BURBUMARA_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -Os -Wall -Wextra -Werror -I$(@D)/src \
		-DBURBUMARA_REPO='"$(BURBUMARA_REPO)"' \
		-o $(@D)/burbumara-agente $(addprefix $(@D)/src/,$(BURBUMARA_AGENT_SRC)) \
		$(TARGET_LDFLAGS) -lmbedcrypto -lm
	sed 's/.*/"&\\n"/' $(@D)/files/burbumara-firma.pub >$(@D)/src/burbumara-firma.pub.h
	$(TARGET_CC) $(TARGET_CFLAGS) -Os -Wall -Wextra -Werror -I$(@D)/src \
		-o $(@D)/burbumara-firma $(@D)/src/burbumara-firma.c $(TARGET_LDFLAGS) -lmbedcrypto
	$(TARGET_STRIP) $(@D)/burbumara-agente $(@D)/burbumara-firma
endef

# Compressed swap in RAM, like the vendor firmware (zram 16 MB, swappiness 100).
define BURBUMARA_LINUX_CONFIG_FIXUPS
	$(call KCONFIG_ENABLE_OPT,CONFIG_SWAP)
	$(call KCONFIG_ENABLE_OPT,CONFIG_ZSMALLOC)
	$(call KCONFIG_ENABLE_OPT,CONFIG_ZRAM)
endef

# What every BurbuMara camera has, whatever its base.
define BURBUMARA_INSTALL_COMMON
	$(INSTALL) -D -m 0755 $(@D)/burbumara-agente $(TARGET_DIR)/usr/sbin/burbumara-agente
	$(INSTALL) -D -m 0755 $(@D)/burbumara-firma $(TARGET_DIR)/usr/sbin/burbumara-firma
	$(INSTALL) -D -m 0644 $(@D)/files/timbre.wav $(TARGET_DIR)/usr/share/burbumara/timbre.wav
	$(INSTALL) -D -m 0644 $(@D)/files/ding.wav $(TARGET_DIR)/usr/share/burbumara/ding.wav
	echo "$(BURBUMARA_VERSION)" >$(TARGET_DIR)/usr/share/burbumara/version
	echo "$(BURBUMARA_REPO)" >$(TARGET_DIR)/usr/share/burbumara/repo
	echo "$(BURBUMARA_PLATFORM)" >$(TARGET_DIR)/usr/share/burbumara/plataforma
endef

# The settings, the watchdog and the updates are the same scripts on both
# bases; they read /usr/share/burbumara/plataforma for what differs.
ifeq ($(BURBUMARA_PLATFORM),thingino)
define BURBUMARA_INSTALL_PLATFORM
	$(INSTALL) -D -m 0755 $(@D)/files/S10burbumara $(TARGET_DIR)/etc/init.d/S10burbumara
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-conf $(TARGET_DIR)/usr/sbin/burbumara-conf
	$(INSTALL) -D -m 0755 $(@D)/files/S33burbumara-vigia $(TARGET_DIR)/etc/init.d/S33burbumara-vigia
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-vigia $(TARGET_DIR)/usr/sbin/burbumara-vigia
	$(INSTALL) -D -m 0755 $(@D)/files/S89burbumara-sd $(TARGET_DIR)/etc/init.d/S89burbumara-sd
	$(INSTALL) -D -m 0755 $(@D)/files/S92burbumara-agente $(TARGET_DIR)/etc/init.d/S92burbumara-agente
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-ota $(TARGET_DIR)/usr/sbin/burbumara-ota
	$(INSTALL) -D -m 0644 $(@D)/files/burbumara.conf.example $(TARGET_DIR)/usr/share/burbumara/burbumara.conf.example
endef
else
# OpenIPC starts in another order: the SD card is mounted by mdev (S38) and
# the WiFi comes up at S40, so the card's settings go at S39; the streamer
# starts at S95, after the vendor's modules (S70), so the watchdog goes after
# it, at S97. OpenIPC's busybox has no "echo -c".
# The camera's model (for updates) is written by compila-openipc.sh.
# OpenIPC keeps the time zone as a POSIX rule in /etc/TZ and has no zone
# names: the names of the build machine's zone database, with their rules.
BURBUMARA_ZONEINFO = /usr/share/zoneinfo
define BURBUMARA_ZONES
	[ -f $(BURBUMARA_ZONEINFO)/Europe/Madrid ] || { echo "burbumara: no zone database in $(BURBUMARA_ZONEINFO)"; exit 1; }
	cd $(BURBUMARA_ZONEINFO) && find Africa America Antarctica Asia Atlantic Australia Europe Indian Pacific Etc \
		-type f 2>/dev/null | LC_ALL=C sort | while read -r z; do \
		r=$$(tail -n 1 "$$z"); \
		case "$$r" in "" | *" "*) ;; *) echo "$$z $$r" ;; esac; \
	done >$(@D)/zonas
	grep -q '^Europe/Madrid CET-1CEST,M3.5.0,M10.5.0/3$$' $(@D)/zonas || { echo "burbumara: zone table is wrong"; exit 1; }
endef
define BURBUMARA_INSTALL_PLATFORM
	sed 's/echo -c [0-9]* /echo /' $(@D)/files/S10burbumara >$(@D)/S39burbumara
	$(INSTALL) -D -m 0755 $(@D)/S39burbumara $(TARGET_DIR)/etc/init.d/S39burbumara
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-conf $(TARGET_DIR)/usr/sbin/burbumara-conf
	sed 's/echo -c [0-9]* /echo /' $(@D)/files/S33burbumara-vigia >$(@D)/S97burbumara-vigia
	$(INSTALL) -D -m 0755 $(@D)/S97burbumara-vigia $(TARGET_DIR)/etc/init.d/S97burbumara-vigia
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-vigia $(TARGET_DIR)/usr/sbin/burbumara-vigia
	sed 's/echo -c [0-9]* /echo /' $(@D)/files/S89burbumara-sd >$(@D)/S89burbumara-sd
	$(INSTALL) -D -m 0755 $(@D)/S89burbumara-sd $(TARGET_DIR)/etc/init.d/S89burbumara-sd
	sed 's/echo -c [0-9]* /echo /' $(@D)/files/S92burbumara-agente >$(@D)/S92burbumara-agente
	$(INSTALL) -D -m 0755 $(@D)/S92burbumara-agente $(TARGET_DIR)/etc/init.d/S92burbumara-agente
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-ota $(TARGET_DIR)/usr/sbin/burbumara-ota
	$(INSTALL) -D -m 0644 $(@D)/files/burbumara.conf.example $(TARGET_DIR)/usr/share/burbumara/burbumara.conf.example
	$(INSTALL) -D -m 0644 $(@D)/files/modelo $(TARGET_DIR)/usr/share/burbumara/modelo
	$(BURBUMARA_ZONES)
	$(INSTALL) -D -m 0644 $(@D)/zonas $(TARGET_DIR)/usr/share/burbumara/zonas
endef
endif

define BURBUMARA_INSTALL_TARGET_CMDS
	$(BURBUMARA_INSTALL_COMMON)
	$(BURBUMARA_INSTALL_PLATFORM)
endef

# Standby (the "Camera" switch) must hold after a power cut: the streamer and
# daynightd do not start while /run/burbumara/standby exists (S10burbumara
# creates it at boot from the saved setting). Their init scripts belong to
# other packages, so the check is added here, after every package is in.
define BURBUMARA_STANDBY_GUARD
	for s in S31prudynt S10daynightd; do \
		f=$(TARGET_DIR)/etc/init.d/$$s; \
		grep -q '^start() {$$' $$f || { echo "burbumara: no start() in $$s"; exit 1; }; \
		grep -q burbumara/standby $$f || \
			sed -i '/^start() {$$/a\	[ -e /run/burbumara/standby ] \&\& { echo "BurbuMara standby: not starting"; return 0; }' $$f; \
	done
endef

# No ONVIF: Frigate only uses it for PTZ, and the Mi 2K does not move. Two-way
# talk does not need it (the backchannel is part of prudynt's RTSP). Thingino
# forces the package in with BR2_THINGINO_DEV_IPCAM, so it is removed here, after
# every package is installed.
define BURBUMARA_REMOVE_ONVIF
	rm -rf $(TARGET_DIR)/var/www/onvif
	rm -f $(TARGET_DIR)/usr/sbin/onvif_notify_server $(TARGET_DIR)/usr/sbin/wsd_simple_server \
		$(TARGET_DIR)/etc/onvif.json $(TARGET_DIR)/etc/init.d/S96onvif_discovery \
		$(TARGET_DIR)/etc/init.d/S97onvif_notify
endef
# Services of Thingino that BurbuMara does not use: each one less is memory
# and an open door less. mdnsd (.local names: Home Assistant and Frigate use
# MQTT and the address), WireGuard (no VPN on the camera), the local recorder
# (Frigate records) and mqttsub (the web page's MQTT; the agent is ours).
# Kept: netwatch (it restarts the camera if the network stays lost, which
# nothing else does), the console getty (serial port only) and the web page.
# Thingino installs them whatever the configuration says, so they are taken
# out here, after every package is in. The streamer's start-up waits up to
# 2 x 15 s for the recorder: that wait goes too.
define BURBUMARA_REMOVE_UNUSED
	rm -f $(TARGET_DIR)/etc/init.d/S50mdnsd $(TARGET_DIR)/usr/sbin/mdnsd $(TARGET_DIR)/usr/bin/mquery \
		$(TARGET_DIR)/etc/init.d/S42wireguard $(TARGET_DIR)/usr/bin/wg $(TARGET_DIR)/usr/bin/wg-quick \
		$(TARGET_DIR)/etc/init.d/S98recorder $(TARGET_DIR)/etc/init.d/S95recordmgr $(TARGET_DIR)/usr/sbin/recordmgr \
		$(TARGET_DIR)/etc/init.d/S91mqttsub
	f=$(TARGET_DIR)/etc/init.d/S31prudynt; \
	grep -q '^resume_recorder() {$$' $$f || { echo "burbumara: no resume_recorder() in S31prudynt"; exit 1; }; \
	grep -q 'S98recorder ] || return 0' $$f || \
		sed -i '/^resume_recorder() {$$/a\	[ -x /etc/init.d/S98recorder ] || return 0' $$f
endef
# The camera never speaks on its own: Thingino says its name through the speaker
# on the first start after it is flashed (S97sysupgrade), at any hour. The mark
# that the install is complete stays; only the voice goes. S97sysupgrade comes
# from Thingino's rootfs overlay, copied after the finalize hooks have run (and
# with its sound's extension still a placeholder then): so this is a rootfs
# pre-command hook, on the finished copy the image is made from, as Thingino's
# own thingino-sounds does for that placeholder. A missing script fails the
# build: a hook that finds nothing to do must not pass in silence.
define BURBUMARA_NO_VOICE
	f=$(TARGET_DIR)/etc/init.d/S97sysupgrade; \
	[ -e $$f ] || { echo "burbumara: no S97sysupgrade in the image"; exit 1; }; \
	sed -i 's/^\([[:space:]]*\)play \/usr\/share\/sounds\/thingino\.[^[:space:]]*$$/\1: # BurbuMara: no voice/' $$f; \
	! grep -q 'play ' $$f || { echo "burbumara: S97sysupgrade still plays a sound"; exit 1; }; \
	sh -n $$f || { echo "burbumara: S97sysupgrade broken"; exit 1; }
	rm -f $(TARGET_DIR)/usr/share/sounds/thingino.*
endef
ifeq ($(BR2_PACKAGE_BURBUMARA)$(BURBUMARA_PLATFORM),ythingino)
TARGET_FINALIZE_HOOKS += BURBUMARA_REMOVE_ONVIF BURBUMARA_REMOVE_UNUSED BURBUMARA_STANDBY_GUARD
ROOTFS_PRE_CMD_HOOKS += BURBUMARA_NO_VOICE
endif

$(eval $(generic-package))
