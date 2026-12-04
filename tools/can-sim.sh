#!/bin/sh
# Simulate car CAN frames on the HZ-B500 (runs on the board, can-utils).
# Frames sent on can0 loop back to vehicled, so the car view, dashboard and
# PDC overlay react as with a real car (BMW E9x signal layout).
#
# Copy and run over ADB:
#   adb push tools/can-sim.sh /tmp/ && adb shell sh /tmp/can-sim.sh dash 20
#
#   can-sim.sh dash SECONDS            80 km/h, 845 rpm, 90 C, 60 % fuel,
#                                      left indicator, high beam
#   can-sim.sh speed SECONDS           80 km/h and 845 rpm
#   can-sim.sh body SECONDS DOORS LIGHTS TURN [TRUNK]
#                                      hex bytes: DOORS (0x2FC byte 1) 01 front
#                                      left, 04 front right, 10 rear left,
#                                      40 rear right, 55 all; LIGHTS (0x21A)
#                                      05 low beam, 07 high beam, 00 off;
#                                      TURN (0x1F6) 10 left, 20 right;
#                                      TRUNK (0x2FC byte 2) 01 open
#   can-sim.sh frames SECONDS FRAME... any frames, e.g. 330#2F4E01 (mileage)
#
# Every mode repeats its frames every 100 ms for SECONDS.
IF=${CAN_IF:-can0}

send() { cansend "$IF" "$1" 2>/dev/null; }

# 0x1A6: wheel speed counter (4 kHz clock) +99 per 100 ms ~ 80 km/h,
# 0x0AA: engine speed 845 rpm
speed_frames() {
	c=$(((c + 99) & 65535)); k=$(((k + 400) & 4095))
	send "$(printf '1A6#%02X%02X00000000%02X%02X' $((c & 255)) $((c >> 8)) $((k & 255)) $((k >> 8)))"
	send 0AA#00000000340D0000
}

loop() {
	n=$(($1 * 10)); shift; i=0; c=0; k=0
	while [ $i -lt $n ]; do
		"$@"
		usleep 100000
		i=$((i + 1))
	done
}

dash_frames() {
	speed_frames
	send 1D0#8A00000000000000	# coolant 90 C
	send 349#D00BD00B00		# fuel level 60 %
	send 1F6#10			# left indicator
	send 21A#07			# lights incl. high beam
}

body_frames() {
	send 2FC#00${DOORS}${TRUNK}
	send 21A#$LIGHTS
	send 1F6#$TURN
}

list_frames() {
	for f in $FRAMES; do send "$f"; done
}

case "$1" in
dash)	loop "${2:-10}" dash_frames ;;
speed)	loop "${2:-10}" speed_frames ;;
body)	DOORS=${3:-00}; LIGHTS=${4:-00}; TURN=${5:-00}; TRUNK=${6:-00}
	loop "${2:-10}" body_frames ;;
frames)	s=${2:-10}; shift 2; FRAMES="$*"; loop "$s" list_frames ;;
*)	sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
esac
