################################################################################
#
# vehicle
#
################################################################################

VEHICLE_VERSION = 1.0
VEHICLE_SITE = $(VEHICLE_PKGDIR)/src
VEHICLE_SITE_METHOD = local
VEHICLE_LICENSE = GPL-2.0
VEHICLE_DEPENDENCIES = hz-can

define VEHICLE_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -std=gnu11 -Wall -Wextra \
		-o $(@D)/vehicled $(@D)/vehicled.c $(@D)/vehicle.c $(@D)/vehicle_clock.c
endef

define VEHICLE_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/vehicled $(TARGET_DIR)/usr/sbin/vehicled
	$(INSTALL) -D -m 0755 $(VEHICLE_PKGDIR)/S42vehicle $(TARGET_DIR)/etc/init.d/S42vehicle
	$(INSTALL) -D -m 0644 $(VEHICLE_PKGDIR)/vehicle.default $(TARGET_DIR)/etc/default/vehicle
endef

$(eval $(generic-package))
