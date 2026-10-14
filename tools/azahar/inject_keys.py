#!/usr/bin/env python3
"""Send scheduled key presses to Azahar on an Xvfb display via XTEST.

Usage: inject_keys.py <t0_epoch_seconds> <schedule>
  schedule: comma list of  seconds:key[:hold_seconds]   e.g. "5:a,6:start:0.5"
  seconds are measured from t0 (the moment Azahar was launched).

Key names are 3DS buttons; run.sh maps each button to a plain letter in
Azahar's private input profile (see KEYMAP below - keep the two in sync).
There is no window manager on the Xvfb display, so before every press the
pointer is parked over the Azahar window and input focus is set to it.
"""
import os
import sys
import time

from Xlib import X, XK, display
from Xlib.ext import xtest

# 3DS button -> X keysym name. Must match run.sh's qt-config.ini profile.
KEYMAP = {
    "a": "a", "b": "b", "x": "x", "y": "y",
    "l": "q", "r": "w", "zl": "1", "zr": "2",
    "start": "s", "select": "e", "home": "h",
    "up": "i", "down": "k", "left": "j", "right": "l",
    "cup": "t", "cdown": "g", "cleft": "f", "cright": "v",
}


def find_azahar(d):
    """Largest mapped top-level window whose name mentions Azahar."""
    root = d.screen().root
    best = None
    for w in root.query_tree().children:
        try:
            attrs = w.get_attributes()
            if attrs.map_state != X.IsViewable:
                continue
            name = w.get_wm_name() or ""
            geo = w.get_geometry()
        except Exception:
            continue
        if "azahar" not in str(name).lower():
            continue
        area = geo.width * geo.height
        if best is None or area > best[0]:
            best = (area, w, geo)
    return best


def focus(d):
    found = find_azahar(d)
    root = d.screen().root
    if found:
        _, w, geo = found
        # centre of the top screen area of the window
        root.warp_pointer(geo.x + geo.width // 2, geo.y + geo.height // 3)
        try:
            w.set_input_focus(X.RevertToPointerRoot, X.CurrentTime)
        except Exception:
            pass
    else:
        s = d.screen()
        root.warp_pointer(s.width_in_pixels // 2, s.height_in_pixels // 3)
    d.sync()


def press(d, keyname, hold):
    sym = XK.string_to_keysym(KEYMAP[keyname])
    code = d.keysym_to_keycode(sym)
    if not code:
        print(f"[inject] no keycode for {keyname}", flush=True)
        return
    focus(d)
    xtest.fake_input(d, X.KeyPress, code)
    d.sync()
    time.sleep(hold)
    xtest.fake_input(d, X.KeyRelease, code)
    d.sync()


# Bottom-screen origin in root coordinates; must match CROP_BOT in run.sh.
BOTTOM_X, BOTTOM_Y = 250, 487


def tap(d, x, y, hold):
    """Touch the 3DS bottom screen at (x, y): Azahar maps a left click there."""
    root = d.screen().root
    focus(d)
    root.warp_pointer(BOTTOM_X + x, BOTTOM_Y + y)
    d.sync()
    xtest.fake_input(d, X.ButtonPress, 1)
    d.sync()
    time.sleep(hold)
    xtest.fake_input(d, X.ButtonRelease, 1)
    d.sync()


def main():
    t0 = float(sys.argv[1])
    events = []
    for item in sys.argv[2].split(","):
        item = item.strip()
        if not item:
            continue
        parts = item.split(":")
        t = float(parts[0])
        names = parts[1].lower()
        hold = float(parts[2]) if len(parts) > 2 else 0.2
        for name in names.split("+"):          # "start+select" = chord
            if name.startswith("tap@"):            # "tap@160/226" = touch
                continue
            if name not in KEYMAP:
                sys.exit(f"[inject] unknown key '{name}' (known: {', '.join(KEYMAP)})")
        events.append((t, names.split("+"), hold))
    events.sort(key=lambda e: e[0])

    d = display.Display(os.environ["DISPLAY"])
    for t, names, hold in events:
        delay = t0 + t - time.time()
        if delay > 0:
            time.sleep(delay)
        if names[0].startswith("tap@"):
            x, y = (int(v) for v in names[0][4:].split("/"))
            tap(d, x, y, hold)
        elif len(names) == 1:
            press(d, names[0], hold)
        else:
            focus(d)
            codes = [d.keysym_to_keycode(XK.string_to_keysym(KEYMAP[n])) for n in names]
            for c in codes:
                xtest.fake_input(d, X.KeyPress, c)
            d.sync()
            time.sleep(hold)
            for c in reversed(codes):
                xtest.fake_input(d, X.KeyRelease, c)
            d.sync()
        print(f"[inject] t={time.time() - t0:5.1f}s {'+'.join(names)} (hold {hold}s)", flush=True)


if __name__ == "__main__":
    main()
