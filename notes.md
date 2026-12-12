# tinydaw notes

A running log of major changes since 0.8.0: what changed, why, where it lives in the code, and
what was decided along the way. Newest first. It's here to give context to whoever picks the work up
next. The manual (`docs/manual.md`) says how things work for users; this says why they're built the
way they are.

## 0.14.0 (released 2026-12-12)

### 2026-12-12: Natural singer

The Singer has a **Natural** style: it speaks whole words with eSpeak NG, analyzes them with the
vendored WORLD vocoder, and resynthesizes the vowels at the notes. It is slower to rebuild than the
Clear singer, is still synthetic, and loses its words on high notes (above about MIDI 72). Optional **Piper** can replace eSpeak NG for Natural: set the
program and a voice `.onnx` in the Singer; the two paths live in the settings file. Piper, voices and
downloads are not bundled and tinydaw never fetches them. WORLD is vendored under
`third_party/world` with its modified-BSD licence.
- Eight example songs (pop, house, rock, hip-hop, synthwave, techno, trap, disco) sing with Natural;
  only their sung lines were changed in the files. Chip and breakcore keep the Robot voice.

### 2026-12-11: the Generator sounds, remade

- All 62 Generator presets were rebuilt around what the Synth can do now: second oscillator and FM,
  unison, filter envelopes and sweeps, drive, vowel formants, the two LFOs and the mod envelope.
  Names, kinds, notes and the saved-patch format stay the same; each preset is saved as a recipe, so
  old songs and old library sounds keep the sound they already have.
- Each preset has its own live output trim. The trim is in the patch text, so it survives Save and
  Reopen; old files without one read it as 1.0. The Trim keeps the live track voice in the
  -6..-1 dBFS window; kept samples still normalise to 0.8 x Volume, and the left-over trim is not
  applied twice to them.
- `tools/preset-audition.py` builds a file with every preset old then new. The example songs were
  not regenerated: they keep their saved patches and export bit for bit as before.
- The preset render hash test was refreshed; it catches a later DSP change, and is Linux-only
  because Windows' maths rounds differently.

### 2026-12-10: nav round 3, items 6-8

- **Mixer, Add effect everywhere.** `mixer_add_effect_row` sits under the page tabs in
  `mixer_content`, so `+ Add effect` is on Levels, Track, Clips, Effects and Buses. It uses the same
  `mixer_add_effect` smart target as the Track rack (selected clips/notes, else the selected track),
  and `mixer_add_r` is the rect the narrow/overlap test checks. The rack editor keeps its full list,
  plugins included, for the Track, Bus and console racks.
- **Pads, one heading.** The two bodies are **Play** and **Instrument sound**; a sub-tab called
  `Pads` repeated the dock tab. The selected-pad heading is `PAD n · name` (the note for a note pad,
  `empty` for an empty one), stored in `pads_heading` for the test. The Instrument sound section
  heading no longer repeats its tab name.
- **Synth, one Save sound menu.** `save_sound_menu` holds `One note` (the old Keep as a library
  sound and the compact Keep it, which were the same render) and `A set of notes...` (the old Keep
  as sounds). The Note and Length fields
  stay beside it in both layouts; no keep button remains.
- **Tests.** The mixer guard checks `mixer_add_r` is inside the pane and opens an effect from the
  Clips tab; the pads guard checks the selected pad's number/name heading; the Synth guard checks
  the four menu rows and that `One note` renders into the library. Manual updated.

### 2026-12-11: Hi-fi theme

- **Hi-fi** is the tenth look and the second styled dark one: an 80s hi-fi faceplate in charcoal, amber
  for "on" and the accent, near-black fields like display windows, brushed-metal bars. Our own design.
- The Look page lays the ten themes out in two columns, or five when the pane is 620 px or wider, so
  every row is full at any width.

### 2026-12-10: three themes

- **Y2K** replaces Y2K Cyber (same slot, so a saved choice carries over): the 1997-2004 look is icy
  blue, silver and chrome with gel pill buttons and lime, not near-black neon. **Technozen** is the
  mid-2000s Japanese-tech look: white, warm grey, matcha green, pale wood bars. **Classic** is the
  90s desktop: grey 3D bevels (`ST.bevel`, `bevel()` in `src/ui_core.c`), white fields, a navy bar.
- All three are light themes (`theme_light`). The Look page now has three full rows of three.

## 0.13.1 (released 2026-12-10)

### 2026-12-10: SF2/SFZ notes in a clip no longer buzz

