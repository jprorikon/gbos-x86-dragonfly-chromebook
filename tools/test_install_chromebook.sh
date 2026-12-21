#!/bin/sh
# usb/install.sh on Chromebook stock firmware (depthcharge): a clean install gets p5 KERN-A (priority 15, tries 15, successful) before
# GBOS_DATA, holding the stick's kernel partition byte for byte; p1-p4 keep their numbers. Runs the installer's own partitioning,
# formatting and KERN-A code on a 20 GiB loop device (needs root and losetup -P), with a fake stick whose p3 is a vboot kernel.
#   tools/test_install_chromebook.sh [KERNEL_PARTITION_IMAGE]   (default: a small vboot-signed test kernel made here)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
INST=$ROOT/usb/install.sh
W=$(mktemp -d "${TMPDIR:-/tmp}/instcros.XXXXXX")
LOOP=; SLOOP=; PLOOPS=
cleanup() {
  for l in $PLOOPS; do losetup -d "$l" 2>/dev/null; done
  for l in $LOOP $SLOOP; do rm -f "$l"p[0-9]*; losetup -d "$l" 2>/dev/null; done
  rm -rf "$W"
}
# partnodes DISK_LOOP: /dev/loopNpK for each partition, as symlinks to loop devices at the partition's offset (this container's
# kernel makes no partition nodes for loop devices)
partnodes() {
  rm -f "$1"p[0-9]*
  sfdisk -d "$1" 2>/dev/null | sed -n 's|^'"$1"'p\([0-9]*\) : start= *\([0-9]*\), size= *\([0-9]*\),.*|\1 \2 \3|p' | while read n st sz; do
    l=$(losetup -f --show -o $((st * 512)) --sizelimit $((sz * 512)) "$(losetup -nO BACK-FILE "$1" | tr -d ' ')")
    echo "$l" >> "$W/ploops"
    ln -sf "$l" "$1p$n"
  done
  [ -f "$W/ploops" ] && PLOOPS=$(cat "$W/ploops")
  return 0
}
trap cleanup EXIT HUP INT TERM
fail=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }

# the stick: p1 EFI, p2 GBOS, p3 KERN-A with a kernel signed by the developer keys
if [ $# -ge 1 ]; then
  cp "$1" "$W/kern.img"
else
  K=/usr/share/vboot/devkeys
  head -c 3000000 /dev/urandom > "$W/vmlinuz"
  echo "gbos_boot=depthcharge" > "$W/cmdline"
  head -c 4096 /dev/zero > "$W/bootloader.bin"
  vbutil_kernel --pack "$W/kern.img" --keyblock $K/kernel.keyblock --signprivate $K/kernel_data_key.vbprivk \
    --version 1 --vmlinuz "$W/vmlinuz" --config "$W/cmdline" --bootloader "$W/bootloader.bin" --arch x86 >/dev/null
fi
truncate -s 200M "$W/stick.img"
sfdisk -q "$W/stick.img" <<EOF
label: gpt
size=16MiB, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="EFI"
size=64MiB, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="GBOS"
size=64MiB, type=FE3A2A5D-4F32-41A7-B725-ACCC3285A309, name="KERN-A", attrs="GUID:48,49,50,51,52,53,54,55,56"
EOF
SLOOP=$(losetup -f --show "$W/stick.img")
partnodes "$SLOOP"
[ -b ${SLOOP}p3 ] || { echo "FAIL no partition node for the fake stick"; exit 1; }
dd if="$W/kern.img" of=${SLOOP}p3 bs=1M conv=fsync 2>/dev/null

# the internal disk
truncate -s 20G "$W/nvme.img"
LOOP=$(losetup -f --show "$W/nvme.img")
T=${LOOP##*/}; TD=$LOOP

# the installer's pieces: detection block, cros_kern_write, the clean-install partition/format block
awk '/^# Chromebook stock firmware \(depthcharge\) boots only/ { emit=1 } emit { print } emit && /^}$/ { exit }' "$INST" > "$W/detect.sh"
awk '/^  case \$T in \*\[0-9\]\) P=\$\{TD\}p;;/ { emit=1 } emit && /^  TARGET_EFI=\$\{P\}1$/ { exit } emit { print }' "$INST" > "$W/part.sh"
[ -s "$W/detect.sh" ] && [ -s "$W/part.sh" ] || { echo "FAIL could not extract the installer blocks"; exit 1; }

I=$ROOT/usb/installer
tool() { $I/lib/ld-musl-x86_64.so.1 --library-path $I/lib $I/bin/"$@"; }
die() { echo "DIE: $*"; exit 1; }
say() { echo "  say: $*"; }
log() { :; }
mdev() { partnodes "$TD"; }
blockdev() { :; }
L=$W; STICKDISK=${SLOOP##*/}; CONFIRM=1
printf 'BOOT_IMAGE=x gbos_boot=depthcharge\n' > "$W/cmdline.fake"
# the detection reads /proc/cmdline: point it at the fake one
sed -i "s|/proc/cmdline|$W/cmdline.fake|" "$W/detect.sh"
. "$W/detect.sh"
[ "$CROS_KERN" = /tmp/cros_kern.img ] && ok "depthcharge boot detected, the stick's KERN-A read" || bad "detection: CROS_KERN=[$CROS_KERN]"
. "$W/part.sh"

D=$(sfdisk -d "$TD")
printf '%s\n' "$D" | grep -q "^${TD}p1 .*name=\"GBOS_EFI\"" && printf '%s\n' "$D" | grep -q "^${TD}p2 .*name=\"GBOSSYS\"" &&
  printf '%s\n' "$D" | grep -q "^${TD}p3 .*name=\"GBOS_META\"" && printf '%s\n' "$D" | grep -q "^${TD}p4 .*name=\"GBOS_DATA\"" \
  && ok "p1-p4 keep their numbers and names" || bad "partition numbers: $D"
cgpt show -i 5 "$TD" | grep -q 'Attr: priority=15 tries=15 successful=1' && cgpt show -i 5 -t "$TD" | grep -qi FE3A2A5D \
  && ok "p5 KERN-A: ChromeOS kernel type, priority 15, tries 15, successful" || bad "KERN-A attributes: $(cgpt show -i 5 "$TD")"
s5=$(cgpt show -i 5 -b "$TD"); s4=$(cgpt show -i 4 -b "$TD")
[ "$s5" -lt "$s4" ] && ok "KERN-A lies before GBOS_DATA" || bad "KERN-A at $s5, GBOS_DATA at $s4"
head -c $(wc -c < "$W/kern.img") ${TD}p5 | cmp -s - "$W/kern.img" && ok "KERN-A holds the stick's kernel byte for byte" || bad "KERN-A content"
vbutil_kernel --verify ${TD}p5 --signpubkey /usr/share/vboot/devkeys/kernel_subkey.vbpubk >/dev/null 2>&1 \
  && ok "KERN-A verifies with the developer kernel subkey" || bad "vbutil_kernel --verify"
blkid ${TD}p2 | grep -q 'LABEL="GBOSSYS"' && blkid ${TD}p4 | grep -q 'LABEL="GBOS_DATA"' && ok "GBOSSYS and GBOS_DATA formatted" || bad "filesystems"
rm -f /tmp/cros_kern.img

[ "$fail" = 0 ] && echo TEST_INSTALL_CHROMEBOOK_PASS
exit "$fail"
