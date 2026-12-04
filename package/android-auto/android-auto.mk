################################################################################
#
# android-auto
#
################################################################################

# Source from the Tina port (package/multimedia/android-auto), with the CedarC
# video sink replaced by GStreamer (native/gst_sink.c) and without aws-lc-rs.
ANDROID_AUTO_VERSION = 0.3.8
ANDROID_AUTO_SITE = $(ANDROID_AUTO_PKGDIR)/src
ANDROID_AUTO_SITE_METHOD = local
ANDROID_AUTO_LICENSE = LGPL-3.0+
ANDROID_AUTO_DEPENDENCIES = host-protobuf alsa-lib libdrm gstreamer1 \
	gst1-plugins-base gst1-plugins-good gst1-plugins-bad

# musl targets link statically by default; GStreamer is shared
ANDROID_AUTO_CARGO_ENV = \
	PROTOC=$(HOST_DIR)/bin/protoc \
	PKG_CONFIG=$(PKG_CONFIG_HOST_BINARY) \
	CARGO_TARGET_$(call UPPERCASE,$(RUSTC_TARGET_NAME))_RUSTFLAGS="-C target-feature=-crt-static"
ANDROID_AUTO_CARGO_BUILD_OPTS = --features cedar,usb,ab5301b --bin cedar-headunit

# ponytail: local packages are not vendored at download time, so fetch the
# locked crates into Buildroot's cargo home first (needs network once)
define ANDROID_AUTO_FETCH_CRATES
	cd $(@D) && $(PKG_CARGO_ENV) cargo fetch --locked \
		--target $(RUSTC_TARGET_NAME) --manifest-path Cargo.toml
endef
ANDROID_AUTO_PRE_BUILD_HOOKS += ANDROID_AUTO_FETCH_CRATES

define ANDROID_AUTO_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 \
		$(@D)/target/$(RUSTC_TARGET_NAME)/release/cedar-headunit \
		$(TARGET_DIR)/usr/bin/aa-headunit
	$(INSTALL) -D -m 0644 $(ANDROID_AUTO_PKGDIR)/files/alsa.conf \
		$(TARGET_DIR)/usr/share/android-auto/alsa.conf
endef

$(eval $(cargo-package))