- **The bug:** `sf_track_render` (`src/sf.c`) never emptied its event queue, so every note a clip
  queued on a SoundFont/SFZ track was started again in each later 256-frame block, until the
  transport stopped. The instrument buzzed at the block rate (187.5 Hz at 48 kHz) and never went
  quiet. Notes played live were not affected (they don't use the queue).
- **Fix:** the queue is emptied at the end of each render. A self-test queues one note, renders two
  seconds, and checks the queue is empty and the track is silent; it fails on 0.13.0.

## 0.13.0 (released 2026-12-09)

### 2026-12-10: Protected plugins, crash phase 3 (Linux, CLAP MVP)

- **Phase 4a (threads, async open, VST3).** The child now has an audio pthread that owns
  `process()`/events/feedback and a main thread for control, state, GUI, timers and `plug_idle`.
  `audio_beat` covers the audio thread; `main_beat` plus `main_busy` covers the main thread. A
  stopped audio thread is caught after 2 s even while the main thread answers; a main thread in a
  declared state/GUI call has 30 s, otherwise 2 s. Protected open/restart spawns/opens the child on a
  worker thread (`plug_starting`, "Starting…"); export opens synchronously because it has no UI
  frames. VST3 is selectable as Protected on Linux; protected VST3 export is byte-identical to
  native and VST3 has no child-owned window. State saves and GUI opens send their request and return
  immediately; `prot_idle` collects the ordered replies without blocking, so autosave never sleeps
  on a slow/hung state save and the 30 s long-call limit stays only in the hang check. STATE_SET is
  queued too; a hung state load does not block frames. An explicit song Save waits up to 2 s for
  fresh protected state, while autosave uses the last good copy; the gain fixture's changed value
  was present after Save. In the child
  audio thread, `SDL_SetThreadPriority(TIME_CRITICAL)` (falling back to `setpriority(-15)`) gives the
  same `nice -15`/TS class as SDL's `SDLAudioP15`; `ps -L` showed both at -15. `plug_idle_main`
  shares the timer/fd work between the UI and the child's main thread. Publish is under the mixer's
  audio lock; restart/automation has a 200-restart ASan/UBSan hammer check.
- **User model.** A per-instance **Protected** switch (default off) is saved as
  `plugprotected <ref> 1` beside the plugin. Native stays the fast path. Protected starts one child
  process per plugin instance, the same tinydaw executable in a new `--plugin-host` mode.
- **Bridge.** `src/protected.h` defines the shared block: sixteen audio double buffers, sequence
  numbers, transport, event and feedback rings. The child sleeps on an eventfd, woken once per audio
  block (and a 1 s heartbeat while idle), instead of polling at 500 Hz. `src/protected.c` is the parent `PlugOps` backend;
  it spawns with a CLOEXEC socketpair and an inherited memfd for the block (a path-less
  shared mapping also works inside sandboxes), passes the parent pid, then never waits in the
  audio callback. The child sets `PR_SET_PDEATHSIG(SIGKILL)` and closes inherited fds above 5, so
  killing tinydaw kills its hosts. The parent sends block N and reads `N-L`; `L` is
  `ceil(callback/256)+1` (2 at 256, 3 at 512, 5 at 1024) and that many 256-frame blocks are added
  to `plug_latency`/tail, never to offline mode. A real device-buffer change re-arms and is counted;
  loop/count-in splits do not.
- **Carried.** Open/close, parameter metadata/values both ways, state get/set (64 MiB cap checked
  before the child), note on/off with frame offsets, transport, latency/tail, restart requests and
  all-notes-off. Offline waits for each block synchronously, so protected export is sample-exact
  with native (verified).
- **Crash/hang.** The host disables core dumps at startup (`RLIMIT_CORE=0`). `plug_idle` reaps
  the child and watches separate audio/main heartbeats; a stopped audio thread is killed after two
  seconds, and a stopped main thread after two unless it is in a declared state/GUI call (30 s). The track
  fades the last good block once over 256 frames and then outputs zeros (no repeated stale block);
  the plugin keeps its last state and the project keeps the reference; **Restart plugin** respawns,
  restores state/params and resumes. Messages appear in the plugin panel and the status line;
  saving a crashed plugin saves its last good state. Only an offline/export instance notes a crash
  for the export warning (an atomic flag), so a live crash during an export is not misreported; the
  warning names the plugin and the m:ss from which its track is silent.
- **Window.** A protected CLAP child opens the plugin's own top-level window (X11/XWayland); a
  protected VST3 has no child-owned window yet because the VST3 view needs an embedding parent.
  Pure Wayland and embedding are left for later.
- **Windows.** The switch is hidden and `plug_protected_supported()` is false; the rest compiles and
  the native self-test passes. VST3 protection is phase 4.
- **Tests.** `tests/test-protected.c` has ten CLAP fixtures (normal gain, crash/hang in process,
  crash in state load, crash in GUI create, slow process, 500 ms and 5 s state saves, 3 s open and
  3 s GUI). The self-test covers native vs protected offline equality, realtime PDC latency,
  crash/hang/state/GUI detection, loop wraps, async open/restart frames, a 500 ms save with zero
  missed blocks, a 5 s save and a busy window that stay alive, restart, persistence and the switch. `tests/test-protected.sh` / `make test-protected` adds native-vs-protected
  byte equality, a crash with another track still playing, and a hang; both stay up.
- **Measured.** 512 frames (10.7 ms) of added scheduling lookahead at a 256-frame device buffer;
  768 at 512 and 1280 at 1024. A real CLAP stress run with Dragonfly
  Room Reverb protected had 0 slow/stalled callbacks, slowest parent callback 0.38-0.77 ms (native
  4.12-4.19 ms); the child does the plugin work. Crash reap is 0.12-0.15 s after cores were disabled;
  a hang is killed after the 2 s heartbeat (2.1 s); restart is 9-19 ms; a hung save returns in
  ~2.06 s. A realtime crash test keeps the audio-path call under 0.1 ms and detects the crash in
  ~0.12 s. Four protected instances over 60 s had **0 missed blocks** at dummy device buffers 256,
  512 and 1024, and with the default backend at 512; the same 512 run without periodic state saves
  also had 0. Phase 4a: 500 ms state save kept **0 missed blocks**; a 5 s save and a 3 s GUI stayed
  alive; a 3 s open and restart each ran ~85 main-loop frames; 4 protected VST3 instances at 512
  had 0 missed blocks, 0 re-arms, slowest 1.68 ms, and VST3 protected export was byte-identical to
  native. One idle protected host used 0.000% CPU over 2 s. A plugin whose declared state/GUI call
  exceeds 30 s is still treated as hung (phase 4b can add a separate heartbeat if needed). Phase 4:
  grouped hosts, native Wayland/embedding, Windows, per-instance memory and startup, and a
  real-plugin crash fixture.

### 2026-12-07: one Put on timeline, a console that fits, and the review leftovers

- **Part 1, one beat action.** Create > Beats and Drums share the words **Put on timeline** and the
  same `GENRES` order. `drum_put_on_timeline()` chooses the selected track when the playhead's bar is
  free and otherwise makes a new drum track; it writes one drum clip, one `history_check()` step and a
  status naming the track and bar. Create keeps its drag handle and **Edit in Drums**; Drums keeps
  **New from style** and puts the primary action beside it in the same row. `drum_from_grid()` keeps
  Create's edited grid (not just the style) when it creates the pattern.

- **Part 2, console fit.** `console_draw` computes a strip width from the window and the number of
  tracks+buses: at most 136, at least 128, and writes `console_strip_w`. If that still overflows it
  keeps a visible horizontal scrollbar (`console_scrollbar_r`/thumb) and the wheel over the strip
  area scrolls; Shift+wheel uses the same axis. The scrollbar thumb can be dragged. A change of
  `sel_track` scrolls that channel into view once (`console_last_sel`), so the wheel is not pulled
  back every frame. `console_track_r[]`/
  `console_bus_r[]` expose the strip rects for the test, and the Channels header now says “Scroll
  for the rest” instead of promising every strip.

- **Part 3, review repairs.** The plain 0.12 leftovers were repaired: `Open console window`, a
  `SOUNDS` heading with its drag hint as a tooltip, two-line `Computer keyboard` input row, wrapping
  key descriptions, a shortened GitHub URL, the `Export` menu label, a shorter piano-roll status,
  and a 32 px Pads tile minimum so all 16 pads fit the default 1280x720 dock. `nav2-report.md` lists
  every nav-review finding as fixed in 0.12, fixed now, or left for a user design decision.

### 2026-12-08: Synth modulation (0.13 phase 1)

- Added two configurable LFOs and a Mod envelope to `SynthPatch`, with per-voice phase, retrigger,
  fade, tempo sync and a single target each (pitch, cutoff, pulse width, volume, pan, FM). The old
  fixed Vibrato/Wobble path is untouched; new fields default off and `synth_patch_text` writes them
  only when used. `mod_rate_hz`/`mod_shape`/`mod_env_level` are control-rate in `synth_voice_render`,
  and live/offline still share `SynthVoice`.
- The Synth page adds LFO 1, LFO 2 and MOD ENV sections with target/shape/sync/retrigger controls
  and the existing knob style. Macros and automation do not target the new depth/rate controls: the
  TP scheme covers track parameters, not SynthPatch fields, and extending it is not a small repair.
- Tests: each target changes the render, LFO 2, tempo-synced rate, retrigger, Mod envelope,
  old/new patch text and project save/load; the 62-preset hash and old exports stay unchanged.

### 2026-12-08: MIDI output (0.13 phase 2)

- Each track may name a MIDI output port and channel (`Track.midi_out`, `Track.midi_ch`, saved as
  `trackmidi <channel> <name>`; old files unchanged). Note clips queue note on/off at their absolute
  frame times; the audio callback only pushes fixed events into an SPSC ring. A sender thread does
  the ALSA sequencer or winmm calls. The output ALSA port is named `tinydaw`.
- The piano roll, pads, live keyboard and MIDI input send through the same queue. All notes off
  (CC 123) is queued on stop, jump/loop wrap, a port or channel change, and close. Missing ports are
  reported and keep their setting.
- Settings > Input has **Send MIDI clock** (off by default); clock ticks, start and stop use the
  same port list. MIDI clock is not saved as a project property.
- Tests drive the producer/scheduler directly (no virtual ALSA port exists here), check note times,
  jump/stop all-notes-off, missing ports, track labels, and the saved port name/channel. The Windows
  build could not be checked: the mingw sysroot dependencies are not installed (`make windows` asks
  for `win/fetch-deps.py`).

### 2026-12-09: Audio follows tempo changes (0.13 phase 3)

- A tempo-map edit now remaps the whole song, not only the selected clips: clip starts, lengths,
  offsets and fades, note starts/lengths, automation points, the loop and the playhead go through
  old frame -> quarter notes -> new frame. Audio clips are stretched/remade at their new length;
  one-shots keep their length. A clip spanning a change gets one ratio for the whole clip (the
  documented limit). Chords, markers/sections and session lengths are already in beats/bars.
- `Clips follow tempo changes` is a program setting in Settings > Project, on by default. Off keeps
  the old selected-clip `tempo_apply` behaviour exactly. When on, one whole-song remap replaces it.
- The remap runs once under the lock after the slow stretching/remaking has happened. Undo is one
  step; the pre-remap state also keeps the old sample list so undo restores the saved file
  byte-for-byte.
- Tests: clips before/after a 120->90 change at bar 5, a 4/3 audio loop, one-shot length, a spanning
  clip, notes/automation/loop/playhead, first BPM, removing a change, undo bytes, and the setting
  saved with the program settings.

### 2026-12-09: SoundFont 2 and SFZ instruments (0.13 phase 4)

- New `src/sf2.c`, `src/sfz.c`, `src/sf.c`, `src/sf_instrument.c`: our own bounds-checked readers
  and a 64-voice pool. Loaded/decoded on the main thread and swapped under LOCK; the audio callback
  only reads the immutable instrument and renders voices.
- SF2: RIFF/sfbk, INFO ignored, sdta smpl/sm24, pdta phdr/pbag/pmod/pgen/inst/ibag/imod/igen/shdr;
  preset bank/program, key/vel zones, global zones, sampleID, root override, coarse/fine tune,
  scale, sampleModes, offsets, attenuation, pan, volume envelope, exclusive class and stereo links.
  Filter/mod-env/LFO generators are ignored and the manual says so.
- SFZ: region/group/global/control, sample, key/vel ranges, key centre, tune/transpose, volume,
  pan, loop_mode/points, offset, ampeg, group/off_by, default_path; WAV/FLAC/OGG through
  libsndfile; unknown opcodes counted.
- Track instrument menu adds SoundFont / SFZ..., with an SF2 preset picker; header `SF2: ...` /
  `SFZ: ...`; saved path + bank/program; missing files keep the setting and are silent; note clips,
  piano roll, pads, live keys/MIDI, export and stems share the mixer path.
- Tests build tiny SF2 and SFZ/WAV fixtures, check presets/zones/root/pitch/loops/release/choke/
  stereo/velocity, project save/load, missing file and truncation/corruption fuzzing. 3x selftest.

### 2026-12-09: Recording several inputs (0.13 phase 5)

- The capture device opens with as many channels as SDL offers (up to 16); the ring stores every
  channel and is allocated outside the callback. Each armed track has `rec_first`/`rec_ch` (mono
  input or stereo pair), default Inputs 1+2, saved as `trackrec`; old projects keep the default.
- Every armed track drains its chosen channels into its own take buffer. One Rec starts all of them
  at the same song start with the same latency offset; each becomes a WAV named with its track and
  a clip on its track. The whole set is one undo step. Two tracks may share an input.
- Input choice is in the track menu (**Record from**) and Mixer > Track; the arm dot shows its
  chosen input's level. Settings > Input draws one meter per channel. Monitor plays each armed
  track's input through that track's fader and pan, not all channels summed.
- Tests feed a fake 4-channel interface with four tones, arm tracks on 1, 2 and 3+4, and check the
  three takes, their pitches/channels, the same start and one undo. The existing mono microphone
  test stays.

### 2026-12-09: Fail closed on inputs and disk (0.13 phase 1)

- Project frames, offsets and fades are checked with `frame_add`/`frame_ok` against a 60-hour
  project limit; a hostile clip such as start/length 4e18 fails at its line instead of wrapping
  signed `long`.
- MIDI gets a two-million-note cap, a billion-tick cap, a 64-track cap and truncation detection;
  WAV/FLAC/OGG imports get a two-hour/eight-channel (16-channel reader) cap and SFZ samples two
  hours; rejected with a message.
- Plugin state is capped at 64 MB when saving and loading. A larger state is dropped on load and
  not written on save; the plugin starts fresh instead of exhausting memory.
- Recording and bounce write a `.part` file, check every frame and `sf_close`, and only rename on
  success. A failed take stays in memory and retries; autosave failures show once per streak.
- A running marker is written at start and removed on a clean exit; when present, the next start
  says tinydaw closed unexpectedly and points at recovery.
- Tests: hostile clip, huge MIDI delta, 32-channel import, 64 MB plugin state, short write through
  `/dev/full`, and marker write/check/clear.

### 2026-12-09: The sixteen examples remastered (0.13)

- `examples/make_examples.py` grew a live-Synth track writer (tracksynth/trackpatch), SFZ/SF2
  track writing, project tunings and full note-pad lines. Every song now uses a live Synth or the
  sampled instruments; 12 use live Synth parts, 12 use SFZ/SF2, Ambient is 5-limit just and
  Experimental is 19-TET, and the tempo maps/note pads were extended where they help.
- New `examples/sounds/` (2.3 MB): electric piano, bell and plucked bass as 16-bit 48 kHz mono
  multisamples with three SFZ files, plus `tinydaw.sf2` with two presets (Tiny Electric, Tiny Bell)
  written by the Python script. `win/package.py` copies the folder into the zip.
- The examples were remastered in the generator, not by hand: the live patches add synced filter
  LFOs, slow pan/PW LFOs, vibrato fade and an 808 pitch mod envelope; SFZ/SF2 parts replace
  rendered recipes for keys, basses and bells. Masters/limiters were measured to -15.6..-12.3 LUFS
  with true peaks <= -1.1 dBTP; lengths are within +10% of the originals.
- Chiptune's export was not deterministic because eSpeak used its normal random mode. `-D`
  (deterministic random) is now passed to every eSpeak call; all sixteen examples export byte for
  byte the same twice. The load times here are 0.3–5.2 s, none over 10 s.
- New instruments are generated fresh from additive/plucked synthesis, so the examples still need
  no installed sound library.

### 2026-12-09: Watchdog and reliable autosave (0.13 crash phase 2)

- `project_save` now shares `project_write` with `project_serialize`: the song can be written to
  memory (`open_memstream` on Linux, `tmpfile` on Windows) byte for byte as it is written to a file.
- Autosave runs every five seconds while the song is dirty. The main thread serializes and copies a
  stable snapshot for the watchdog/crash handler; a writer thread does `.part`, `fsync`, `rename`,
  so disk speed never sits in a frame. Plugin state is captured on the main thread; a call over one
  second says so once. A 64-track/5000-clip/20000-note project serializes in about 26 ms here.
- A watchdog sees the main-thread heartbeat, honours pause markers around export, project open/save,
  plugin scans, audio open and rate changes, ignores open file dialogs and the first three seconds,
  and at ten seconds writes the latest snapshot/autosave plus `hung.marker` with the last status.
  It removes the marker when the main thread returns; startup reports it like the crash marker.
- The crash handler (sigaltstack + SIGSEGV/SIGBUS/SIGFPE/SIGILL/SIGABRT on Linux; unhandled
  exception filter on Windows) writes only a pre-copied emergency buffer with open/write/fsync/
  rename and re-raises. The next start moves a newer emergency file into the normal recovery path.
- The slow sample rebuild in `set_rate` no longer runs under the audio lock: the output device is
  paused while the project is rebuilt, then reopened. Other long operations (export, load/save,
  plugin scans, file dialogs) are known work rather than lock-held I/O; no file, plugin or
  stretching call was found inside a LOCK block. `se_apply`'s large in-memory edit transaction is
  still under the lock, but does no I/O or plugin calls.
- Tests: memory serialization equals project_save byte for byte; the writer thread writes a
  submitted buffer; atomic writer leaves no `.part`; fake-clock watchdog stall/pause/grace; a
  crashing child leaves the last serialized song in the emergency file; an emergency file becomes
  the next autosave. Exports remain byte-identical.

### 2026-12-09: Microtonal tunings (0.13 phase 6)

- New `src/tuning.c`: a bounds-checked Scala `.scl`/`.kbm` reader, built-ins (12-TET, just,
  Pythagorean, quarter-comma meantone, 19/24/31-TET), and the single `tuning_hz`/`tuning_ratio`
  conversion. With no tuning the old exact formula is returned bit for bit.
- Wired into the Synth (live and offline), library-sample note playback, pads/keyboard, SF2/SFZ
  (root-to-note step only; zone tuning still applies), Generator tones and Theory's audition.
  Plugins and MIDI out keep plain MIDI notes. The Singer, chord detection and Theory's note names
  remain 12-TET.
- Settings > Project has the tuning menu and Scala/mapping file dialogs; loaded scales are saved
  in the project. Piano-roll rows keep MIDI notes and show scale degrees. A4 remains the 12-TET
  reference; `.kbm` reference note/frequency anchors other mappings.
- Tests parse cents/ratio scales and a mapping with x keys, check 12-TET over all 128 notes, 24-TET
  quarter-tone and just fifth ratios, project save/load, and fuzz truncated text.

## 0.12.0 (released 2026-12-07)

### 2026-12-07: Pads dock, Use wording, track menu, session start, examples

- **D, Pads.** The default bottom dock gets a `.37` share when Pads opens (and Sound design uses the
  same). The page is a compact one-row toolbar (`Rec`, `Quantize`, `Preset`+`Load`, `Fill`, `Clear`)
  above a 4x4 grid whose tile height is measured from the dock; the selected pad's fields sit beside
  the grid when the content is wide (1600) and below it, with the page's normal scroll, at 1280.
  The old MIDI/explanation lines became tooltips; no control was removed. `pads_view_h`/
  `pads_dock_y` are set by `pads_pane`; the grid is `pad_rects[]`.
- **E, Plugins.** The instrument dropdown now says **Use**, matching the row button and the detail
  button; the row action keeps its 48 px slot at 307 px.
- **F, Track menu.** Right-clicking a header opens `track_menu`: a ticked `Instrument` line (which
  opens the instrument submenu, whose current entry is also ticked), `Rename track`, `Duplicate
  track` and `Delete track...`. Rename edits the header name in place; duplicate copies clips and
  note patterns, automation and the session row; delete asks first and removes clips, automation
  and the session row. All are one undo step. `project_duplicate_track`/`project_delete_track` live
  in `roll.c` beside the header code; `track_delete_pending` draws a modal.
  Duplicate and Delete are both on the menu and run under the audio lock after silencing the
  track's live voices, Synth and plugin notes. Delete shifts every track-numbered field (clips,
  notes' clip ownership, automation, drum patterns, session rows/queue/log, pad targets, mixer
  per-track filters/compressors/racks/pdc/Synths, UI selection and the sidechain). A duplicate gets
  independent note and drum patterns; a plugin instrument is not copied, so the copy uses its
  library sound. The house-example test deletes track 2, checks later tracks keep their own data,
  and checks undo saves and exports byte-for-byte.
