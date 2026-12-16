# HZ-B500 — mainline Linux for an Allwinner F133 car head unit

A [Buildroot](https://buildroot.org) external tree (`BR2_EXTERNAL`) for the
HZ-B500 head unit (Allwinner F133-B / D1s, RISC-V C906, 64 MB DDR2,
1024×600 touch display). It replaces the stock Melis firmware with mainline
Linux, a native LVGL user interface and a wired/wireless Android Auto receiver.

Linux runs from the SD card. The stock firmware in the 16 MB SPI NOR is never
touched: remove the card and the unit boots its original system again.
The [Hackaday project](https://hackaday.io/project/205793-reverse-engineering-f133d1s-device) has hardware details, firmware analysis and how to enter FEL mode.

This should replace the [Tina Linux](https://github.com/Gamadril/hz-b500-linux) build.

![home.png](pics/home.png)

![sys.png](pics/sys.png)

## Features

- **Boot without U-Boot**: Allwinner Boot0 (brandy-2.0 SPL, built from
  source) → OpenSBI 1.8 → Linux 7.2, with the boot splash shown by OpenSBI
  and taken over seamlessly by the DRM driver.
- **Display and touch**: sun4i-drm (DE2 → TCON LCD) with a 1024×600 panel,
  Goodix GT968 touch, picture adjustment (brightness, contrast, hue,
  saturation) through the TCON colour matrix.
- **UI** (`package/hz-ui`, LVGL 9 on `/dev/fb0`):
  home screen with live vehicle panel, dashboard (gauges, mileage),
  music and video player from USB (hardware H.264 via Cedrus), Bluetooth
  music, settings (sound output incl. FM transmitter and car Bluetooth,
  backlight, picture, phones, Wi-Fi, system information).
- **Android Auto** (`package/android-auto`): USB and wireless (Wi-Fi access
  point + Bluetooth bootstrap), H.264 through Cedrus to a display plane,
  ALSA audio, touch, night mode from the headlights, microphone for the
  Assistant and calls, optional "sound via car Bluetooth".
- **Audio**: D1 internal codec (playback and microphone capture) feeding the
  AB5301B audio/Bluetooth companion (`package/ab5301b`: volume, speaker,
  sources, pairing, A2DP/AVRCP, FM transmitter).
- **Vehicle data**: CAN through a serial CAN adapter (`package/hz-can`,
  `package/vehicle`): speed, rpm, doors, lights, parking sensors, gear,
  fuel, mileage (BMW E9x signal layout).
- **Wi-Fi**: SSV6x5x driver (`package/ssv6x5x`), access point for wireless
  Android Auto or client mode (ADB over Wi-Fi).
- **Car-proof storage**: read-only root file system, settings on a small
  `/data` partition, so a power cut never needs a file system recovery.

## Layout

```
board/hz-b500/       board files: genimage, boot package, splash, sys_config,
                     kernel config, rootfs overlay, post-image script
                     NOR dumper: nordump.cmd, uboot-nordumper.fragment,
                     boot_package-/genimage-nordumper.cfg,
                     post-image-nordumper.sh
board/hz-b500/patches/
                     linux (DTS, codec, TCON, DRM splash takeover, ...),
                     opensbi, uboot, gst1-plugins-bad/-good, android-tools,
                     ssv6x5x
configs/hz_b500_defconfig, hz_b500_nordumper_defconfig
package/             ab5301b, android-auto, hz-b500-boot0, hz-can, hz-pack
                     (host tool: Boot0 header, TOC1, splash), hz-ui,
                     ssv6x5x, vehicle
external.desc, external.mk, Config.in
```

## Build

Requires an unmodified Buildroot 2026.11 next to (or anywhere outside of)
this tree.

```sh
wget https://buildroot.org/downloads/buildroot-2026.11.tar.xz
tar xf buildroot-2026.11.tar.xz
git clone <this repository> hz-b500
cd buildroot-2026.11
make BR2_EXTERNAL=../hz-b500 hz_b500_defconfig
make
```

**Toolchain: keep GCC 14.** Buildroot 2026.11's default Bootlin toolchain
(stable 2026.08-1) ships GCC 15.3, which miscompiles some 32-bit shifts on
RV64 ([GCC PR target/120368](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=120368)):
a shift with a masked count is emitted as the 64-bit `sll` instead of `sllw`.
On this board that breaks the pin interrupt acknowledge in `pinctrl-sunxi`.
The touch interrupt (PE10) is never cleared, the kernel disables it after an
interrupt storm (`irq 120: nobody cared`) and the touchscreen is dead.
`hz_b500_defconfig` therefore uses Bootlin stable 2025.08-1 (GCC 14.3) as a
custom external toolchain (hash in
`board/hz-b500/patches/toolchain-external-custom/`). Before switching to a
newer toolchain, make sure its GCC has the fix and that
`objdump -d vmlinux --disassemble=sunxi_pinctrl_irq_ack` shows `sllw`.

The car parts are options (`make menuconfig`, External options › HZ-B500
packages), all on in `hz_b500_defconfig`:

| Option | Content |
|---|---|
| `vehicle` (needs `hz-can`) | CAN data; in the UI the car panel (home, BT Music, Music), Dashboard, parking-sensor overlay, headlight dimming |
| `android-auto` | the receiver, its tile and the "Car Bluetooth" sound output |

With both off (and `hz-can` too, if no CAN adapter) the unit is a plain
tablet: Music, Video, BT Music and Settings, the tiles over the full width.
hz-ui reads the choice at build time: `make hz-ui-dirclean all` after a
change.

The result is `output/images/sdcard.img`:

| Offset | Content |
|---|---|
| 8 KiB (copy at 128 KiB) | Boot0 |
| 16400 KiB (copy at 25 MiB) | TOC1: OpenSBI, DTB, Linux Image (uncompressed) |
| 36 MiB, p1 | ext4 root file system (read-only) |
| p2 | raw boot splash |
| p3 | ext4 `/data` (settings) |

## Flash and boot

```sh
sudo dd if=output/images/sdcard.img of=/dev/sdX bs=1M conv=fsync
```

Insert the card and power the unit. Console on UART0 (PE2 TX / PE3 RX),
115200 8N1, login `root` without password. The UI starts directly.

For development, Settings › Wi-Fi › "Connect to a local network" makes the
unit a Wi-Fi client; `adb connect <ip>:5555` then works over the network
(wireless Android Auto needs the access-point mode, so switch it off again).

Screenshots of the UI over ADB: `tools/screenshot.sh [out.png] [ip:5555]`
(reads `/dev/fb0`; video and Android Auto run on a separate display plane
and appear black).

CAN test data without a car: `tools/can-sim.sh` (runs on the board) sends
the car's frames on `can0`, which loop back to `vehicled`:
`adb push tools/can-sim.sh /tmp/ && adb shell sh /tmp/can-sim.sh dash 20`
(modes: `dash`, `speed`, `body`, `frames`; see the script header).

CAN adapter firmware (ESP32-C3 uart2can bridge, UART update with rollback):
set `BR2_PACKAGE_HZ_CAN_BRIDGE_FIRMWARE` to its `firmware.bin` and S41can
brings the adapter to that image at boot (`can-fw ... sync`, log in syslog).
By hand: `adb push firmware.bin /tmp/ && adb shell /etc/init.d/S41can firmware
/tmp/firmware.bin`; `can-fw /dev/ttyS3 info` (with S41can stopped) shows the
running image. The adapter needs a firmware with UART update flashed once
over USB. Host check: `python3 package/hz-can/test/can-fw-test.py can-fw`
(a host build of `package/hz-can/src/can-fw.c`).

## Dumping the SPI NOR

A tiny image that boots from the SD card, reads the whole 16 MiB SPI NOR
(stock firmware) and saves it on the card, for a backup without FEL, a USB
cable, a serial adapter or Linux. U-Boot only: Boot0 and OpenSBI start
U-Boot proper (mainline, with the D1 target added in `patches/uboot`)
instead of Linux, and it runs `nordump.scr` from the card's FAT partition.

```sh
make BR2_EXTERNAL=../hz-b500 O=output-nordumper hz_b500_nordumper_defconfig
make O=output-nordumper
```

| Image (`output-nordumper/images/`) | Backlight |
|---|---|
| `nor_dumper_backlight.img` | HZ-B500: on while dumping, off when finished |
| `nor_dumper.img` | not touched (no GPIO access, for boards with unknown wiring) |

Write either to a card like `sdcard.img` (about 18 MB: the free space of
the FAT partition is not part of the file). p1 is a 40 MiB FAT16 partition
labelled `NORDUMP`. U-Boot finds the flash size, reads the flash (up to
32 MiB), writes `nordump.bin` and `nordump.log` (`result`, `error`, `size`,
`sha256`) there and stops at its prompt. Nothing is written to the flash,
and U-Boot keeps no environment anywhere. Progress and errors also go to
UART0.

Disconnect the power once the backlight goes off (or after a minute with
the plain image) and copy `nordump.bin` from the `NORDUMP` partition on a
PC; `nordump.log` says whether it worked. `dump_tool` and `img_tool` from
[d1s-melis-tools](https://github.com/Gamadril/d1s-melis-tools) unpack it.
The script is `board/hz-b500/nordump.cmd`.

## Notes

- Mainline DRM has no colour controls; the picture settings use the TCON
  colour enhancement unit through a sysfs attribute added by
  `patches/linux/0009`.
- GStreamer's `v4l2codecs` normally needs udev; this image runs on plain
  devtmpfs, so `patches/gst1-plugins-bad/0001` finds the decoder through
  `/dev/media*` and sysfs, and `external.mk` enables the plugin.
- The FM transmitter of the AB5301B cannot be switched off completely by
  its firmware: "off" mutes it, the carrier stays until the module loses
  power.

## Licenses

This tree (board files, patches, packages, scripts) is licensed under the
GNU General Public License version 2, see [LICENSE](LICENSE), unless a file
or package says otherwise. Each package states its license in its `.mk`
file (`*_LICENSE`):
Boot0 GPL-2.0+, U-Boot (NOR dumper only) GPL-2.0+, android-auto LGPL-3.0+, LVGL MIT, Noto Sans and
FontAwesome OFL-1.1, the HZ-B500 packages and patches GPL-2.0. Buildroot
itself is GPL-2.0.
