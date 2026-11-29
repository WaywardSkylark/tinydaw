#!/usr/bin/env python3
"""Compares tinydaw --reference DIR with Ardour's render of the same session (tests/judges/ardour-reference.lua):
DIR/tinydaw-dry.wav against DIR/dry.wav (tinydaw's path itself), DIR/tinydaw.wav against DIR/ardour.wav."""
import sys
import numpy as np
src = open(__file__.replace("reference.py", "null.py")).read().split("d = sys.argv[1]")[0]
ns = {}
exec(src, ns)
read, null = ns["read_wav"], ns["null"]
d = sys.argv[1]
EDGE = 64   # tinydaw fades a clip's last 64 frames (CLIP_EDGE: cuts don't click); the source ends there, abruptly
dry = read(f"{d}/dry.wav")
n0 = len(dry) - EDGE
print(f"  (comparing the first {n0} frames: the last {EDGE} are tinydaw's fade at the clip's end)")
ok = null("tinydaw's path: dry in, dry out", dry[:n0], read(f"{d}/tinydaw-dry.wav")[:n0])
a, t = read(f"{d}/ardour.wav").astype(float)[:n0], read(f"{d}/tinydaw.wav").astype(float)[:n0]
n = min(len(a), len(t), 150000)
lag = max(range(-600, 601), key=lambda L: np.dot(a[max(0, L):n + min(0, L), 0], t[max(0, -L):n - max(0, L), 0]))
print(f"  time offset between them: {lag} frames")
ok &= null("plugins and automation: tinydaw vs Ardour", a, t)
sys.exit(0 if ok else 1)
