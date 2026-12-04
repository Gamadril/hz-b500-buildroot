################################################################################
#
# hz-pack
#
################################################################################

# HZ-B500 packing helpers (std-only Rust): TOC1 boot package and Boot0 header.
# Imported from hz-b500-linux tools/hz-pack.
HZ_PACK_VERSION = 0.1.0
HZ_PACK_SITE = $(BR2_EXTERNAL_HZ_B500_PATH)/package/hz-pack/src
HZ_PACK_SITE_METHOD = local
HZ_PACK_LICENSE = GPL-2.0-only

$(eval $(host-cargo-package))