- **G, Session.** The empty scene header has a primary **Make scenes from sections** button and a
  one-line explanation; `sess_from_sections()` still does the work.
- **H, Examples.** An empty timeline shows **Open an example**, which opens the browser's Examples
  tab; every project card has a visible **Open** button. No hamburger entries were added.
- **Pads duplication.** Fill and Clear are each one function (`pads_fill_empty`, `pads_clear_all`),
  shared by the compact and narrow toolbars.
- **Tests.** The Pads grid fits its dock; the menu labels/tick, duplicate/delete/undo, Rename, the
  house-example track-2 deletion (later clips, drums, automation, Synth patch and pad targets;
  byte-for-byte save and export after undo), the session button and the Examples button/card are
  covered. `./tinydaw --selftest`: 0 failed.

### 2026-12-07: Synth playback, Generator tab, Draw notes

- **A, transport.** The Synth page's old one-note `Play` became **Hear C4** (the note's name) beside
  the **Note** field; **Play track**, **Stop** and **Loop** call the top bar's `toggle_play`/`toggle_loop`,
  so there is one transport state. A compact row holds them in the dock; the pop-out has the same row.
- **A, mini roll.** `synth_panel.c` draws the selected track's real note clips from `P.clips`/`P.notes`
  and `P.playhead` in the empty lower part of the pop-out, with **Open roll** and, when the track has
  none, **No notes on this track** plus **Draw notes**. A two-octave C3-B4 keyboard calls the existing
  `synth_live_note` under the audio lock. The dock has a foldable **Notes** section (`synth_notes_open`)
  and the same mini roll. No second note model or playhead exists.
- **B, name.** Create's `Synth` tab is **Generator**; the rail's **Synth** remains the track instrument.
  The tab array, self-test, manual and tips use the new name.
- **C, Draw notes.** `roll_draw_notes(t)` finds a note clip at the playhead's bar, or calls
  `new_note_clip`, then opens the roll; `history_check()` makes creation one undo step. It is on the
  Synth's compact row and in the Plugins detail box when that instrument is on the selected track.
- **Tests.** Play/Stop/Loop, the dock Notes row, Draw notes (new clip + one undo), the pop-out mini
  roll/Open roll/keyboard, and the plugin detail action. `./tinydaw --selftest`: 0 failed.

### 2026-12-06: The Generator's synth becomes a live instrument

Asked for: a proper traditional synthesizer panel whose knobs change the sound while notes play, so the
Generator's offline synth first had to become a voice a track can play live.

- **One voice, two uses.** `SynthVoice` (`src/daw.h`) holds every bit of a note's state; `synth_voice_init`,
  `synth_voice_update`, `synth_voice_note_off` and `synth_voice_render` (`src/synth.c`) do the work.
  `render_synth()` now makes one voice in mode 0 (a whole sound: its envelope ends at `total`) and the mixer
  makes real-time ones in mode 1 (an ADSR released by note-off). The per-sample code is one function, not two.
- **Bit for bit.** Hashes of `render_synth()` for all 62 presets were taken from the 0.11 source before the
  move; `src/selftest.c` renders every preset and compares hashes and frame counts. The one trap found: 0.11
  measured `peak` from the **double** samples before the float store, not from the stored floats; measuring
  the floats first moved every hash. `SynthVoice.peak` keeps the old point.
- **A track's Synth.** `Track.synth` and `Track.synth_sound` (`SynthSound`: patch + the five macros + note,
  seconds, volume, a4). Written after the `track` line as `tracksynth ...` + `trackpatch ...` (the same split
  the library's `synth` sample uses). 0.11's loader has no `else` for an unknown word: `ok` stays 1 and the
  line is skipped, so old builds open a new song and new builds open an old one (checked with the lines
  stripped). Undo/redo need nothing: `State` already copies whole `Track`s.
- **Playing clips.** The mixer keeps a preallocated `SynthTrack` (16 voices, `SYNTH_EV` note events) per track;
  `add_clip` sends a note clip's notes to `synth_clip_events` and `synth_bank_block` starts/stops them at their
  frame in the block. The voices render into `m->trk[t]` before `process_track`, so the strip, rack, sends,
  bus, sidechain and stems/export are the plugin instrument's path, unchanged. All 16 busy: the oldest voice
  fades over 64 frames into a spare `tail` voice while the new note starts, so stealing is silent.
- **Live notes.** `synth_live_note` (call it under the audio lock, like `voice_start`) is the UI/MIDI entry.
  `live.c` routes MIDI and the new qwerty keys through it, and `roll.c` hears a clip's notes on its track's
  Synth. The qwerty layout is the tracker one (Z row + Q row, 24 notes) but needs **Settings > Input > Synth
  keys** on, because those letters are also commands; the choice is saved in `pads.conf`.
- **Knobs on a sounding note.** Cutoff, resonance, the sub/noise/second-oscillator levels, detune/semi2,
  pulse width, FM, LFO, pitch drop/sweep, pitch wheel and OUT volume follow within a block (cutoff and the
  levels glide, the volume ramps over the block). Wave, wave2, unison count, `noosc`, filter type, ADSR,
  drive, crush, vowel/formant settings and noise bursts wait for the next note: they change the shape, so
  there is no click-free way to swap them under a held note.
- **Cost.** `make bench-synth` (`tests/bench-synth.c`) renders 16 voices of every preset at 48 kHz for four
  seconds with the live update path and divides processor time by audio time. On the development laptop (Linux, the build
  machine) the heaviest is **Shimmer pad**, 46.2-56.1% of one core over runs (about 50%); the callback
  allocates, locks, logs and reads no files. The figure is the voices alone, without track effects or master.

### 2026-12-07: Controllers in the drum and pads panels

- **Names.** `ctrl_style_of` uses SDL's controller type, mapping and name (Xbox; Nintendo by name,
  mapping or `switch`/`joy-con`; everything else, including PlayStation, is unknown as the user
  asked). `ctrl_button_label` prints the letters for the style, swapping A/B and X/Y for Nintendo.
  `ctrl_code_name` turns the raw joystick code into a button, D-pad, stick or trigger name; an
  unknown controller falls back to the old `button 3`, `hat 1 up`, `axis 0-`. `joy_label`,
  `bind_label`, the pad tips, Settings > Input's new **Pad bindings** list and the connected-device
  row all use it. `joy_added` stores the friendly name, style and GUID; the status line says both.
- **Layouts.** `CtrlLayout` is a named `NPADS` array of raw joy codes for one GUID; `LayoutActive`
  remembers the chosen one. They are saved in `pads.conf` as `layout <guid> <name%20encoded>
  <style> <16 codes>` and `layout_active <guid> <name>`, after the old `pad` lines. An old file
  with only `pad` lines sets `binds_legacy_joy`: the first connection turns those exact bindings
  into the model's first layout instead of overwriting them. Otherwise `layout_default_codes`
  gives Xbox/Nintendo the face buttons, shoulders, Back/Start, sticks and D-pad (triggers on LT/RT
  where SDL exposes them as axes), and unknown controllers the old numbered layout. `joy_added`
  applies the active layout; `joy_removed` applies the next controller's; `binds_save` syncs the
  active layout before writing. `controller_layout_section` (shared by Pads and Drums) picks,
  duplicates, renames, resets and deletes; **Learn this pad** starts the existing learn path.
- **Tests.** Style labels and Nintendo swaps; an unknown controller's name/style and numbered
  labels; an old `pads.conf` keeping its bindings on connect; an Xbox controller, a Nintendo
  controller with two different layouts, reconnecting the second and getting its layout back.
  `./tinydaw --selftest`: 943 pass, 0 failed at the end of this phase.
- **Weak.** A layout stores raw SDL button codes, not SDL's logical buttons: it follows the
  controller's mapping, which is what the event path uses, but a remapped controller needs its
  layout reset. The layout table is capped at 64; the fold/scroll is the whole panel, and the
  binding list is 16 rows (Settings scrolls). PlayStation is deliberately unknown and numbered. The
  default for a known model without an SDL mapping falls back to button numbers.

### 2026-12-06: The Plugins page is a list of actions

- **Rows.** `plugins_content` now builds `plugins_found_i[]`/`plugins_found_r[]` as it draws the
  found list, with the row's own `Use`, `Open` and `Remove` buttons. `plugins_track_ref` finds the
  instrument or rack ref for the selected track; `plugins_use_on_track` routes an instrument through
  `track_instrument_choose` (one undo step) and an effect through `plugins_add_effect` (new
  `PlugRef` + rack slot, one `history_check`); `plugins_remove_from_track` removes the instrument
  and/or rack slots for that plugin, one step. The row is marked with an accent bar and "on track"
  when it is in use, and the detail box is a fixed height so a second click lands on the same row
  (a double-click must not move its target).
- **Drag.** `D_PLUGPEND`/`D_PLUG` promote after 4 px; `end_drag` accepts a drop anywhere over the
  track headers or lanes, resolves `lane_at(my)` and calls the same use helper. The pointer label
  and hand cursor include it.
- **Search and filters.** `plugins_q`, `plugins_filter` and `plugins_matches` filter by name, maker or
  format; `subtabs` draws All/Instruments/Effects. A query change sets `plugins_reveal`, which
  scrolls the first match into the panel on the next frame. The selected detail is fixed height.
- **Makers.** `PlugFold` keeps a closed flag per vendor; the heading is a full-width button with a
  triangle and count, and the rows below it cost nothing while folded.
- **Keyboard.** `plugins_key` (called from `key` before the clip arrows, only while the pointer is
  over `plugins_pane_r`) walks `plugins_found_i[]`, scrolls the chosen row into view, and Enter uses
  or opens it. The search field still owns the keys while it is active.
- **Tests.** Found rows, filters, search, effect use/remove, instrument use/remove, drag onto a
  header, arrows/click/double-click/Use button/Enter, and folding a maker. 936 checks pass.
- **Weak.** A row's action buttons are small at a narrow dock width; the detail box reserves room
  for the both-instrument-and-effect case even when it is not used. The row list is a redraw-time
  snapshot, so a scan from a button and an arrow key in the same frame use the previous snapshot.

### 2026-12-06: Plugins in one step, and the roll hears them

- **One step.** `track_instrument_choose` (`src/live.c`) takes either a scanned plugin index or
  `TI_LIBRARY`/`TI_SYNTH`/`TI_WINDOW`, sets `Track.instrument`/`Track.synth` under the audio lock, and
  calls `history_check` once. Two scanned plugins are never deduped: `plugref_add` appends, and the
  track stores `index + 1`, as before. The same list is drawn by the Plugins page dropdown, the
  track-header right-click (`track_instrument_menu` → `CM_TRACKINST`, dispatched in `panels.c`) and the
  Inspector's Instrument sound row (the row stays clickable and keeps the `instrument_row`/
  `midi_row` adjacency the tests pin). The header prints `track_instrument_label` under the name where
  the lane is tall enough; clicking it opens the plugin window or the Synth page.
- **The roll.** `roll_hear` still prefers the clip track's Synth; if the track has a plugin instrument
  it queues `plug_note_ui` there and `roll_quiet` queues the matching note-off. It falls back to the
  clip's sample only when neither is running. The queue is lock-free; the `PlugInst *` is looked up
  again for the off, never cached, because the mixer can replace it.
- **Tests.** Choosing a plugin (one undo step), the menu's Synth/back entries, choosing the Synth and
  clearing to the library sound, and a piano-roll click on a plugin track rendering the plugin's tone.
- **Weak.** A context menu holds ten items: with more instruments than fit it offers "More instruments
  in Plugins..." and leaves the full list to the Plugins page. The track header only shows the name in
  tall enough lanes (one-row lanes keep the name only). The Inspector row is a menu trigger, not a
  dropdown in place.

### 2026-12-06: Note pads, missing plugins, and sounds as sets

