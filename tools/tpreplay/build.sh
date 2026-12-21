#!/bin/sh
# Build tpreplay against the ChromeOS gesture library (https://chromium.googlesource.com/chromiumos/platform/gestures).
# usage: GESTURES_SRC=/path/to/gestures sh build.sh   (needs clang++, libjsoncpp-dev, libgtest-dev headers)
set -e
: "${GESTURES_SRC:?set GESTURES_SRC to a checkout of the gesture library}"
OUT=${OUT:-$(dirname "$0")/build}
mkdir -p "$OUT"
HERE=$(cd "$(dirname "$0")" && pwd)
SRCS=$(sed -n '/^cc_library_static {/,/^}/p' "$GESTURES_SRC/Android.bp" | grep -o 'src/[a-z0-9_]*\.cc')
for f in $SRCS; do
  o="$OUT/$(basename "$f" .cc).o"
  [ "$o" -nt "$GESTURES_SRC/$f" ] || clang++ -std=c++20 -O1 -fno-exceptions -DGESTURES_INTERNAL=1 -D__STDC_FORMAT_MACROS=1 \
    -DVCSID='"tpreplay"' -I"$GESTURES_SRC" -I"$GESTURES_SRC/include" -I/usr/include/jsoncpp -c "$GESTURES_SRC/$f" -o "$o"
done
clang++ -std=c++20 -O1 -I"$GESTURES_SRC" -I/usr/include/jsoncpp "$HERE/tpreplay.cc" "$HERE/log.cc" "$OUT"/*.o -ljsoncpp -o "$OUT/tpreplay"
echo "$OUT/tpreplay"
