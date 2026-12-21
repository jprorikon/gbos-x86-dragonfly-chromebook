#!/bin/sh
# hook.sh's gbos_idc_rc: the init "write" line it prints must give back the IDC file's content (comments and blank lines dropped)
# when parsed the way init's tokenizer parses an unquoted argument (\n -> newline, "\ " -> space, "\\" -> "\").
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
sed -n '/^  gbos_idc_rc() {/,/^  }/p' usb/hook.sh > "$T/f.sh"
[ -s "$T/f.sh" ] || { echo "FAIL gbos_idc_rc not found in usb/hook.sh"; exit 1; }
printf '%s\n' '# comment' 'device.internal = 1' '' 'touch.deviceType = touchPad   ' 'gestureProp.Palm_Pressure = 20000.0' 'odd.value = a\b' > "$T/in.idc"
sh -c ". $T/f.sh; gbos_idc_rc $T/in.idc /data/system/devices/idc/X.idc" > "$T/line"
python3 - "$T/line" <<'PY'
import sys
line = open(sys.argv[1]).read().rstrip('\n')
toks, cur, i, intok = [], '', 0, False
while i < len(line):
    c = line[i]
    if c in ' \t':
        if intok: toks.append(cur); cur = ''; intok = False
        i += 1; continue
    intok = True
    if c == '\\':
        n = line[i + 1]; cur += {'n': '\n', 'r': '\r', 't': '\t', '\\': '\\'}.get(n, n); i += 2; continue
    cur += c; i += 1
if intok: toks.append(cur)
want = 'device.internal = 1\ntouch.deviceType = touchPad\ngestureProp.Palm_Pressure = 20000.0\nodd.value = a\\b\n'
ok = toks[:2] == ['write', '/data/system/devices/idc/X.idc'] and len(toks) == 3 and toks[2] == want
print('IDC_RC_TEST_PASS' if ok else 'FAIL %r' % toks); sys.exit(0 if ok else 1)
PY
