# tdaw-random

A random-song generator for **tinydaw**, in C, with a small window of its own.

It is a program of its own: it does not use tinydaw's code.  It writes ordinary
tinydaw projects in which every sound is stored as a recipe (a tone, a chord, a drum
loop), so a generated song opens in tinydaw with its notes, chords, drum loops,
sections and mixer all editable.  tinydaw's **Create > Random song...** runs it.

## Build and check

```sh
make -C tools          # tools/tdaw-random-c: a C11 compiler, libc and libm
make -C tools gui      # tools/tdaw-random-gui: also SDL2 and SDL2_ttf
make -C tools test     # the checks, with a sanitizer build
make -C tools test-gui # the window's checks, without a screen
```

`make -C tools test` builds the program and an address/undefined-behaviour
sanitizer build, then checks every style, byte-for-byte determinism, the argument
errors, and, when tinydaw is found (`TINYDAW=path/to/tinydaw`), that every style
exports through it without an error line.  With `python3` it also measures how
different 20 songs of each style are (`tools/variety.py`, below).

## Make a song

```sh
tools/tdaw-random-c                          # a random style, 32 bars
tools/tdaw-random-c --play                   # make one and hear it right away
tools/tdaw-random-c -g house -s 42 -o house.tdaw
tools/tdaw-random-c -g lofi --key "A minor" --bpm 78 --title "Rain on the Bus"
```

Options: `-g/--genre`, `-s/--seed`, `-b/--bars` (8 to 256, a multiple of 4),
`-o/--out`, `--bpm`, `--key "A minor"`, `--title`, `--play`, `--wav OUT.wav`.
The seed is printed; the same seed and options always write the same bytes.
`tdaw-random-c genres` lists the styles and scales.

## Play a `.tdaw` file

```sh
tools/tdaw-random-c play song.tdaw                       # render and play it
tools/tdaw-random-c play song.tdaw --wav out.wav --no-play   # render only
```

Playing and `--wav` render with tinydaw's own engine, `tinydaw FILE --export
OUT.wav` (from `$TINYDAW`, else a `tinydaw` beside the program, else `PATH`), then
play the WAV with the first of `paplay`, `pw-play`, `aplay`, `ffplay` or `mpv` that
exists.  If tinydaw is not found the program says so in one line and exits non-zero.

## The window

`tools/tdaw-random-gui`: pick a style and a length, press Generate, then Play,
Stop or Open in tinydaw on a song in the list.  Songs go to `~/Music/tdaw-random`,
or the folder given as its argument.  The window runs `tdaw-random-c` beside it
for the work.

## What a song contains

- A key and scale, a chord track (so **Theory** and **Create > Parts** work), named
  sections and a tempo.
- Five tracks: Drums, Bass, Chords, Lead and Arp, with pans, filters, delay and
  reverb sends.  Bass, lead and arp are **note clips**, so they open in the piano roll.
- Eleven styles: ambient, chiptune, disco, dnb, hiphop, house, lofi, rock,
  synthwave, techno and trap.

## How it works

The sources are `tdaw-random.c` (command line and playback), `tdaw-project.c`
(songs and the `.tdaw` writer) and `tdaw-compose.c` (styles, drum feels and the
composer), with `tdaw-random.h` between them.  It uses its own small PRNG (PCG32).

Each song draws, from its style:

- its sounds: bass, lead, arp and pad waves from the style's palette, one of three
  envelopes for each, and its filter cut, sends, drive and pans;
- one of three arrangements for its length (intro, groove, drop, break, final,
  outro in different orders and lengths);
- one of the style's 7-8 chord progressions, and another for a Break;
- one of the style's three bass patterns, an arp rate and direction, and its own
  drum kit and ghost kick;
- a lead **motif** of one or two bars.  Every Drop and Final plays it in phrases of
  four: the motif from the chord's root, its answer (upside down), the motif again,
  and the motif with a changed last bar, so the song has a tune of its own.

It then voices the chords with smooth voice leading and writes the parts.

`tools/variety.py FOLDER STYLE...` measures how different the songs in a folder are:
distinct sound sets, arrangements, progressions, bass and arp rhythms and drum sets,
and how often the lead's opening comes back.

## License

MIT, like tinydaw.
