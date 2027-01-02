# The tinydaw manual

Everything tinydaw does, panel by panel. New here? Start with [Your first minute](#your-first-minute).

## Contents

- [Your first minute](#your-first-minute)
- [Finding your way around](#finding-your-way-around)
- [The workspace](#the-workspace)
- [Arranging](#arranging)
- [Chords and keys](#chords-and-keys)
- [The session view](#the-session-view)
- [Notes and automation](#notes-and-automation)
- [Making sounds and parts](#making-sounds-and-parts)
- [Mixing](#mixing)
- [Playing live: pads and MIDI](#playing-live-pads-and-midi)
- [Saving and exporting](#saving-and-exporting)
- [Watching it: the visualizer](#watching-it-the-visualizer)
- [The example songs](#the-example-songs)
- [Settings](#settings)
- [Command line](#command-line)
- [Limits](#limits)

## Your first minute

The ☰ menu's **Panels** section lists the rail pages; each item toggles that page and carries a tick
when it is open. In a very short window the menu drops that section (and tightens its headings) so
**Quit** stays reachable. The Export dialog's **Recent** list holds the last five folders and skips missing ones.

1. **Hear an example:** ☰ > **Open a project or example...**, the **Examples** tab, then press **Space**.
   It opens as a copy, so change anything. **Open a file from disk...** is the other Open command: it
   asks your system's file dialog for one `.tdaw` file anywhere.
2. **Start your own:** ☰ > **New**. In **Create > Beats**, pick a **Style** and press
   **Put on timeline**.
3. **Add chords:** in **Theory > Keys**, press **Place** next to a progression. The chords go on
   the CHORDS strip above the tracks.
4. **Write parts from them:** **Create > Parts**, pick **Bass** or **Melody** and press **Make it**.
   **Try another** writes it again differently.
5. **Save** with Ctrl+S and **export** with Ctrl+E.

Hold the mouse over anything to see what it does. Settings > **Keys** lists every shortcut.

## Finding your way around

- **Top bar:** the ☰ menu (grouped by task: Project, Create, Song, View, Panels); undo and redo; **Save**
  and **Export**; play and loop; **Roll** for the piano roll; tempo, time signature, Snap and the
  metronome (whose arrow also has tuning A4 and tempo changes); where you are in the song; and the
  master level.
- **The rail** down the left, most-used first: Create, Mixer, Drums, Plugins, Pads, Theory, Visual,
  Synth and Settings. Each opens a panel with its own tabs. Click the open one again, or press **Ctrl+B**,
  to hide it and give the timeline the full width. **Ctrl+1** to **Ctrl+9** open them from the
  keyboard, in that order. The **Plugins** page lists every CLAP and VST3 plugin found, with its
  format and vendor and where this song uses it, and rescans from there.
  **Double-click** a rail entry to open that page in a window of its own as well; the page stays in
  the rail, and **Esc** or the window's close button closes it.
  **Shift+click** (or right-click) a second one to open it beside the first, when the window is wide
  enough. Click inside a panel to give it the keys (it gets a coloured line along its top); click its
  rail button to close it. Drag a panel's right edge to make it wider.
- **The timeline:** tracks down the side, bars and minutes:seconds along the top.
- **Sections that fold:** panel headings (THEME, DELAY, INSTRUMENT SOUND...) fold their controls
  away: click a heading, or its arrow, and click it again to open it. What is folded stays folded
  while tinydaw runs.
- **Tooltips:** hold the mouse still over anything for a moment and it says what it is and how to
  use it (turn them off in Settings > Look).
- **Size:** Settings > Look > **Interface size** (or Ctrl+= and Ctrl+-, Ctrl+0 for automatic) makes
  everything bigger or smaller together. Automatic matches your screen's scaling, and text stays
  sharp at every size.

## The workspace

The window is a set of docks: a rail of icons on the far left, a left dock, the centre (Arrangement, Piano roll and
Session as tabs), a right dock split into a top and a bottom, and a bottom dock. Click a rail icon to fold a dock open
or shut; it keeps what was in it.

Drag a page's tab to move it to another dock. Drag it out of every dock to float it in a window of its own; close that
window and it docks again. Drag the bars between docks to resize them: they stop at a usable minimum.

**Lock layout** (Ctrl+Shift+L) stops accidental drags, and **Reset layout** puts the default back. A page you close
comes back from the rail.

Four presets set the whole arrangement at once, from the ☰ menu (> View) or Ctrl+Alt+1..4. **Compose** is the
default: Create on the left, Theory and the Inspector on the right. **Mix** gives the mixer the wider left dock.
**Sound design** puts Create on the left, Plugins and the Inspector on the right and Pads along the bottom. **Live**
puts Pads on the left, the session view in the centre and Drums along the bottom. Changing the layout by hand clears
the tick beside the preset's name. On a first run, or when nothing has been saved, a chooser offers the four.

**The Inspector** is a page like any other, usually docked bottom right. It shows the selected clips (gain, pitch,
fades, reverse) or, with nothing selected, the track they belong to: instrument sound, MIDI input, rack, output,
volume and pan. Most of its fields can be edited there, and an edit goes through the same path as the Mixer's, so the
two never disagree.

## Arranging

**Sections.** The strip above the tracks names the parts of the song. Drag along it (or press **+**
beside SECTIONS) to mark one; new ones are named in the usual order (Intro, Verse, Chorus...), and
sections with the same name share a colour.

| To | Do this |
|---|---|
| Go to a section | Click it; **Ctrl+PageUp** / **Ctrl+PageDown** for the previous / next |
| Rearrange the song | Drag a section to another section's edge: everything in it (clips, automation, chords, tempo and key changes) moves, and what was between moves along. Clips crossing an edge are split there |
| Rename / resize | Double-click it to type a name; drag its right end |
| Repeat, loop or cut | Right-click: **Copy it in after itself**, **Loop it**, **Remove the marker** (the music stays) or **Remove it and its bars** |

| To | Do this |
|---|---|
| Play / stop | Space, or **Play**. Home goes to the start, End to the end |
| Transport | The buttons at the bottom centre: to the start, back a bar, play/pause, stop (back to where play began; again for the start), forward a bar, to the end, loop and record |
| Put a sound in the song | Drag it from the library onto a track |
| Hear a sound first | Click it in the library (click again to stop) |
| Remove a sound | The **×** on its row in the library, or right-click it > **Remove from the library**. Its clips go too; Ctrl+Z brings both back |
| Give a sound layers | Right-click it > **Open in the clip editor** > **Layers** 1-4 and **Round-robins** 1-3 (**Hear them** plays each). Generator sounds get 3 x 2 as they're made (set it under the sliders), drum kits too; the library shows it as "3x2". Drum patterns, note clips, pads and MIDI input pick a layer by how hard each hit is |
| Edit a clip or a sound | Double-click an audio clip: the clip editor opens in its own window (trim, fades, gain, pitch, reverse, normalize, split). Right-click a library sound > **Open in the clip editor** to shape the sound itself, then **Save as a new sound** (the original stays) |
| Keep a sound for later | Right-click it in the library > **Save for future sessions**: a copy goes in Music/tinydaw/Saved sounds, and every project's library has it. **Pin to the top** keeps it first in the list (and saves it). **Forget the saved copy** moves the file out to Unsaved sounds |
| Copy a sound | Right-click a library sound, pad or the instrument sound slot > **Copy**, then right-click another > **Paste** (or Ctrl+C / Ctrl+V over them). Pad to pad copies its settings too |
| Make a sound of clips | Drag clips onto the library: they become one new sound with their tracks' effects, saved as a WAV in `Music/tinydaw/Sounds` |
| Move a clip | Drag it, in time and between tracks. Arrow keys nudge it |
| Put the playhead there | A plain click on empty lane space (the selection clears); dragging from there still box-selects, and clicking a clip still selects it |
| Trim / fade a clip | Drag its edges, or the small squares on its top corners |
| Slice at the playhead | **S**, or ☰ > **Slice clips at the playhead**: every clip crossing the playhead becomes two, as one undo step. Away from the cut the audio is unchanged, but the new edges get the short fade every clip edge has, so the join is a quick fade, not a sample-identical one |
| Edit a clip in detail | Double-click it: a window opens with a large waveform (trim, fade, zoom, click to hear), exact start, length and offset, gain, pitch, reverse, fades, and Normalize, Fit to whole bars, Split at the playhead, New sound with its effects and Delete |
| Make a clip louder or quieter | Alt + mouse wheel over it |
| Transpose / reverse a clip | `[` and `]` move it a semitone, Ctrl+R plays it backwards |
| Select several | Drag a box over empty timeline, Shift+click to add or remove, Ctrl+A for all, Esc for none. Moves, deletes, copies, transposes and gain changes then apply to all of them |
| Copy | Ctrl+drag, Ctrl+D (a copy straight after), or Ctrl+C / Ctrl+X then Ctrl+V (pastes at the playhead) |
| Delete | Delete, or right-click a clip |
| Undo / redo | Ctrl+Z, Ctrl+Shift+Z (300 steps) |
| Loop part of the song | Right-drag in the ruler, then **Loop** or L |
| Snap to the grid | **Snap** steps through off, bar, 1/2 … 1/16; its arrow opens the list. Hold Shift while dragging to ignore it |
| Jump around | Ctrl+←/→ a bar, Ctrl+Shift+←/→ a beat, Alt+←/→ to the next clip edge, F shows the playhead, Z zooms to fit the song |
| Follow the playhead | While playing, the view keeps the playhead in sight. **Shift+F** (or ☰ > **Follow the playhead**) turns that off and on; scrolling by hand turns it off |
| Zoom / scroll | Ctrl + wheel to zoom, wheel to scroll, + and - also zoom |
| Scroll along the song | The scrollbar under the lanes: drag its thumb, click either side to page, or use the wheel. Shift+wheel over the lanes still scrolls the tracks |
| Change a number | Click it and type, drag it, or use the wheel (Shift for fine steps). Note boxes take names like `C4`, `F#3` or `Bb2` |
| Edit typed text | In a name, folder or a number being typed: click to put the caret there, ←/→ to move it (Ctrl: a word), Home / End, Backspace and Delete |
| Tempo / time signature | **BPM** and the box beside it (4/4, 3/4, 6/8...) set them for the part of the song the playhead is in (BPM shows `BPM*` inside a change). The metronome menu adds a change at the playhead's bar; changes show as flags above the bar numbers (click to go there, right-click to remove). With **Settings > Project > Clips follow tempo changes** on (the default), editing the first BPM or adding/editing/removing a change keeps every clip, note, automation point, loop and the playhead on its bar and beat; audio is stretched or remade. A clip that spans a change gets one stretch for the whole clip. With it off, only selected clips follow the old one-tempo rule |
| Tuning | **A4** beside BPM (415–466 Hz, e.g. 432). New sounds use it |
| Metronome | **Click** in the top bar, or M. Its arrow sets the sound, 8th/16th ticks, accent and a 1-2 bar count-in |
| Add a track | **+** next to TRACKS (up to 64). Each track has mute, solo and volume. When there are more than fit, the wheel over the track names (or Shift+wheel over the lanes) scrolls them |
| Track menu | Right-click a track header: the ticked **Instrument** opens the instrument list (the current one is ticked); **Rename track** edits the name in place; **Duplicate track** copies its clips, notes, automation and session row; **Delete track...** asks first. All are undoable. A duplicate starts on the library sound when the original uses a plugin instrument, since plugin instances are not shared |
| Bring in audio | Drop WAV, FLAC, OGG or MP3 files on the window |

## Chords and keys

**The chord track.** The CHORDS strip under the sections holds the song's chords: what the harmony
is, bar by bar. It makes no sound on its own; it's there to see, to play from, and to write parts
from. Each chord shows its name and its Roman numeral in the key (Am vi, G V), coloured by where it
sits in the key.

| To | Do this |
|---|---|
| Add a chord | Click the strip: a chord fills the rest of that bar. Drag along it to set the length yourself, or press **+** beside CHORDS for a bar at the playhead. It suggests the next chord the key usually goes to (I, then V, vi, IV) and opens the chord picker |
| Change a chord | Double-click it. The picker has the key's own chords (with **7ths** for sevenths), any root and any of the 19 chord types, and a bass note for slash chords (C/E). Each change plays as you click |
| Hear a chord | Click it |
| Move / resize | Drag it (it takes the place of any chord it lands on); drag its right end |
| Remove | Delete with the pointer on the strip, or right-click > **Remove it** |
| Put in a progression | Theory > Keys > **Place**: one chord a bar on the chord track, from the bar nearest the playhead |
| Find the chords in a part | Select a note clip, then right-click the strip > **Chords from the selected note clip**. It works half a bar at a time (a bar at a time in 3/4 and 6/8) and joins repeats |
| Hear the chords | Right-click the strip > **Make a chord part**, or use [Create > Parts](#parts-written-from-the-chords) for a chord part, a bassline, a melody or drum fills |

**The key.** Every song has a key, saved with it, and shown beside CHORDS. Theory always shows the
key where the playhead is, and changing it in Theory > Keys changes the key there. For a key change
part-way through (the last chorus up a step), right-click the chord strip > **A key change here**,
then pick the new key in Theory > Keys with the playhead after it. A key change is a flag on the
chord strip: click it to go there, right-click to remove it. Chords are named and numbered in the
key where they are.

## The session view

**View: Session** (the switch at the top left, or **Tab**) swaps the timeline for a grid to jam with: scenes across,
tracks down the side (the same tracks, mixer, effects and macros). Each cell is a slot. Click a slot to
launch it on the next bar: its track plays it round and round instead of the timeline. Click a scene's
name to launch the whole row (an empty slot leaves its track as it is).

**What plays.** The **Plays** list at the top left of the session decides how the session and the
timeline share the music:

- **Timeline + session**: a track with a launched slot plays it; every other track plays the timeline.
  Jam over the song.
- **Session only**: only launched slots play; the timeline is silent. The session as its own thing.
- **Timeline only**: the timeline plays as written; launched slots wait (they stay launched for when
  you switch back). Good for comparing.

Back in the timeline view the switch says **View: Timeline**; hovering it tells you whether the session
has tracks, and each lane the session is playing says so ("Playing the session: Chorus"; "Stopped in the
session"; "Silent: the session plays alone").

| To | Do this |
|---|---|
| Get going | The example songs come with their session filled in: a scene for each section. For your own songs, **Make scenes from sections** (or the top bar's **From sections**) does the same: one scene per marked section, each track's slot looping its part |
| Fill a slot | Drag a sound from the library onto it, or drop sound files on it from your file manager (several fill the empty slots after it). Or right-click it: **Paste here**, **Import a sound file here...**, **Put the selected clip here** (any clip: audio, notes or drums, with its pitch curve), **Loop the timeline here** (the section at the playhead) |
| Copy and paste | Right-click a slot > **Copy**, or Ctrl+C with the pointer on it (Ctrl+X cuts). A copied slot pastes into another slot, onto the timeline (Ctrl+V there, at the playhead) or, as its sound, into the library or a pad. A slot takes whatever was copied last: a slot, clips copied on the timeline, or a sound copied from the library or a pad |
| Move a slot | Drag it to another slot (with Ctrl: a copy). Delete with the pointer on it clears it |
| How a slot plays | The button in its corner: **Loop** (round and round until something else is launched on the track), **Toggle** (click again to stop it), **Hold** (plays while you hold it down; holding a scene's name holds its Hold slots) or **Once** (one pass). When a Toggle, Hold or Once slot stops, its track goes back to the timeline |
| Onto the timeline | Right-click > **Put it on the timeline at the playhead**: one pass of it, as clips |
| Change a slot | Right-click: **Twice as long**, **Half as long**, **Clear the slot** |
| Stop a track | The square beside its slots: it plays nothing, not even the timeline |
| Back to the timeline | The arrow beside its slots, or **All timeline** for every track |
| When launches start | **Launch: next bar**, **next beat** or **at once** |
| Scenes | **+** beside SCENES adds one; double-click a scene's name to rename it; right-click it to insert, remove or launch |
| Keep what you played | **Capture** writes everything you launched onto the timeline, where it played, replacing what the timeline had on those tracks there. One Ctrl+Z takes it off again |

The session plays while you listen; exporting always plays the timeline (capture first to keep a jam).
Scenes and slots are saved with the song.

## Notes and automation

**Piano roll.** Double-click an empty spot on a track to make a note clip (one bar, using the
instrument sound chosen in Pads, or a saw if none is set). Press **Roll** in the top bar to open the
selected note clip, or to make one on the selected track; double-click a note clip (or select it and
press Enter) also opens it. The roll takes over the timeline until you press **Done** or Esc.

| To | Do this |
|---|---|
| Add a note | Click the grid. It snaps to the grid and is as long as the last note you drew |
| Move / stretch | Drag a note, or drag its right end. Shift turns snapping off |
| Delete | Right-click it, or select and press Delete |
| Select | Click, Shift+click, Shift+drag a box, Ctrl+A |
| Transpose / nudge | Up / Down (Shift: an octave), Left / Right |
| Copy | Ctrl+drag, or Ctrl+D for a copy straight after |
| Velocity | Drag across the bars in the Velocity strip at the bottom |
| Fade a note in or out | Drag the end of its ramp in the **FADES** lane, under the notes and above Velocity. The whole selection follows (grabbing an unselected note's handle selects just it), and a fade can be as long as its note |
| Tidy / loosen timing | **Quantize** moves the selected notes (or all) onto the Snap grid; **Humanize** nudges them a little in time and velocity, like a player |
| Hear a note | Click a key on the keyboard |

A bar/beat/time ruler along the top matches the arrange view's; click or drag it to move the
playhead. The bar along the top picks the clip's sound, the note it plays unpitched at (**Root**) and its
length in bars; a note past the end makes the clip grow. While the roll is open, **Roll** buttons in
Theory > Keys and Chords put a chord (or a whole progression, a bar each) into it. Copies of a note clip share their notes, so
editing one edits all of them; **Make unique** gives a copy its own. `[` and `]` and the Mixer's
Pitch still transpose a whole note clip.

Note fades are saved with the song; songs saved before they existed open unchanged, with none. They
are applied by the sampler, so they hold for playback, mixdown, export (stems included) and session
clips. A note clip played through a CLAP or VST3 instrument only sends the plugin note-on, note-off
and velocity, so there the plugin's own envelope decides; MIDI export has no fades.

**Drums.** The Drums panel (Ctrl+3) holds each track's drum patterns: a row per sound, 16 or 32
steps of a 16th each. Start one with **New from style** (any of Theory's 30 beats, with its kit), or
drag a sound from the panel's list onto it; dropping a sound on a step puts a hit there, on a row's
name swaps that row's sound. **Play pattern** hears it once with the drum sounds on its rows, and
**Stop** stops it. **New from style** makes a pattern, and **Put on timeline** beside it places that
pattern on the selected track at the playhead's bar (a new drum track when that bar is busy).
Create > Beats has the same **Put on timeline** action; **Edit in Drums** turns the beat you see into
one.

| To | Do this |
|---|---|
| Add or remove hits | **Hits**: click a step, or drag along a row to paint |
| Set how hard | **Velocity**: drag up and down inside a hit |
| Make a hit occasional | **Chance**: drag up and down inside a hit (a dot marks a hit with a chance) |
| Feel | **Swing** moves the off-beat 16ths later |
| Use it | **Put on the timeline** makes a drum clip, 1 to 8 bars; drag its edge to repeat it longer |

Every drum clip of a pattern plays it, so editing the pattern changes them all; **Copy as new** gives
you one to change separately. Double-click a drum clip to open its pattern. A step's chance is decided
the same way every time, so playback and export match.

**Automation.** Press **A** on a track to open its lane underneath, pick what it automates (volume,
pan, filter cutoff, delay send or reverb send), then click to add points, drag them and right-click to
remove them. Between points the value moves in a straight line; before the first and after the last
it holds. A lane with points overrides that control, and an orange dot on **A** means a hidden lane
has points. Automating the cutoff turns the track's filter on as a low-pass if it was off.

## Making sounds and parts

Everything that makes something new is in **Create** (Ctrl+1), beside your library. The first
button on its Library tab is **Draw your music...** (F6): a melody or a new sound, drawn by hand
(see [Drawing music](#drawing-music)):

| Tab | What it makes |
|---|---|
| Library | The sounds you have: search by name above the list, click to hear, drag onto a track, right-click to pin, save or edit |
| Generator | **Ready sounds**: the Generator's ready-made sounds. **Build a tone**: plain waves and simple drums |
| Voice | The Singer: words sung on a tune |
| Beats | Drum beats in 30 styles |
| Parts | A chord part, a bassline, a melody or drum fills, written from the chord track |

**Create > Generator > Ready sounds** (the Generator) is the quickest way to a sound, with no synth knowledge needed:

1. **Click a sound** to hear it. The sounds are listed first, so there is no style or kind to pick
   before hearing one. Its controls open underneath:

| Control | What it does |
|---|---|
| Brightness | dark to bright: muffled or crisp |
| Softness | snappy to smooth: a hard start and short tail, or a slow fade in and long tail |
| Thickness | thin to fat: more detuned copies, wider stereo, more sub |
| Grit | clean to dirty: saturation, then bit-crushing |
| Wobble | still to wobbly: the filter moving in a rhythm |
| Note, Length, Volume | the pitch it plays at, how long it lasts, how loud |

Each control starts in the middle, which is the sound as designed. You hear every change as you let
go, double-clicking a control puts it back, and **Back to how it was** resets the lot. **Surprise
me** picks a random sound that fits your choices, with a little variation.

2. **Narrow the list** with **Filters**, beside the sound list's heading. The style and kind
   filters are under the list, so the sounds stay first: the styles are House, Techno, Hip-hop,
   Trap, Lo-fi, Drum & bass, Dubstep, Synthwave, Pop, R&B, Ambient or Chiptune (or Any style), and
   the kinds are Bass, Lead, Pad, Keys, Pluck, Vocals, Drums or FX (or Anything). Each kind says
   what it's for in plain words; Vocals are wordless voices: choirs, oohs and aahs, and synths
   that talk. Picking one brings the shortened list back to the top. Then:

- **+ Library** keeps it, ready to drag onto a track.
- **Put it at the playhead** places it straight into the song, on the first free track.
- **Play notes with it** makes it the instrument sound, so double-clicking a track writes notes with it
  in the piano roll, and your MIDI input plays it.

Generator sounds are saved as recipes, like everything else that tinydaw makes.

**Create > Voice** (the Singer) sings words you type:

1. **Type the words.** Each word gets a note; split longer words with `-` to give each part its
   own (`hap-py birth-day`). A comma leaves a short gap and a full stop a longer one. The line
   underneath shows exactly how it will be split.
2. **Pick a tune:** One note, Up and down, Rising, Falling, Bouncy or Call and answer, in the key
   set in Theory > Keys, starting on the note you choose, at a slow, medium or fast pace. Or
   **From a note clip**: write a melody in the piano roll, select its clip, and the words are sung
   on its notes, one word per note.
3. **Pick a voice.** **Clear** is a singer: pick Aria (high, bright), Lumi (high, soft), Kai
   (low, warm) or Ren (low, plain). **Natural** speaks each word whole and then
   stretches it onto its notes, so words run together more like singing; it takes longer to
   build and suits lower notes best (up to about the C above middle C). **Robot**, **Talkbox**, **Choir** and **Whisper**
   are vocoder voices, low or high. Then one of 12 languages and how much vibrato.
4. **Shape the pitch** (optional): the line's notes are drawn with the pitch as it will be sung
   over them. Draw on it to bend notes (Shift: whole semitones), right-click to rub a bend out, or
   start from **Scoops** (up into each note), **Slides** (gliding note to note) or **Fall-offs**
   (dropping away at phrase ends); **Flat** clears it. Bends change the pitch, never the timing.
5. **Sing it** to hear it, then **+ Library** or **Put it at the playhead** (**Put it with the
   clip** when singing a note clip's melody, so it lines up underneath).

The words are spoken by [eSpeak NG](https://github.com/espeak-ng/espeak-ng), a free speech
program: the Windows download includes it, and on Linux it's the `espeak-ng` package. Sung lines are
saved as words, notes and pitch curve, so they stay in a project (silent) where eSpeak NG is missing.

**Natural** can optionally use a Piper program you installed yourself. In the Singer, under
**Piper (optional)**, set the path to the `piper` program and to a Piper voice `.onnx` file. Those
paths are stored in tinydaw's settings, not in the song. Piper and voices are **not** included and
tinydaw never downloads them; leave both empty to use eSpeak NG. A song's Natural lines are built
again when it is opened, so the same song sounds different on a computer without Piper.

For your own sounds, use the **Library** search. **Build a tone** builds a plain tone instead: choose sine, square, saw, triangle, noise, kick,
snare or hat. Then set the note, length, volume and envelope (attack, release), and the tuning (A4,
415–466 Hz). **Play** lets you hear it before adding it to the library.

### The Synth page

The rail's **Synth** page (Ctrl+8) is the selected track's own instrument: a traditional panel with
OSC 1, OSC 2, SUB + NOISE, FM, FILTER, AMP ENVELOPE, VIBRATO / WOBBLE, LFO 1, LFO 2, MOD ENV,
PITCH, TONE and OUT, from left to right.
Your notes play it, live keys play it, and changing a knob changes it while it sounds. Nothing is
rendered in advance, so a sound is never "as it was when you pressed play".

The top strip names the track, shows its level and has the way in and out: **Play this track with the
Synth** (one undoable step) and, once it plays the Synth, **Use the library sound again** (back to the
library sound or the plugin instrument the track had). It also has
the Generator's presets by genre (picking one sets every knob), **Start plain** (a simple saw), a
**Note** and a **Length**, and one **Save sound** menu. It holds **One note**, which renders the
current patch at that note and length into the library as the Generator does; **A set of notes...**,
the same offline range as Mixer > Track's **Keep as sounds**. **Simple / Full**
switches between the five
friendly controls (Brightness, Softness, Thickness, Grit, Wobble: 50% is the preset as designed) and
the knobs; both edit the same sound, and the choice is remembered between runs.

**Play track**, **Stop** and **Loop** are the song's real transport, the same state as the top bar.
**Hear C4** (it names the patch's Note) is beside the **Note** field: hold it to hear just that note.
The track's own note clips play through the Synth when you press **Play track**. A green light on the
rail's Synth icon says the selected track plays its Synth. OSC 1 draws its wave, FILTER its response
and AMP ENVELOPE its shape as you turn the knobs. LFO 1 and LFO 2 each have a target
(**Pitch**, **Cutoff**, **Pulse width**, **Volume**, **Pan** or **FM amount**), a shape, a free rate
or a tempo-synced division from 1/16 to 4 bars, depth, fade-in and retrigger-on-note; **MOD ENV** is
a third ADSR with an amount that can be bipolar. The old **Vibrato** and **Wobble** controls stay
as they were. All new modulation starts off, so old sounds and presets are unchanged.

The Synth's window, under the sections, has a small piano roll of the selected track's real note clips
and the playhead, with **Open roll** to edit the clip. When the track has no notes it says **No notes
on this track** and offers **Draw notes**. A two-octave keyboard under the roll plays the patch while
you hold a key. In the dock the same thing is a foldable **Notes** section under a compact transport
row. **Draw notes** on the Synth page makes a note clip at the playhead's bar (or opens the one already
there) and opens the piano roll, as one undo step.

Each knob turns by dragging up or down, takes **Shift** for fine movement, and a double-click puts it
back to its default; the value under it is in real units (Hz, ms, %, semitones, cents, octaves). The
wheel turns a knob when the whole page is in view, and scrolls the page when it is not. Hover
for its name and what it does. **Tab** reaches the knobs one by one and the arrow keys turn the focused
one (**Shift** fine, **Home** the default, **Esc** leaves). The panel follows the selected track, in any
dock or in a window of its own (double-click its rail entry). A narrow dock wraps the sections and
scrolls; the top strip stays in place.

A knob that changes the tone - cutoff, resonance, the oscillator levels, detune and semitones, pulse
width, FM, the LFOs, the Mod envelope, pitch drop and OUT - follows a note that is already sounding,
smoothly. A held
one-shot that has faded to silence lets go of its voice. Knobs that
change the shape (the waves, the unison count, the filter type, the envelope times, drive, crush and the
vocal formants) take effect on the next note, because there is no click-free way to swap them under a
held note. Whole sounds are saved with the song, so they come back and undo covers them.

To play the computer keyboard as a piano, turn on **Settings > Input > Synth keys**: the Z row and the
Q row above it play 24 notes starting at the track's own note. (The letters are commands otherwise, so
this is a switch.) MIDI input and clicking notes in the piano roll play the same Synth without it.

### Drawing music

Create (Ctrl+1) > **Draw your music...** (or **F6**; also in the ☰ menu's Create group) opens a
canvas in a window of its own, with two modes:

- **Piano roll:** left to right is time, up and down is pitch. Draw a line; on letting go it snaps to
  the Snap grid and becomes a new note clip on the selected track at the bar the playhead is in (the
  first track if none is selected), which then opens in the piano roll.
- **Waveform:** left to right is the phase of one cycle, up and down is its height. The stroke becomes
  a 128-point cycle, played with the Generator's settings (the same pitch, length, envelope and
  volume as Create > Generator > Ready sounds) and added to the library for a pad or the instrument sound. The
  middle line is silence: draw above and below it. The cycle is saved with the song, so the sound
  survives reopening and a change of sample rate.

**Clear** empties the canvas, and **Undo last stroke** takes back the clip or sound the last stroke
of the mode you're in made. Esc closes the window.

**Create > Beats** has 30 styles: house, deep house, tech house, techno, trance, UK garage,
breakbeat, drum & bass, jungle, dubstep, hip-hop, trap, UK drill, phonk, R&B, pop, rock, funk, disco,
synthwave, electro, footwork, lo-fi, reggaeton, dancehall, reggae, afrobeats, amapiano, bossa nova
and jazz swing. Each has its own tempo, swing, key and drum kit, and a step grid you can edit.
**Play** previews it, **+ Library** adds it as a loop, **Put on timeline** puts it on the selected
track at the playhead's bar (or a new drum track when that bar is busy), or drag the orange bar onto
any track. The Drums page's **Put on timeline** is the same action and uses the same style list.

### A random song

The ☰ menu's Create group > **Random song...** asks `tdaw-random-c`, the generator in `tools/`, for a new
song and opens it as the project (when the current one has unsaved changes, it asks first, as Open does).
Each song is saved in `~/Music/tdaw-random/` under the time it was made. The generator is found through
`TDAW_RANDOM` when that is set, else as `tools/tdaw-random-c` beside the tinydaw program, else on the PATH;
if it isn't there, the status line says so: build it with `make -C tools`. Not on Windows yet.

**Random songs window...**, in the same Create group, opens `tdaw-random-gui` in a window of its own
(run `make -C tools gui` to build it), so you can try styles and lengths while tinydaw stays open.
It is looked for in `TDAW_RANDOM`'s folder when that is set, else as `tools/tdaw-random-gui` beside the
program, else on the PATH. A click while the window is already open says so rather than opening a second.

### Parts written from the chords

**Create > Parts** writes a part from the chord track, in the key wherever it is. Pick the part,
its style, how busy it is, its octave and its sound (any Generator preset that suits it, or the
instrument sound chosen in Pads), and where it goes: the whole chord track, the loop, or the section the
playhead is in. **Make it** puts it on a free track as a note clip you can edit in the piano roll;
**Try another** writes it again differently, in the same clip.

Or drag the **:: Drag it onto the timeline ::** strip to where the part should go: it's written on
that track, from the start of the bar you drop it in, following the chords there. Where still says
how far it runs: to the end of the chords, as long as the loop, or (This section) the section you
drop it in. A ghost shows where it will land. Fills drag the same way: drop them on the drum track
they're for.

| Part | Styles |
|---|---|
| Chords | **Held** (pads), **Pulse** and **Stabs** (keys), **Arp up** and **Arp up & down** (plucks). Each chord is voiced close to the last, so the voices move as little as they can |
| Bass | **Roots**, **Pulse** (8ths), **Octaves**, **Off-beat**, **Walking** (quarters that lead into each new chord a step away) and **Groove** (a syncopated pattern with the fifth and octave). Slash chords put their bass note in the bass |
| Melody | **Hook** (short and catchy), **Flowing** (moves more) and **Sparse** (room to breathe, or to sing). Short cells come back (A A B A), the strong beats land on chord tones, and each phrase ends on the root or third |
| Fills | **Snare roll**, **Build**, **Toms** and **Drop-out**, in the bar before each section or every 4 or 8 bars, a beat, half a bar or a whole bar long. Each fill is made from that bar of your own drum pattern and becomes a pattern of its own you can open in Drums |

**Theory** has three tabs. Everything you can hear in them has a **+** that adds it to the library.
The strip at the top of each tab sets which wave and length those sounds use. Adding the same thing
twice doesn't make a copy, and the Create button counts what you've added.

| Tab | What's there |
|---|---|
| Keys | The song's key (where the playhead is) and 12 scales and modes: the notes, the chords of the key (triads or 7ths, with Roman numerals) and 12 common progressions to play, add, or **Place** on the chord track |
| Chords | 19 chord types on the chosen root |
| Reference | The circle of fifths, intervals (with their just-intonation ratios), tempo maths (delay times in ms), and the frequency of every note |

**Dragging from Theory.** Chord rows in Chords, progression rows and the scale buttons and note
cells in Keys, the interval rows in Reference and the note cells on Reference's Notes page can all
be dragged. Drop one on a pad (with Pads open, or beside Theory) to make it that pad's sound; on the
**CHORDS** strip to put the chord at the bar under the pointer (a progression goes one chord a bar);
or on the timeline to make a clip on the track under the pointer, from that bar (a progression makes
one clip a bar). A seven-note scale can't become one sound — a sound holds six notes — so it says so
and isn't dropped; a single note, an interval or a five- or six-note scale works.

## Mixing

**Mixer** (or F3) has five pages, each one a job, with a line under the tabs saying what the open
page is for. **+ Add effect** sits under the tabs on every page, so adding one is never behind the
Track page: it adds to the edit target in the same way the Track page's rack does.

| Page | What's there |
|---|---|
| Levels | Every track's fader (in dB, with its meter), pan, mute and solo, then the buses, the master and the loudness. Drag a fader or use the wheel over it (half a dB a notch, Shift for a tenth); double-click puts it back to 0 dB. A fader whose volume is automated follows its lane. Click a name for its track, or a bus for its controls |
| Track | The track the next effect goes to. Volume, pan, a filter (low-, high- or band-pass with cutoff and resonance), 3-band EQ, drive, how much it ducks, its sends to the delay and reverb, its stereo width (0 mono to 2 twice as wide) and its own compressor (threshold, ratio, attack, release, makeup, and how hard it's working). Below them: the track's **Instrument sound**, its live controls (**Bend range** and the mod wheel), where it plays (its **Output**), its sends to your buses, its **effect rack** and its macros |
| Clips | Gain, pitch, fades and reverse for the selected clips, and a pitch bend drawn over them |
| Effects | The delay (in time with the tempo, 1/16 to 1/2 including dotted and triplet, feedback, tone, ping-pong), the reverb (size, damping), the sidechain (which track makes the others duck), and the master: **Off**, **Glue** or **Loud**, or set the compressor and the limiter's ceiling yourself, with a loudness meter |
| Buses | The Delay and Reverb buses and your own, each with a level, pan, mute and an effect rack |

**What an effect edits.** The Track page follows the edit target, shown at its top: *EFFECTS GO TO*.
When clips are selected, that is the track holding them; when notes are selected in the piano roll,
it is the track of the clip being edited; with nothing selected it is the selected track (click a
track's name in the timeline or Levels). Select clips on several tracks and the page shows the one
clicked last while rack additions go to every one of those tracks and strip/rack edits are mirrored
onto them; instruments and macro links stay with the shown track. The **Aim: track / Aim:
selection** button switches between the selection and the selected track, and the line under it
says exactly which track will change.

**The effect rack.** After a track's fixed strip comes a rack of up to eight effects, played in
order: **EQ** (low shelf, mid peak, high shelf), **Filter** (low-, high- or band-pass), **Drive**,
**Compressor**, **Delay** (in time with the tempo, with ping-pong), **Reverb**, **Chorus**, **Phaser**,
**Bitcrusher** and **Gate**. **+ Add an effect** puts one at the end; each has **On** to hear the sound
without it, arrows to move it earlier or later (drive then filter isn't filter then drive) and **x**
to take it out. Click a number to type it, or drag it.

**Plugins.** tinydaw hosts plugins in the CLAP and VST3 formats. It looks for them where they're
installed: `~/.clap`, `~/.vst3`, `/usr/lib/clap` and `/usr/lib/vst3` on Linux; `Common Files\CLAP` and
`Common Files\VST3` on Windows; and any folders in `CLAP_PATH` or `VST3_PATH`.

- **The Plugins page (Ctrl+4)** is the home for them: every plugin found is a row with its name,
  format (CLAP or VST3), vendor and whether this song uses it (its instrument sound, or a slot in a
  track's or bus's rack). **Scan for plugins** looks again in the folders above, so one installed
  while tinydaw runs shows up. A song's own plugins that aren't installed here are listed too,
  marked "not installed".
- **Rows are actions:** click a row to select it and see what it is (instrument or effect, format,
  maker) and its buttons. **Double-click** or **Use** puts an instrument on the selected track
  (the same one undoable step as the **Use** list) or adds an effect to its rack. Drag
  a row onto a track's name or lane to use it on that track. A plugin already on the selected track
  shows a mark and **Open** (its own window) and **Remove** (takes it off that track). The status
  line says what happened and where.
- **Finding one:** the search box looks in names, makers and formats; **All / Instruments /
  Effects** filter the list. Plugins are grouped under their maker; click the maker's heading to
  fold or open the group. The arrow keys move through the rows, **Enter** uses the selected one,
  and **Esc** clears the selection.
- **Effects** appear in the rack's list as **Plugin: name (CLAP)** or **(VST3)**.
- **Instrument sounds:** Mixer > Track > **Instrument sound** picks one for the track (a virtual
  instrument plugin, not your keyboard). It then plays the track's note clips instead of pitching a
  sound, and your MIDI input when it's the instrument track.
- **MIDI out:** the track's instrument menu also has **MIDI out...**. Choose an output port and
  channel 1-16; the track header then reads **MIDI: port, ch 3**. Its note clips send note on/off at
  their frames, and the piano roll, pads set to that track, and the live keyboard/MIDI input send
  their notes too. The port name and channel are saved with the song. A port that is not connected
  shows **(missing)** and the setting is kept; opening such a song says so on the status line.
  **All notes off** is sent on stop, on a jump or loop wrap, when the setting changes, and when the
  song closes, so no note hangs.
- **SoundFont / SFZ:** a track can also play an SF2 or SFZ file. The track's instrument menu has
  **SoundFont / SFZ...**; pick an SF2 and then a bank/program preset, or an SFZ. The header shows
  **SF2: preset** or **SFZ: file**, and the file is saved with the project (relative when it is
  beside the song). Note clips, the piano roll, pads, live keys, MIDI input, export and stems all
  play it. Missing files keep the setting and leave the track silent. The SF2 reader supports key
  and velocity zones, root/tune/scale, sample loops, envelopes, pan/level, choke groups and stereo
  links; its filter, modulation envelope and LFO generators are ignored. The SFZ reader covers
  region/group/global, key and velocity ranges, tuning, volume/pan, loop modes and points, offset,
  amplitude envelope, group/off_by and default_path; unknown opcodes are counted and named in the
  status line. Samples are decoded with libsndfile (WAV, FLAC, OGG).
- **In one step, from anywhere:** the Plugins page's **Use** list, a track's
  right-click menu, and the **Instrument sound** row in the Inspector all offer **Library sound**,
  **Synth**, and every instrument plugin found. Choosing one is one undoable step; **Use the library
  sound again** takes it back. The track header shows the name under the track (click it to open the
  plugin's own window), and the Inspector does too.
- **The piano roll hears it:** clicking, drawing or dragging notes on a note clip plays the clip
  track's plugin instrument or Synth, not the library sound. When that instrument is on the selected
  track, its detail box has **Draw notes**: it makes a note clip at the playhead's bar (or opens the
  clip already there) and opens the roll in one undo step.
- **Keep as sounds:** with an instrument chosen, Mixer > Track > **Keep as sounds** renders the notes
  from a low to a high note, every chosen number of semitones and at a chosen length, through the
  instrument with its current settings, offline. It becomes **one** library entry (the first note is
  the entry; the rest are hidden), and the instrument sound and pads play it by picking the nearest
  sampled note and pitching from it, so the plugin is not needed. A plugin's notes are kept as WAV
  files in Music/tinydaw/Sets; the Synth's are kept as recipes. Old builds open the first note (the
  set line is unknown to them). The Synth's **Save sound** menu has the same job as **A set of
  notes...**, for a track playing the built-in Synth.
- **Protected (Linux, CLAP and VST3):** a plugin's panel has a **Protected** switch. Off (the default)
  is the fast native path; on runs that instance in a child process of its own. The child has an
  audio thread that does only `process()` and a main thread for state, GUI, timers and idle work,
  so a slow state save or a busy window does not stop the sound. The main thread shows **Starting…**
  while the child opens or restarts, and the interface keeps running. Protected audio runs one
  scheduling lookahead behind: 2 blocks (512 frames, 10.7 ms) for a 256-frame device buffer, 3 for
  512, 5 for 1024; that latency is reported to delay compensation. If the audio thread stops for
  two seconds, or the main thread stops without a declared state/GUI call, tinydaw fades that
  track out, keeps the rest running, and shows **Plugin crashed** with **Restart plugin**. State
  save/load and GUI creation get 30 seconds before they count as a hang. The switch is saved with
  the plugin. Saving the song waits up to two seconds for a fresh protected state, then falls back
  to the last good one; autosave uses the last good state and only asks, so a slow plugin does not
  hold up the interface. A protected state load and window open are queued the same way. Export
  and bounce wait for the child instead of adding the block, and a protected export matches the
  native one. If a protected plugin crashes during an export, the export
  finishes with that track silent but the status line and command line say which plugin crashed
  and from which m:ss. Windows hides this switch until the next phase. A protected VST3 has no
  plugin-created child window yet (the native VST3 window needs an embedding parent); CLAP child
  windows are separate top-level windows.
- **Their own windows:** **Window** opens the plugin's own window, with all its controls. A protected
  plugin's window is a separate top-level window owned by its child process. Its settings
  also show as sliders in tinydaw (up to 64 of them).
- **Automation:** a track's macros can link to a plugin's settings (in **Links**), so a macro knob or
  its automation lane can move them.
- **Delay compensation:** a plugin that holds the sound back (a look-ahead limiter, say) has the other
  tracks wait for it, so everything stays in time. Export does the same.
- **Saving:** plugins and their settings are saved with the song. A song that uses a plugin this
  computer doesn't have still opens: an effect lets the sound through untouched and says which plugin
  it wants; an instrument says once, naming the plugin and its tracks, and those tracks play their
  library sound instead of silence.

**Buses.** A bus sums several tracks so they can be treated as one: set a track's **Output** to a bus
(Drums, say) and one fader, pan, mute and rack then works on all of them. Or keep a track going to
the master and **send** some of it to a bus, as you would to a reverb. **+ New bus** on the Buses page
makes one (up to eight in all); a bus can send to the delay and reverb too. The shared delay and
reverb are buses 1 and 2: every track's Delay and Reverb sends feed them, and their own racks come
after the echoes and the room, so a filter on the Reverb bus darkens just the reverb. Removing a bus
sends its tracks back to the master.

**Presets.** The Track page's **Preset** list sets a track's whole chain at once (filter, EQ, drive,
sends, duck, width, compressor and macros) while it keeps its name, level and pan: Clean, Warm tape,
Telephone, Wide pad, Pumping, Lo-fi crush, Filter sweep, Vocal, Punchy drums, Dub send, Dreamy
(chorus into reverb) and Bitcrushed. A preset includes the track's rack. **Save as**
keeps the chain as a preset of your own, listed as "Saved:" in every project (they're small files in
Music/tinydaw/Presets). The Effects page has the same for the shared delay (Slapback, Eighth echo,
Dotted 8th, Triplet bounce, Dub quarter, Long half) and reverb (Room, Plate, Hall, Cathedral, Dark
chamber).

**Macros.** Each track has four macro knobs, at the bottom of the Track page. A macro turns up to
four of the track's settings at once (any knob in its rack too), each between two values you choose: **Links** opens it, **+
Link** adds a setting (then pick which, and its From and To), and the knob sweeps them all together.
A linked setting follows its macro instead of its own box. Name a macro by typing in its box. Macros
can be automated (the track's A lane lists them by name), and they're saved with presets, so a preset
like Warm tape comes with a "Warmth" knob.

**Pitch bend.** Mixer > Clips draws a pitch curve over the selected clip: any clip, whether audio,
notes or drums. Drag across the curve to draw the pitch, from 12 semitones down to 12 up (24 once you
need it); hold Shift for whole semitones, right-click or Ctrl+drag to rub a bend out. Or start from
**Scoops** or **Fall-offs** (on each note of a note clip, or the clip's start or end), **Vibrato**,
**Rise** or **Dive** (an octave over the clip); **Flat** takes the bend away. Notes and drum hits
follow the curve as they play, slides included. For an audio clip, choose **Keep timing** (the
pitch moves and the clip stays in time: it's pitch-shifted when you let go, which suits single
voices and instruments best) or **Tape** (the speed moves with the pitch, like a tape or turntable).
The curve belongs to the clip: it moves, trims and splits with it, and copies share it until you
bend one of them.

**The mixing console** (the button at the top of Levels, or ☰ > Mixing console) is the expanded view:
it opens in its own window you can put anywhere, even another screen, and keeps the master strip
(Off / Glue / Loud, how hard it is working, the loudness and the master fader) on screen whatever
page it is on. Its pages are:

- **Channels**: a strip per track, side by side, with EQ, compressor, width and sends labelled,
  pan, a tall fader and meter, mute and solo, and an **FX** button to open that channel's whole rack;
  a strip per bus after them. Strips shrink to 128 px; when tracks and buses still do not fit, the
  bar along the bottom scrolls them (mouse wheel, Shift+wheel, or drag the bar) and a newly selected
  track scrolls into view. The header says so rather than promising that every strip is on screen at once.
- **Buses**: every bus, and the selected bus's level, pan, mute, sends and effect rack.
- **Racks**: the target track's whole channel (strip, instrument, output, rack and macros) with room
  for every knob. It is the Mixer's Track page, in the bigger window.
- **Effects**: the shared delay, reverb, sidechain and master controls, roomy.

The console opens on the page matching the Mixer pane (Levels to Channels, Track to Racks, Effects
to Effects, Buses to Buses) and then keeps its own page as you move around it, so switching the
inline pane does not yank the console away from what you are doing. Both views edit the same track,
bus and selection. Esc closes it.

Tracks with effects show `fx` under their name, and every track has a level meter. What you export
sounds exactly like what you hear, including the delay and reverb dying away after the last note.

## Playing live: pads and MIDI

**Pads** (or F2) has 16 pads, under **Play**; its other body is **Instrument sound** (the MIDI
input's sound). The heading beside the settings is the selected pad's number and name, so the page
does not repeat its own name. In its default bottom dock it keeps one compact toolbar above the
4x4 grid: **Rec**, **Quantize**, **Preset** and **Load**, **Fill** and **Clear**, with the pad
settings beside the grid when the dock is wide and below it (the page scrolls) when it is narrow.
Drag library sounds onto the pads, press **Fill** from the library, or pick a **Preset** to fill all
16 at once (Ctrl+Z puts the old pads back):

| Preset | What goes on the pads |
|---|---|
| Drum kit | The Beats style's kit: kick, snare, clap, hats and percussion, then toms, a ghost snare and tuned variations |
| Drums + chords | Eight drums, then the seven chords of the Theory key and the first one with a seventh |
| Chords of the key | The key's seven triads, its seven sevenths, then I up an octave and IV, held while you press |
| Scale notes | 16 notes of the Theory scale, climbing from the key note in the middle octave |
| Bass notes | The same, two octaves down, on the bass track |
| Beat loops | The Beats style's whole beat and its parts as loops, then other styles' beats |

- **Playing them:** keys 1-4, Q-R, A-F and Z-V (while the panel is open), a game-controller button,
  a MIDI note, or a click.
- **Modes:** **One-shot** plays to the end, **Hold** plays while you hold it, **Loop** starts and
  stops on each press.
- **All 16 on screen:** in the default bottom dock at 1280x720 the grid tiles shrink to 32 px so the
  fourth row is fully visible; the selected pad's settings scroll below it.
- **Note pads:** a pad can play a note on a track's Synth or instrument plugin instead of a library
  sound. Select the pad and press **Play a note on a track's instrument instead**, then choose the
  **Note** and the **Track**; it plays while held, and recording a take writes its notes into a note
  clip on that track. **Use a library sample instead** goes back. Old songs open as sample pads.
- **Rebinding:** select a pad, press **Learn input**, then press any key, controller button, stick,
  trigger, MIDI note or knob.
- **Pitch bend:** a MIDI pitch wheel, or a controller stick (the right stick's up/down to start
  with; choose another or turn it off in Settings > Input). It springs back to centre; **Bend
  range** on the Mixer's Track page sets how far it bends.
- **Instrument sound:** a MIDI input device (a keyboard or pad controller) plays a chosen sound at
  every pitch. On a piano keyboard, press **Stop MIDI input triggering pads** in Settings > Input so
  every key plays the instrument sound.
- **Controllers:** tinydaw reads a game controller as an Xbox-style pad, a Nintendo-style pad or an
  unknown controller, and prints the name and style in Settings > Input and on the status line. The
  pads, tips and Settings > Input's binding list use the names on the pad: A, B, X, Y, LB, RB, LT,
  RT, D-pad up, Start, Back or Select, L stick, R stick. Nintendo swaps A/B and X/Y; an unknown
  controller keeps numbered buttons. Old pad bindings still work as they did.
- **Layouts:** a layout is a named set of button-to-pad bindings for one controller model (its SDL
  GUID). Pads > **Controller layout** and Drums > **Controller layout** pick one, duplicate it,
  rename it, delete it or put it back to the model's default. The layout is applied when that
  controller connects, and kept in the settings folder, so unplugging and plugging it back in (or
  using two different controllers) brings each one's layout back. Select a pad, press **Learn
  input**, then press a controller button to change that pad's binding.
- **Recording:** press **Rec** (it starts the song, after a count-in if one is set) and play along.
  A timer runs beside the transport; when you stop, the take is on an open track (a new one if
  none is free). Pad hits become clips; MIDI keys become notes in a note clip you can edit in the
  piano roll, quantized to the Snap grid unless you turn that off beside **Rec**. One Ctrl+Z undoes a take.
- **Microphone / line inputs:** one audio interface may offer several inputs. Click a track's red
  dot to arm it, then press **Rec**; every armed track records its own take at the same time, from
  the same start, each as a WAV in Music/tinydaw/Recordings named with its track. Settings > Audio
  picks the interface, its gain, **Hear yourself** (use headphones) and the offset, which moves
  every take earlier to make up for the audio system's delay (automatic by default). Settings >
  Input shows one meter per channel; an armed track's dot shows the input chosen for it. Choose
  **Input 1**, **Input 2**, ... or a stereo pair **Inputs 1+2**, **3+4**, ... from **Record from**
  in the track's right-click menu or Mixer > Track; the default is Inputs 1+2. Two tracks may
  record the same input. Several interfaces at once are not supported. On Windows, Settings >
  Privacy > Microphone must allow apps to use it.

Controllers and MIDI devices are picked up when they're plugged in, even while tinydaw is running.
Pads play through their track's effects.

## Saving and exporting

**Finding a project.** **☰ > Open a project or example...** (Ctrl+O) shows your projects as cards: a picture of
the first 16 bars (each track's clips, the sections along the top), the tempo, key, length and track
count, when it was last changed, and its tags. **Recent** has the ones you opened or saved lately,
**My projects** everything in Music/tinydaw (and the folders in it), newest first, and **Examples** the
example songs. Type to search names and tags, click a tag at the top to see only projects with it, and
click a card to open it. **Tags** on a card adds words to find it by (lo-fi, demo, finished...); they're
kept in the project file. **Another file...** at the left opens one from anywhere with your system's
dialog; **Close** at the right edge leaves the browser.

Projects are small `.tdaw` files, saved in `Music/tinydaw` by default. They store how each sound was
made rather than the audio, so they open at full quality at any sample rate. Imported audio files
are linked, not copied; if one moves, its clips play silence until it's back.

Unsaved work is autosaved every 5 seconds while it is changing; a writer thread puts the snapshot
on disk, so a slow disk does not stop the window. After a crash, ☰ > **Recover unsaved work**
brings it back. Projects also open by dropping them on the window or naming them on the command line.

**If tinydaw closes unexpectedly.** tinydaw keeps a small marker while it is running and removes it
on a clean exit. If the marker is still there at the next start, the status line says so even when
there is no autosave to offer; if there is one, **File > Recover unsaved work** opens it. The
autosave can be up to 5 seconds old. If the window stops responding for ten seconds, a watchdog
also writes the latest snapshot and a small note with what the interface was doing; the next start
reports that too. A crash handler writes the latest in-memory snapshot to an emergency file using
only async-signal-safe calls, and the next start offers it like an autosave. A plugin can be run
**Protected** (Linux, CLAP) so a crash or hang takes only that plugin's track down; see the Plugins
section. VST3 plugins and the Windows build still run natively, so one of those that crashes takes
tinydaw with it. A
recording is written to a temporary file first: if the disk fills, the take is kept in memory, the
status line asks you to free space, and it retries saving; a short write never becomes a clip.
Autosave failures are shown once, not silently.

**Export** (Ctrl+E):

| Option | Choices |
|---|---|
| Format | WAV, AIFF, FLAC, OGG Vorbis, Opus, MP3 |
| Bit depth | 16-bit, 24-bit, 32-bit float (FLAC up to 24-bit; lossy formats have a quality setting instead) |
| Sample rate | The project's, or 44.1–192 kHz (Opus is always 48 kHz, MP3 at most 48 kHz) |
| Channels | Stereo or mono |
| Range | The whole song or the loop |
| Output | The mix, or one file per track |
| Level | As mixed, peaks at -1 or -0.1 dB, or a loudness: -14 LUFS (what streaming services play at) or -9 LUFS (loud), with peaks kept under -1 dB |
| Dither | For 16-bit files |

**Folder** and **File name** say where it goes. Type in either, or press **Choose...** for your
system's save dialog. The file is named after the project, or the date and time if it hasn't been
saved yet. Typing a name ending in `.mp3`, `.flac` and so on also picks that format. The dialog
warns before replacing a file, and the folder you choose is kept until you close tinydaw.

**MIDI files:** ☰ > **Import a MIDI file** (or drop a `.mid` on the window) brings each part in as a
note clip on its own track, from the bar at the playhead; an empty song takes the file's tempo and
time signatures. ☰ > **Export MIDI** writes every note clip, with the tempo map.

## Watching it: the visualizer

**Visual** (or F4) has a spectrum analyzer, a waveform, a stereo view (with a warning when left and
right would cancel in mono) and level meters with clip warnings.

**F11** starts a full-screen show with 17 scenes. Pick one in **Visual** (the Show list), or use
←/→ inside the show. With cycling on (Tab), they crossfade from one to the next every 24 seconds,
or however long you set.

- **Blobs:** a glowing blob for every track that's playing, in its colour, circling in time with the
  song, with a ring of spectrum bars and a ripple on every beat.
- **Sacred geometry:** the Flower of Life, Metatron's Cube, the Sri Yantra, the
  Platonic solids, golden-angle phyllotaxis, star polygons, a torus of circles and spirographs, each
  drawing itself in.
- **Shaders:** plasma, tunnel, fire, metaballs, a raymarched torus and sphere, a
  starfield, interference and Voronoi cells.

The music drives every scene: the bass makes the picture breathe, beats make it pulse, and louder
music draws it faster. Space plays and stops, the pad keys still work, and Esc leaves.

## The example songs

An empty project shows **Open an example** in the arrangement; it opens this Examples tab. Every
card also has a visible **Open** button (clicking the card works too).

| Song | What's in it |
|---|---|
| House: Late Train | 124 BPM, A minor. Four-on-the-floor patterns (intro, groove, build, drop) with ghost hats that come and go, an off-beat live-Synth bass and accented piano stabs with a tempo-synced filter LFO, a pad, a live-Synth pluck with a slow stereo pan answering the hook, and Lumi singing "Late train" with slides and fall-offs |
| Hip-hop: Rooftop Static | 90 BPM, C minor (Cm9, Abmaj7, Fm9, G7). Swung boom-bap with ghost notes, a sampled electric piano (the Tiny Electric SoundFont preset) and upright bass (SFZ) written from the chords, a flute answering in the hook with scoops, Kai singing the hook, drop-out fills, and the beat winding down like a tape stopping |
| Experimental: Tidal Clockwork | 108 BPM in 19-TET. Clockwork in 5/4, a tide in 7/8, a waltz in 6/8, then home in 4/4, and the key moving from D Dorian to F# Lydian and back. Sampled glass bells arpeggiated up and down from the chords, a live-Synth shimmer pad with two slow LFOs, a flute line with vibrato, ticking percussion that bends down as it runs out, and wind rising in pitch. The 19-TET is deliberate: the bell, pad and lead note parts are retuned through it, while the drone and wind are fixed-pitch 12-TET layers under them |
| Breakcore: Static Bloom | A half-time intro at 86 BPM, then 172 with chopped two-bar break patterns and rising stutter rolls, four bars of 7/8, and a faster run at 186. A live-Synth shimmer pad with a tempo-synced filter LFO, a live wobble reese, a sampled bell, a robot voice leaping an octave, and the Loud master |
| Rock: Paper Lanterns | 140 BPM, D major, and the last chorus a step up in E. Doubled live-Synth crunch guitars, palm-muted in the verse, a sampled picked bass written from the chords, a live-Synth lead with vibrato fade, tom fills into each section, and Aria singing the chorus |
| Trap: Midnight Hollow | 140 BPM, F minor, half-time. Two-bar drum patterns with hat bursts, triplet and thirty-second rolls, a live 808 whose mod envelope drops its pitch, the Tiny Bell SoundFont preset, an intro opening under a filter, and a talkbox tag that scoops and falls |
| Synthwave: Neon Coastline | 100 BPM, F# minor. A gated snare, a live-Synth bass with a synced filter LFO, live sixteenth arps with a pan LFO, a retro lead with delayed vibrato, a pad and bass pumping with the kick, a filter opening over the intro, and a talkbox singing the chorus |
| Techno: Concrete Hours | 130 BPM, G minor, pushed to 133 for the peak. Four-on-the-floor with a live-Synth rumble, a live stab every three sixteenths against the bar, a live acid line with a tempo-synced filter LFO, and a robot voice |
| Pop: Paper Planes | 118 BPM, C major. Sampled electric-piano verses and a live-Synth supersaw chorus over C - G - Am - F; live bass and pluck; Aria sings the verses and Lumi the chorus with Kai a third below, each line shaped with scoops, slides and fall-offs |
| Chiptune: Pixel Quest | 150 BPM, C major. A title screen, two levels (the second a whole step up), a boss fight in 3/4 at 170 and a victory jingle. Live pulse lead, fast live arpeggios and a live pulse bass jumping octaves, with noise drums |
| Lo-fi: Window Rain | 76 BPM, F major (Fmaj7, Em7, Dm9, Cmaj7). Lazy swung drums, sampled electric-piano keys with a tape wobble (a vibrato pitch curve), a sampled upright bass on the roots, a flute that barely speaks, rain and vinyl, and a slower fade at the end |
| Drum & Bass: Night Bus | 174 BPM, F minor. Two-step breaks with ghost snares, a sampled sub on the roots, a live wobble reese off the beat, a live pad with a slow pan LFO, a sampled bell hook, snare rolls into each section, and the sub diving at the drop's end |
| Jazz: Blue Lamp | 132 BPM swung, Bb major: ii-V-I-vi with a turnaround, then the last chorus up a minor third in Db. Ride, cross-stick and feathered kick, a sampled walking upright bass, the Tiny Electric SoundFont comping keys, and a flowing flute, all written from the changes |
| Ambient: Slow Tide | 70 BPM, E Lydian, in 5-limit just intonation. A live-Synth shimmer pad with very slow pan and pulse-width LFOs, sampled glass bells rising and falling, a choir singing a sparse line, a soft pulse, drones, wind that swells and settles in pitch, and a slower ebb at the end |
| Disco: Mirror Ball | 120 BPM, A minor (Am7, D9, Gmaj7, Cmaj7). Four on the floor with off-beat open hats, a sampled octave bass, sampled electric-piano stabs and held strings, a supersaw hook, builds into each section, and Lumi singing the chorus |
| Afrobeats: Golden Hour | 104 BPM, G major. A rolling kick and rim pattern with shakers, a sampled bass, the Tiny Electric SoundFont keys, plucks arpeggiating the chords, a vocal-like lead hook with scoops, and tom fills |

Every drum part is a pattern you can open in the Drums panel, the kits and keys have velocity
layers and round-robins, the sung lines have pitch curves, the parts are named on the arranger
strip, and the chords are on the chord track (Chiptune changes key three times). The newer songs (Hip-hop,
Rock, Experimental and the six after Chiptune) had their bass, chord and melody parts and their drum
fills written by Create > Parts, from the command line (`--part`, `--fills`). Each sets up the pads with its own sounds too.

Several remastered songs play a part on a **live Synth** track (its patch, LFOs and mod envelope
are in the song), and several use the small instrument set in `examples/sounds/`: three SFZ
instruments (electric piano, bell, plucked bass) and one SoundFont with two presets. The folder is
about 2.65 MB and travels with the Windows zip; the songs need nothing installed. Ambient is in
5-limit just intonation and Experimental's lines are written for 19-TET; the others stay in
12-TET. `examples/make_examples.py` writes the songs and `examples/sounds/`; the `--part` and
`--fills` calls fill the chord-derived parts before saving.

## Settings

- **Look:** Dark, Light, System (follows your desktop's dark/light setting), Windows XP, Frutiger
  Aero, Blender, Y2K (icy blue and silver, chrome bars, gel buttons), Technozen (white, matcha green, pale wood), Classic (grey 3D buttons, a navy title bar) or Hi-fi (dark charcoal, amber lights, brushed-metal bars); tooltips on or off; and the interface size (Automatic, or 100% to 200%, as far as
  the screen has room for).
- **Audio:** first the project's sample rate (44.1 to 192 kHz) and master volume, then the
  output device, the microphone input and its gain, hearing yourself, and the recording offset.
- **Project:** at the end of Settings > Audio, **Clips follow tempo changes** (on by default) and
  **Tuning**. Tuning starts at 12-TET (equal); the menu has built-in Just intonation, Pythagorean,
  quarter-comma meantone, 19-TET, 24-TET and 31-TET, plus **Load Scala file...** for a `.scl` and
  **Load keyboard mapping...** for a `.kbm`. A loaded scale is saved in the song (its parsed
  degrees, not a path), so it plays the same elsewhere. Without a `.kbm` the scale's 1/1 is on the
  song's key root (C4 for C); the A4 number is the reference for 12-TET only, and is not used to
  anchor other tunings. A `.kbm` can map keys to degrees, leave keys `x` silent, and name a
  reference note and frequency. In the piano roll the rows still show MIDI notes, with their scale
  degree beside them; a 19/24/31-TET lays the keys out one degree per MIDI key. Plugins and MIDI
  out still receive plain MIDI notes (they cannot be retuned without MPE or per-note pitch bend).
  The Singer, chord detection and Theory's note names remain 12-TET.
- **Input:** MIDI input devices and controllers, MIDI input options (play pads or the instrument
  sound), **Send MIDI clock** (24 ppqn, off by default), and which stick bends pitch.
- **Keys:** every shortcut.
- **About:** the version, where projects, pad bindings and autosaves are kept, and **Open settings
  folder** / **Open recordings folder** buttons that show those two folders in your file manager.

Your theme, interface size, output and input devices, metronome and pad bindings are remembered: in `~/.config/tinydaw/` on
Linux and `%APPDATA%\tinydaw` on Windows.

## Command line

```sh
./tinydaw song.tdaw                       # open a project
./tinydaw a.wav b.flac                    # start with these in the library
./tinydaw --demo                          # a two-bar beat to play with
./tinydaw --beat trap --export trap.wav   # render a genre beat (4 bars, its tempo and key)
./tinydaw song.tdaw --export song.flac --bits 24 --rate 96000
./tinydaw --demo --save demo.tdaw         # write a project without opening a window
./tinydaw song.tdaw --part "bass,style=Walking,sound=Upright bass" --fills "style=Build" --save song.tdaw
./tinydaw song.tdaw --scenes --save song.tdaw   # fill the session view: a scene for each section
                                          # write parts and fills from the chord track (as Create > Parts)
./tinydaw --version
```

`./tinydaw --help` lists every option.

## Limits

A song holds up to 64 tracks, and far more sounds, clips and notes than a song needs (16,384
sounds, 262,144 clips, about a million notes; imported audio is limited to two hours at the
file's rate and sixteen channels, and MIDI files to 64 tracks and two million notes). Recording uses one audio interface with several
inputs; two separate interfaces at once are not supported. Recording notes from the keyboard into a clip needs an instrument sound chosen,
even when a plugin plays the track. Plugins normally run inside tinydaw itself, so one that crashes
takes tinydaw with it. On Linux a CLAP or VST3 plugin can be **Protected** (one child per
instance, one 256-frame block of latency); Windows doesn't have this switch yet. A clip that spans a tempo change gets one time-stretch ratio for the whole clip, not a true
per-segment warp. Microtonal tuning changes pitched playback, not plugin/MIDI note numbers; the
Singer, chord detection and Theory's note names stay 12-TET. SF2 filter, modulation-envelope and LFO generators are ignored in this version. The drum patterns are approximations of each style, meant as a starting point,
and the Singer sounds synthetic.
