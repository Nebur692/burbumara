################################################################################
#
# burbumara-placa
#
################################################################################

# daynightd from the same Thingino commit as prudynt's patches, with the same
# BurbuMara patch as the Thingino cameras (0100: the day/night decision, from
# parches/thingino-daynightd, copied here by compila-openipc.sh). A single C
# file: put where Thingino keeps it (files/), so the patch applies as there.
BURBUMARA_PLACA_VERSION = 40b583734783720e3d44006c6f530bd438b7895f
BURBUMARA_PLACA_SITE = https://raw.githubusercontent.com/themactep/thingino-firmware/$(BURBUMARA_PLACA_VERSION)/package/thingino-daynightd/files
BURBUMARA_PLACA_SOURCE = daynightd.c
BURBUMARA_PLACA_LICENSE = GPL-2.0+
BURBUMARA_PLACA_DEPENDENCIES = burbumara-jct

define BURBUMARA_PLACA_EXTRACT_CMDS
	mkdir -p $(@D)/files
	cp $(BURBUMARA_PLACA_DL_DIR)/$(BURBUMARA_PLACA_SOURCE) $(@D)/files/
endef

# The patch's IR-off probe calls Thingino's "light ir850|ir940 off|on"; here
# the LEDs are burbumara-daynight's: the 850 nm commands become its own and
# the 940 nm ones empty (skipped). Exactly those four, or the build stops.
define BURBUMARA_PLACA_LIGHT_TO_PLACA
	[ "$$(grep -o -e '"light ir850 off"' -e '"light ir850 on"' -e '"light ir940 off"' -e '"light ir940 on"' $(@D)/files/daynightd.c | wc -l)" = 4 ] || \
		{ echo "burbumara-placa: daynightd does not call light ir850/ir940 off and on once each"; exit 1; }
	sed -i -e 's/"light ir850 off"/"burbumara-daynight ir off"/' \
		-e 's/"light ir850 on"/"burbumara-daynight ir on"/' \
		-e 's/"light ir940 off"/""/' -e 's/"light ir940 on"/""/' $(@D)/files/daynightd.c
	! grep -q '"light ' $(@D)/files/daynightd.c
endef
BURBUMARA_PLACA_POST_PATCH_HOOKS += BURBUMARA_PLACA_LIGHT_TO_PLACA

# The exposure comes from burbumara-imp, not from Ingenic's /proc.
define BURBUMARA_PLACA_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -Os -I$(STAGING_DIR)/usr/include -I$(@D)/files \
		'-DISP_M0_PATH="/run/burbumara/isp-m0"' \
		$(@D)/files/daynightd.c -o $(@D)/daynightd \
		$(TARGET_LDFLAGS) -L$(STAGING_DIR)/usr/lib -ljct -lm
	$(TARGET_CC) $(TARGET_CFLAGS) -Os -Wall $(BURBUMARA_PLACA_PKGDIR)/src/burbumara-pwm.c \
		-o $(@D)/burbumara-pwm $(TARGET_LDFLAGS)
endef

define BURBUMARA_PLACA_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/daynightd $(TARGET_DIR)/usr/sbin/daynightd
	$(INSTALL) -D -m 0755 $(BURBUMARA_PLACA_PKGDIR)/files/burbumara-daynight $(TARGET_DIR)/usr/sbin/burbumara-daynight
	$(INSTALL) -D -m 0755 $(@D)/burbumara-pwm $(TARGET_DIR)/usr/sbin/burbumara-pwm
	$(INSTALL) -D -m 0755 $(BURBUMARA_PLACA_PKGDIR)/files/burbumara-led $(TARGET_DIR)/usr/sbin/burbumara-led
	$(INSTALL) -D -m 0644 $(BURBUMARA_PLACA_PKGDIR)/files/placa.sh $(TARGET_DIR)/usr/lib/burbumara/placa.sh
	$(INSTALL) -D -m 0644 $(BURBUMARA_PLACA_PKGDIR)/files/daynight.json $(TARGET_DIR)/etc/burbumara/daynight.json
	$(INSTALL) -D -m 0644 $(BURBUMARA_PLACA_PKGDIR)/files/placa.conf $(TARGET_DIR)/etc/burbumara/placa.conf
	$(INSTALL) -D -m 0755 $(BURBUMARA_PLACA_PKGDIR)/files/S96burbumara-placa $(TARGET_DIR)/etc/init.d/S96burbumara-placa
	# the WiFi chip OpenIPC loads when the bootloader environment names none
	w=$$(sed -n 's/^WLANDEV=//p' $(BURBUMARA_PLACA_PKGDIR)/files/placa.conf); \
	if [ -n "$$w" ]; then echo "$$w" >$(TARGET_DIR)/etc/wlandev; fi
endef

$(eval $(generic-package))
