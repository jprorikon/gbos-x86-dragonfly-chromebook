#!/bin/sh
# Make a gbOS86 stick image bootable by Chromebook stock firmware (depthcharge, developer mode, Ctrl+U), without flashing firmware.
#
#   sh tools/add_cros_kernel.sh IMAGE [KERNEL]
#     IMAGE   a stick image from tools/make_gbos86_image.sh (GPT: EFI, gbOS86), changed in place
#     KERNEL  the gbOS86 kernel with its stage0 initramfs (default usb/out/BOOTX64.EFI: an EFI-stub bzImage, which depthcharge
#             boots as is)
#
# Depthcharge boots only ChromeOS kernel partitions (type FE3A2A5D-4F32-41A7-B725-ACCC3285A309) holding a vboot-signed kernel. This
# packs KERNEL with vbutil_kernel, signed with the public developer keys (developer mode accepts them; normal mode never does), with
# the command line "gbos_boot=depthcharge" (usb/install.sh then installs the same KERN-A on the internal disk, and stage0's setup
# sees which firmware started it), and writes it to a 64 MiB partition named KERN-A with priority 15, tries 15, successful
# (GPT attribute bits 48-56). An image that already has one gets the new kernel in it; otherwise the image grows by 65 MiB and the
# partition is added after the last one. Nothing outside IMAGE is touched.
#
# Needs vbutil_kernel and the developer keys (Debian/Ubuntu: apt install vboot-kernel-utils vboot-utils; keys in
# /usr/share/vboot/devkeys, or VBOOT_DEVKEYS=DIR) and sfdisk.
set -e
IMG=$1
ROOT=$(cd "$(dirname "$0")/.." && pwd)
KERNEL=${2:-$ROOT/usb/out/BOOTX64.EFI}
K=${VBOOT_DEVKEYS:-/usr/share/vboot/devkeys}
GUID=FE3A2A5D-4F32-41A7-B725-ACCC3285A309
ATTRS="GUID:48,49,50,51,52,53,54,55,56"
SIZE_SEC=131072	# 64 MiB
die() { echo "add_cros_kernel: $*" >&2; exit 1; }
[ -f "$IMG" ] || die "usage: $0 IMAGE [KERNEL]"
[ -f "$KERNEL" ] || die "no kernel $KERNEL"
command -v vbutil_kernel >/dev/null || die "vbutil_kernel not found (apt install vboot-kernel-utils)"
command -v sfdisk >/dev/null || die "sfdisk not found"
[ -f "$K/kernel.keyblock" ] && [ -f "$K/kernel_data_key.vbprivk" ] && [ -f "$K/kernel_subkey.vbpubk" ] || die "no developer keys in $K"
sfdisk -d "$IMG" 2>/dev/null | grep -q '^label: gpt' || die "$IMG has no GPT"

W=$(mktemp -d "${TMPDIR:-/tmp}/croskern.XXXXXX"); trap 'rm -rf "$W"' EXIT
echo "gbos_boot=depthcharge" > "$W/cmdline"
head -c 512 /dev/zero > "$W/bootloader.bin"	# x86 depthcharge ignores it, vbutil_kernel wants one
vbutil_kernel --pack "$W/kpart" --keyblock "$K/kernel.keyblock" --signprivate "$K/kernel_data_key.vbprivk" --version 1 \
  --vmlinuz "$KERNEL" --config "$W/cmdline" --bootloader "$W/bootloader.bin" --arch x86 > /dev/null
vbutil_kernel --verify "$W/kpart" --signpubkey "$K/kernel_subkey.vbpubk" > /dev/null || die "the packed kernel does not verify"
[ "$(wc -c < "$W/kpart")" -le $((SIZE_SEC * 512)) ] || die "the packed kernel is larger than 64 MiB"

# Existing KERN-A, else a new one after the last partition.
LINE=$(sfdisk -d "$IMG" | awk -v g=$GUID 'toupper($0) ~ ("TYPE=" g) {print; exit}')
if [ -n "$LINE" ]; then
  START=$(echo "$LINE" | sed -n 's/.*start= *\([0-9]*\),.*/\1/p')
  PSIZE=$(echo "$LINE" | sed -n 's/.*size= *\([0-9]*\),.*/\1/p')
  [ "$(wc -c < "$W/kpart")" -le $((PSIZE * 512)) ] || die "the image's KERN-A ($PSIZE sectors) is too small"
  echo "add_cros_kernel: writing the kernel into the existing KERN-A (sector $START)"
else
  END=$(sfdisk -d "$IMG" | sed -n 's/.*start= *\([0-9]*\), *size= *\([0-9]*\),.*/\1 \2/p' | awk '{e=$1+$2; if (e>m) m=e} END {print m}')
  START=$(( (END + 2047) / 2048 * 2048 ))
  NEED=$(( (START + SIZE_SEC + 2048) * 512 ))
  [ "$(stat -c %s "$IMG")" -ge $NEED ] || truncate -s $NEED "$IMG"
  sfdisk -q --relocate gpt-bak-std "$IMG"
  echo "start=$START, size=$SIZE_SEC, type=$GUID, name=\"KERN-A\", attrs=\"$ATTRS\"" | sfdisk -q --append "$IMG"
  echo "add_cros_kernel: added KERN-A at sector $START"
fi
# the whole partition: the kernel, then zeros (no stale bytes of an older, longer one)
dd if=/dev/zero of="$IMG" bs=512 seek="$START" count="$SIZE_SEC" conv=notrunc status=none
dd if="$W/kpart" of="$IMG" bs=512 seek="$START" conv=notrunc status=none
dd if="$IMG" bs=512 skip="$START" count="$SIZE_SEC" status=none > "$W/check"
vbutil_kernel --verify "$W/check" --signpubkey "$K/kernel_subkey.vbpubk" > /dev/null || die "KERN-A does not verify after writing"
echo "add_cros_kernel: done; boot it on a Chromebook in developer mode with Ctrl+U (needs dev_boot_usb=1: crossystem dev_boot_usb=1 in ChromeOS)"
