// tpreplay: feed a recorded touchpad event stream (struct input_event, as tpfix --record writes it) through ChromeOS's gesture
// library the way Android's TouchpadInputMapper does, and print every gesture it makes. Used to find out offline why a gesture
// does or does not happen on the real touchpad.
//
//   tpreplay [-i file.idc] [-p "Prop Name=value"]... [-v] events.bin
//
// Hardware description: the HP Elite Dragonfly Chromebook's ELAN2703 (04f3:323b): x 0..3630 res 32, y 0..2346 res 31,
// 5 slots, 5 touches, button pad, pressure reported. -i reads gestureProp.* lines of an IDC file (as Android does); -p sets one
// property (applied after the IDC). Android's own runtime settings are applied too (custom accel curves, tap to click on,
// tap dragging off, right-click zone off). -v prints every hardware state as well.
//
// Build: see tools/tpreplay/build.sh (needs the gesture library's sources).

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "include/gestures.h"

namespace {

struct Prop {
  std::string name;
  enum { kInt, kBool, kReal, kString } type;
  void* loc;
  size_t count;
};
std::map<std::string, Prop> g_props;
std::map<std::string, std::string> g_overrides;
bool g_verbose = false;

void apply_override(Prop& p, const std::string& v) {
  if (p.count != 1) {
    fprintf(stderr, "property \"%s\" is an array; not set\n", p.name.c_str());
    return;
  }
  switch (p.type) {
    case Prop::kInt: *(int*)p.loc = atoi(v.c_str()); break;
    case Prop::kBool: *(GesturesPropBool*)p.loc = (v == "1" || v == "true"); break;
    case Prop::kReal: *(double*)p.loc = atof(v.c_str()); break;
    case Prop::kString: break;
  }
  fprintf(stderr, "set \"%s\" = %s\n", p.name.c_str(), v.c_str());
}

GesturesProp* add(const char* name, int type, void* loc, size_t count) {
  Prop p{name, (decltype(Prop::type))type, loc, count};
  auto it = g_overrides.find(name);
  if (it != g_overrides.end()) apply_override(p, it->second);
  g_props[name] = p;
  return reinterpret_cast<GesturesProp*>(&g_props[name]);
}
GesturesProp* create_int(void*, const char* name, int* loc, size_t count, const int* init) {
  for (size_t i = 0; i < count; i++) loc[i] = init[i];
  return add(name, Prop::kInt, loc, count);
}
GesturesProp* create_bool(void*, const char* name, GesturesPropBool* loc, size_t count, const GesturesPropBool* init) {
  for (size_t i = 0; i < count; i++) loc[i] = init[i];
  return add(name, Prop::kBool, loc, count);
}
GesturesProp* create_string(void*, const char* name, const char** loc, const char* const init) {
  *loc = init;
  return add(name, Prop::kString, loc, 1);
}
GesturesProp* create_real(void*, const char* name, double* loc, size_t count, const double* init) {
  for (size_t i = 0; i < count; i++) loc[i] = init[i];
  return add(name, Prop::kReal, loc, count);
}
void register_handlers(void*, GesturesProp*, void*, GesturesPropGetHandler, GesturesPropSetHandler) {}
void free_prop(void*, GesturesProp*) {}

GesturesPropProvider g_pp = {create_int, nullptr, create_bool, create_string, create_real, register_handlers, free_prop};

// Timers: the library asks for callbacks; we run them when the replayed clock passes their deadline.
struct Timer {
  bool armed = false;
  stime_t deadline = 0;
  GesturesTimerCallback cb = nullptr;
  void* data = nullptr;
};
std::vector<Timer*> g_timers;
stime_t g_now = 0;
GesturesTimer* timer_create(void*) {
  Timer* t = new Timer;
  g_timers.push_back(t);
  return reinterpret_cast<GesturesTimer*>(t);
}
void timer_set(void*, GesturesTimer* gt, stime_t delay, GesturesTimerCallback cb, void* data) {
  Timer* t = reinterpret_cast<Timer*>(gt);
  t->armed = true;
  t->deadline = g_now + delay;
  t->cb = cb;
  t->data = data;
}
void timer_cancel(void*, GesturesTimer* gt) { reinterpret_cast<Timer*>(gt)->armed = false; }
void timer_free(void*, GesturesTimer* gt) { reinterpret_cast<Timer*>(gt)->armed = false; }
GesturesTimerProvider g_tp = {timer_create, timer_set, timer_cancel, timer_free};

void run_timers_until(stime_t t) {
  for (;;) {
    Timer* next = nullptr;
    for (Timer* x : g_timers)
      if (x->armed && x->deadline <= t && (!next || x->deadline < next->deadline)) next = x;
    if (!next) break;
    next->armed = false;
    g_now = next->deadline;
    stime_t again = next->cb(g_now, next->data);
    if (again >= 0.0) {
      next->armed = true;
      next->deadline = g_now + again;
    }
  }
  g_now = t;
}

void gesture_ready(void*, const Gesture* g) { printf("%.4f GESTURE %s\n", g_now, g->String().c_str()); }

struct Slot {
  bool in_use = false;
  int tracking_id = -1, x = 0, y = 0, major = 0, minor = 0, pressure = 0, tool = 0, orientation = 0;
};

void read_idc(const char* path) {
  FILE* f = fopen(path, "r");
  if (!f) {
    perror(path);
    exit(2);
  }
  char line[512];
  while (fgets(line, sizeof(line), f)) {
    char* k = line;
    while (*k == ' ' || *k == '\t') k++;
    if (strncmp(k, "gestureProp.", 12)) continue;
    k += 12;
    char* eq = strchr(k, '=');
    if (!eq) continue;
    std::string name(k, eq - k), val(eq + 1);
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
    for (char& c : name)
      if (c == '_') c = ' ';
    size_t a = val.find_first_not_of(" \t"), b = val.find_last_not_of(" \t\r\n");
    val = a == std::string::npos ? "" : val.substr(a, b - a + 1);
    g_overrides[name] = val;
  }
  fclose(f);
}

}  // namespace

