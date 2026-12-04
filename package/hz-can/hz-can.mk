################################################################################
#
# hz-can
#
################################################################################

HZ_CAN_VERSION = 1.0
HZ_CAN_SITE = $(HZ_CAN_PKGDIR)/src
HZ_CAN_SITE_METHOD = local
HZ_CAN_LICENSE = GPL-2.0

define HZ_CAN_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -Wall -Wextra \
		-o $(@D)/can-attach $(@D)/can-attach.c
endef

define HZ_CAN_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/can-attach $(TARGET_DIR)/usr/bin/can-attach
	$(INSTALL) -D -m 0755 $(HZ_CAN_PKGDIR)/S41can $(TARGET_DIR)/etc/init.d/S41can
endef

$(eval $(generic-package))
