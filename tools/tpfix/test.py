#!/usr/bin/env python3
"""tpfix frame logic: a finger whose tool type turns to palm while pressing stays a finger; a palm from touch-down stays a palm;
finger-count keys (BTN_TOOL_*) follow the slots in use."""
import struct
import subprocess
import sys

EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
SLOT, TRACK, TOOL, PX, PY = 0x2F, 0x39, 0x37, 0x35, 0x36
BTN_LEFT = 0x110
BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP = 0x145, 0x14D, 0x14E
FINGER, PALM = 0, 2
FMT = 'llHHi'
SZ = struct.calcsize(FMT)
t = [0.0]


def ev(typ, code, val):
    t[0] += 0.001
    s = int(t[0])
    return struct.pack(FMT, s, int((t[0] - s) * 1e6), typ, code, val)


def syn():
    return ev(EV_SYN, 0, 0)


o = b''
# contact 1 (slot 0): finger, presses, firmware marks it palm while pressed, drags, releases, lifts
o += ev(EV_ABS, SLOT, 0) + ev(EV_ABS, TRACK, 10) + ev(EV_ABS, TOOL, FINGER) + ev(EV_ABS, PX, 100) + ev(EV_ABS, PY, 100) + syn()
o += ev(EV_ABS, TOOL, PALM) + ev(EV_ABS, PX, 101) + syn()          # palm one frame before the click (pressure rising)
o += ev(EV_ABS, PX, 102) + ev(EV_KEY, BTN_LEFT, 1) + syn()
for i in range(5):
    o += ev(EV_ABS, PX, 110 + 20 * i) + syn()
o += ev(EV_KEY, BTN_LEFT, 0) + syn()
o += ev(EV_ABS, TOOL, FINGER) + syn()
o += ev(EV_ABS, TRACK, -1) + syn()
# contact 2 (slot 1): a resting palm from touch-down, never clicks: stays a palm
o += ev(EV_ABS, SLOT, 1) + ev(EV_ABS, TRACK, 11) + ev(EV_ABS, TOOL, PALM) + ev(EV_ABS, PX, 3000) + syn()
o += ev(EV_ABS, PX, 3001) + syn()
o += ev(EV_ABS, TRACK, -1) + syn()
# contact 3 (slot 0): finger presses and the palm mark comes with the click
o += ev(EV_ABS, SLOT, 0) + ev(EV_ABS, TRACK, 12) + ev(EV_ABS, TOOL, FINGER) + ev(EV_ABS, PX, 500) + syn()
o += ev(EV_ABS, TOOL, PALM) + ev(EV_KEY, BTN_LEFT, 1) + syn()
o += ev(EV_ABS, PX, 600) + syn()
o += ev(EV_KEY, BTN_LEFT, 0) + ev(EV_ABS, TRACK, -1) + syn()
# contact 4 (slot 0): one finger, but the pad says two while it presses (BTN_TOOL_DOUBLETAP)
o += ev(EV_ABS, SLOT, 0) + ev(EV_ABS, TRACK, 13) + ev(EV_ABS, TOOL, FINGER) + ev(EV_ABS, PX, 700) + ev(EV_KEY, BTN_TOOL_FINGER, 1) + syn()
o += ev(EV_KEY, BTN_TOOL_FINGER, 0) + ev(EV_KEY, BTN_TOOL_DOUBLETAP, 1) + ev(EV_KEY, BTN_LEFT, 1) + syn()
o += ev(EV_ABS, PX, 800) + syn()
o += ev(EV_KEY, BTN_LEFT, 0) + ev(EV_KEY, BTN_TOOL_DOUBLETAP, 0) + ev(EV_ABS, TRACK, -1) + syn()

p = subprocess.run([sys.argv[1], '--filter'], input=o, capture_output=True)
out = p.stdout
events = [struct.unpack(FMT, out[i:i + SZ]) for i in range(0, len(out), SZ)]
slot, track, tools = 0, {}, []
for _, _, typ, code, val in events:
    if typ == EV_ABS and code == SLOT:
        slot = val
    elif typ == EV_ABS and code == TRACK and val >= 0:
        track[slot] = val
    elif typ == EV_ABS and code == TOOL:
        tools.append((track.get(slot), val))
palms = [tid for tid, v in tools if v == PALM]
fail = 0
# finger-count keys as Android would accumulate them, checked at every frame end against the slots in use
keys = {}
active = {}
slot = 0
bad_frames = 0
for _, _, typ, code, val in events:
    if typ == EV_KEY and code in (BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP):
        keys[code] = val
    elif typ == EV_ABS and code == SLOT:
        slot = val
    elif typ == EV_ABS and code == TRACK:
        active[slot] = val >= 0
    elif typ == EV_SYN:
        n = sum(1 for a in active.values() if a)
        want = {0: None, 1: BTN_TOOL_FINGER, 2: BTN_TOOL_DOUBLETAP, 3: BTN_TOOL_TRIPLETAP}[n]
        on = [k for k, v in keys.items() if v]
        if (want is None and on) or (want is not None and on != [want]):
            bad_frames += 1
if bad_frames:
    print("FAIL finger-count keys disagree with the slots in %d frames" % bad_frames); fail = 1
if 10 in palms:
    print("FAIL contact 10 (finger, marked palm while pressing) reached Android as a palm"); fail = 1
if 12 in palms:
    print("FAIL contact 12 (palm mark with the click) reached Android as a palm"); fail = 1
if 11 not in palms:
    print("FAIL contact 11 (palm from touch-down, no click) was turned into a finger"); fail = 1
print(p.stderr.decode().strip())
print("TPFIX_TEST_PASS" if not fail else "TPFIX_TEST_FAIL")
sys.exit(fail)
