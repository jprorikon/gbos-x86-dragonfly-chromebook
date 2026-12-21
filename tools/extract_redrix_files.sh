#!/bin/sh
# HP Elite Dragonfly Chromebook (redrix): make the stick-only tuning folders from Google's ChromeOS image for the brya boards.
# They are Google's data, so they are never in this public repository; run this locally and copy the result to the stick
# (gbos/camera-redrix/ and gbos/audio-redrix/, next to gbos/hook.sh). usb/install.sh copies both to the internal disk.
#
#   sh tools/extract_redrix_files.sh CHROMEOS_IMAGE OUTDIR
#     CHROMEOS_IMAGE  the brya recovery image (chromeos_<version>_brya_recovery_stable-channel_*.bin, unzipped; from
#                     https://dl.google.com/dl/edgedl/chromeos/recovery/recovery2.json, board "brya", model "redrix"), or its
#                     ROOT-A filesystem already cut out
#     OUTDIR          gets camera-redrix/ and audio-redrix/
#
#   audio-redrix/dsp.ini       ChromeOS's /etc/cras/redrix/dsp.ini (3-band DRC, then EQ: the speakers distort on bass without it),
#                              with the source section naming its device (device=speaker) instead of CRAS's disable expression,
#                              which gbOS86's audio server (dras) reads; hook.sh installs it next to the audio config (SPEAKER_DSP=0: off)
#   camera-redrix/ov5675_lsc.txt  lens shading of the OV5675 module from /etc/camera/camera_TC_d3f1_ov5675_YHUE-8.aiqb
#                              (tools/extract_aiqb_ccm.py --lsc)
#   camera-redrix/ov5675_ccm.txt  the white points of illuminants A, D50 and D65 from the same records (the camera bridge's auto
#                              white balance follows them); the matrix is the bridge's generic saturation 1.6, not a calibration
#
# Needs debugfs (e2fsprogs), sfdisk and python3. Tested with ChromeOS 16868.39.0 (brya, BryaMPKeys-v23).
set -e
IMG=$1; OUT=$2
ROOT=$(cd "$(dirname "$0")/.." && pwd)
die() { echo "extract_redrix_files: $*" >&2; exit 1; }
[ -f "$IMG" ] && [ -n "$OUT" ] || die "usage: $0 CHROMEOS_IMAGE OUTDIR"
command -v debugfs >/dev/null || die "debugfs not found (e2fsprogs)"
W=$(mktemp -d "${TMPDIR:-/tmp}/redrix.XXXXXX"); trap 'rm -rf "$W"' EXIT

# ROOT-A out of a whole recovery image (GPT, partition named ROOT-A), else IMG is the filesystem itself
FS=$IMG
if sfdisk -d "$IMG" 2>/dev/null | grep -q 'name="ROOT-A"'; then
  L=$(sfdisk -d "$IMG" | grep 'name="ROOT-A"')
  S=$(echo "$L" | sed -n 's/.*start= *\([0-9]*\),.*/\1/p'); N=$(echo "$L" | sed -n 's/.*size= *\([0-9]*\),.*/\1/p')
  dd if="$IMG" of="$W/root.img" bs=512 skip="$S" count="$N" status=none
  FS=$W/root.img
fi
get() { debugfs -R "cat $1" "$FS" 2>/dev/null > "$2"; [ -s "$2" ] || die "$1 not found in $IMG"; }
get /etc/cras/redrix/dsp.ini "$W/dsp.ini"
get /etc/camera/camera_TC_d3f1_ov5675_YHUE-8.aiqb "$W/ov5675.aiqb"
VER=$(debugfs -R "cat /etc/lsb-release" "$FS" 2>/dev/null | sed -n 's/^CHROMEOS_RELEASE_VERSION=//p')

mkdir -p "$OUT/audio-redrix" "$OUT/camera-redrix"
tr -d '\r' < "$W/dsp.ini" > "$W/dsp.lf"
grep -qx 'disable=(not (equal? dsp_name "speaker_eq"))' "$W/dsp.lf" || die "dsp.ini: the source section's disable line is not the expected one"
{
  echo "; HP Elite Dragonfly Chromebook (Redrix) speaker DSP, from ChromeOS ${VER:-?} /etc/cras/redrix/dsp.ini:"
  echo "; 3-band DRC (crossovers 200 Hz / 2 kHz) then EQ (150 Hz high-pass and cuts). For dras (gbOS86): the source"
  echo "; section names its device instead of CRAS's disable expression; everything else is ChromeOS's."
  sed 's/^disable=(not (equal? dsp_name "speaker_eq"))$/device=speaker/' "$W/dsp.lf"
} > "$OUT/audio-redrix/dsp.ini"

python3 -I "$ROOT/tools/extract_aiqb_ccm.py" --lsc "$W/ov5675.aiqb" > "$OUT/camera-redrix/ov5675_lsc.txt"
python3 -I - "$OUT/camera-redrix/ov5675_lsc.txt" > "$OUT/camera-redrix/ov5675_ccm.txt" <<'EOF'
import sys
# CIE 1931 chromaticity of the illuminants the tuning file's lens-shading records are calibrated for
XY = {1: (0.4476, 0.4074), 4: (0.3457, 0.3585), 6: (0.3127, 0.3290)}  # A, D50, D65
s, luma = 1.6, (0.2126, 0.7152, 0.0722)  # the bridge's generic saturation (Rec. 709 luma)
m = [s * (i == j) + (1 - s) * luma[j] for i in range(3) for j in range(3)]
wp = {}
for line in open(sys.argv[1]):
    f = line.split()
    if f and f[0] == "lsc":
        wp[int(f[1])] = (float(f[2]), float(f[3]))
missing = [i for i in XY if i not in wp]
if missing:
    sys.exit("lens-shading records lack illuminant(s) %s" % missing)
print("# Redrix OV5675: white points of the Planckian illuminants (A, D50, D65) from the lens-shading records of")
print("# ChromeOS camera_TC_d3f1_ov5675_YHUE-8.aiqb; matrix = the bridge's generic saturation 1.6 (Rec. 709 luma), not a calibration.")
print("# id r_over_g b_over_g x y m00 m01 m02 m10 m11 m12 m20 m21 m22")
for i in sorted(XY):
    print("%d %.5f %.5f %.4f %.4f %s" % (i, wp[i][0], wp[i][1], XY[i][0], XY[i][1], " ".join("%.5f" % v for v in m)))
EOF
echo "extract_redrix_files: wrote $OUT/audio-redrix/dsp.ini and $OUT/camera-redrix/ov5675_{lsc,ccm}.txt (ChromeOS ${VER:-?});"
echo "  copy both folders into the stick's gbos/ folder. Google's data: keep them out of git."
