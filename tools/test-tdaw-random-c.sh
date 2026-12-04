#!/bin/sh
# SPDX-License-Identifier: MIT
# Checks for tools/tdaw-random.c.  Run with: make -C tools test
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
bin=$here/tdaw-random-c
san=$here/tdaw-random-c-san
styles="ambient chiptune disco dnb hiphop house lofi rock synthwave techno trap"

tmp=$(mktemp -d "$here/.test-tmp.XXXXXX") || {
    echo "test: cannot make a temporary folder under $here" >&2
    exit 1
}
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT HUP INT TERM

count=0
skipped=
ok() {
    count=$((count + 1))
    printf 'ok %d - %s\n' "$count" "$1"
}
fail() {
    printf 'FAIL: %s\n' "$1" >&2
    exit 1
}

# Run the generator, keeping stdout and stderr for the caller.
gen() {
    "$bin" "$@" >"$tmp/out" 2>"$tmp/err"
}
gen_san() {
    ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
        "$san" "$@" >"$tmp/san.out" 2>"$tmp/san.err"
}
san_clean() {
    if grep -Eq 'AddressSanitizer|LeakSanitizer|runtime error:' "$tmp/san.err"; then
        cat "$tmp/san.err" >&2
        fail "$1: sanitizer report"
    fi
}
expect_failure() {
    desc=$1
    shift
    if gen "$@"; then
        fail "$desc: command succeeded"
    fi
}

[ -x "$bin" ] || fail "missing $bin (run make -C tools)"
[ -x "$san" ] || fail "missing $san (run make -C tools)"

# The style list and scale list.
gen genres || fail "genres failed"
for g in $styles; do
    grep -q "  $g " "$tmp/out" || fail "genres is missing $g"
done
grep -q '^scales: ' "$tmp/out" || fail "genres has no scale list"
ok "genres lists the eleven styles and the scales"

# Every style makes a project with the expected parts.
for g in $styles; do
    gen -g "$g" -s 11 -b 16 -o "$tmp/$g.tdaw" || fail "$g: generation failed"
    head -n 1 "$tmp/$g.tdaw" | grep -qx 'tinydaw-project 1' || fail "$g: bad header"
    [ "$(grep -c '^track ' "$tmp/$g.tdaw")" -eq 5 ] || fail "$g: not five tracks"
    [ "$(grep -c '^section ' "$tmp/$g.tdaw")" -ge 3 ] || fail "$g: no sections"
    [ "$(grep -c '^harmony ' "$tmp/$g.tdaw")" -gt 0 ] || fail "$g: no chord track"
    grep -q '^track .* Chords$' "$tmp/$g.tdaw" || fail "$g: no Chords track"
    [ "$(grep -c '^sample ' "$tmp/$g.tdaw")" -gt 0 ] || fail "$g: no sounds"
    [ "$(grep -c '^clip ' "$tmp/$g.tdaw")" -gt 0 ] || fail "$g: no clips"
    [ "$(grep -c '^note ' "$tmp/$g.tdaw")" -gt 0 ] || fail "$g: no notes"
done
ok "all eleven styles generate five tracks, sections, chords, clips and notes"

# Same seed and options write the same bytes; a different seed does not.
gen -g trap -s 1234 -b 16 -o "$tmp/seed-a.tdaw" || fail "seed run A failed"
gen -g trap -s 1234 -b 16 -o "$tmp/seed-b.tdaw" || fail "seed run B failed"
cmp -s "$tmp/seed-a.tdaw" "$tmp/seed-b.tdaw" || fail "same seed wrote different bytes"
ok "the same seed and options write the same bytes"
gen -g trap -s 1235 -b 16 -o "$tmp/seed-c.tdaw" || fail "seed run C failed"
if cmp -s "$tmp/seed-a.tdaw" "$tmp/seed-c.tdaw"; then
    fail "different seeds wrote the same bytes"
fi
ok "a different seed writes a different song"

# The bar limits.
gen -g house -s 1 -b 8 -o "$tmp/bars8.tdaw" || fail "8 bars was refused"
gen -g house -s 1 -b 256 -o "$tmp/bars256.tdaw" || fail "256 bars was refused"
ok "8 and 256 bars are accepted"
for b in 0 4 10 257 260; do
    expect_failure "$b bars" -g house -s 1 -b "$b" -o "$tmp/bad.tdaw"
    grep -q 'multiple of 4, from 8 to 256' "$tmp/err" || fail "$b bars: wrong message"
done
ok "bars outside 8..256 or not a multiple of 4 are refused"

