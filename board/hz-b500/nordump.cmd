# NOR dumper, a U-Boot script (mkimage -T script) that U-Boot runs from the
# NORDUMP partition, see uboot-nordumper.fragment. It reads the whole SPI NOR
# into nordump.bin and writes nordump.log (result, error, size, sha256) next
# to it. Nothing is ever written to the flash.
#
# Lines starting with "gpio" switch the HZ-B500 backlight (enable PG15, PWM
# pin PD22 driven high = full brightness): on at the start, off at the end.
# post-image-nordumper.sh drops them for the plain image, which touches no
# GPIO.
#
# Memory (64 MiB DRAM from 0x40000000): OpenSBI below 0x40080000, U-Boot
# loaded at 0x40200000 and relocated to the top; the dump buffer takes up to
# 32 MiB from 0x40400000, this script is loaded at 0x42800000.

gpio set PG15
gpio set PD22
setenv buf 0x40400000
setenv tmp 0x42600000
setenv result failed
setenv size
setenv sha256

setenv error "no SPI flash found on SPI0, or one U-Boot does not know (UART shows its id)"
if sf probe 0; then
	echo nordump: finding the flash size, "past flash size" errors are expected
	if sf read ${tmp} 0x2000000 1; then
		setenv error "the flash is larger than 32 MiB, too big for the buffer"
	else
		# the size is the largest power of two whose last byte can be read
		for s in 0x2000000 0x1000000 0x800000 0x400000 0x200000 0x100000 0x80000; do
			if test -z "${size}"; then
				setexpr last ${s} - 1
				if sf read ${tmp} ${last} 1; then
					setenv size ${s}
				fi
			fi
		done
		setenv error "cannot find the flash size"
		if test -n "${size}"; then
			echo nordump: reading ${size} bytes
			setenv error "read error"
			if sf read ${buf} 0 ${size}; then
				hash sha256 ${buf} ${size} sha256
				setenv error "cannot write nordump.bin, the partition may be full"
				if fatwrite mmc 0:1 ${buf} nordump.bin ${size}; then
					setenv result ok
					setenv error
				fi
			fi
		fi
	fi
fi

# filesize counts the terminating NUL of the export
env export -t ${tmp} result error size sha256
setexpr filesize ${filesize} - 1
fatwrite mmc 0:1 ${tmp} nordump.log ${filesize}
gpio clear PD22
gpio clear PG15
echo nordump: ${result} ${error}
