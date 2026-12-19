################################################################################
#
# burbumara-imp
#
################################################################################

# The code is ours (src/). Two things come from outside, each at a fixed
# commit and downloaded at build time, never kept in this repository:
# - Divinus (MIT): its HAL for the HiSilicon MPI, which loads the vendor
#   libraries at run time.
# - ingenic-headers: the IMP headers that prudynt is written against.
BURBUMARA_IMP_VERSION = 4511067b5f220061199b068586055fc2fae33604
BURBUMARA_IMP_SITE = $(call github,OpenIPC,divinus,$(BURBUMARA_IMP_VERSION))
BURBUMARA_IMP_SOURCE = divinus-$(BURBUMARA_IMP_VERSION).tar.gz
BURBUMARA_IMP_HEADERS_VERSION = 4e04a60041e6ffb97c9972e4f27964a887549b1c
BURBUMARA_IMP_HEADERS_SOURCE = ingenic-headers-$(BURBUMARA_IMP_HEADERS_VERSION).tar.gz
BURBUMARA_IMP_EXTRA_DOWNLOADS = \
	$(call github,gtxaspec,ingenic-headers,$(BURBUMARA_IMP_HEADERS_VERSION))/$(BURBUMARA_IMP_HEADERS_SOURCE)
BURBUMARA_IMP_LICENSE = GPL-2.0 (burbumara-imp), MIT (Divinus HAL)
BURBUMARA_IMP_INSTALL_STAGING = YES

# Divinus unpacks into the build directory; the headers and our code go
# beside it.
define BURBUMARA_IMP_ADD_SOURCES
	mkdir -p $(@D)/ingenic-headers
	$(call suitable-extractor,$(BURBUMARA_IMP_HEADERS_SOURCE)) \
		$(BURBUMARA_IMP_DL_DIR)/$(BURBUMARA_IMP_HEADERS_SOURCE) | \
		$(TAR) --strip-components=1 -C $(@D)/ingenic-headers $(TAR_OPTIONS) -
	cp -r $(BURBUMARA_IMP_PKGDIR)/src $(@D)/burbumara-imp
endef
BURBUMARA_IMP_POST_EXTRACT_HOOKS += BURBUMARA_IMP_ADD_SOURCES

BURBUMARA_IMP_MAKE_OPTS = \
	CC="$(TARGET_CC)" \
	CFLAGS="$(TARGET_CFLAGS) -Os" \
	LDFLAGS="$(TARGET_LDFLAGS)" \
	DIVINUS=$(@D)/src \
	IMP_HEADERS=$(@D)/ingenic-headers/T31/1.1.6/en \
	O=$(@D)/out

define BURBUMARA_IMP_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) $(BURBUMARA_IMP_MAKE_OPTS) -C $(@D)/burbumara-imp all
endef

BURBUMARA_IMP_LIBS = imp alog sysutils audioProcess muslshim

# prudynt brings its own copy of the Ingenic headers (its include/ submodule).
define BURBUMARA_IMP_INSTALL_STAGING_CMDS
	$(foreach l,$(BURBUMARA_IMP_LIBS),
		$(INSTALL) -D -m 0755 $(@D)/out/lib$(l).so $(STAGING_DIR)/usr/lib/lib$(l).so)
endef

# HiSilicon's voice engine stages (libupvqe.so dlopen()s one per stage when the
# microphone's noise reduction is switched on, placa.conf MIC_NR=hisi): the
# talk engine's high-pass, noise reduction and gain control, with their common
# part. OpenIPC ships them in its SDK package but installs them only in its
# ultimate images; they are copied from there at build time, never kept here.
BURBUMARA_IMP_VQE_DIR = $(BR2_EXTERNAL_GENERAL_PATH)/package/hisilicon-osdrv-hi3516ev200/files/lib
BURBUMARA_IMP_VQE_LIBS = libhive_common.so libhive_HPF.so libhive_ANR.so libhive_AGC.so

define BURBUMARA_IMP_INSTALL_TARGET_CMDS
	$(foreach l,$(BURBUMARA_IMP_LIBS),
		$(INSTALL) -D -m 0755 $(@D)/out/lib$(l).so $(TARGET_DIR)/usr/lib/lib$(l).so)
	$(foreach l,$(BURBUMARA_IMP_VQE_LIBS),
		$(INSTALL) -D -m 0644 $(BURBUMARA_IMP_VQE_DIR)/$(l) $(TARGET_DIR)/usr/lib/$(l))
endef

$(eval $(generic-package))
