################################################################################
#
# burbumara-jct
#
################################################################################

# The jct of the Thingino cameras (thingino-jct), for OpenIPC.
BURBUMARA_JCT_VERSION = v1.2.1
BURBUMARA_JCT_SITE = $(call github,themactep,jct,$(BURBUMARA_JCT_VERSION))
BURBUMARA_JCT_LICENSE = MIT
BURBUMARA_JCT_LICENSE_FILES = LICENSE
BURBUMARA_JCT_INSTALL_STAGING = YES

define BURBUMARA_JCT_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) CROSS_COMPILE=$(TARGET_CROSS) \
		LDFLAGS="$(TARGET_LDFLAGS)" -C $(@D) lib jct
endef

# Thingino also links libjson-c.so to libjct; here that would hide
# OpenIPC's real json-c, so only libjct and its own headers.
define BURBUMARA_JCT_INSTALL_STAGING_CMDS
	$(INSTALL) -D -m 0755 $(@D)/libjct.so $(STAGING_DIR)/usr/lib/libjct.so.1.0.0
	ln -sf libjct.so.1.0.0 $(STAGING_DIR)/usr/lib/libjct.so.1
	ln -sf libjct.so.1.0.0 $(STAGING_DIR)/usr/lib/libjct.so
	$(INSTALL) -D -m 0644 $(@D)/src/json_config.h $(STAGING_DIR)/usr/include/json_config.h
	$(INSTALL) -D -m 0644 $(@D)/src/jsonpath.h $(STAGING_DIR)/usr/include/jsonpath.h
endef

define BURBUMARA_JCT_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/libjct.so $(TARGET_DIR)/usr/lib/libjct.so.1.0.0
	ln -sf libjct.so.1.0.0 $(TARGET_DIR)/usr/lib/libjct.so.1
	ln -sf libjct.so.1.0.0 $(TARGET_DIR)/usr/lib/libjct.so
	$(INSTALL) -D -m 0755 $(@D)/jct $(TARGET_DIR)/usr/bin/jct
endef

# On the build machine: merges a camera's prudynt.json into the defaults.
define HOST_BURBUMARA_JCT_BUILD_CMDS
	$(HOST_MAKE_ENV) $(MAKE) CC="$(HOSTCC)" AR="$(HOSTAR)" -C $(@D) jct
endef

define HOST_BURBUMARA_JCT_INSTALL_CMDS
	$(INSTALL) -D -m 0755 $(@D)/jct $(HOST_DIR)/bin/jct
endef

$(eval $(generic-package))
$(eval $(host-generic-package))
