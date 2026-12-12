################################################################################
#
# burbumara
#
################################################################################

BURBUMARA_VERSION = 0.1.10
BURBUMARA_SITE_METHOD = local
BURBUMARA_SITE = $(BR2_EXTERNAL_THINGINO_PATH)/package/burbumara
BURBUMARA_LICENSE = GPL-2.0
# Where the firmware looks for its updates.
BURBUMARA_REPO = Nebur692/burbumara

BURBUMARA_DEPENDENCIES = mbedtls

# The Home Assistant agent: one C file, no library beyond the C library.
# The update signature checker: the release public key built in, mbedtls.
define BURBUMARA_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -Os -Wall -Wextra -Werror \
		-DBURBUMARA_REPO='"$(BURBUMARA_REPO)"' \
		-o $(@D)/burbumara-agente $(@D)/src/burbumara-agente.c $(TARGET_LDFLAGS)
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

define BURBUMARA_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/files/S10burbumara $(TARGET_DIR)/etc/init.d/S10burbumara
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-conf $(TARGET_DIR)/usr/sbin/burbumara-conf
	$(INSTALL) -D -m 0755 $(@D)/files/S33burbumara-vigia $(TARGET_DIR)/etc/init.d/S33burbumara-vigia
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-vigia $(TARGET_DIR)/usr/sbin/burbumara-vigia
	$(INSTALL) -D -m 0755 $(@D)/files/S89burbumara-sd $(TARGET_DIR)/etc/init.d/S89burbumara-sd
	$(INSTALL) -D -m 0755 $(@D)/files/S92burbumara-agente $(TARGET_DIR)/etc/init.d/S92burbumara-agente
	$(INSTALL) -D -m 0755 $(@D)/burbumara-agente $(TARGET_DIR)/usr/sbin/burbumara-agente
	$(INSTALL) -D -m 0755 $(@D)/burbumara-firma $(TARGET_DIR)/usr/sbin/burbumara-firma
	$(INSTALL) -D -m 0755 $(@D)/files/burbumara-ota $(TARGET_DIR)/usr/sbin/burbumara-ota
	$(INSTALL) -D -m 0644 $(@D)/files/burbumara.conf.example $(TARGET_DIR)/usr/share/burbumara/burbumara.conf.example
	$(INSTALL) -D -m 0644 $(@D)/files/timbre.wav $(TARGET_DIR)/usr/share/burbumara/timbre.wav
	echo "$(BURBUMARA_VERSION)" >$(TARGET_DIR)/usr/share/burbumara/version
	echo "$(BURBUMARA_REPO)" >$(TARGET_DIR)/usr/share/burbumara/repo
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
ifeq ($(BR2_PACKAGE_BURBUMARA),y)
TARGET_FINALIZE_HOOKS += BURBUMARA_REMOVE_ONVIF BURBUMARA_REMOVE_UNUSED BURBUMARA_STANDBY_GUARD
endif

$(eval $(generic-package))