- **Note pads.** `Pad.kind`/`Pad.note` are appended after `pan`; the `pad` line writes them at the end
  and the loader accepts the old six/seven-field line as a sample pad (defaults zero). A note pad
  ignores the sample fields and the One-shot/Hold/Loop mode: it plays while held. `pad_hit` sends
  `synth_live_note` or `plug_note_ui` for the pad's track, remembers the track for the release, and
  records through `rec_push`; `rec_drain` has a note-pad branch that keeps one note clip per track
  (`take.pad_clip[]`) and `take_notes_finish` quantizes them like the instrument take. The Pads page
  has "Play a note on a track's instrument instead" / "Use a library sample instead", a Note picker,
  and the existing Track picker; note tiles show "A4 · Synth" and are never treated as empty.
- **Missing plugins.** `plugins_missing_message` scans once, names each absent `PlugRef` and the tracks
  that use it, and `open_project` puts that on the status line. Playback already fell through to
  `add_pattern` when `track_instrument` returns NULL; the test now pins that a saved song with a
  missing plugin plays its library sound (the old manual's "stays silent" was wrong). The reference
  and its saved state stay in the song, so installing it later brings it back.
- **Sets.** A set is one visible header `Sample` plus hidden member samples. The header has
  `set/nset/setnote[64]/setchild[64]`; child 0 is -1 (the header itself), the rest are
  `Sample` indices. `sample_for_note` picks the nearest key; `add_pattern`, `inst_note`, `pad_hit`
  and `roll_hear` use it and pitch from the picked note instead of the clip/instrument root. The
  plugin path renders each note offline with `render_track_note` (a temp project, `render_range`,
  track effects and release tail), writes a WAV in `Music/tinydaw/Sets`, and `sample_add`s it with the
  path. The Synth path uses `render_synth` with the note and length+release, so members are recipes.
  Saved as the normal `sample ...`/`path`/`synth` lines plus `setnotes n note child ...`; 0.11 ignores
  `setnotes` and plays the header (first note). `Keep as sounds` sits in Mixer > Track > Instrument
  sound with Low/High/Every/Length fields.
- **Weak.** A set's plugin WAVs live beside the song's library, not inside the `.tdaw`, so moving a
  project folder elsewhere loses them (like an imported sound). A set has at most 64 notes; the
  UI defaults to C2-C6 every 3 semitones. The set header is the first note, so a library preview hears
  that one note. `keep_sounds` runs on the UI thread and can take a moment for a large range; there is
  no progress bar. Note pads are always held; the mode buttons are hidden for them.

### 2026-12-06: The Synth page

- **Where.** `src/synth_panel.c`, `RI_SYNTH` (between Visual and Settings), drawn as a dock body. It
  reads `sel_track` and `P.tracks[t].synth_sound`; the workspace struct and `layout()` are untouched, so
  it works in any dock and in a pop-out through the same `pane_pop_draw` as every other page.
- **Layout.** Ten section boxes flow left to right and wrap when the dock is narrow; the page scrolls
  with its own scrollbar and the top strip stays put. A 1800x1000 bottom dock is one row; a 1000x760
  left dock wraps into one section a row. The knob cells are 58x74 and section widths are 96-186, so the
  smallest left dock (280) fits a section without clipping.
- **Knobs.** `Knob` carries the field, range, log scale, default and value kind; `knob_draw` draws the
  arc and pointer, `knob_input`/`knob_drag_run` handle drag, Shift, wheel and double-click, and the
  registry at `knobs[]` is what Tab and the arrows walk. Cutoff and LFO rate are log, so drag and
  keyboard move in octaves. The values are formatted once (`knob_text`): Hz/kHz, ms/s, %, st, cents,
  octaves, ratio or a choice.
- **Keyboard.** `synth_key` is called early in `key()` and only takes Tab/arrows when the Synth page was
  the last one shown or a knob has focus: the timeline keeps its own Tab and arrow keys everywhere else.
  Focus is dropped by clicking outside the page or Esc; the page scrolls the focused knob into view.
- **Top strip.** The enable/disable button calls `track_synth_on`/`track_synth_off` (the former clears a
  plugin instrument; both are one undoable state change). The preset picker is two dropdowns: genre,
  then the presets in it. **Keep as a library sound** copies the sound under the lock and renders it
  outside it at the chosen note and length. The level meter reuses `track_meter[t]` (fed by `vis_update`).
- **Simple / Full.** The five macros were the Generator's friendly controls; the simple view shows them
  as five 0..1 sliders with their low/high words, and both views write the same `synth_sound`.
- **Decisions / weak.** `synth_simple_view` is not saved (it starts on Full each run). The preset
  dropdown shows "Choose a preset" when the sound came from somewhere else (a saved song, Start plain,
  a knob edit); it does not try to name the current patch. The panel edits a track's stored Synth sound
  even when the track is not using it, so the enable step keeps what was set up. The level meter is the
  track's, not the synth voice's alone.
- **Tests.** The rail page and its 31 knobs, the one-step enable and disable, Start plain, Tab plus an
  arrow turning a knob, Simple/Full, a preset loading every knob, Keep adding a library sound, the
  pop-out window, and a narrow dock wrapping and scrolling.
- **Phase 2b changes (review round).** Cells are 60x88 with a radius-20 knob and the name above a clear
  gap; values are clipped to the cell but 60 px fits the longest ("+0.0 oct"), and an unset FM ratio
  reads 1.00:1 because that is what the voice uses. The narrow top strip is four rows (title and meter,
  the enable step, Start / Simple / Full / Keep, one flat "Genre: Preset" list); Keep opens a temporary
  Note/Length/Keep-it row. Simple/Full is saved as `synthview` in settings.conf. A held sustain-0 voice
  frees itself below -90 dB. `track_synth_on` keeps the plugin in `synth_prev_instrument` (saved as
  `tracksynthprev`) and `track_synth_off` puts it back. The live path got its CPU down without touching
  the offline render: the sine table, the decay-to-sustain and FM depth as per-sample recurrences/control
  rate, pitch and FM decay at control rate, a Pade tanh, conditional phase wraps, and live-only table
  sine. 16 voices of Shimmer pad fell from 46.2-56.1% to 22.4-23.4% of one core (same bench), and the
  overall heaviest preset is 18-23%. e52afc4 fixed the live release to run from its level at
  note-off (the faster envelope had compounded it). The live filter updates every 16 samples (offline
  stays 8) and `synth.c` is built -O3. Offline hashes still match.

## 0.11.0 (released 2026-12-03)

### 2026-12-02: A data model behind the layout, and docks that share one draw path

Asked for: a dockable workspace with a rail that toggles docks, tabbed left/centre/right/bottom
regions, two stacked right docks, a collapsible Pads dock, draggable splitters, save/restore with
a `ver`, lock and reset, and an Inspector.

- **Why a model first:** the old layout rebuilt `T_L` every frame from hardcoded rules and
  globals (`pane_other`, `RAIL_FLAG`, `pane_req`, `pane_swap`), so a second panel was a special
  case. `Workspace` (`src/workspace.h`, fixed by `docs/dock-contract.md`) replaces it: arrays of
  `PaneSlot {pane, frac}` for the left, right and bottom docks (the right column's `right[0..nrtop)`
  is the top dock), `railw`, and the splitter shares. `layout()` calls `ws_solve()`, which turns
  the model into `ws_cell`/`ws_body` and `L.left/tl_x/tl_w/right/bottom`.
- **Panes were not rewritten:** a dock body sets `L.pane_x/L.pane_w/L.top/L.status` to the body and
  calls the pane's existing draw function, which is what `pane_pop_draw` already did with the whole
  window. The panes therefore keep computing absolute window coordinates, which the cross-dock
  drags (library -> pads, Theory -> timeline) depend on. The old two-panel system is gone.
- **Tabs and drags:** a dock with several pages shows one body and a tab row. Pressing a tab picks
  it; dragging it over another dock moves the page there (`ws_move`), and dragging it out of every
  dock gives it its existing pop-out window (`ws_float`); closing that window puts it back. A page
  that is not in the saved layout (the Compose preset leaves most of them out) is one rail click
  away, and `ws_place()` finds it a dock with room.
- **The centre:** Arrangement / Piano roll / Session are tabs above the same views, setting
  `roll_clip`/`session_view` so the old shortcuts (Tab, Esc, double-click a clip) still work.
- **The default is Compose:** `ws_default()` is exactly the Compose preset from
  `src/workspace_presets.c` (Create left; Theory over the Inspector right; no bottom dock), because
  the presets branch applies and restores through it.
- **Persistence:** `settings.conf` stores the model with a `ver`; an unknown or old version restores
  the default instead of misreading it. Lock layout (Ctrl+Shift+L, the menu, Settings > Look) stops
  tab and splitter drags; Reset layout puts Compose back.
- **Inspector:** `RI_INSPECTOR` is a real pane id and a dock page. feat-inspector owns
  `src/inspector.c`; `workspace.c` keeps a weak fallback (`inspector_pane`, `inspector_scroll`) so
  the docks branch links alone and the strong definitions win at merge. It shows the selection
  through `mix_target()`, with "Instrument sound" and "MIDI input" as adjacent rows.
- **Two deliberate deviations from the contract text, reported to the lead:**
  the right column's second dock and the tab/visibility state need fields the contract's struct
  does not have, so `nrtop`, `splitV`, `active[]` and `vis[]` are appended *after* its fields;
  and a dock cell sets `L` to the body rect, not `0/W/0/0` (which stays right for pop-outs), because
  panes store absolute rects used by cross-dock drags.
- **Tests:** the dock workspace has its own block (default rects and minimums, each cell drawing,
  tabs switching, a tab moved between docks and floated/redocked, splitters including their
  minimums, save -> restore, a bad ver, lock, reset, the rail folding, Ctrl+B, the Inspector
  following the selection, and the menu/shortcut commands). 823 checks, 0 failed.

## 0.10.5 (released 2026-12-02)

### 2026-12-02: Every tab opens in a window of its own on a double-click

Asked for: the Library, Synth and Voice tabs (and every other tab strip) should pop out with a
double click, as rail pages do.

- **One window per page, one helper:** `subtabs_pop` (`panels.c`) wraps the existing `subtabs` row:
  on a double-click it sets the tab and calls `pane_pop_open` for that page; a single click still
  draws the row and switches the tab inline. The window is the page's existing pop-out, so there is
  no new `POP_*` slot per tab and no second window system; the page's tab state is what the window
  remembers. `pane_pop_draw` lays `L` out for the pop window (pane at 0, full width, no top or
  status) and restores it afterwards, so a tab body fills the window like a page body does.
- **Strips covered:** Create's Library/Synth/Voice/Beats/Parts and Synth's Presets/Tones and Parts'
  Chords/Bass/Melody/Fills; Pads' Pads/Instrument sound; Theory's Keys/Chords/Reference and
  Reference's Circle/Intervals/Tempo/Notes; Visual's Analyzer/Meters; Settings' Look/Audio/Input/
  Keys/About; and the Mixer's five pages. The Mixer pane already had this in 0.10.4; it now uses the
  same helper. The console's own pages stay as they are: the console is already its own window, so
  a second pop-out per console page would be redundant.
- **Drums:** the page has no literal tab row in 0.10.4; its pattern chips are the row that switches
  the body (one pattern at a time), so a double-click on a chip opens the Drums window on it. The
  16/32 and Hits/Velocity/Chance rows are modes, not tabs, and stay inline.
- **Not covered:** the project browser's Recent/My projects/Examples row is a modal full-window
  chooser, not a page tab, and has no page window to open.
- **Tests:** every strip above is double-clicked; each case checks the window opens on the right
  tab, paints from edge to edge, restores the main layout, closes, and leaves the main window
  framing. Single clicks are checked to still switch inline without opening a window, and the
  Drums pattern chips do the same. 140 new checks (670 -> 810), 0 failed.

## 0.10.4 (released 2026-12-02)

### 2026-12-02: Mixer pages regrouped, smart track, and a roomier console

Asked for: tabs simplified without losing anything, an expanded mixing console, and effects aimed at
the selected clips/notes when there is a selection and at the selected track otherwise.

- **Pages:** six tabs became five, one job each: **Levels** (all faders/meters, buses, master,
  loudness), **Track** (the target track: strip, instrument, output/sends, rack, macros, and the
  live controls that used to be the Live tab), **Clips** (the old Clip page), **Effects** (shared
  delay, reverb, sidechain, master) and **Buses**. Each page has a one-line description under the
  tabs (`mixer_page_about`); `MIXPAGE_*` names the indices. Live's Bend range and mod wheel moved to
  Track > PLAY IT LIVE; nothing moved out of reach. A sub-tab double-click still opens that page in
  its own window.
- **Smart track (`mix_target`, console.c):** notes selected in the roll come first, then selected
  clips; the target is the track that holds them (with a multi-track selection, the clip clicked
  last is the primary and the tracks list holds every one). With nothing selected the target is
  `sel_track`. The Track page's rack editor and strip edit that track, so an effect action follows
  the selection. A multi-track selection is a target set: `mixer_track_mirror` copies the primary's
  changed strip fields and rack edit to the others (an identical rack is copied whole; a different
  one gets the matching slots' knobs and any appended effect). Instruments and macro links are
  per-track and are not mirrored. `mixer_target_bar` on the Track page (and the console's Racks
  page) says "EFFECTS GO TO <track>", says whether that is the selection or the track, and offers
  **Aim: track / Aim: selection**. `mixer_add_effect` is the same routing for actions and tests.
- **Console (console.c):** it has its own pages: **Channels** (strips 96 -> 136 px, labelled EQ /
  COMPRESSOR / WIDTH AND SENDS, pan, tall fader, M/S, an FX button to the channel, buses after the
  tracks), **Buses** (every bus and the selected bus's level/pan/sends/rack, wide), **Racks** (the
  Track page in full, roomy) and **Effects** (the shared effects page, roomy). The master strip is
  pinned on every page. Pages are independent of the pane's after opening (the window is its own
  canvas) but it is seeded from the pane's page the first time, and both edit the same track, bus
  and target. Forms scroll with the wheel; Channels scrolls sideways as before.
- **Tests:** 26 new checks (623 -> 649): every page draws, changes nothing while merely looked at,
  and the `MIXCTL_*` inventory proves the five pages still cover every control group the six tabs
  had; target picks selection (clips and roll notes), the selected track, and a multi-track set;
  the Aim switch; an effect action lands on the selection's track and undoes in one step; adding on
  two tracks hits both; mirroring a strip and rack edit; the console opens on the matching page,
  keeps the master on screen on all four pages, has strips at least 120 px wide, and draws the
  Racks/Buses content.
- **Left out:** plugin parameter sliders are not mirrored across a multi-track selection (each
  track has its own plugin instance); instrument choice and macro links stay with the shown track,
  as the target bar's note says. The pane and console deliberately keep separate page state.

### 2026-12-02: Navigation: a Plugins page, most-used-first rail, foldable sections, menus in pop-outs

- **Plugins (Ctrl+4):** a rail page in `live.c` that lists every `plug_scan` result with its name,
  format (CLAP/VST3), vendor and use in the song, and the song's own plugins (marked missing when
  not installed). **Scan for plugins** calls the new `plug_scan_again`, which resets the found list
  and re-walks the standard folders; the existing per-file cache means unchanged files aren't
  loaded again. It reuses `Project.plugs` and the mixer's slots; nothing opens a plugin by itself.