# Keys.
gen -g techno -s 3 -b 12 --bpm 101 --key 'A minor' --title 'A Title' \
    -o "$tmp/key.tdaw" || fail "'A minor' was refused"
grep -qx 'key 9 1' "$tmp/key.tdaw" || fail "'A minor' did not write key 9 1"
grep -qx 'title A Title' "$tmp/key.tdaw" || fail "the title was not written"
grep -qx 'bpm 101' "$tmp/key.tdaw" || fail "the tempo was not written"
gen -g techno -s 3 -b 12 --key 'F# dorian' -o "$tmp/key2.tdaw" || fail "'F# dorian' was refused"
grep -qx 'key 6 4' "$tmp/key2.tdaw" || fail "'F# dorian' did not write key 6 4"
gen -g house -s 1 -b 8 --key 'Eb minor' -o "$tmp/flat.tdaw" || fail "'Eb minor' was refused"
grep -qx 'key 3 1' "$tmp/flat.tdaw" || fail "'Eb minor' did not write key 3 1"
gen -g house -s 1 -b 8 --key 'Bb major' -o "$tmp/flat.tdaw" || fail "'Bb major' was refused"
grep -qx 'key 10 0' "$tmp/flat.tdaw" || fail "'Bb major' did not write key 10 0"
gen -g house -s 1 -b 8 --key 'Db major' -o "$tmp/flat.tdaw" || fail "'Db major' was refused"
grep -qx 'key 1 0' "$tmp/flat.tdaw" || fail "'Db major' did not write key 1 0"
gen -g house -s 1 -b 8 --key 'eb minor' -o "$tmp/flat.tdaw" || fail "lowercase 'eb minor' was refused"
grep -qx 'key 3 1' "$tmp/flat.tdaw" || fail "lowercase 'eb minor' did not write key 3 1"
ok "'A minor', 'F# dorian', flats (Eb, Bb, Db) and lowercase eb reach the project"
expect_failure "bad key" -g house -s 1 -b 8 --key 'H major' -o "$tmp/bad.tdaw"
grep -q 'wants something like' "$tmp/err" || fail "bad key: wrong message"
expect_failure "bad scale" -g house -s 1 -b 8 --key 'A bogus' -o "$tmp/bad.tdaw"
grep -q 'unknown scale' "$tmp/err" || fail "bad scale: wrong message"
ok "a bad key is refused with a clear message"

# Bad options and values.
if gen --bogus; then fail "--bogus was accepted"; else st=$?; fi
[ "$st" -eq 2 ] || fail "--bogus exited $st, wanted 2"
grep -q '^usage: ' "$tmp/err" || fail "--bogus printed no usage line"
if gen -Z; then fail "-Z was accepted"; else st=$?; fi
[ "$st" -eq 2 ] || fail "-Z exited $st, wanted 2"
grep -q '^usage: ' "$tmp/err" || fail "-Z printed no usage line"
expect_failure "bad bpm" -g house -s 1 -b 8 --bpm 19 -o "$tmp/bad.tdaw"
grep -q 'between 20 and 999' "$tmp/err" || fail "bad bpm: wrong message"
expect_failure "bad genre" -g polka -s 1 -b 8 -o "$tmp/bad.tdaw"
grep -q 'unknown genre' "$tmp/err" || fail "bad genre: wrong message"
ok "a bad option exits non-zero with a usage line"

# The whole generator under AddressSanitizer and UndefinedBehaviorSanitizer.
for g in $styles; do
    gen_san -g "$g" -s 11 -b 16 -o "$tmp/san-$g.tdaw" || {
        cat "$tmp/san.err" >&2
        fail "$g: sanitizer build failed"
    }
    san_clean "$g"
done
ok "the sanitizer build generates every style without a report"

gen_san -g trap -s 99 -b 16 -o "$tmp/san-a.tdaw" || fail "sanitizer seed A failed"
gen_san -g trap -s 99 -b 16 -o "$tmp/san-b.tdaw" || fail "sanitizer seed B failed"
san_clean "sanitizer seed A"
san_clean "sanitizer seed B"
cmp -s "$tmp/san-a.tdaw" "$tmp/san-b.tdaw" || fail "sanitizer build is not deterministic"
ok "the sanitizer build is deterministic"

if gen_san -g house -s 1 -b 10 -o "$tmp/bad.tdaw"; then fail "sanitizer accepted 10 bars"; fi
san_clean "sanitizer bad bars"
if gen_san --bogus; then fail "sanitizer accepted --bogus"; fi
san_clean "sanitizer bad option"
if gen_san -g house -s 1 -b 8 --key 'A bogus' -o "$tmp/bad.tdaw"; then
    fail "sanitizer accepted a bad scale"
