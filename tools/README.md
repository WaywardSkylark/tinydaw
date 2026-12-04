# tdaw-random

A standalone random-song generator for **tinydaw**, and a standalone player for
`.tdaw` files.

It is a program of its own.  It does not use tinydaw's code, does not need
tinydaw installed, and does not call it.  It writes ordinary tinydaw projects: every
sound is stored as a recipe (a tone, a chord, a drum loop), so a generated song opens
in tinydaw with its notes, chords, drum loops, sections and mixer all editable, and
it re-renders at whatever sample rate you open it at.

`tdaw-random` is the generator and standalone player.  **`tdaw-deck` is the
standalone desktop app**: the Y2K cyber deck as a native window, with the waveform,
spectrum, channel meters, seek, volume, archive, `.tdaw` opener and native save
dialogs.  It runs the Python engine in-process and talks to the UI over a
QWebChannel bridge inside a PyQt6/QtWebEngine window.  There is **no HTTP server,
no browser tab and no localhost port** in this path.

`tdaw-random gui` remains an optional local-browser/server mode for remote or
headless use.  The desktop app is the normal way to run the deck.

## Standalone desktop app (no server)

```sh
./install-deck.sh
```

This builds an install under `~/.local/share/tdaw-deck/` with its own QtWebEngine
runtime, then adds **TDAW://RANDOM** to the applications menu.  Launch it from the
menu, or with:

```sh
~/.local/share/tdaw-deck/bin/tdaw-deck --windowed
```

The app is a single native window.  It contains its own Python + PyQt6/QtWebEngine
runtime (about 600 MB); the browser is not involved and no server is started.  A
file lock keeps it single-instance.  The first launch can take a little while
while QtWebEngine initializes; a 16-bar render takes roughly ten seconds.

![The standalone TDAW://RANDOM app](gui/app-preview.jpg)


### Performance engine

The renderer's three hottest loops — the two-stage moving-average filters, the
block compressor, and the early-reflection reverb — also have a small native C
implementation in `dsp_kernel.c`.  `install-deck.sh` builds `dsp_kernel.so` with
`cc` and installs it next to `tdaw-random`; the Python/NumPy implementation
remains as a fallback if no C compiler is available.  The audio is the same
engine, not a different sound: a 16-bar render matched the old renderer to a
maximum difference of 1.8e-7, with correlation 0.99999999999999.

On this HP a 16-bar, 42-second synthwave render went from **13.8 s to 5.2 s**
(2.6×), and warm in-app renders now land around **3–5 s**, down from about 10 s.  Rebuild the
native library after editing the C with:

```sh
./build-dsp.sh
```

The app reuses the same `gui/` page and the same generator/player engine as the
browser deck.  Generated `.tdaw` files still go to `~/Music/tinydaw/random` (or
`--songs-dir`), and **OPEN .TDAW**, **SAVE .TDAW** and **EXPORT WAV** use native
Qt file dialogs.  Because QtWebEngine/Skia cannot use a GPU reliably on every
remote/hybrid desktop, the launcher starts it with software rendering and a
private profile; its content is all local.  To rebuild after changing the source,
run `./install-deck.sh` again.

## What you need

- Python 3.8 or newer for the Python CLI and generator.
- For the C generator: a C11 compiler (`cc`) and `make`; no Python or numpy.
- `numpy`, but only to play or to use the deck. Generating songs uses the standard
  library alone.
- For the standalone app: `uv` (the installer creates an isolated runtime) and a
  desktop with X11/Xwayland (the default launcher) or Wayland (set
  `QT_QPA_PLATFORM=wayland`) plus audio.  The Qt/Chromium libraries are bundled
  in the installed runtime; no system QtWebEngine package is needed.  A C
  compiler is optional: the installer uses it to build the native DSP kernels;
  without one the optimized NumPy renderer is used.
- A browser only for the optional browser deck (Chromium, Firefox, Safari, Edge).
- For CLI playback: `paplay` (PulseAudio), `pw-play` (PipeWire), `aplay` (ALSA),
  `ffplay`, `mpv`, `afplay` on macOS, or the Windows sound API.  If none is
  available the program says so and leaves the WAV where it rendered it; `--wav`
  always writes one.  The standalone app plays through QtWebEngine and does not
  need those CLI players.

## The C generator (this branch)

The generator and its command line are in C11: `tools/tdaw-random.c` (command
line and playback), `tools/tdaw-project.c` (songs and the `.tdaw` writer) and
`tools/tdaw-compose.c` (styles, drum feels and composer), with
`tools/tdaw-random.h` between them.  `make -C tools` builds
`tools/tdaw-random-c` with plain `cc`, libc and libm; it needs no Python and no
numpy.  It writes the same `.tdaw` project format and takes the same options as
the Python command line: `-g/--genre`, `-s/--seed`, `-b/--bars`, `-o/--out`,
`--bpm`, `--key`, `--title`, `--play`, `--wav`, plus `genres` and `play FILE`.

It has a small window of its own, `tools/tdaw-random-gui` (`make -C tools gui`;
needs SDL2 and SDL2_ttf, no Python): pick a style and a length, press Generate,
then Play, Stop or Open in tinydaw on a song in the list.  Songs go to
`~/Music/tdaw-random`, or the folder given as its argument.  The window runs
`tdaw-random-c` beside it for the work.  `make -C tools test-gui` checks it
without a screen.

Generation is deterministic: the same seed and options always write the same
bytes.  The C program uses its own small PRNG (PCG32), so **a seed does not give
the song the Python version gives for that seed**; the two programs have
different random streams.  The styles, arrangement, harmony, parts and drum
feels are the same design, not the same random choices.

Playing and exporting do not use the Python renderer or `dsp_kernel.c`.  They
render with tinydaw's own engine, `tinydaw FILE --export OUT.wav` (from
`$TINYDAW`, else a `tinydaw` beside the program, else `PATH`), and then play the
WAV with the first of `paplay`, `pw-play`, `aplay`, `ffplay`, `mpv` that exists.
If tinydaw is not found the program says so in one line and exits non-zero.

