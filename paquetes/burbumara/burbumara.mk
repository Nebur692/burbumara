################################################################################
#
# burbumara
#
################################################################################

BURBUMARA_VERSION = 0.1.0
BURBUMARA_SITE_METHOD = local
BURBUMARA_SITE = $(BR2_EXTERNAL_THINGINO_PATH)/package/burbumara/files
BURBUMARA_LICENSE = GPL-2.0

# Compressed swap in RAM, like the vendor firmware (zram 16 MB, swappiness 100).
define BURBUMARA_LINUX_CONFIG_FIXUPS
	$(call KCONFIG_ENABLE_OPT,CONFIG_SWAP)
	$(call KCONFIG_ENABLE_OPT,CONFIG_ZSMALLOC)
	$(call KCONFIG_ENABLE_OPT,CONFIG_ZRAM)
endef

define BURBUMARA_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/S10burbumara $(TARGET_DIR)/etc/init.d/S10burbumara
	$(INSTALL) -D -m 0755 $(@D)/burbumara-conf $(TARGET_DIR)/usr/sbin/burbumara-conf
	$(INSTALL) -D -m 0755 $(@D)/S33burbumara-vigia $(TARGET_DIR)/etc/init.d/S33burbumara-vigia
	$(INSTALL) -D -m 0755 $(@D)/burbumara-vigia $(TARGET_DIR)/usr/sbin/burbumara-vigia
	$(INSTALL) -D -m 0644 $(@D)/burbumara.conf.example $(TARGET_DIR)/usr/share/burbumara/burbumara.conf.example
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
ifeq ($(BR2_PACKAGE_BURBUMARA),y)
TARGET_FINALIZE_HOOKS += BURBUMARA_REMOVE_ONVIF
endif

$(eval $(generic-package))