fi
san_clean "sanitizer bad scale"
ok "the sanitizer build stays clean on error paths"

# Rendering through tinydaw, headless.
tinydaw=
if [ -n "${TINYDAW:-}" ] && [ -x "${TINYDAW}" ]; then
    tinydaw=$TINYDAW
elif command -v tinydaw >/dev/null 2>&1; then
    tinydaw=$(command -v tinydaw)
fi
mkdir -p "$tmp/home" "$tmp/cfg" "$tmp/data" "$tmp/tiny"
if [ -n "$tinydaw" ]; then
    for g in $styles; do
        export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
        export HOME="$tmp/home" XDG_CONFIG_HOME="$tmp/cfg" XDG_DATA_HOME="$tmp/data"
        "$tinydaw" "$tmp/$g.tdaw" --export "$tmp/tiny/$g.wav" \
            >"$tmp/tiny/$g.out" 2>&1 || {
            cat "$tmp/tiny/$g.out" >&2
            fail "$g: tinydaw could not export"
        }
        [ -s "$tmp/tiny/$g.wav" ] || fail "$g: tinydaw wrote no WAV"
        head -c 4 "$tmp/tiny/$g.wav" | grep -q 'RIFF' || fail "$g: not a WAV"
        if grep -Eqi 'error|failed|cannot|can.t' "$tmp/tiny/$g.out"; then
            cat "$tmp/tiny/$g.out" >&2
            fail "$g: tinydaw printed an error line"
        fi
    done
    ok "tinydaw opens and exports every style without an error line"

    # Each player must get its own arguments, counted by its NULL terminator.
    mkdir -p "$tmp/players" "$tmp/tmp"
    for p in paplay pw-play aplay ffplay mpv; do
        mkdir -p "$tmp/players/$p"
        cat > "$tmp/players/$p/$p" <<'STUB'
#!/bin/sh
printf '%s\n' "$0" > "$ARGS_LOG"
for a in "$@"; do printf '%s\n' "$a" >> "$ARGS_LOG"; done
STUB
        chmod +x "$tmp/players/$p/$p"
        log="$tmp/players/$p.args"
        rm -f "$log"
        ARGS_LOG="$log" PATH="$tmp/players/$p" TINYDAW="$tinydaw" TMPDIR="$tmp/tmp" \
            "$bin" -g ambient -s 2 -b 8 -o "$tmp/player-$p.tdaw" --play \
            >"$tmp/player-$p.out" 2>"$tmp/player-$p.err" || {
            cat "$tmp/player-$p.err" >&2
            fail "$p: --play failed"
        }
        [ -s "$log" ] || fail "$p: the player was not run"
        case "$(sed -n '1p' "$log")" in
            */"$p") ;;
            *) fail "$p: wrong program in the argument list" ;;
        esac
        n=$(wc -l < "$log")
        case "$(sed -n "${n}p" "$log")" in
            *.wav) ;;
            *) fail "$p: the WAV is not the last argument" ;;
        esac
        case "$p" in
            paplay|pw-play) : > "$tmp/players/expected" ;;
            aplay) printf '%s\n' "-q" > "$tmp/players/expected" ;;
            ffplay) printf '%s\n' "-nodisp" "-autoexit" "-loglevel" "quiet" > "$tmp/players/expected" ;;
            mpv) printf '%s\n' "--no-video" "--really-quiet" > "$tmp/players/expected" ;;
        esac
        if [ "$n" -le 2 ]; then
            : > "$tmp/players/actual"
        else
            sed -n "2,$((n - 1))p" "$log" > "$tmp/players/actual"
        fi
        cmp -s "$tmp/players/expected" "$tmp/players/actual" || {
            echo "expected:" >&2
            cat "$tmp/players/expected" >&2
            echo "got:" >&2
            cat "$tmp/players/actual" >&2
            fail "$p: wrong arguments"
        }
    done
    ok "each player gets its own argument list (ffplay's four flags included)"

    gen_san -g ambient -s 2 -b 8 -o "$tmp/san-render.tdaw" || fail "sanitizer render generation failed"
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
    HOME="$tmp/home" XDG_CONFIG_HOME="$tmp/cfg" XDG_DATA_HOME="$tmp/data" \
        "$tinydaw" "$tmp/san-render.tdaw" --export "$tmp/san-render.wav" \
        >"$tmp/san-render.out" 2>&1 || fail "sanitizer render: tinydaw failed"
    head -c 4 "$tmp/san-render.wav" | grep -q 'RIFF' || fail "sanitizer render: not a WAV"
    san_clean "sanitizer render"
    ok "the sanitizer build renders through tinydaw without a report"
