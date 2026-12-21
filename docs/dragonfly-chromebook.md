# gbOS86 on the HP Elite Dragonfly Chromebook (redrix)

This fork (`gbos-x86-dragonfly-chromebook`) is [gbOS86](https://github.com/linuxkid473/gbos-x86) plus what the
**HP Elite Dragonfly Chromebook** (board **redrix**, Google "brya" family, Intel Core i5-1245U Alder Lake, 13.5" 2256x1504)
needs. It runs on the **stock ChromeOS firmware** in developer mode. No firmware is flashed: not MrChromebox, not the EC, not the
fingerprint MCU.

> 中文简介：这是 gbOS86 针对 HP Elite Dragonfly Chromebook（redrix）的分支。它使用原装 ChromeOS 固件的开发者模式启动，
> 不刷任何固件。指纹、触控板按压拖动、扬声器 DSP、平板模式、摄像头、雷电口视频输出都已经可以使用。更新请用本分支做的
> U 盘镜像走菜单 1，不要用 gbOS86 Updater（本分支默认关闭它）。

## Status (tested on one i5-1245U / 256 GB unit, 2026-12)

| Part | State | How |
| --- | --- | --- |
| Boot from USB / internal NVMe | works | ChromeOS kernel partition (KERN-A) signed with the developer keys: Ctrl+U (stick), Ctrl+D (installed) |
| Display (i915) | works | `i915.enable_psr2_sel_fetch=0` in `gbos.cfg` `MODOPTS` (else short blackouts) |
| USB-C / Thunderbolt video out | works | `cros_ec_typec`, `cros_usbpd_notify`, `intel_pmc_mux`, `intel_scu_pltdrv` modules |
| Wi-Fi, Bluetooth | works | upstream |
| Speakers, headphones, microphones | works | SOF + rt5682; ChromeOS's speaker DSP (`audio-redrix/dsp.ini`, stick only) stops the bass distortion |
| Touchscreen, keyboard, keyboard backlight | works | upstream + ChromeOS EC drivers (the stylus was not tested) |
| Haptic touchpad (ELAN 04f3:323b) | works, incl. one-finger press-and-drag | ChromeOS gesture settings in its IDC, written by init (see below) |
| Tablet mode (folded 360°) | works | `cros_ec_keyb` switch; keyboard and touchpad are inhibited while folded |
| Front camera (OV5675, IPU6) | works | IPU6 loopback bridge, `CAMERA_BRIDGE=1`; tuning from ChromeOS (`camera-redrix/`, stick only) |
| Fingerprint (ChromeOS fingerprint MCU, bloonchipper firmware) | works (enroll, unlock) | own HAL `gbos_fp_cros` on `/dev/cros_fp` (`fingerprint/crosfp.h`), templates kept encrypted by the MCU |
| Device name | "HP Elite Dragonfly Chromebook" | `DEVICE_MODEL=auto`, Chromebook boards from `usb/chromebook_models.tsv` |

Known limits:
* The boot menu on the stick needs **Enter** after the digit with the kernel in this tree; `usb/stage0_init.sh` already takes a
  single key, which arrives with the next kernel build (stage0 is inside the kernel's initramfs). Stick images for installing
  set `MODE=install` instead, which skips the menu.
* Leave the stick out when starting the installed system: stage0 prefers a stick when one is present.
* The gbOS86 Updater app is off (`SYSUPDATE=0`): the project's published updates are its own sets, without this fork's
  changes, and installing one removes the fingerprint HAL and the Chromebook settings.

## What you need

* The Chromebook in **developer mode** (Esc+Refresh+Power, then Ctrl+D; this wipes ChromeOS's data) with USB boot allowed:
  in ChromeOS, open a VT2 or crosh shell and run `sudo crossystem dev_boot_usb=1`.
* A 64 GB USB stick (the flash scripts look for one external disk of 50-70 GB).
* To build: what upstream's `./build.sh` needs (Linux or macOS, docker, ~35 GB), plus `vboot-kernel-utils` (vbutil_kernel and
  the developer keys in `/usr/share/vboot/devkeys`), `e2fsprogs` and `sfdisk`.
* Google's ChromeOS recovery image for **brya** (model redrix), for the two stick-only tuning folders.

**Never turn OS verification back on** at the "OS verification is OFF" screen: that leaves developer mode, the firmware then
refuses gbOS86 and wipes the disk.

## Building a stick image

```sh
./build.sh                                  # upstream's build: dist/gbOS86-YYYYMMDD.img (standard image)
# Google's tuning for this laptop (never in git): camera-redrix/ and audio-redrix/
sh tools/extract_redrix_files.sh chromeos_16868.39.0_brya_recovery_stable-channel_BryaMPKeys-v23.bin /tmp/redrix
# copy them into the image's gbOS86 partition, next to gbos/hook.sh (mtools; the partition starts at sector 526336):
O=$((526336*512))
MTOOLS_SKIP_CHECK=1 mcopy -s -i dist/gbOS86-YYYYMMDD.img@@$O /tmp/redrix/camera-redrix /tmp/redrix/audio-redrix ::/gbos/
# make it bootable by the Chromebook's firmware: adds the KERN-A partition (64 MiB)
sh tools/add_cros_kernel.sh dist/gbOS86-YYYYMMDD.img
```

Then write the image to the stick (`dd`, balenaEtcher, ...), plug it in, switch on and press **Ctrl+U**.

The ChromeOS EC modules (fingerprint MCU, keyboard backlight, tablet switch, Type-C DP alt mode) are enabled in
`kernel/configure_whl.py` for the kernel build. The fork's v4.x images carry them as out-of-tree builds of the same sources against
the shipped kernel; a kernel built with these options has not been tested on the laptop yet, so check that `cros_ec_spi.ko`,
`cros_ec_keyb.ko` and `cros_ec_typec.ko` are in the image's `gbos/modules` after building.

For an installing stick, set `MODE=install` in the stick's `gbos/gbos.cfg`: it starts the installer directly (which still asks
before writing anything).

## Installing on the internal NVMe

1. Back up anything you need from ChromeOS; the whole disk is erased. A ChromeOS recovery stick (Chromebook Recovery Utility)
   gets ChromeOS back later.
2. Start the stick with Ctrl+U, choose **Install** (menu 2, or directly with `MODE=install`), then **2) Full clean install**,
   and type the disk's serial number when asked. Dual-boot with ChromeOS is not offered on this firmware.
3. The installer lays out GBOS_EFI, GBOSSYS, GBOS_META, KERN-A (the stick's kernel partition, copied and checked) and GBOS_DATA.
4. Remove the stick, switch on and press **Ctrl+D** at the "OS verification is OFF" screen (every start).

**Updating** an install: start a newer stick of this fork with Ctrl+U and choose **1) Update** (apps, accounts and settings stay;
it also refreshes KERN-A). **3)** only copies the installed system's logs to the stick.

