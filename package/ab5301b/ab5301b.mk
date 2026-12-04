################################################################################
#
# ab5301b
#
################################################################################

# AB5301B audio/Bluetooth companion controller (UART4), from the HZ-B500
# Tina port (package/utils/ab5301b).
AB5301B_VERSION = 1.0
AB5301B_SITE = $(AB5301B_PKGDIR)/src
AB5301B_SITE_METHOD = local
AB5301B_LICENSE = GPL-2.0-only

define AB5301B_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu11 -Wall -Wextra \
		-o $(@D)/ab5301b $(@D)/ab5301b.c $(TARGET_LDFLAGS)
endef

define AB5301B_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/ab5301b $(TARGET_DIR)/usr/bin/ab5301b
	$(INSTALL) -D -m 0755 $(AB5301B_PKGDIR)/S51ab5301b \
		$(TARGET_DIR)/etc/init.d/S51ab5301b
	$(INSTALL) -D -m 0644 $(AB5301B_PKGDIR)/ab5301b.default \
		$(TARGET_DIR)/etc/default/ab5301b
endef

$(eval $(generic-package))
