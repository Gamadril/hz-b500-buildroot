include $(sort $(wildcard $(BR2_EXTERNAL_HZ_B500_PATH)/package/*/*.mk))

# GStreamer v4l2codecs (Cedrus stateless H.264) without udev: buildroot ties
# the option to libgudev, the patch in board/hz-b500/patches/gst1-plugins-bad
# finds the decoder through /dev/media* and sysfs instead. Meson takes the
# last -D, so this overrides the -Dv4l2codecs=disabled from the package.
ifeq ($(BR2_PACKAGE_GST1_PLUGINS_BAD),y)
GST1_PLUGINS_BAD_CONF_OPTS += -Dv4l2codecs=enabled
endif