## What this fork changes (files)

* Chromebook boot: `tools/add_cros_kernel.sh`; `usb/install.sh` (KERN-A from the stick, installed and refreshed on update; no
  dual-boot on Chromebook firmware); `tools/test_install_chromebook.sh`.
* Fingerprint: `fingerprint/crosfp.h` (the HAL's backend for the ChromeOS FPMCU: FP_INFO v2/v3, FP_MODE, FP_FRAME, FP_TEMPLATE,
  FP_CONTEXT, FP_SEED; wakes the MCU from deep sleep), `fingerprint/crosfp_sim_test.c`, `usb/gbos_fp_cros`, `usb/hook.sh`.
* Touchpad: `usb/hook.sh` writes the touchpad IDC with init's `write` (init's `copy` refuses every file on the stick's vfat:
  "Skipping insecure file", so no touchpad IDC had ever been installed) and the ChromeOS settings for ELAN haptic pads
  (pressure from contact size, palm pressure 20000: the default 200 made the pressing finger a palm). Tools: `tools/tplog`,
  `tools/tpfix` (event recorder, `TOUCHPAD_LOG=1`), `tools/tpreplay` (replays a recording through ChromeOS's gesture library offline;
  `GESTURES_SRC=<checkout of chromiumos/platform/gestures> sh tools/tpreplay/build.sh`). tplog and tpfix are static C programs
  (`gcc -O2 -static -o usb/installer/bin/tpfix tools/tpfix/tpfix.c`); `python3 tools/tpfix/test.py ./tpfix` tests tpfix.
* Audio: speaker DSP install in `usb/hook.sh`; `tools/extract_redrix_files.sh`.
* Tablet mode: `usb/tablet_mode.sh` (inhibit built-in keyboard and touchpad), `cros_ec_keyb` in the modules.
* Device name: `tools/make_chromebook_models.py`, `usb/chromebook_models.tsv`, `usb/hook.sh` (`DEVICE_MODEL=auto` fixed).
* Camera: `kernel/ipu6-loopback.c`, `usb/installer/bin/ipu6-camera-bridge.sh` (redrix OV5675: white balance, exposure, speed).
* Defaults in `usb/gbos.cfg`: `CAMERA_BRIDGE=1`, `i915.enable_psr2_sel_fetch=0`, `DEVICE_MODEL=auto`, `SYSUPDATE=0`.
* Diagnostics: `LOGCAT=1`, `TOUCHPAD_LOG=1` (`dumpsys-input.txt`, `touchpad-events.bin`).

Never in git (Google's data, made locally): `camera-redrix/`, `audio-redrix/`, the ChromeOS image.

## Following upstream

```sh
git remote add upstream https://github.com/linuxkid473/gbos-x86
git fetch upstream && git merge upstream/main     # then rebuild and test a stick before updating the install
```
