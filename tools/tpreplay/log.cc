// The gesture library's log hook (Android routes it to logcat tag "Gestures"); tpreplay prints errors and, with
// TPREPLAY_LOG=1, everything.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

extern "C" void gestures_log(int verb, const char* fmt, ...) {
  static int all = getenv("TPREPLAY_LOG") && *getenv("TPREPLAY_LOG") == '1';
  if (verb != 0 /* GESTURES_LOG_ERROR */ && !all) return;
  va_list ap;
  va_start(ap, fmt);
  printf("LOG ");
  vprintf(fmt, ap);
  va_end(ap);
}
