#!/bin/sh
# Boot0 payload, uncompressed TOC1 items: hz-opensbi (fw_jump) to
# 0x40000000, hz-dtb to 0x40100000, hz-linux (Image) to 0x40200000. Boot0
# loads the TOC1 at 0x41000000 and copies them, so the Image must end below
# it, and the TOC1 must fit between 16400 KiB and its backup at 25 MiB.
set -e
BOARD_DIR="$(dirname "$0")"
B="$BINARIES_DIR"
DTB="$B/sun20i-d1s-hz-b500.dtb"

size=$((0x200000 + $(stat -c %s "$B/Image")))
if [ "$(stat -c %s "$B/fw_jump.bin")" -gt $((0x100000)) ] ||
   [ "$(stat -c %s "$DTB")" -gt $((0x100000)) ] ||
   [ "$size" -gt $((0x1000000)) ]; then
	echo "post-image: OpenSBI/DTB/Image overlap in the Boot0 payload" >&2
	exit 1
fi

rm -f "$B/epos.img" "$B/epos.img.lzma"

# Boot splash for SD partition 2 (Boot0 loads it, OpenSBI shows it)
"$HOST_DIR/bin/hz-pack" splash "$BOARD_DIR/logo.bmp" "$B/splash.bin"

cp "$BOARD_DIR/boot_package.cfg" "$B/boot_package.cfg"
"$HOST_DIR/bin/hz-pack" toc1 "$B/boot_package.cfg" "$B/boot_package.fex"
if [ "$(stat -c %s "$B/boot_package.fex")" -gt $(((25 * 1024 - 16400) * 1024)) ]; then
	echo "post-image: boot package overlaps its backup copy at 25 MiB" >&2
	exit 1
fi

exec support/scripts/genimage.sh "$@"
