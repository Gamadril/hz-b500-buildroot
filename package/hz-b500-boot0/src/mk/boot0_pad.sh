#!/usr/bin/env bash
# Replaces the closed gen_check_sum/encrypto_boot0 pair: zero-pad Boot0 to a
# 16 KiB multiple and store that length in the header (offset 16). The
# checksum BROM verifies is written later by "hz-pack boot0-header".
# Usage: boot0_pad.sh INPUT.bin OUTPUT.bin
set -euo pipefail
size=$(( ($(stat -c %s "$1") + 16383) / 16384 * 16384 ))
cp -- "$1" "$2"
truncate -s "$size" "$2"
printf "$(printf '\\%03o' $((size & 255)) $((size >> 8 & 255)) \
	$((size >> 16 & 255)) $((size >> 24 & 255)))" |
	dd of="$2" bs=1 seek=16 conv=notrunc status=none
