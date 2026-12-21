#!/bin/sh
# hook.sh's DEVICE_MODEL=auto (gbos_device_model): DMI maker + model, Chromebook marketing names from chromebook_models.tsv,
# and that it is resolved before gbos.rc (gbos_devname's Settings device name) is written.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
H="$ROOT/usb/hook.sh"
W=$(mktemp -d "${TMPDIR:-/tmp}/devmodel.XXXXXX")
trap 'rm -rf "$W"' EXIT HUP INT TERM
fail=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }

awk '/^gbos_device_model\(\)/ { emit=1 } emit { print } emit && /^}/ { exit }' "$H" > "$W/fn.sh"
mkdir -p "$W/dmi"

model() ( # VENDOR PRODUCT [DEVICE_MODEL]
  printf '%s\n' "$1" > "$W/dmi/sys_vendor"
  printf '%s\n' "$2" > "$W/dmi/product_name"
  DEVICE_MODEL=${3-auto}
  DMI_DIR="$W/dmi"
  G="$ROOT/usb"
  log() { :; }
  . "$W/fn.sh"
  gbos_device_model
  printf '%s' "$DEVICE_MODEL"
)

[ "$(model Google Redrix)" = "HP Elite Dragonfly Chromebook" ] && ok "Redrix -> HP Elite Dragonfly Chromebook" || bad "Redrix: [$(model Google Redrix)]"
[ "$(model Google Atlas)" = "Google Pixelbook Go" ] && ok "Atlas -> Google Pixelbook Go" || bad "Atlas: [$(model Google Atlas)]"
[ "$(model Google Nosuchboard)" = "Google Nosuchboard" ] && ok "unknown Chromebook board: Google <board>" || bad "unknown board"
[ "$(model 'Dell Inc.' 'Latitude 7320 Detachable')" = "Dell Inc. Latitude 7320 Detachable" ] && ok "other laptops: DMI vendor + product" || bad "Dell: [$(model 'Dell Inc.' 'Latitude 7320 Detachable')]"
[ "$(model 'Microsoft Corporation' 'Surface Laptop 7')" = "Microsoft Corporation Surface Laptop 7" ] && ok "vendor not repeated rule unchanged" || bad "Surface"
[ "$(model LENOVO 'LENOVO ThinkPad')" = "LENOVO ThinkPad" ] && ok "product containing the vendor kept as is" || bad "Lenovo"
[ -z "$(model 'To be filled' 'To be filled by O.E.M.')" ] && ok "placeholder DMI: Google's own name" || bad "placeholder"
[ "$(model Google Redrix 'My laptop')" = "My laptop" ] && ok "explicit DEVICE_MODEL kept" || bad "explicit"
[ "$(model "Evil'Co" "X\$(reboot)\`y\`")" = 'EvilCo X(reboot)y' ] && ok "quotes, \$ and backquotes removed" || bad "sanitize: [$(model "Evil'Co" "X\$(reboot)\`y\`")]"

# resolved before the rc that carries gbos_devname is written
call=$(grep -n '^gbos_device_model$' "$H" | head -1 | cut -d: -f1)
rc=$(grep -n 'cat > /tmp/sysinit/gbos.rc <<RC' "$H" | cut -d: -f1)
[ -n "$call" ] && [ -n "$rc" ] && [ "$call" -lt "$rc" ] && ok "DEVICE_MODEL resolved before gbos.rc (gbos_devname)" || bad "auto resolved after gbos.rc"

awk -F '\t' 'NF != 2 || $1 !~ /^[A-Z0-9]+$/ || length($2) > 40 || $2 ~ /['"'"'"$`\\]/ { bad=1; print "bad line " NR ": " $0 } END { exit bad }' \
  "$ROOT/usb/chromebook_models.tsv" && ok "chromebook_models.tsv: CODE<TAB>name, names <= 40 chars, no quotes" || bad "table format"

[ "$fail" = 0 ] && echo DEVICE_MODEL_TEST_PASS
exit "$fail"
