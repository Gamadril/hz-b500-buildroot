#!/bin/sh
# Screenshot of the HZ-B500 UI over ADB: reads /dev/fb0 (1024x600 BGRA) on
# the board and converts it to PNG on the PC (ImageMagick).
#   tools/screenshot.sh [OUT.png] [ADB_SERIAL]
# The UI framebuffer only: video and Android Auto run on a separate display
# plane and show as black; the picture settings (TCON colour matrix) are
# applied after the framebuffer and are not visible here either.
set -e
out=${1:-screenshot-$(date +%Y%m%d-%H%M%S).png}
adb=${2:+-s $2}
raw=$(mktemp)
trap 'rm -f "$raw"' EXIT
# adbd 4.2 has no exec-out: copy to the board's /tmp, pull, remove
adb $adb shell 'head -c 2457600 /dev/fb0 > /tmp/fb.raw'
adb $adb pull /tmp/fb.raw "$raw" >/dev/null
adb $adb shell 'rm -f /tmp/fb.raw'
convert -size 1024x600 -depth 8 "bgra:$raw" -alpha off "$out"
echo "$out"
