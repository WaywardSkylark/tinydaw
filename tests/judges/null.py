#!/usr/bin/env python3
"""Subtracts the renders `tinydaw --null-tests DIR` wrote and prints how deep each null is: the peak of the
difference in dB relative to full scale (and to the render's own peak). -140 dB or lower passes."""
import struct, sys, glob, os
import numpy as np

def read_wav(path):
    with open(path, "rb") as f:
        data = f.read()
    assert data[:4] == b"RIFF" and data[8:12] == b"WAVE", path
    pos, fmt, ch = 12, None, 2
    while pos < len(data):
        cid, size = data[pos:pos + 4], struct.unpack("<I", data[pos + 4:pos + 8])[0]
        body = data[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            fmt, ch = struct.unpack("<HH", body[:4])
            bits = struct.unpack("<H", body[14:16])[0]
        elif cid == b"data":
            assert bits == 32 and fmt in (3, 0xFFFE), f"{path}: wants 32-bit float"
            return np.frombuffer(body, "<f4").reshape(-1, ch)
        pos += 8 + size + (size & 1)
    raise ValueError(path)

def db(x):
    return 20 * np.log10(x) if x > 0 else -np.inf

def null(name, a, b):
    n = min(len(a), len(b))
    d = a[:n].astype(np.float64) - b[:n].astype(np.float64)
    peak, sig = np.abs(d).max() if n else 0.0, np.abs(a[:n]).max() if n else 0.0
    rest = np.abs(a[n:]).max() if len(a) > n else np.abs(b[n:]).max() if len(b) > n else 0.0
    ok = db(peak) <= -140 and db(rest) <= -140
    print(f"  {name:34s} {n:8d} frames   difference peak {db(peak):8.1f} dBFS ({db(peak) - db(sig):8.1f} dB below the signal)"
          f"   past the shorter: {db(rest):7.1f} dBFS   {'PASS' if ok else 'FAIL'}")
    return ok

d = sys.argv[1]
all_ok = True
for a_path in sorted(glob.glob(os.path.join(d, "*-a.wav"))):
    scene = os.path.basename(a_path)[:-6]
    a = read_wav(a_path)
    print(f"{scene}: {len(a)} frames exported, peak {db(np.abs(a).max()):.1f} dBFS")
    for what, label in (("again", "exported again, nothing changed"), ("b", "state saved and loaded"), ("pdc", "a 64+ frame late plugin added")):
        p = os.path.join(d, f"{scene}-{what}.wav")
        if os.path.exists(p):
            all_ok &= null(label, a, read_wav(p))
    rt = os.path.join(d, f"{scene}-rt.f32")
    if os.path.exists(rt):
        all_ok &= null("offline export vs real-time play", a, np.fromfile(rt, "<f4").reshape(-1, 2))
    rtb, b_path = os.path.join(d, f"{scene}-b-rt.f32"), os.path.join(d, f"{scene}-b.wav")
    if os.path.exists(rtb) and os.path.exists(b_path):   # both made from the saved state
        all_ok &= null("same, both from the saved state", read_wav(b_path), np.fromfile(rtb, "<f4").reshape(-1, 2))
stems = os.path.join(d, "stems")
if os.path.isdir(stems):                         # each track alone: which plugin a difference comes from
    print("tracks alone:")
    for a_path in sorted(glob.glob(os.path.join(stems, "*-a-track*.wav"))):
        a = read_wav(a_path)
        for what in ("again", "b", "pdc"):
            p = a_path.replace("-a-", f"-{what}-")
            if os.path.exists(p):
                null(f"{os.path.basename(a_path)[:-4]} vs {what}", a, read_wav(p))
sys.exit(0 if all_ok else 1)
