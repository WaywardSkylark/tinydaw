#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""How different the songs of one style are: tdaw-random's variety measure.

usage: variety.py FOLDER STYLE [STYLE...]
FOLDER holds STYLE-SEED.tdaw files.  For each style it prints, over its seeds,
the number of distinct sound sets, arrangements, Drop progressions, bass
rhythms, arp rhythms and drum patterns, and in how many songs the lead's
opening two bars come back in a later section (the motif).  The test script
reads the last line, one style per field: style:sounds:arr:prog:bass:arp:drums:motif:leads
"""
import glob
import os
import sys


def parse(path):
    song = {"samples": [], "tracks": [], "sections": [], "harmony": [], "clips": [],
            "notes": {}, "bpm": 120.0, "key": 0}
    cur = None
    with open(path, encoding="utf-8") as f:
        for line in f:
            w = line.split()
            if not w:
                continue
            if w[0] == "bpm":
                song["bpm"] = float(w[1])
            elif w[0] == "key":
                song["key"] = int(w[1])
            elif w[0] == "sample":
                cur = {"kind": w[1], "name": " ".join(w[3:]), "gen": None, "lanes": []}
                song["samples"].append(cur)
            elif w[0] == "gen" and cur is not None:
                cur["gen"] = w[1:]
            elif w[0] == "beat" and cur is not None:
                cur["beat"] = w[1:]
            elif w[0] == "lane" and cur is not None:
                cur["lanes"].append(w[2])
            elif w[0] == "end":
                cur = None
            elif w[0] in ("track", "trackfx"):
                song["tracks"].append(tuple(w))
            elif w[0] == "section":
                song["sections"].append((int(w[1]), int(w[2]), " ".join(w[3:])))
            elif w[0] == "harmony":
                song["harmony"].append((float(w[1]), int(w[3])))
            elif w[0] == "clip":
                # sample track start off length gain fade-in fade-out [pattern root]
                song["clips"].append((int(w[1]), int(w[2]), int(w[3]), int(w[9]) if len(w) > 9 else 0))
            elif w[0] == "note":
                song["notes"].setdefault(int(w[1]), []).append(
                    (int(w[2]), int(w[3]), int(w[4])))
    return song


def sounds(s):
    """The synth sounds without their pitch, the first chord sound and the track settings."""
    key = []
    for smp in s["samples"]:
        if smp["kind"] == "gen":
            g = smp["gen"]
            key.append((smp["name"].split()[0], g[0], g[2], g[3], g[4], g[5]))
    chords = [smp for smp in s["samples"] if smp["kind"] == "chord"]
    if chords:
        g = chords[0]["gen"]
        key.append(("chord", g[0], g[3], g[4], g[5]))
    return tuple(key) + tuple(s["tracks"])


def first_section(s, *names):
    for want in names:
        for sec in s["sections"]:
            if sec[2].startswith(want):
                return sec
    return None


def progression(s):
    sec = first_section(s, "Drop", "Final", "Groove")
    if not sec:
        return None
    lo, hi = sec[0] * 4.0, (sec[0] + sec[1]) * 4.0
    roots = [(r - s["key"]) % 12 for at, r in s["harmony"] if lo <= at < hi]
    if not roots:
        return None
    # one turn of the cycle; the same chords started elsewhere are the same progression
    p = next(p for p in range(1, len(roots) + 1)
             if all(roots[i] == roots[i % p] for i in range(len(roots))))
    turn = roots[:p]
    return min(tuple(turn[i:] + turn[:i]) for i in range(p))


def frames_per_beat(s):
    return 48000 * 60.0 / s["bpm"]


def track_index(s, name):
    names = [t[-1] for t in s["tracks"] if t[0] == "track"]
    return names.index(name) if name in names else -1


def section_notes(s, track):
    """(section start bar, [(beat, length beats, note)]) for each note clip on the track."""
    fpb = frames_per_beat(s)
    out = []
    for clip in s["clips"]:
        if clip[1] != track or not clip[3]:
            continue
        notes = [(round(st / fpb, 2), round(ln / fpb, 2), n)
                 for n, st, ln in s["notes"].get(clip[3], [])]
        out.append((round(clip[2] / fpb / 4), sorted(notes)))
    return sorted(out)


def rhythm(s, name):
    """The 16th steps a track plays on over its first Drop-like section, folded into
    one bar.  A floor: two patterns on the same steps (octave jumps or not) count once."""
    t = track_index(s, name)
    sec = first_section(s, "Drop", "Final", "Groove")
    if t < 0 or not sec:
        return None
    for bar, notes in section_notes(s, t):
        if bar == sec[0]:
            return tuple(sorted({round((b % 4) * 4) for b, ln, n in notes}))
    return None


def drums(s):
    beats = [smp for smp in s["samples"] if smp["kind"] == "beat" and "fill" not in smp["name"]]
    return tuple(tuple(b["lanes"]) + tuple(b["beat"][4:9]) for b in beats)


def motif(s):
    """None without a lead in two sections; else whether the first two bars come back."""
    t = track_index(s, "Lead")
    parts = section_notes(s, t) if t >= 0 else []
    if len(parts) < 2:
        return None
    def opening(notes):
        first = [(b, ln, n) for b, ln, n in notes if b < 8.0]
        return tuple((b, ln, n - first[0][2]) for b, ln, n in first) if first else ()
    a = opening(parts[0][1])
    return bool(a) and any(opening(p[1]) == a for p in parts[1:])


def main():
    folder, styles = sys.argv[1], sys.argv[2:]
    fields = []
    for style in styles:
        songs = [parse(p) for p in sorted(glob.glob(os.path.join(folder, style + "-*.tdaw")))]
        if not songs:
            sys.exit(f"variety: no {style} songs in {folder}")
        kinds = [len({f(s) for s in songs}) for f in (
            sounds, lambda s: tuple(s["sections"]) and tuple((n, b) for _, b, n in s["sections"]),
            progression, lambda s: rhythm(s, "Bass"), lambda s: rhythm(s, "Arp"), drums)]
        m = [motif(s) for s in songs]
        leads = sum(x is not None for x in m)
        kept = sum(bool(x) for x in m)
        print(f"  {style:10s} of {len(songs)}: sounds {kinds[0]:2d}  arrangements {kinds[1]}  "
              f"progressions {kinds[2]:2d}  bass {kinds[3]:2d}  arp {kinds[4]:2d}  "
              f"drums {kinds[5]:2d}  motif back {kept}/{leads}")
        fields.append(":".join([style] + [str(k) for k in kinds] + [str(kept), str(leads)]))
    print(" ".join(fields))


if __name__ == "__main__":
    main()