- **Rail order:** Create, Mixer, Drums, Plugins, Pads, Theory, Visual, Settings (Ctrl+1..Ctrl+8).
  Rail buttons are `RAIL_ITEM_H` high, all in one column, so Settings no longer floats to the
  bottom and the eight fit the minimum window. No feature moved out of reach.
- **Top bar:** Save, Export and Roll are buttons now; A4 tuning moved into the metronome arrow's
  menu, with the tempo changes. Roll opens the selected note clip, or makes one on the selected
  track. The ☰ menu is grouped (Project, Create, Song, Windows), puts Draw your music under Create,
  and adds the piano roll. It shrinks its rows to fit a short window.
- **Instrument vs MIDI:** user-facing text now says "instrument sound (virtual instrument)" for the
  sound and "MIDI input" for the keyboard/devices: Pads' second tab and heading, Mixer > Track,
  Settings > Input, status lines and tooltips. Code types keep their names.
- **Menus in pop-outs:** an open drop-down or right-click menu now remembers the window it was
  opened in (`pass_pop`, `dd_pop`, `cm_pop`). `pop_pass` runs that menu's input before the pane and
  draws it with the pop-out's renderer and mouse; the main window skips menus it doesn't own, and
  `pop_close` forgets them. No new event routing was needed.
- **Foldable sections:** `section_begin`/`section_end` replace the old `section()`; a heading is a
  clickable row with a fold arrow, the body is drawn by the caller only when open, and the fold is
  kept in `secs[]` for the run. Every panel, tab and clip-editor section uses it.
- **Drums:** **Play pattern** / **Stop** auditions a pattern once through the scratch preview buffer,
  with its rows' current drum sounds, velocity, chance and swing; the timeline is untouched.
- **Test fix:** the slot launch-mode block pauses the audio device (as the other audio-timing
  blocks do), so the audio thread can't carry the queued launch away between the click and its
  check. Same assertions, no timing assumption.
- **Tests:** rail order, the menu's remaining actions, Plugins page listing and Scan, Draw your
  music from Create and F6, fold/unfold and remembering it, pattern audition start/stop, and a
  drop-down opened and picked inside a Drums pop-out. With the mixer pages' 26 checks: 671 passing, 0 failed.

## 0.10.0 (released 2026-12-02)

### 2026-12-02: Draw your music: a canvas that writes notes, or one cycle of a sound

- **Window:** `canvas.c`, opened by F6 or ☰ > Draw your music..., through the same
  `pop_open`/`pop_pass` as the clip editor. Two modes, a Clear and an Undo last stroke.
- **Piano roll:** x is time over the two bars from the playhead's bar, y is pitch over 36 rows
  around the instrument's root. Letting go quantizes the stroke with `quant_grid` and writes a new
  note clip (`new_note_clip`) on the selected track at that bar, one note per snapped point, then
  opens it in the roll. Duplicates on the same row and step are dropped.
- **Waveform:** x is the phase of one cycle, y the amplitude. `cv_build_cycle` turns the stroke
  into `DRAWN_POINTS` (128) values; `sample_generate_wave` gives it the Generator's settings and
  calls `render_drawn`, which removes the shape's mean and reads it at the Generator's pitch, so a
  stroke that sits high still sings. The sound goes into the library like any other.
- **Saved:** `Sample.drawn`, `cycle` and `ncycle`; `project.c` writes them as a `drawn` sample next
  to its `gen` line, so the sound comes back on load, at another rate (`project_set_rate`) and
  transposed (`variant_render`) from the same shape. This is the new sample kind in the .tdaw file.
- **Tests:** both modes: the clip on the selected track and bar, its notes on the Snap grid and in
  pitch range, the clip opening in the roll, the sound in the library with its cycle and settings,
  save and reopen sample for sample, Undo, and Clear.

### 2026-12-02: Rail pages in windows of their own

- Double-clicking a rail entry calls `pane_pop_open` after `show_panel`, so the page stays in the
  rail and also opens in a window. It reuses the clip editor's `pop_open`/`pop_pass`: one renderer
  per window, and the page's drawing function runs with that window's size and mouse.
- `PANE_WIN` gives each rail page its pop slot, title, default size and minimum: Create, Theory,
  Pads, Drums, Mixer, Visual and Settings. `PANE_POP_DRAW` maps each to its pane function, and
  `pane_pop_draw` moves the pane rectangle to the whole window for the pass, so no pane needed a
  second layout.
- Esc in a pop window and its close button both `pop_close`; the inline page stays open. Opening
  again raises the same window. The Mixer page gets this too; the mixing console was already a
  window of its own.
- **Tests:** every page opens, its pass fills its window without disturbing the main layout, and it
  closes again; a rail double-click opens the Pads window.

### 2026-12-02: Theory rows drag onto pads, the chord strip and the timeline

- `th_drag_begin` starts a `D_THPEND` drag with the row's notes, so a click still plays the row and
  only a moving pointer becomes a drag. Chord rows (Chords), progression rows, scale buttons and
  note cells (Keys), interval rows and Notes-page cells (Reference) all start one.
- `theory_drop` tries a pad first: `pad_at_mouse` sees the Pads pane whether it is the open one or
  the one beside Theory, and the drop makes a library sound and puts it on the pad. Then the
  CHORDS strip (`theory_to_chords`: the chord at the bar under the pointer, a progression one chord
  a bar) and the timeline (`theory_to_timeline`: a clip on the track and bar under the pointer, one
  clip a bar for a progression). A note set dropped on the chord strip that makes no chord is
  refused, with "drop it on the timeline instead".
- **Six notes:** a generated sound holds six, so a set with more (a seven-note scale) is refused
  with the count and a pointer at the CHORDS strip or the individual notes, rather than dropped
  silently. Five- and six-note scales drag.
