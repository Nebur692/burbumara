################################################################################
#
# burbumara-prudynt
#
################################################################################

# The prudynt of the Thingino cameras, at the commit Thingino pins
# (thingino.ref), with the include/ submodule (the Ingenic headers).
BURBUMARA_PRUDYNT_VERSION = a61ca60f2a9ab34877b292870e5b1b8223c6590a
BURBUMARA_PRUDYNT_SITE = https://github.com/themactep/prudynt-t
BURBUMARA_PRUDYNT_SITE_METHOD = git
BURBUMARA_PRUDYNT_GIT_SUBMODULES = YES
BURBUMARA_PRUDYNT_LICENSE = GPL-3.0
BURBUMARA_PRUDYNT_LICENSE_FILES = LICENSE
BURBUMARA_PRUDYNT_DEPENDENCIES = burbumara-imp burbumara-jct host-burbumara-jct \
	opus-openipc libcurl-openipc

# Thingino's own patches, downloaded from the same Thingino commit; ours
# (0100 and up, from parches/prudynt-t) are copied next to this file by
# compila-openipc.sh and applied after them.
BURBUMARA_PRUDYNT_THINGINO = https://raw.githubusercontent.com/themactep/thingino-firmware/40b583734783720e3d44006c6f530bd438b7895f/package/prudynt-t
BURBUMARA_PRUDYNT_PATCH = $(addprefix $(BURBUMARA_PRUDYNT_THINGINO)/, \
	0001-backchannel-reset-aac-decoder-after-error.patch \
	0002-faac-3-abi.patch \
	0003-t23-preserve-normal-isp-links.patch \
	0004-audio-clear-input-after-teardown.patch \
	0005-rtsp-follow-real-time-across-source-jumps.patch \
	0006-rtsp-refresh-audio-track-on-audio-changes.patch \
	0007-video-stop-encoders-before-teardown.patch \
	0008-fmp4-follow-real-time-across-source-jumps.patch)

# What the test bench builds and runs (paquetes/burbumara-imp/banco):
# the T31 interface, which burbumara-imp provides; Opus, the audio Frigate
# takes; no AAC, MP3 or FLAC (their libraries are not in OpenIPC and
# nothing here sends them); no burned-in OSD, which burbumara-imp does not
# draw; no motion pre-buffer, as on the Thingino cameras with 64 MB.
# -fsigned-char: prudynt is written for MIPS, where char is signed (its
# tables hold -1); on ARM char is unsigned and they would not compile.
BURBUMARA_PRUDYNT_CFLAGS = $(TARGET_CFLAGS) -Os -fsigned-char -DPLATFORM_T31 -DBINARY_DYNAMIC \
	-I$(STAGING_DIR)/usr/include
# The C++ runtime is linked in: OpenIPC drops libstdc++ from musl images
# (general/scripts/rootfs_script.sh), and only the part prudynt uses is
# carried, not the whole 1.4 MB library.
BURBUMARA_PRUDYNT_LDFLAGS = $(TARGET_LDFLAGS) -L$(STAGING_DIR)/usr/lib \
	-static-libstdc++ \
	-Wl,--no-as-needed -lmuslshim -Wl,--as-needed

define BURBUMARA_PRUDYNT_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) \
		CROSS_COMPILE=$(TARGET_CROSS) \
		CFLAGS="$(BURBUMARA_PRUDYNT_CFLAGS)" \
		LDFLAGS="$(BURBUMARA_PRUDYNT_LDFLAGS)" \
		DEBUG_STRIP=1 USE_WEBSOCKETS=0 USE_EXECINFO=0 \
		USE_OPUS=1 USE_AAC=0 USE_MP3=0 USE_FLAC=0 USE_PREBUFFER=0 \
		USE_OSD_BURNIN=0 commit_tag=$(shell echo $(BURBUMARA_PRUDYNT_VERSION) | cut -c1-7) \
		-C $(@D) all
endef

# The settings: prudynt's defaults with the camera's prudynt.json
# (capa/<camera>/prudynt.json, copied here by compila-openipc.sh) on top.
define BURBUMARA_PRUDYNT_INSTALL_TARGET_CMDS
	$(TARGET_STRIP) $(@D)/bin/prudynt -o $(TARGET_DIR)/usr/bin/prudynt
	$(INSTALL) -D -m 0755 $(@D)/bin/prudyntctl $(TARGET_DIR)/usr/bin/prudyntctl
	cp $(@D)/res/prudynt.json $(@D)/prudynt.final.json
	$(HOST_DIR)/bin/jct $(@D)/prudynt.final.json import $(BURBUMARA_PRUDYNT_PKGDIR)/files/prudynt.camera.json
	$(INSTALL) -D -m 0644 $(@D)/prudynt.final.json $(TARGET_DIR)/etc/prudynt.json
	$(INSTALL) -D -m 0755 $(BURBUMARA_PRUDYNT_PKGDIR)/files/S95prudynt $(TARGET_DIR)/etc/init.d/S95prudynt
endef

$(eval $(generic-package))
