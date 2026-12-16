#!/bin/sh
# NOR dumper: pack OpenSBI + U-Boot into the TOC1 boot package, compile the
# two scripts (with and without the backlight GPIOs), build both card images,
# then cut the zero tail off each. The tail is free space of the FAT
# partition, so the card needs none of it written.
set -e
BOARD_DIR="$(dirname "$0")"
B="$BINARIES_DIR"

# Boot0 copies U-Boot to 0x40200000 and the DTB to 0x40100000
if [ "$(stat -c %s "$B/fw_jump.bin")" -gt $((0x100000)) ] ||
   [ "$(stat -c %s "$B/u-boot.dtb")" -gt $((0x100000)) ] ||
   [ "$(stat -c %s "$B/u-boot.bin")" -gt $((0x200000)) ]; then
	echo "post-image-nordumper: OpenSBI/DTB/U-Boot overlap" >&2
	exit 1
fi

cp "$BOARD_DIR/boot_package-nordumper.cfg" "$B/boot_package.cfg"
"$HOST_DIR/bin/hz-pack" toc1 "$B/boot_package.cfg" "$B/boot_package.fex"
# genimage-nordumper.cfg places the TOC1 at 16400 KiB, the FAT at 18 MiB
if [ "$(stat -c %s "$B/boot_package.fex")" -gt $(((18 * 1024 - 16400) * 1024)) ]; then
	echo "post-image-nordumper: boot package overlaps the FAT partition" >&2
	exit 1
fi

"$HOST_DIR/bin/mkimage" -A riscv -T script -C none -n "HZ-B500 NOR dumper" \
	-d "$BOARD_DIR/nordump.cmd" "$B/nordump-backlight.scr"
sed '/^[[:space:]]*gpio /d' "$BOARD_DIR/nordump.cmd" > "$B/nordump-plain.cmd"
"$HOST_DIR/bin/mkimage" -A riscv -T script -C none -n "HZ-B500 NOR dumper" \
	-d "$B/nordump-plain.cmd" "$B/nordump.scr"

support/scripts/genimage.sh "$@"

for img in "$B/nor_dumper.img" "$B/nor_dumper_backlight.img"; do
	python3 - "$img" <<'EOF'
import sys
path = sys.argv[1]
data = open(path, "rb").read().rstrip(b"\0")
end = -(-len(data) // 512) * 512
open(path, "r+b").truncate(end)
EOF
done
