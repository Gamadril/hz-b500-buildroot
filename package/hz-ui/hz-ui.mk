################################################################################
#
# hz-ui
#
################################################################################

# LVGL itself is the package source; the app is copied in from src/.
HZ_UI_VERSION = 9.2.2
HZ_UI_SITE = $(call github,lvgl,lvgl,v$(HZ_UI_VERSION))
HZ_UI_LICENSE = MIT (LVGL), GPL-2.0 (app), OFL-1.1 (Noto Sans, FontAwesome font)
HZ_UI_DEPENDENCIES = freetype gstreamer1 host-pkgconf
HZ_UI_LICENSE_FILES = LICENCE.txt

define HZ_UI_COPY_APP
	cp $(HZ_UI_PKGDIR)/src/main.c $(HZ_UI_PKGDIR)/src/dashboard.c $(HZ_UI_PKGDIR)/src/dashboard.h \
		$(HZ_UI_PKGDIR)/src/lv_conf.h \
		$(HZ_UI_PKGDIR)/src/Makefile.hz $(@D)/
endef
HZ_UI_POST_EXTRACT_HOOKS += HZ_UI_COPY_APP

# the car parts follow their packages: vehicle (CAN data) and android-auto
HZ_UI_DEFINES = \
	$(if $(BR2_PACKAGE_VEHICLE),-DHZ_VEHICLE) \
	$(if $(BR2_PACKAGE_ANDROID_AUTO),-DHZ_AA)

# C906 scalar extensions (enabled by Boot0) and -O3: LVGL's copy into the
# uncached framebuffer uses paired stores, 30 instead of 19 fps on a page
# slide ("hz-ui transition": flush 8 instead of 22 ms per frame).
HZ_UI_OPT = -O3 -march=rv64gc_xtheadba_xtheadbb_xtheadbs_xtheadcondmov_xtheadmemidx_xtheadmempair \
	-mtune=thead-c906

define HZ_UI_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) -f Makefile.hz \
		CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS) $(HZ_UI_OPT) $(HZ_UI_DEFINES) -I$(STAGING_DIR)/usr/include/freetype2 \
		$$($(PKG_CONFIG_HOST_BINARY) --cflags gstreamer-1.0)" \
		LDFLAGS="$(TARGET_LDFLAGS)" LDLIBS="$$($(PKG_CONFIG_HOST_BINARY) --libs gstreamer-1.0)" hz-ui
endef

ifeq ($(BR2_PACKAGE_VEHICLE),y)
define HZ_UI_INSTALL_VEHICLE
	$(INSTALL) -d $(TARGET_DIR)/usr/share/hz-ui/vehicle
	$(INSTALL) -m 0644 $(HZ_UI_PKGDIR)/files/vehicle/*.png \
		$(TARGET_DIR)/usr/share/hz-ui/vehicle/
endef
endif

define HZ_UI_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/hz-ui $(TARGET_DIR)/usr/bin/hz-ui
	$(INSTALL) -D -m 0644 $(HZ_UI_PKGDIR)/files/NotoSans-Regular.ttf \
		$(TARGET_DIR)/usr/share/hz-ui/NotoSans-Regular.ttf
	$(INSTALL) -D -m 0644 $(HZ_UI_PKGDIR)/files/noto-core.txt \
		$(TARGET_DIR)/usr/share/hz-ui/noto-core.txt
	$(INSTALL) -D -m 0644 $(HZ_UI_PKGDIR)/files/fontawesome-webfont.ttf \
		$(TARGET_DIR)/usr/share/hz-ui/fontawesome-webfont.ttf
	$(HZ_UI_INSTALL_VEHICLE)
	$(INSTALL) -D -m 0755 $(HZ_UI_PKGDIR)/files/S00hz-ui \
		$(TARGET_DIR)/etc/init.d/S00hz-ui
endef

$(eval $(generic-package))