else
    skipped="${skipped}tinydaw exports; "
    printf 'skip - tinydaw is not installed or TINYDAW is not set\n'
fi

# Against the Python version: five tracks and some notes over 20 seeds.  Sections and
# note counts no longer match: the C version picks its arrangement, bass and arp per song.
if command -v python3 >/dev/null 2>&1; then
    mkdir -p "$tmp/avg"
    for g in house lofi chiptune; do
        s=1
        while [ "$s" -le 20 ]; do
            python3 "$here/tdaw-random" -g "$g" -s "$s" -b 16 \
                -o "$tmp/avg/py-$g-$s.tdaw" >"$tmp/avg/py-$g-$s.out" 2>&1 \
                || fail "$g seed $s: Python generation failed"
            "$bin" -g "$g" -s "$s" -b 16 -o "$tmp/avg/c-$g-$s.tdaw" \
                >"$tmp/avg/c-$g-$s.out" 2>&1 || fail "$g seed $s: C generation failed"
            s=$((s + 1))
        done
    done
    python3 - "$tmp/avg" <<'PY' || exit 1
import sys

def counts(path):
    c = {"track": 0, "section": 0, "harmony": 0, "sample": 0, "clip": 0, "note": 0}
    with open(path, encoding="utf-8") as f:
        for line in f:
            word = line.split(" ", 1)[0]
            if word in c:
                c[word] += 1
    return c

root = sys.argv[1]
for genre in ("house", "lofi", "chiptune"):
    c_notes = p_notes = 0
    for seed in range(1, 21):
        a = counts(f"{root}/py-{genre}-{seed}.tdaw")
        b = counts(f"{root}/c-{genre}-{seed}.tdaw")
        if a["track"] != b["track"] or a["track"] != 5:
            sys.exit(f"{genre} seed {seed}: tracks differ: Python {a['track']}, C {b['track']}")
        if a["harmony"] < 1 or b["harmony"] < 1:
            sys.exit(f"{genre} seed {seed}: no chord track")
        if a["note"] < 1 or b["note"] < 1:
            sys.exit(f"{genre} seed {seed}: no notes")
        c_notes += b["note"]
        p_notes += a["note"]
    print(f"  {genre}: tracks 5, 20-seed notes C {c_notes / 20:.1f} / "
          f"Python {p_notes / 20:.1f}")
PY
    ok "C and Python both write 5 tracks and notes over 20 seeds"

    # Songs of one style differ: 20 seeds of each, 32 bars.
    mkdir -p "$tmp/variety"
    for g in $styles; do
        s=1
        while [ "$s" -le 20 ]; do
            "$bin" -g "$g" -s "$s" -b 32 -o "$tmp/variety/$g-$s.tdaw" >/dev/null 2>&1 \
                || fail "$g seed $s: generation failed"
            s=$((s + 1))
        done
    done
    python3 "$here/variety.py" "$tmp/variety" $styles > "$tmp/variety.out" \
        || fail "variety: the measure failed"
    sed '$d' "$tmp/variety.out"
    for f in $(tail -n 1 "$tmp/variety.out"); do
        # style:sounds:arrangements:progressions:bass:arp:drums:motif-back:leads
        set -- $(printf '%s\n' "$f" | tr ':' ' ')
        g=$1
        # every song has its own sounds; all three arrangements turn up; a style has
        # 7-8 progressions; bass rhythms are a floor (pulse and octave share steps)
        [ "$2" -ge 15 ] || fail "$g: only $2 sound sets in 20 songs"
        [ "$3" -ge 3 ] || fail "$g: only $3 arrangements in 20 songs"
        [ "$4" -ge 7 ] || fail "$g: only $4 progressions in 20 songs"
        [ "$5" -ge 2 ] || fail "$g: only $5 bass rhythms in 20 songs"
        [ "$7" -ge 10 ] || fail "$g: only $7 drum sets in 20 songs"
        [ "$9" -ge 5 ] || fail "$g: a lead in two sections in only $9 songs"
        [ "$8" -eq "$9" ] || fail "$g: the motif comes back in $8 of $9 songs"
    done
    ok "20 songs of each style: own sounds, 3 arrangements, 7+ progressions, the motif comes back"
else
    skipped="${skipped}Python comparison; "
    printf 'skip - python3 is not installed\n'
fi


printf '\n%d checks passed' "$count"
if [ -n "$skipped" ]; then
    printf ' (%sskipped)' "$skipped"
fi
printf '\n'
