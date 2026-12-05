################################################################################
#
# hz-can
#
################################################################################

HZ_CAN_VERSION = 1.0
HZ_CAN_SITE = $(HZ_CAN_PKGDIR)/src
HZ_CAN_SITE_METHOD = local
HZ_CAN_LICENSE = GPL-2.0
HZ_CAN_FIRMWARE = $(call qstrip,$(BR2_PACKAGE_HZ_CAN_BRIDGE_FIRMWARE))

define HZ_CAN_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -Wall -Wextra \
		-o $(@D)/can-attach $(@D)/can-attach.c
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -std=gnu11 -Wall -Wextra \
		-o $(@D)/can-fw $(@D)/can-fw.c
endef

ifneq ($(HZ_CAN_FIRMWARE),)
define HZ_CAN_INSTALL_FIRMWARE
	$(INSTALL) -D -m 0644 $(HZ_CAN_FIRMWARE) $(TARGET_DIR)/usr/share/hz-can/uart2can.bin
endef
endif

define HZ_CAN_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/can-attach $(TARGET_DIR)/usr/bin/can-attach
	$(INSTALL) -D -m 0755 $(@D)/can-fw $(TARGET_DIR)/usr/bin/can-fw
	$(INSTALL) -D -m 0755 $(HZ_CAN_PKGDIR)/S41can $(TARGET_DIR)/etc/init.d/S41can
	$(HZ_CAN_INSTALL_FIRMWARE)
endef

$(eval $(generic-package))
