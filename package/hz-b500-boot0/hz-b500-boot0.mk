################################################################################
#
# hz-b500-boot0
#
################################################################################

# Imported from hz-b500-linux lichee/brandy-2.0/spl (git-tracked files only),
# adapted to a current GCC/binutils; see src/mk/boot0_pad.sh.
HZ_B500_BOOT0_VERSION = 1.0
HZ_B500_BOOT0_SITE = $(HZ_B500_BOOT0_PKGDIR)/src
HZ_B500_BOOT0_SITE_METHOD = local

HZ_B500_BOOT0_SYS_CONFIG = $(or $(call qstrip,$(BR2_PACKAGE_HZ_B500_BOOT0_SYS_CONFIG)),$(BR2_EXTERNAL_HZ_B500_PATH)/board/hz-b500/sys_config.fex)
HZ_B500_BOOT0_LICENSE = GPL-2.0+
HZ_B500_BOOT0_INSTALL_TARGET = NO
HZ_B500_BOOT0_INSTALL_IMAGES = YES
HZ_B500_BOOT0_DEPENDENCIES = host-hz-pack

HZ_B500_BOOT0_MAKE_OPTS = CROSS_COMPILE="$(TARGET_CROSS)"

# The first call selects the platform (writes .module.common.mk).
define HZ_B500_BOOT0_BUILD_CMDS
	$(MAKE1) -C $(@D) $(HZ_B500_BOOT0_MAKE_OPTS) p=sun20iw1p1
	$(MAKE1) -C $(@D) $(HZ_B500_BOOT0_MAKE_OPTS) mmc
endef

define HZ_B500_BOOT0_INSTALL_IMAGES_CMDS
	$(INSTALL) -m 0644 $(@D)/nboot/boot0_sdcard_sun20iw1p1.bin \
		$(BINARIES_DIR)/boot0_sdcard.fex
	$(HOST_DIR)/bin/hz-pack boot0-header $(BINARIES_DIR)/boot0_sdcard.fex \
		$(HZ_B500_BOOT0_SYS_CONFIG)
endef

$(eval $(generic-package))
