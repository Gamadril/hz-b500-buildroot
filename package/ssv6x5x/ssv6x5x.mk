################################################################################
#
# ssv6x5x
#
################################################################################

SSV6X5X_VERSION = d0c7c5a966e520ece255e5b4d68d1c744e957c3e
SSV6X5X_SITE = $(call github,cdhigh,armbian_sv6256p,$(SSV6X5X_VERSION))
SSV6X5X_LICENSE = GPL-2.0 or BSD
SSV6X5X_LICENSE_FILES = LICENSE

define SSV6X5X_INSTALL_FIRMWARE
	$(INSTALL) -D -m 0644 $(@D)/ssv6x5x-sw.bin $(TARGET_DIR)/lib/firmware/ssv6x5x-sw.bin
	$(INSTALL) -D -m 0644 $(@D)/ssv6x5x-wifi.cfg $(TARGET_DIR)/lib/firmware/ssv6x5x-wifi.cfg
endef
SSV6X5X_POST_INSTALL_TARGET_HOOKS += SSV6X5X_INSTALL_FIRMWARE

$(eval $(kernel-module))
$(eval $(generic-package))
