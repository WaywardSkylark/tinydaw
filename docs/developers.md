# Working on tinydaw

Major changes since 0.8.0, and the reasoning behind them, are logged in [notes.md](../notes.md).

## Layout of the code

**The interface** is drawn fresh every frame with SDL's 2D renderer. Its modules share one internal
header, `src/ui.h` (types, globals, every function's prototype), and each defines its own part:

- `src/main.c`: fonts and `main()`, the command line
- `src/ui_core.c`: colours, text, input, layout, project edits, the metronome and the widgets
- `src/history.c`: undo and redo (snapshots compared after each frame)
- `src/files.c`: opening and saving, the file dialogs, recent projects and the project browser
- `src/live.c`: pads and live input, the library, the Generator, the Singer and tones
- `src/visual.c`: the visualizer and the full-screen show
- `src/panels.c`: the rail and its pages, the mixer pane, automation lanes and note clips
- `src/workspace.c` and `src/workspace.h`: the dockable workspace: the model, the solver behind
  `layout()`, the dock tab bars and splitters, save/restore with its `ver`, lock and reset. The
  `Workspace` model and its API are fixed by [dock-contract.md](dock-contract.md); other branches
  (the Inspector, the workspace presets) build against that header and must not change it
- `src/roll.c`: the piano roll
- `src/arrange.c`: the chord track, Create > Parts, and the timeline
- `src/session.c`: the session view
- `src/edit_input.c`: dragging and the keyboard
- `src/audio_io.c`: audio devices, the microphone and the demo
- `src/theory_ui.c`, `src/drums_ui.c`, `src/editor.c`, `src/console.c`: the Theory pane and genre beats,
  the Drums panel, the clip editor window, and the faders, strips, mixer pages' target bar and
  mixing console
- `src/canvas.c`: the drawing canvas (Create > Draw your music..., F6): a freehand stroke becomes a
  new note clip, or one cycle of a new sound
- `src/selftest.c`: the self-test (see Tests)

**The engine** (no interface; it doesn't include `ui.h`):

- `src/audio.c`: sounds, synthesis, import, sample-rate changes, export
- `src/fx.c`: the mixer and effects: a state-variable filter, RBJ biquad EQ, tanh drive, a tempo-synced
  delay and a Freeverb-style reverb; the effect rack (`RACK_KINDS`, `rack_run`: ten kinds, each with
  its own state per track or bus slot, made again when the kind changes) and the buses
- `src/analysis.c`: the FFT behind the analyzer and the show
- `src/fx.c` also plays note clips, evaluates automation, runs the master compressor and
  look-ahead limiter, and holds the tempo map (frames, beats and bars, either way)
- `src/scenes.c`: the show's geometry and shader scenes. Lines are drawn by stamping soft points
  along them and blurring once for the glow; per-pixel scenes run on every core
- `src/project.c`: the `.tdaw` format. Sounds are stored as recipes: a sound's kind is `synth`,
  `vocal`, `gen`, `chord`, `beat`, `hit`, `drawn`, `variant`, `layer`, `file` or `raw`. A `drawn`
  sound keeps the Generator settings and its cycle (`drawn N` and N points, up to
  `DRAWN_POINTS`), so it is rendered again at any rate rather than stored as audio
- `src/plugin.c`, `src/plugin.h`, `src/plugin_impl.h`: hosting plugins, the part both formats share. It
  finds them (`plug_scan`: CLAP_PATH, VST3_PATH, `~/.clap`, `~/.vst3`, `/usr/lib/clap`, `/usr/lib/vst3`; on
  Windows `Common Files\CLAP|VST3` and `%LOCALAPPDATA%\Programs\Common\CLAP|VST3`). It also keeps the
  parameter cache and the queued notes and parameter changes, cuts audio into pieces, runs the timers and
  file descriptors plugin windows need, and opens and closes windows. Each format is a `PlugOps` table:
  - `src/plug_clap.c`: CLAP (headers in `third_party/clap`, MIT).
  - `src/plug_vst3.c`: VST3, through Steinberg's C API (`third_party/vst3`, BSD-style licence). The
    host-side objects it needs are written in C: the host application, the component handler,
    parameter-change queues, event lists, streams, the window frame, the Linux run loop, and messages
    with attribute lists.
- `tests/test-plugin.c` (a CLAP gain, and a sine synth 64 frames late) and `tests/test-vst3.c` (a VST3
  gain) are what the self-test hosts. They're built as `build/tinydaw-test.clap` and
  `build/tinydaw-test.vst3`, and not shipped.
- `src/midi.c`: MIDI input (ALSA on Linux, winmm on Windows)
- `src/theory.c`: scales, chords, progressions and the beat styles
- `src/harmony.c`: the chord track and the song's key: which chord and key are where, voicing chords
  so each voice moves as little as it can, and naming them (theory.c's `chord_guess` names the chord
  a set of notes makes)
- `src/parts.c`: parts written from the chord track (chord parts, basslines, melodies) and drum fills;
  deterministic for a seed, so Try another is the next seed
- `src/bend.c`: pitch curves on clips: the warp (how far into a sound a bent clip is) that notes, drum hits
  and tape-style audio play through, and the WSOLA pitch shifter for audio that keeps its timing
- `src/voice.c`: the Singer: runs eSpeak NG for each syllable, then either re-pitches it with
  PSOLA (Clear) or sings it through a 28-band vocoder, stretching the vowel to the note's length
- `src/synth.c`: the Generator's synth (unison oscillators, FM, a resonant filter with its own
  envelope and LFO, drive and crushing) and its genre presets
- `src/midifile.c`: reading and writing Standard MIDI Files
- `src/loudness.c`: ITU-R BS.1770 loudness (K-weighting, gating)
- `src/compat.h`: the few things that differ on Windows

## How some of it works
- The audio callback runs on SDL's audio thread, and every edit takes the audio device lock.
- Undo compares the project with a snapshot after every frame, so no edit can forget to record itself.
- Sounds are mixed in 32-bit float at the project rate. Changing the rate rebuilds synthesized sounds
  and reloads imported ones at the new rate, rather than resampling them.
- Routing: each track runs its strip, then its rack, then goes to the master or into a bus (`out`),
  with sends to the delay bus (0), the reverb bus (1) and any others (`send[b]`). Group buses (2 and
  up) run first, then the delay and reverb, which run their effect and then their rack, fader and pan.
  A bus at 0 dB, centred, unmuted and with an empty rack adds exactly as before buses existed, so old
  songs render bit for bit the same. Rack knobs are track parameters `TP_RACK + slot * 6 + knob`, so
  macros can turn them (`track_param_info` gives their names and ranges).
- The Mixer pane is five pages, one job each (`MIXPAGE_*` in `ui.h`): Levels, Track, Clips, Effects,
  and Buses. `mixer_content` keeps the tab row and the one-line description; the page bodies are
  `levels_tab`, `track_page`, `clips_page`, `effects_page` and `buses_tab`, so the console can draw
  the same Track and Effects pages at its own width.
- **Smart track (`mix_target`, console.c):** a selection of notes or clips decides which track the
  Track page and its rack edit. Notes in the roll win, then selected clips (the clip clicked last is
  the primary when they span tracks); with nothing selected it is `sel_track`. A multi-track
  selection is a target set: `mixer_track_mirror` copies the primary's strip and rack edit onto the
  others (an identical rack is copied whole; otherwise matching slots get the knobs and an added
  effect is appended). Instruments and macro links stay per track. `mixer_target_bar` draws what the
  next change will hit on the Track page and the console's Racks page, with the Aim switch. The
  `MIXCTL_*` bitmask records the control groups each page drew, which is how the self-test proves
  the regrouping lost nothing. The console's own pages are `CONSOLE_*`; they are independent of the
  pane's page (seeded from it when the window first opens) and the master strip is pinned on all of
  them.
- A tab row in a page is `subtabs` (`ui_core.c`); `subtabs_pop` (`panels.c`) adds the pop-out: a
  double-click opens that page's window on the tab, a single click still switches it inline. One
  window per page serves all its tabs (there is no `POP_*` per tab), and `pane_pop_draw` lays `L` out
  for the pop pass and restores it. The Drums page's pattern chips are its tab row; the console's
  pages are already a window, so they need no second one.
- **The docks (`workspace.c`):** the rail is an icon strip (Create, Mixer, Drums, Plugins, Pads,
  Theory, Visual, Settings, in Ctrl+1..Ctrl+8 order); each icon opens its page's dock, picks that
  tab, or folds the dock away. `Workspace` holds the pages of the left dock, of the right column
  (two stacked docks: `right[0..nrtop)` over the rest) and of the bottom dock, each as a `PaneSlot`
  (page id + share), plus `railw` and the splitter shares. `layout()` calls `ws_solve()` to turn it
  into `ws_cell`/`ws_body`, `L.left/tl_x/tl_w/right/bottom` and the dock splitter rects. A dock body
  draws its pane with `L.pane_x/w/top/status` set to the body (the same trick `pane_pop_draw` uses
  with the whole window), so every pane still reads only `L` and no pane body was rewritten.
  `ws_move(pane, dock, index)` is a tab moving between docks (never duplicated); dragging one out of
  every dock opens its existing pop-out window (`ws_float`), and closing that window docks it again.
  `ws_default()` is the Compose preset; the settings file stores the whole model with `ver`, and an
  unknown version restores the default. Lock layout (Ctrl+Shift+L, the menu, Settings > Look) stops
  tab and splitter drags; Reset layout puts the default back. The Inspector is a dock page
  (`RI_INSPECTOR`) drawn by `inspector.c`, with `workspace.c`'s weak fallback until that file is
  linked.
- Pages use headings drawn with
  `section_begin`/`section_end` (`live.c`): the heading folds its body away, and the fold is kept in
  `secs[]` for the run. `plugins_pane`/`plugins_content` (`live.c`) lists `plug_scan`'s cache and
  `Project.plugs`, and reuses `plug_scan_again` (the per-file cache means unchanged files aren't
  loaded again). Menus belong to the window they were opened in: `pass_pop` is the pop-out being
  drawn, `dd_pop`/`cm_pop` say which window owns an open drop-down or right-click menu, and only
  that window runs its input and draw (`console.c`, `editor.c`'s `pop_pass`).
- A note's fades are `Note.fade_in`/`fade_out`, in frames from its start and end (0 = none), saved on
  the `note` line after velocity; a file without them opens as no fades. `add_pattern` (fx.c) applies
  them beside the clip fades, `CLIP_EDGE` and `NOTE_ATTACK`. A track with an instrument plugin takes
  the `pattern_events` path instead, which sends only note-on/off and velocity, so the plugin's own
  envelope governs; MIDI export has no fades.

## Tests

The self-test lives in `src/selftest.c`, on its own. New tests go there, in a block of their own with a
comment saying what it covers.

`make` builds the files side by side (one object each, in `build/`), so an edit rebuilds only its own
file: a few seconds for most, about 30 for `selftest.c`.

```sh
./tinydaw --selftest                      # the self-test: drives the real interface with simulated input
./tinydaw --demo --screenshot ui.bmp      # draw the window off-screen
TINYDAW_DEBUG_INPUT=1 ./tinydaw           # print every key, controller and MIDI input
TINYDAW_CHECK_TEXT=1 ./tinydaw            # report any text that overlaps other text or outgrows its button
TINYDAW_SCALE=1.5 ./tinydaw               # the automatic interface size, overridden
TINYDAW_SHOT_MIXER=0 TINYDAW_SHOT_MIXSUB=4 TINYDAW_SHOT_RACK=1 ./tinydaw --demo --screenshot b.bmp
                                          # a Mixer page (0 Levels, 1 Track, 2 Clips, 3 Effects, 4 Buses),
                                          # with a bus and a rack to show
```

The self-test covers editing, undo, saving and reopening sound for sound, pads, MIDI and controller
input, every effect measured on rendered audio, the Generator and Singer (pitch included), tempo
changes, the clip editor window, the drawing canvas, Theory drags, the roll's ruler and fades, the
timeline's playhead, slicing, following and scrollbar, the themes and the example songs, and the
Mixer's five pages, smart-track target and console pages. It also covers the rail order, the Plugins
page and its Scan, Draw your music under Create (and F6), sections
that fold, the Drums panel's pattern audition, a drop-down opened and picked in a pop-out window,
every tab strip's double-click window and single-click inline switch, and that the menu still reaches
every action that moved.

**Windows builds** are cross-compiled on Linux with llvm-mingw against MSYS2's libraries:
`make dist-windows`, see [win/README.md](../win/README.md). The version lives in `VERSION`, and the
program, saved projects, the Windows file properties and the zip name all use it.

**Built with** SDL2 and SDL2_ttf (zlib licence), libsndfile and alsa-lib (LGPL-2.1), libsamplerate
(BSD-2) and the DejaVu fonts. The Windows zip includes their licences, and eSpeak NG (GPL-3) as a
separate program in its own folder.