int main(int argc, char** argv) {
  const char* file = nullptr;
  std::vector<std::pair<std::string, std::string>> cmdline;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-i") && i + 1 < argc) {
      read_idc(argv[++i]);
    } else if (!strcmp(argv[i], "-p") && i + 1 < argc) {
      std::string s = argv[++i];
      size_t eq = s.find('=');
      if (eq == std::string::npos) return 2;
      cmdline.push_back({s.substr(0, eq), s.substr(eq + 1)});
    } else if (!strcmp(argv[i], "-v")) {
      g_verbose = true;
    } else {
      file = argv[i];
    }
  }
  if (!file) {
    fprintf(stderr, "usage: %s [-i file.idc] [-p \"Prop=value\"]... [-v] events.bin\n", argv[0]);
    return 2;
  }
  for (auto& kv : cmdline) g_overrides[kv.first] = kv.second;
  // Android's runtime settings (TouchpadInputMapper::reconfigure), unless overridden.
  const char* android_defaults[][2] = {{"Tap Enable", "1"}, {"Tap Drag Enable", "0"}, {"Button Right Click Zone Enable", "0"},
                                       {"Use Custom Touchpad Pointer Accel Curve", "0"},
                                       {"Use Custom Touchpad Scroll Accel Curve", "0"}};
  for (auto& d : android_defaults)
    if (!g_overrides.count(d[0])) g_overrides[d[0]] = d[1];

  FILE* in = fopen(file, "rb");
  if (!in) {
    perror(file);
    return 2;
  }

  GestureInterpreter* gi = NewGestureInterpreter();
  gi->SetPropProvider(&g_pp, nullptr);
  gi->SetTimerProvider(&g_tp, nullptr);
  gi->Initialize(GESTURES_DEVCLASS_TOUCHPAD);
  HardwareProperties hw;
  hw.left = 0;
  hw.top = 0;
  hw.right = 3630;
  hw.bottom = 2346;
  hw.res_x = 32;
  hw.res_y = 31;
  hw.orientation_minimum = 0;
  hw.orientation_maximum = 0;
  hw.max_finger_cnt = 5;
  hw.max_touch_cnt = 5;
  hw.supports_t5r2 = 0;
  hw.support_semi_mt = 0;
  hw.is_button_pad = 1;
  hw.has_wheel = 0;
  hw.wheel_is_hi_res = 0;
  hw.is_haptic_pad = 0;
  hw.reports_pressure = true;
  gi->SetHardwareProperties(hw);
  gi->SetCallback(gesture_ready, nullptr);

  Slot slots[16];
  int slot = 0, left = 0, middle = 0, right = 0;
  int tool_keys[6] = {0};
  long msc_timestamp = 0;
  struct input_event ev;
  long frames = 0;
  while (fread(&ev, sizeof(ev), 1, in) == 1) {
    if (ev.type == EV_ABS) {
      if (ev.code == ABS_MT_SLOT) {
        slot = ev.value;
        continue;
      }
      if (slot < 0 || slot >= 16) continue;
      Slot& s = slots[slot];
      switch (ev.code) {
        case ABS_MT_TRACKING_ID:
          s.tracking_id = ev.value;
          s.in_use = ev.value >= 0;
          break;
        case ABS_MT_POSITION_X: s.x = ev.value; break;
        case ABS_MT_POSITION_Y: s.y = ev.value; break;
        case ABS_MT_TOUCH_MAJOR: s.major = ev.value; break;
        case ABS_MT_TOUCH_MINOR: s.minor = ev.value; break;
        case ABS_MT_PRESSURE: s.pressure = ev.value; break;
        case ABS_MT_TOOL_TYPE: s.tool = ev.value; break;
        case ABS_MT_ORIENTATION: s.orientation = ev.value; break;
      }
    } else if (ev.type == EV_KEY) {
      switch (ev.code) {
        case BTN_LEFT: left = ev.value; break;
        case BTN_MIDDLE: middle = ev.value; break;
        case BTN_RIGHT: right = ev.value; break;
        case BTN_TOOL_FINGER: tool_keys[1] = ev.value; break;
        case BTN_TOOL_DOUBLETAP: tool_keys[2] = ev.value; break;
        case BTN_TOOL_TRIPLETAP: tool_keys[3] = ev.value; break;
        case BTN_TOOL_QUADTAP: tool_keys[4] = ev.value; break;
        case BTN_TOOL_QUINTTAP: tool_keys[5] = ev.value; break;
      }
    } else if (ev.type == EV_MSC && ev.code == MSC_TIMESTAMP) {
      msc_timestamp = ev.value;  // HardwareStateConverter: microseconds, for this frame only
    } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
      stime_t t = ev.time.tv_sec + ev.time.tv_usec / 1e6;
      run_timers_until(t);
      // HardwareStateConverter::produceHardwareState
      std::vector<FingerState> fs;
      int palms = 0;
      for (auto& s : slots) {
        if (!s.in_use) continue;
        if (s.tool == MT_TOOL_PALM) {
          palms++;
          continue;
        }
        FingerState f{};
        f.touch_major = s.major;
        f.touch_minor = s.minor;
        f.width_major = 0;
        f.width_minor = 0;
        f.pressure = s.pressure;
        f.orientation = s.orientation;
        f.position_x = s.x;
        f.position_y = s.y;
        f.tracking_id = s.tracking_id;
        fs.push_back(f);
      }
      int touch = 0;
      for (int k = 5; k >= 1; k--)
        if (tool_keys[k]) {
          touch = k;
          break;
        }
      HardwareState hs{};
      hs.timestamp = t;
      hs.msc_timestamp = msc_timestamp / 1e6;
      hs.buttons_down = (left ? GESTURES_BUTTON_LEFT : 0) | (middle ? GESTURES_BUTTON_MIDDLE : 0) |
                        (right ? GESTURES_BUTTON_RIGHT : 0);
      hs.finger_cnt = fs.size();
      hs.touch_cnt = touch - palms < 0 ? 0 : touch - palms;
      hs.fingers = fs.data();
      if (g_verbose) printf("%.4f STATE %s\n", t, hs.String().c_str());
      gi->PushHardwareState(&hs);
      msc_timestamp = 0;
      frames++;
    }
  }
  run_timers_until(g_now + 1.0);
  fprintf(stderr, "%ld frames\n", frames);
  DeleteGestureInterpreter(gi);
  return 0;
}
