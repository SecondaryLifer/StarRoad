#!/usr/bin/env python3
"""Politely close Azahar's main window (WM_DELETE_WINDOW) on $DISPLAY.

Azahar buffers its log file and only flushes it on Error-level lines or a
clean shutdown; SIGINT/SIGKILL lose the tail. A WM_DELETE_WINDOW client
message makes Qt run the normal close path (confirmClose=false in the
harness config, so no dialog). Exit status 0 if a window was found.
"""
import os
import sys

from Xlib import X, display, protocol


def main():
    d = display.Display(os.environ["DISPLAY"])
    root = d.screen().root
    wm_protocols = d.intern_atom("WM_PROTOCOLS")
    wm_delete = d.intern_atom("WM_DELETE_WINDOW")
    sent = 0
    for w in root.query_tree().children:
        try:
            if w.get_attributes().map_state != X.IsViewable:
                continue
            if "azahar" not in str(w.get_wm_name() or "").lower():
                continue
        except Exception:
            continue
        ev = protocol.event.ClientMessage(window=w, client_type=wm_protocols,
                                          data=(32, [wm_delete, X.CurrentTime, 0, 0, 0]))
        w.send_event(ev, event_mask=X.NoEventMask)
        sent += 1
    d.sync()
    sys.exit(0 if sent else 1)


if __name__ == "__main__":
    main()