- **Tests:** a chord row to a pad (the pad's sound is C E G) and to the chord strip, a progression
  to the chord strip, and an interval and a Notes-page cell to the timeline.

### 2026-12-02: The roll gets a ruler, and notes get fades

- **Ruler:** `roll_ruler` above the grid, drawn with the arrange view's `grid_walk`, `time_scale`
  and `tl_grid_fn`, so bars, beats and time read the same; press or drag it to move the playhead.
- **Fade lane:** `roll_fade` above the velocity lane draws each note's fade-in and fade-out as a
  ramp with a handle at each end. `roll_fade_at` picks the nearest; `D_NFIN`/`D_NFOUT` drag it in
  frames. The drag follows the selection (grabbing an unselected note's handle selects it), and
  each fade is clamped to the note's length.
- **Files:** `Note.fade_in`/`fade_out` in `daw.h`, frames from the note's start and end, written
  after velocity; a `note` line with only the old fields loads with both 0. Note copies
  (`note_add_fades`), pattern edits and tempo changes carry the fades.
- **Playback:** `add_pattern` in fx.c applies them to the sampler's gain, beside `NOTE_ATTACK`, the
  clip fades and `CLIP_EDGE`. A track whose clip plays a CLAP/VST3 instrument takes
  `pattern_events`, which sends note-on/off and velocity only: the plugin's envelope governs. MIDI
  export has no fades. The manual says both.
- **Tests:** the fade ramp in rendered audio, save and reopen, a note line saved before the fades,
  and both handles dragged in the fade lane.

### 2026-12-02: The timeline follows the playhead

- `follow_playhead` (on by default) moves `view_start` in `console.c`'s frame so the playhead stays
  inside a tenth of the lanes while playing. Shift+F and ☰ > Follow the playhead toggle it.
- A wheel scroll over the lanes, or a click or drag on the scrollbar, turns it off and says so:
  moving the view by hand says where to look. Shift+wheel over the lanes still scrolls the tracks
  and does not turn it off.
- **Tests:** following on inside the margin, Shift+F off, and the view staying where it was put
  afterwards.

### 2026-12-02: Click empty lane space for the playhead; S slices

- Releasing a click on empty lane space with no drag sets `P.playhead` at the pointer (`D_BAND`);
  a drag still box-selects, and a clip click still selects. The playhead is not snapped.
- `slice_at_playhead` splits every clip that strictly contains it through `clip_split_one`, in one
  frame's edit and so one undo step. The right half takes the left's offset plus the cut and the
  left is shortened; the new inner edges lose their user fades.
- **The cut:** past `CLIP_EDGE` (64 frames) either side the samples are unchanged, but the engine's
  built-in edge fade runs at both new edges, so the join is a short fade, not a bit-identical
  continuation. The self-test measures exactly that.
- **Tests:** the empty-lane click and the box drag, the ruler, one slice across several clips and
  the halves carrying on, audio unchanged away from the cut, and a second slice finding nothing.

### 2026-12-02: A scrollbar under the timeline lanes

- `hscrollbar` in ui_core.c is a horizontal bar whose thumb is the view against the song, with half
  a screen of travel past the end so the playhead can sit in the middle. The thumb drags, a click
  either side pages 90% of a view, and the wheel over the lanes scrolls.
- **Tests:** the strip at the bottom, paging either side, dragging the thumb, and the wheel over
  the lanes.

The self-test is 623 checks, none failing.

## 0.9.3 (released 2026-11-29)

### 2026-11-29: Two panels on a 1920x1080 screen at 125%

Asked for: Shift+click did nothing on the Lenovo (1920x1080 at 125% Windows scaling).

- **Cause:** that screen is 1536 points wide. Two panels needed the rail (70), two panels (2 x 480)
  and the timeline's usual minimum of 520: 1550. `open_beside` refused, and its message was too long
  for the status bar (the transport buttons cover its end), so nothing seemed to happen.
- **Fix:** with two panels the timeline's minimum is `TL_MIN_TWO` (400) instead of `TL_MIN_ONE`
  (520), in `layout`, `frame`'s window minimum, `open_beside`, `panes_fit` and the edge drag. Two
  panels now need 1430: they fit 1536 (the timeline gets 506) but not 1366. The "no room" and
  "opened beside" messages are short enough to show whole.
- **Tests:** one more self-test check (fits 1536, not 1366). Checked by hand with a real Shift+click
  on the Windows build on that laptop.

## 0.9.2 (released 2026-11-29)

### 2026-11-29: Two panels side by side

Asked for: Krita-style docking, started small: two rail panels open at once, so you can see whether
that's better before building tabs and drag-to-dock.

- **Using it:** Shift+click (or right-click) a rail button to open that panel beside the open one. A
  click inside a panel gives it the keys. Clicking the side panel's rail button closes it, and closing
  the focused one leaves the other in its place. Ctrl+B hides both and brings both back. Each panel's
  right edge drags it up to `PANE_EXTRA_MAX` (320) wider.
- **How it's drawn:** the focused panel is still the one whose `*_open` flag is set, so the ~50 places
  that ask "is the Mixer open?" didn't change. The other one is `pane_other` (`pane_other_right` says
  which side it's on). `pane_beside_run` (panels.c) draws it by setting only its flag and moving its
  rectangle into `L.pane_x`/`L.pane_w`, then puts both back. While that's going on (`pane_swapped`),
  `open_panel`/`show_panel` only record what was asked, and it's done afterwards. Asking for the
  focused panel changes nothing, asking for another turns the side panel into it, and closing itself
  closes just that one. Without this, the Pads menu's "Settings" with Pads beside Settings closed Pads.
- **Layout:** `layout()` places both (`L.pane2_x`/`L.pane2_w`). If the window can't fit the rail, both
  panels and 520 of timeline, widened panels give the room back first. `frame()` checks the screen's
  usable width whenever the pair or the interface size changes (`panes_check_room`), so a saved pair
  from a bigger screen or a smaller interface size closes the side panel instead of growing the window
  past the screen.
- **Input:** keys go to the focused panel only, because Pads and Drums both take letter keys. Clicking
  the side panel focuses it before anything else sees the click (`pane_focus_other`). The wheel
  scrolls the panel under the pointer. The focused panel gets a 3px accent line along its top. On the
  rail, the side panel's button is lit but without the accent bar (in shaped themes it looks hovered).
- **Saved:** `panel_beside` and `panel_extra` lines in the settings file.
- **Tests:** 13 self-test checks: opening beside, focus moving on click, Page Down and the wheel,
  the edge drag, Ctrl+B, closing either one, the three requests from inside the side panel, and the
  room check. `TINYDAW_SHOT_BESIDE=n[,1]` screenshots a panel beside the open one (widened with `,1`).
- **Next, if this earns it:** tabs in a slot, drag-to-dock onto edges, a top/bottom split for a third
  panel.

## 0.9.0 (released 2026-11-28)

### 2026-11-28: Plugins: their windows, instruments, macros, delay compensation, and VST3

Asked for: everything left from the CLAP start: plugin windows, instruments, automation, delay
compensation and VST3.

- **Split by format:** `plugin.c` is the shared part (scanning, parameter cache, queued notes and
  parameter changes, audio in pieces, timers and fds, windows). Each format is a `PlugOps` table
  (`plugin_impl.h`): `plug_clap.c`, `plug_vst3.c`.
- **Windows:** `plug_gui_open(pi, parent)` embeds in an X11 window (Win32 HWND on Windows). The UI
  (`live.c`, `plugin_window_*`) makes an SDL window per plugin. It gets the native handle with
  `SDL_GetWindowWMInfo` and drops the window's events from tinydaw's own input (`plugin_window_event`,
  first in the main loop), so Space in a plugin's window doesn't start playback. Resizing goes both ways.
  The window closes with its plugin, its slot or the song. CLAP plugins that only float get their own
  window. Linux plugins need the host to run their timers and fds: CLAP's timer-support and
  posix-fd-support, VST3's `IRunLoop`, serviced in `plug_idle` each frame. Checked by eye with Dragonfly
  and LSP (CLAP and VST3) and Dexed (JUCE, VST3), opened from the rack's and the Instrument row's
  **Window** buttons.
- **Instruments:** `Track.instrument` (a `plugs` index + 1; file: `trackinst`). The mixer sends a note
  clip's notes as events at their frames (`pattern_events`) instead of `add_pattern`. After the clips, it
  runs the plugin into the track every block, so tails ring out. A jump or a stop sends note-offs for
  all 128 keys. Live MIDI on the instrument track goes to the plugin (`inst_note`). CLAP plugins whose
  note input only takes MIDI get MIDI events. UI: Mixer > Track > INSTRUMENT.
- **Automation:** macro links can target `TP_PLUG + slot * 4096 + index` (slot 8 is the instrument).
  `plugin_macros` in the mixer sends changes, once the macro has moved. `auto_apply` now writes
  automated macro values into the track copy, so the macro's lane drives them. Links name the plugin
  and parameter (`param_info` in live.c: only the running plugin knows them). The index (not the
  plugin's parameter id) is stored, so a plugin update that reorders parameters would move a link.
- **Delay compensation:** each track's latency is its active rack plugins, plus its instrument, plus
  the rack of the bus it plays into. The mixer reads ahead by the largest (`start += lmax`). Every
  track's output goes through a ring delaying it by `lmax - lat[t]` (`pdc_run`). The rings exist only
  once some plugin reports latency (`mixer_plugins_sync` sizes them), so songs without any take the old
  path, bit for bit. A jump clears the rings. Notes in the read-ahead gap still start, at frame 0
  (`inst_back`): without that, a note right where playback starts was skipped. The self-test caught this.
  Not covered: sends to the delay/reverb buses (their latency isn't compensated) and the read-ahead
  across a loop's end (up to the latency, a few ms, read past the loop).
- **VST3** (`plug_vst3.c`, Steinberg's `vst3_c_api.h` 3.8.1):
  - **Loading:** a bundle (`X.vst3/Contents/x86_64-linux/X.so`, `x86_64-win/X.vst3`) or a single file;
    `ModuleEntry`/`InitDll`, then `GetPluginFactory`; "Audio Module Class" classes.
  - **Ids:** `vst3:` and the class id in hex, read in canonical order, so Windows (COM byte order)
    and Linux name a plugin the same.
  - **Opening:** the component and processor, and the controller: the same object, or a separate one
    connected with `IConnectionPoint`.
  - **Buses:** every bus is active, with its real channel count. Extra inputs get silence, extra
    outputs a scratch buffer. LSP divides by zero otherwise.
  - **Order:** state is restored after `setupProcessing`/`setActive` (LSP crashes before).
  - **Parameters:** in plain units (0..1, or 0..steps). Moves in the plugin's window come in through
    `performEdit` and reach the processor through atomic flags. "MIDI CC n|m" parameters (JUCE and LSP
    add thousands, for MIDI mapping) are hidden.
  - **State:** `TDV3` + the component's + the controller's.
  - **Messages and attribute lists:** implemented (with real reference counts), because DPF plugins
    assert without them.
- **Checked against real plugins** (Arch packages unpacked into a scratch folder, signatures verified):
  - **VST3:** 204 from LSP, Dragonfly, Dexed and JC303: 194 open, process, save and reopen. The other
    10 are LSP's samplers and MIDI triggers, which make no sound with nothing loaded (expected).
    Dexed and JC303 play notes.
  - **CLAP:** the same 194 effects still pass after the split.
- **Tests:** 18 more checks (523):
  - instruments with a test sine synth: pitch and note end; saving; falling back to a sound
  - macros and their automation turning a plugin parameter, and the macro list offering it
  - delay compensation: the synth really is 64 frames late; the note still lands on time; the audio
    track beside it is untouched
  - VST3 with `tests/test-vst3.c`: found with its canonical id, opens, -12 dB quarters the level,
    saves and loads
  - All pass on Linux and under Wine, the test plugins sitting in a `build/` folder beside the exe.
- **Not yet:** plugins run in tinydaw's process (a crashing one takes it down). Presets don't carry
  plugin slots. The plugin's parameter ids aren't used to keep macro links stable. Recording MIDI into
  a clip on a plugin-only track needs an instrument sound chosen. VST3 windows are embedded only.

### 2026-11-28: CLAP plugins, a start: effects in the rack

Asked for: start on plug-in support ("whether they're used or not, they're very popular"). The user
chose CLAP first, then VST3.

- **Host:** `src/plugin.c` / `plugin.h`. Scans the standard folders once, when the rack's add list is
  first drawn. Loads each `.clap` with dlopen/LoadLibrary, keeps libraries loaded for good, and dedupes
  by plugin id. Host extensions given: log, thread-check, params, state. `plug_process` deinterleaves
  into the plugin's main stereo (or mono) port in blocks of up to 4096, and passes a transport (tempo,
  beat position, playing). It also passes queued parameter changes as events, and picks up parameter
  events the plugin sends back.
- **In the project:** a rack slot of kind `FXR_PLUGIN` (100, outside `RACK_KINDS` so the ten built-in
  kinds, their loops, tests and presets are untouched; `RACK_KIND(k)` gives a knob-less descriptor for
  it). `p[0]` indexes `Project.plugs[]` (`PlugRef`: CLAP id, name, saved state, and a serial). Entries
  are never removed during a session, so undoing a slot's removal finds its plugin. In the file:
  `plugin <ref> <id> <name>` and `plugstate <ref> <base64>` lines (1500 characters each, since lines
  are read into 2 KB) before the tracks.
- **Threads:** CLAP wants plugins created on the main thread. Each Mixer keeps its own instances per
  ref (`mixer_plugins_sync`). For the live mixer, `plugins_tick` (each frame) opens them outside the
  audio lock and installs them inside it. A changed serial (another song) closes them. Offline mixers
  (export, bounce, `test_render`) open their own copies from the saved state. So the UI calls
  `plugins_capture` (each instance's state into `Project.plugs`) before save, autosave, export,
  bounce and a rate change.
- **UI:** the rack's add list has `Plugin: <name>` for every effect found. A plugin slot shows up to 64
  of its non-hidden parameters as sliders, with the plugin's own value text. Missing plugins pass
  sound through and say which id they want.
- **Not yet** (as of this entry; see the one above): plugin GUIs, instruments, latency compensation, rescans, automation and macros on
  plugin parameters, presets carrying plugins (preset files drop plugin slots), and scanning out of
  process (a crashing plugin takes tinydaw down with it).
- **Checked against real plugins:** Arch's `lsp-plugins-clap` and `dragonfly-reverb-clap`, unpacked
  into a scratch folder (not installed). All 194 effects open, process, save and reopen in a headless
  harness over `plugin.c`; settings survive saving; scanning 202 plugins takes 0.03 s. Some plugins
  leave parameter names blank (they become "Setting N").
- **Tests:** 6 checks with `tests/test-plugin.c` (a gain): found, opens in a rack, -12 dB quarters
  the level, saves and loads with the song, missing passes sound through, a new song closes them.

### 2026-11-28: Limits raised: storage that grows, and 64 tracks

Asked for: removing the limits (16 tracks, 256 sounds, 2048 clips, 8192 notes).

- **The big lists** (sounds, clips, notes, automation, drum patterns, chords, pitch curves) moved out
  of `Project` into one block per project (`project_init`). It is reserved address space that takes
  memory only where it's touched: `mmap(MAP_NORESERVE)` on Linux, `VirtualAlloc` on Windows. Pointers
  into it never move, so nothing that holds `&P.samples[i]` breaks. The audio thread can read while
  the UI appends, and every `p->clips[i]` stayed as it was. The caps are now 16,384 sounds, 262,144
  clips, 1,048,576 notes, 262,144 automation points, 4,096 drum patterns and pitch curves, 16,384
  chords, and 256 sections. About 190 MB of address space per project, nearly none of it used.
  `project_free` gives the block back.
- `Project` went from 3.4 MB to a few hundred KB. `sample_bounce`'s copy of the project now gets its
  own clip list (it used to write into a copy of the array; now that would be the song's).
- Function-local arrays sized by these caps became `static` (a million `int`s don't fit on a stack,
  and Windows threads get 1 MB).
- **Tracks:** 64 (`MAX_TRACKS`), fixed, since they size mixer state and the session grid. When more
  rows than fit are shown, the lanes scroll by whole rows (`lane_first`), so no half-hidden row's
  buttons sit under the ruler. Wheel over the track names, or Shift+wheel over the lanes. Adding a
  track scrolls to it. `track_y` accounts for the scroll and `track_shown` says if a row is on screen.
  The timeline, the headers and the session grid clip to the lanes. `TRACK_COL` repeats its 16 colours.
- **Tests:** 6 checks: 300 sounds without moving the first, 5000 clips / 20000 notes / 6000 points / 64
  tracks round-trip through a file, scrolling by the wheel, clicking the first visible row.

## 0.8.9 (released 2026-11-28)

### 2026-11-28: Drag a part from the Parts pane onto the timeline

Asked for: dragging from the Parts pane to place on the timeline.

- A drag strip under Make it / Add fills, like the Beats tab's, starts a `D_PART` drag (`.sample` is
  the kind). While dragging, the timeline shows a ghost of where it will be written, and a label
  follows the pointer.
- **Where it goes:** `part_drop_range`. It starts at the bar under the pointer. Where still decides
  the length: Whole song runs to the chords' end, The loop runs for the loop's length, This section
  takes the section under the pointer. It's clamped to the chord track. `part_drop` writes it
  through `part_make`, using its existing `pt_from`/`pt_to`/`pt_force_track` overrides (the command
  line's) for that one call.
- Fills: dropping sets the drum track (`fl_track`) and adds them.
- Not on the session view: it says to switch to the timeline.
- **Tests:** 5 checks, by real drags with simulated input.

### 2026-11-28: Buses and an effect rack

Asked for: buses and a flexible effect chain ("the biggest musical gap"). The user chose "strip +
effect rack" and "group + return buses".

- **Rack:** `Rack` (up to 8 `RackFx`: kind, on, 6 knobs) on every track and bus, run after the fixed
  strip. Ten kinds in fx.c's `RACK_KINDS` table (names, ranges, formats, log scales, choices): EQ,
  Filter (SVF), Drive, Compressor, Delay (tempo divisions, ping-pong), Reverb (its own Freeverb),
  Chorus, Phaser (6 allpasses), Bitcrusher, Gate. State lives in the Mixer per owner (track, or
  MAX_TRACKS + bus) and slot; it's reallocated when the kind in a slot changes.
- **Buses:** `Project.buses[8]`, `nbuses`. Bus 0 is the shared delay, bus 1 the reverb (their racks
  run after the built-in effect). `Track.out` (0 master, b+1 bus b) and `Track.send[b]` for b >= 2;
  buses 0/1 keep using `delay_send` and `reverb_send`. Group buses can send to the delay and reverb.
- **Bit-exact:** a bus at unity, centred, unmuted, with an empty rack takes the old code path, so the
  examples render identically (checked on five songs by comparing the WAV data with a pre-change
  build at 32-bit float).
- **Files:** `bus`, `busrack`, `trackout`, `tsend` and `rack` lines; old files get the two default
  buses from `project_init`. Presets save the rack; two new built-ins (Dreamy, Bitcrushed). Macros
  can link to rack knobs (`TP_RACK + slot*6 + knob`, `track_param_info`, `track_param_valid`).
- **UI:** Mixer > Track has Output, sends to user buses and the rack editor; new Mixer > Buses page
  (Live moved to index 5); bus rows in Levels and bus strips in the console; faders take
  `-2 - b` for bus b.
- **Tests:** 19 checks: every kind changes the sound and does nothing when off, order matters,
  group/fader/mute/pan/rack/sends, the delay bus, saving, macros on rack knobs, the preset, undo.
- **Found along the way:** eSpeak NG renders the syllable "a" (with `-z -b 1`) differently from run
  to run, so the Breakcore example's robot vocal isn't byte-identical between renders. Not ours;
  that song is left out of bit-exact comparisons.

### 2026-11-28: main.c split into modules; tests in their own file

`main.c` had grown to 22,000 lines. It took about 100 s to compile (one translation unit, one core)
and caused stale-build mix-ups.

- **How:** a script split it, not hand edits. It scans the top-level items (comments, strings,
  braces and preprocessor lines respected, and inside function bodies only the first branch of an
  `#if` is counted). Types, macros, includes and size-less constant tables go to `src/ui.h` in their
  original order. Every global gets an `extern` there and every function a prototype. Definitions
  move, minus `static`, to the module for their section. Anonymous-struct globals got named types
  (`T_<name>`). Globals declared twice in the old file (legal within one translation unit) are now
  defined once. Top-level `#if` blocks (the file dialogs) stay whole, and their header lines carry
  the same guards. 17 modules, see docs/developers.md.
- **Building:** one object per file in `build/`, `MAKEFLAGS += -j$(nproc)` by default; `selftest.o`
  is built at -O1 (one huge function). A clean build takes about 42 s; after an edit, a few seconds
  for most files and about 30 s for selftest.c. The Windows target still compiles everything in one
  command.
- **Rule from here on:** tests live in `src/selftest.c`, as their own blocks.
- Nothing changed in behaviour: the same 473 checks pass before and after.

### 2026-11-28: Slot launch modes: loop, toggle, hold, once

Asked for: toggle, loop and hold options in the session view. Once was added as the counterpart to
loop, so slots match the pads' One-shot, Hold and Loop modes.

- `Slot.mode` (LAUNCH_LOOP, TOGGLE, HOLD, ONCE), saved as a separate `slotmode t s m` line so older
  builds aren't confused. A button in the slot's corner cycles through the modes.
- **Toggle:** a click on the playing (or queued) slot queues the timeline. **Hold:** it launches on
  press and stops on release, right away (`sess_release_now`); holding a scene's name (`D_SCENE`)
  holds its Hold slots. **Once:** when the audio thread makes the switch, it queues the timeline at
  the end of one pass, wrapping round the loop when the pass ends past `loop_end`.
- When a slot stops by itself, its track goes back to the timeline (silent in "session only").
- **Tests:** 7 checks. The hold tests accept "queued or already switched", because the self-test's
  dummy audio device really runs once playback starts.

### 2026-11-28: Session and timeline together or apart; slot copy, paste, import; examples with scenes

Asked for: the session and the timeline playable on their own or together, with the user always aware
of which, and a visible option for it; easier import, copy and paste of sounds to and from the session;
the example songs' session view filled in as a demo.

- **What plays** (`P.sess_mode`, live and not saved): SESS_BOTH (a track plays its slot or the timeline),
  SESS_ONLY_SESSION (only launched slots; the timeline is silent), SESS_ONLY_TIMELINE (the session
  is set aside but launched slots stay set, for A/B). `add_clips` decides per mode, and range slots
  read their automation from the source bars only when the session is playing. It's a "Plays:"
  dropdown first in the session toolbar; the less important toolbar buttons drop off when it's narrow.
- **Awareness in the timeline view:** the view toggle reads "Session (N)" and lights up when the
  session has tracks (or "Session (off)" in timeline-only). `session_lane_marks()` covers each affected
  lane with what's happening there: playing a slot, stopped, silent in session-only, or about to
  switch.
- **One clipboard idea for slots:** `last_copy` records which clipboard was used last (a sound from
  the library or a pad, clips from the timeline, or a slot). Copying a slot fills all three: the slot
  board, the timeline's clip clipboard (`slot_clips()`: one pass, so Ctrl+V on the timeline pastes it)
  and the sound clipboard (its sound, for the library or pads). A paste into a slot takes whichever was
  copied last. Ctrl+C, Ctrl+X, Ctrl+V and Delete work with the pointer on a slot.
- **Import:** right-click > "Import a sound file here..." (file dialog mode 4, with audio filters on
  Linux and Windows), or drop files from the file manager onto a slot (`slot_drop_file`: the pointer
  position comes from the global mouse state, since SDL2's drop event has none; several files fill the
  empty slots after it, adding a scene if needed). `import_file` now returns the new sound's index.
- **Drag** a slot to another to move it (Ctrl copies). A click without moving still launches it, now
  on release (`D_SLOT`). "Put it on the timeline at the playhead" writes one pass as clips.
- Right-click menus can now have up to 10 items (they had 6).
- **Examples:** `--scenes` (after any `--part` and `--fills`) runs From sections; `make_examples.py`
  passes it for every song, so all 16 open with a scene for each section.
- **Tests:** 8 checks: the three modes (both tracks rendered alone in each), slot to slot and onto the
  timeline, a library sound into a slot, Ctrl+C/V over slots, drag move and Ctrl copy, one pass onto
  the timeline, importing a WAV into a slot, and that every example has its scenes.

### 2026-11-28: Session fixes: looping capture, launches at the loop's end, slots outside 4/4

Four bugs reported in the session view:

- **Capture doubled clips while looping.** Every wrap started a new segment over the same bars, and
  capture wrote them all, so the copies stacked and played twice as loud. Now each segment is cut back
  by later segments on the same track before anything is written: the newest pass wins.
- **Captured clips drifted after a wrap.** The reopened segment started wherever the next UI frame caught
  the playhead, and capture counted passes from there. Segments now carry `at` (the launch frame):
  after a wrap a segment reopens at `loop_start` with the same `at`, and capture counts passes from
  `at`, as `add_session` plays them. Each written piece is trimmed to what showed, with its offset
  moved to match.
- **A launch in the loop's last bar never fired.** `sess_boundary` gave `loop_end`, which the playhead
  never reaches (audio_cb wraps first). `sess_queue` now queues those at `loop_start` with
  `P.sess_q_wrap[t]` set. The audio thread fires a wrap-queued launch only in the block that holds
  its frame (the blocks before the wrap are past it, so the old rule, "q_at < block end", would have
  fired it at once).
- **Clip slots lost whole bars outside 4/4.** `slot_fill_clip` rounded to multiples of 4 quarter
  notes. It now rounds to the bar length (or, for less than a bar, the beat: 4/den) of the time
  signature at the clip's start.

Tests: 3 regression checks: a loop capture (no overlap, two bars covered, every piece's offset in step
with the launch), a launch queued in the last bar of a loop, and slot lengths in 3/4, 7/8 and 6/8.

### 2026-11-28: Recent projects and a project browser

Asked for: a way to find the dozens of .tdaw files in Music/tinydaw: a browser with a list,
thumbnails of the first bars, and tags.

- **Browser** (`browse_draw`, a full-window view; Ctrl+O now opens it, and the system dialog is
  "Another file..." in it or "Open a file..." in the menu): tabs Recent, My projects (Music/tinydaw
  walked two folders deep, newest first; `TINYDAW_PROJECTS_DIR` overrides it) and Examples (open as
  untitled copies, like the menu). It has search over name, file name and tags, tag chips to filter by,
  and a click to open (through `request()`, so unsaved changes are asked about). Esc closes it.
- **Cards** come from `project_peek()` (project.c): a quick line scan (title, tempo, meter, key,
  tags, track, clip, section, chord and scene counts, the clips in the first 16 bars, the length) that
  makes no sounds. They're cached by path and modification time in `bcache`. The thumbnail places clips
  by the opening tempo and meter (an approximation if the tempo changes early). A file with chords but
  no `key` line is C major.
- **Tags** live in the project (`Project.tags`, a `tags a, b` line), so they travel with the file, and
  they're part of undo and dirty. Editing a closed project's tags uses `project_set_tags()`, which
  rewrites only that line (a temp file then a rename). If it's the open project, `P.tags` follows so a
  later save keeps them. The examples' tags can't be edited.
- **Recent:** `recent.txt` in the config folder, newest first, 20 at most, added on every open and save
  (`TINYDAW_RECENT_FILE` overrides it; headless runs don't touch it). ☰ > Open a recent project lists
  the newest 10 that still exist.
- **Tests:** 8 checks: peek, tags written as one line (the rest byte for byte) and replaced, recent
  order, Ctrl+O, search, tag filter, clicking a card opening it, Esc.

## 0.8.5 (released 2026-11-28)

### 2026-11-28: The session view (clip launcher)

Asked for: an Ableton-style grid of scenes x tracks, launch a scene, jam, capture to the timeline.
Agreed: the same tracks and mixer, and **per-track** playback (a track plays the timeline until a slot
is launched on it).

- **Layout:** tracks stay as rows (their headers and mixer controls stay put); scenes are columns.
  That's Ableton's grid turned sideways to fit tinydaw. Tab or the "Session view" button (where
  "TRACKS" was) toggles it.
- **Slots** (`Slot`, `P.slots[track][scene]`): `SLOT_CLIP` holds a copy of any clip (sample,
  pattern, root, offset, gain, pitch curve); `SLOT_RANGE` loops a stretch of the track's own
  timeline (bar, beats). Range slots are what make "From sections" possible: every song becomes a
  playable session with no setup. A pass's length is `slot_frames` (range: by the tempo map; clip: beats
  at the tempo where it was launched).
- **Live state** (in Project, not saved): `sess_play[t]` (SESS_TIMELINE, SESS_STOPPED or a scene),
  `sess_at[t]`, and a queue (`sess_q`, `sess_q_at`). The UI queues for the next bar or beat; the
  **audio thread** makes the switch inside `mixer_run`, so it lands on the bar exactly.
- **Rendering (fx.c):** `add_clips` was split into `add_clip` (one clip) plus a loop. A playing slot
  is drawn as temporary clips, one per pass from the launch (`add_session`); a range slot copies the
  track's clips in that stretch, trimmed and moved, so notes, drums, bends, layers, macros and effects
  all just work. Passes are counted with floor division, so moving the playhead back before the launch
  keeps the loop in step. A range slot also reads the track's automation at its source time. **Only live
  playback uses the session** (`mixer_run`'s `voices` flag); export and offline renders play the timeline.
- **Capture:** `sess_track()` runs every frame and logs segments (track, a copy of the slot, from,
  to), closing and reopening them when the transport loops. `sess_capture` first builds every clip to
  write (a range slot is read from the timeline *before* it's replaced, in case it loops the bars
  being written over), then clears those stretches on those tracks (split and delete), then adds
  them. It's one undo step. Pieces under 20 ms are skipped.
- **Undo:** scenes, names and slots are in `State` (slots copied only when there are scenes).
- **Pitch curves:** `bend_used()` counts slot clips, so their curves are saved and get playback
  tables and keep-timing renders.
- **File format:** `scene i name` and `slot t s kind beats bar sample pattern root offset length gain
  bend name`. Older builds ignore them. Opening a song puts every track on the timeline.
- **Tests:** 12 checks: From sections; a range slot replacing the timeline; export ignoring the
  session; a queued launch switching exactly on its bar; stop and back to the timeline; a clip slot
  looping; Tab; clicking a scene launching on the next bar; capture landing where it played, as one
  undo step; save and load.
- **Not done:** moving sections doesn't update range slots' bars; there's no MIDI or pad launching
  of slots yet; Parts can't write into a slot yet; a slot's notes can't be edited in the piano roll
  in place (put the clip on the timeline, edit it, then put it back).

### 2026-11-28: Effect presets and macro knobs

Asked for: presets for the delay, reverb and filter, tracks exposing a few macro knobs bound to effect
parameters, and the whole track chain saved as a named preset. The user also proposed a session view
/ clip launcher. That was agreed to come next, with **per-track** launching Ableton-style (a track
plays the timeline until a slot is launched on it; "back to timeline" returns it). Design so far: same
tracks and mixer; slots hold ordinary clips; a playing slot is rendered as a temporary repeated clip
so the existing engine plays it; launches quantized to the bar; capture writes recorded launches onto
the timeline as one undo step.

- **Macros:** `Track.macro[4]`, each with a name, a value 0..1 and up to 4 `MacroLink`s
  (TP_* parameter, lo, hi). `TRACK_PARAMS` (fx.c) lists what can be linked and its range; cutoff is
  log. `macros_apply` runs last in `auto_apply`, so a linked parameter follows its macro, over its
  own knob and automation. Linking the cutoff turns the filter on (low-pass), and linking the
  compressor turns it on. Four automation params, `AUTO_MACRO1..4`, automate the knobs; lanes show
  the macro's name.
- **Why not the Generator's five controls:** those change how a sound is synthesized (the sound is
  re-rendered), so they can't be live per-track knobs. Macros are the mixer's equivalent.
- **Presets:** built-ins in code (`builtin_track_preset`, `builtin_fx_preset`). Yours are saved as
  `<Music>/tinydaw/Presets/{Track,Delay,Reverb}/<name>.preset` (key/value lines;
  `TINYDAW_PRESETS_DIR` overrides the folder, which tests use). Applying a track preset keeps the
  name, volume, pan, mute and solo. Delay and reverb presets apply to `P.fx` (they're shared sends).
- **File format:** `macro i value name` and `mlink i param lo hi` lines after a track's line.
  Older builds ignore them.
- **Tests:** 8 checks: links (log cutoff, filter on), a volume-linked macro silencing the track,
  macro automation, save and load, built-in and saved presets, delay and reverb presets, and that
  just drawing the page changes nothing. (An early version filled in "Macro 1" names while drawing,
  which dirtied the project; it's a placeholder now.)
- **Not done:** the pop-out mixing console doesn't show macro knobs yet.

### 2026-11-27: Sixteen example songs, made with the new tools

Asked for: replace Hip-hop, Rock and Experimental with new songs using the new tools, and fill the
remaining example slots (the menu holds 16).

- New: Hip-hop: Rooftop Static, Rock: Paper Lanterns (key change up a step), Experimental: Tidal
  Clockwork (5/4, 7/8, 6/8, 4/4, two key changes), Lo-fi: Window Rain, Drum & Bass: Night Bus,
  Jazz: Blue Lamp (walking bass, key change up a minor third), Ambient: Slow Tide, Disco: Mirror
  Ball, Afrobeats: Golden Hour. The old Corner Store, Highway Lights and Glass Weather are gone.
- **How they're made:** `make_examples.py` writes the base (sounds, mix, drum patterns, chords and
  key, sections, sung lines, pitch curves via `Song2.bend`), then runs tinydaw on the file with
  `--part` and `--fills` to write the parts with the real generators, and `--save`s it in place.
  So `make` must have built `./tinydaw` before the script runs.
- **New command-line options:** `--part "kind,style=,busy=,octave=,seed=,sound=,bars=a-b,track=,gain=,bend="`
  and `--fills "style=,len=,where=sections|4|8,track=,seed="`, run in order after the project
  loads. `bend=` puts an editor preset (scoops, fall-offs, vibrato, rise, dive) on the part.
  Implemented by `cli_spec` in main.c through overrides (`pt_force_preset`, `pt_force_track`,
  `pt_from/pt_to`) on the same `part_make` and `fills_make` the panel uses.
- **Self-test changes:** it expects 16 examples, and an example needs more than 20 clips, not 40,
  because generated parts are a few long clips, not many short ones. The tests that open an example
  and keep working in it now use Disco: 4/4 throughout, and at 120 BPM a beat is a whole number of frames (the tests compare
  exact positions; Lo-fi at 76 BPM was a frame off); the new Experimental starts
  in 5/4 and broke 25 later checks.
- **Gotcha:** main.c takes about 100 s to compile at -O2. Editing it while a build runs leaves a
  binary newer than the source, which `make` then won't rebuild. Touch the file or remove
  `tinydaw` if a change seems missing.

### 2026-11-27: Pitch bend on any clip

Asked for: the Singer's drawn pitch curve should work on everything, as one of the Mixer tools. The
live wheel and stick bend was left as it is. For audio clips the user wanted both behaviours, as a
toggle.

- **Where:** Mixer > Clip > PITCH BEND (`clip_bend_editor` in main.c). Draw, Shift for semitones,
  right-click or Ctrl+drag to erase; presets Flat, Scoops, Fall-offs, Vibrato, Rise, Dive. On note
  clips, Scoops and Fall-offs go on each note.
- **Data:** `Bend` (id, keep_time, up to 512 points of seconds and semitones) in `Project.bends`;
  `Clip.bend` holds the id. Time is **seconds from the clip's origin** (start - offset), so moving,
  trimming, splitting and changing the sample rate need no changes to the curve. Copies share a
  curve, and editing clones it first (`cb_edit`, copy-on-write). Flat sets `Clip.bend = 0`.
- **Playback (`src/bend.c`, fx.c):** a warp table (`BendMap`), the integral of 2^(st/12) every 32
  frames, maps timeline frames since the origin to frames into the sound. Note clips:
  `pos = step * (W(f) - W(note start))`. Drum hits do the same from each hit. Tape audio uses
  `src = W(offset + rel)`. Keep-timing audio plays a pitch-shifted render (`shift_sound`: grains
  every ~10 ms, read at the bend's ratio, each placed where it best continues the last (WSOLA),
  coarse then fine search, skipped where the curve is flat). It takes about 1.9 s per 3 minutes of
  audio and is rendered when you let go of the curve.
- **Threads:** `bends_build` makes new tables without the audio lock; `bends_install` swaps them in
  under it. main.c's `bends_update()` runs every frame when nothing is being dragged, and before
  export, bounce and test renders. The audio thread checks a table's hash against the curve and
  plays the clip straight if they differ, so it never uses a stale table.
- **File format:** `bend id keep_time`, then `bpt seconds semitones` lines, before the clips. A
  clip line gains an 11th field, the bend id (audio clips then write `0 0` for pattern and root).
  Older builds ignore all of it.
- **Tests:** 12 checks measuring frequency with zero crossings: an octave up on notes, slides, tape
  running fast and ending early, keep-timing at the right pitch and length, drum hits, saving, the
  editor (Shift, copy-on-write, presets, one undo step).
- **Not done:** MIDI export doesn't write the curves as pitch-bend events, and the clip editor
  window doesn't show the curve.

### 2026-11-27: Create panel, and parts written from the chord track

**Menu reorganized.** Everything that makes sound or music now lives in one rail button, **Create**
(it was Sounds), so the tools are in one place:

- Create: Library | Synth (Presets = the Generator, Tones = the old New sound) | Voice (the Singer) |
  Beats (moved from Theory) | Parts (new).
- Theory is harmony and reference only: Keys | Chords | Reference.
- Theory > Keys > **Place** now fills the chord track only. It used to also drop chord audio clips
  on a track, which the Parts generators now do better. The "on track N" picker in Keys is gone.
- The chord strip's right-click "Make a chord part" uses Create > Parts > Chords' settings.
- Internally `sounds_sub` keeps its old numbers (0 library, 1 generator, 2 singer, 3 tones) and
  adds 4 beats and 5 parts, so the self-tests and screenshot hooks kept working. `theory_tab` 6
  (Beats) is mapped to Keys if anything still sets it.

**Parts** (`src/parts.c`, UI in `main.c`, "Create > Parts"). The generators read the chord track
and the key and write `PartNote`s (beats). The UI turns them into a note clip. With no UI or audio
in parts.c it can be tested directly.

- Chords: Held, Pulse, Stabs, Arp up, Arp up & down. Voiced with `chord_voice` so voices move as
  little as possible.
- Bass: Roots, Pulse, Octaves, Off-beat, Walking, Groove. Uses the slash bass when there is one.
  The root sits low in the range with room for an octave above, and stays near the previous root.
  Walking approaches the next root from a step away.
- Melody: Hook (1-bar cells), Flowing, Sparse (2-bar cells). Phrase form A A B A: cells with the
  same letter reuse the same random choices (seeded by letter), so the shape returns over different
  chords. Strong beats snap to chord tones, other notes move by scale step in the key at that beat,
  and the phrase's last note goes to the root or third. `near_prev` keeps leaps under an octave.
- Fills: `drum_fill` copies the bar of the source pattern as it plays there (from the clip's origin)
  and rewrites its end: Snare roll, Build, Toms, Drop-out, a beat, half a bar or a bar long. Rows
  are found by sample name (kick/808, snare/clap/rim, hat, tom/perc). The drum clip is split around
  the bar and the middle piece plays a new pattern named "Fill, bar N".
- Every generator is deterministic for its seed. **Try another** bumps the seed and rewrites the
  same clip (parts) or the same fill patterns, so it's one undo step and no clutter.
- Sounds: a Generator preset of a suitable kind (Pad/Keys/Pluck, Bass, Lead/Pluck/Keys), made into
  the library once and reused by name, or the Pads instrument. Held chords get a "(held)" variant
  long enough for the longest chord.
- Ranges (MIDI): chords 52-72, bass 28-55, melody 60-81, and the Octave buttons move them by 12.

**Gotcha found on the way.** Beats from `meter_beats()` come back a hair off whole numbers
(19.99999 for 20), because they go through frames. That put notes on the wrong side of chord and
bar edges and left 0-length notes. parts.c puts bar starts on a 1/960-beat grid (`tidy`), and
`emit` drops notes shorter than 0.05 beats. Anything new that walks bars by beats should do the same.

Tests: 9 new self-test checks (410 in all): every style stays in range and on the chords or in the
key, determinism, strong beats on chord tones, phrase endings, walking lead-ins, following the key,
Make / Try another / This section, and fills (placement, roll shape, Try another in place).

### 2026-11-27: Chord track and the song's key (commit ee8e4ea)

- A CHORDS strip under SECTIONS. Chords are stored in **beats** (quarter notes from the start),
  not frames, so tempo edits never move them. They're kept sorted and never overlap
  (`chord_put` makes room).
- The song's key is saved in the project, with key changes by bar (`KeyChange`). Theory's key
  (`th_root`/`th_scale`) is synced both ways with the key at the playhead (`key_sync`, every
  frame), like the BPM box with tempo changes.
- `song_edit` (moving, copying, cutting sections) carries chords (split at the edges) and key
  changes (written out at the edges, like the tempo map).
- File format: `key`, `keychange` and `harmony` lines. Not `chord`, which chord sounds already use
  inside their sample recipes. Older builds ignore the new lines.
- `src/harmony.c`: key and chord lookup, `chord_voice` (voice leading), labels and numerals.
  `theory.c`: `chord_guess` names the chord a set of notes makes (used for "chords from a note
  clip").
- The example songs carry their chords and keys, written by `examples/make_examples.py`
  (`Song2.key`, `Song2.harmony`).
- The type is `SongChord`, not `Chord`: Windows' wingdi.h already declares a `Chord()` function,
  and the Windows build broke on it. Check `make windows` when adding short, common type names.
- Decided: the chord track is silent, and parts are written from it. There's one key per stretch,
  with key changes along the song.