The browser server (`gui`) and the PyQt deck are not part of the C build; the
Python files and `gui/` are unchanged.

Check the C version with one command:

```sh
make -C tools test
```

It builds both the normal binary and an address/undefined-behaviour sanitizer
build, then checks every style, byte-for-byte determinism, the argument errors,
tinydaw exports, and the structure against the Python generator.

## Make a song

```sh
./tdaw-random                          # a random style, 32 bars, in this folder
./tdaw-random --play                   # make one and hear it right away
./tdaw-random -g house -s 42 -o house.tdaw
./tdaw-random -g trap -b 16 -s 7
./tdaw-random -g lofi --key "A minor" --bpm 78 --title "Rain on the Bus"
```

Options: `-g/--genre`, `-s/--seed`, `-b/--bars` (8 to 256, multiple of 4),
`-o/--out`, `--bpm`, `--key "A minor"`, `--title`, `--play`, `--wav OUT.wav`.
The seed is printed; the same seed and style always write the same file.

`./tdaw-random genres` lists the styles and scales.

## Optional browser deck (server mode)

```sh
./tdaw-random gui                 # opens the old local-server deck in a browser
./tdaw-random gui --no-browser    # prints the URL and waits (for a remote/headless box)
./tdaw-random gui --port 9000 --songs-dir ~/Music/tinydaw/random
```

The deck is a real player: HTML5 audio with seek, volume, play/pause/stop,
previous/next, a live waveform and spectrum, five track meters and a master meter.
Style chips, seed, bars, tempo, key and title feed the same generator as the CLI.
Choose **SURPRISE** for a random style.  Generated projects are saved to
`~/Music/tinydaw/random` (or `--songs-dir`), and the archive keeps the session's
renders.  **OPEN .TDAW** loads any tinydaw project into the player; **SAVE .TDAW**
and **EXPORT WAV** download what you are hearing.

![The TDAW://RANDOM cyber deck](gui/preview.jpg)

This browser path is one Python file plus the `gui/` folder next to it (HTML, CSS,
JS and three OFL display fonts).  Keep `gui/` with `tdaw-random`.  It binds only to
`127.0.0.1`; close it with Ctrl+C in the terminal.  The standalone app above is
the no-server version.

## Play a `.tdaw` file

```sh
./tdaw-random play song.tdaw                 # render and play it
./tdaw-random play song.tdaw --wav song.wav  # also save the render
./tdaw-random play song.tdaw --wav out.wav --no-play   # render only
```

The player is a small renderer of its own, not tinydaw's engine:

- It plays tone/chord/drum-loop/drum-hit/drawn-wave recipes, pitched and reversed
  copies, velocity layers, WAV imports, note clips on the piano roll, drum patterns,
  the faders, pans, track filters, drive, EQ, delay, reverb, and the master
  compressor/limiter.
- Generator **synth** sounds are approximated (same patch, same oscillator waves and
  envelope, a simpler filter), so they sound close rather than exact.
- **Vocals** (the Singer needs eSpeak), **CLAP/VST3 plugins**, effect **racks**,
  automation and pitch-curve bends are left out; the player says so when a project
  uses them.  tinydaw plays those.

For the exact mix of a project that uses those, open it in tinydaw itself.

## What a generated song contains

- A key and scale, a chord track (so **Theory** and **Create > Parts** work), named
  sections, and a tempo.
- Five tracks: Drums, Bass, Chords, Lead and Arp, with pans, filters, delay and
  reverb sends.
- Drum loops per section, chord stabs or pads, a bass line, a lead line and an
  arpeggio.  Bass, lead and arp are **note clips**, so they open in the piano roll.
- Harmony, melodies and drum patterns follow the style: house, techno, trap, lofi,
  synthwave, chiptune, ambient, dnb, hiphop, disco and rock.

## How it works

The composer picks a style, tempo, key and a chord progression, lays the song out in
sections (intro, groove, drop, break, final, outro), voices the chords with smooth
voice leading, and writes parts from them: a bass line, a melody on chord tones, an
arpeggio, and a drum feel for the section.  The file is written in the line-based
`.tdaw` format tinydaw's `project.c` reads.

## The deck's fonts and libraries

Orbitron, Michroma and Rajdhani are bundled under the SIL Open Font License; the
licences are in `gui/fonts/`.  The rest of the UI is hand-drawn CSS and canvas.

The standalone app's runtime includes **PyQt6** (GPL-3.0 or a Qt commercial
licence) and **QtWebEngine** (LGPL-3.0), installed by `uv`.  `gui/qwebchannel.js`
is the Qt WebChannel client library and carries its own LGPL-3.0/GPL-2.0/GPL-3.0
or commercial licence header.  The tdaw-random source itself remains MIT; if you
redistribute a build that embeds PyQt6, comply with those runtime licences (or use
the Qt commercial licence).

## License

MIT, like tinydaw.

Run its checks with:

```sh
python3 tools/test_tdaw_random.py
```
