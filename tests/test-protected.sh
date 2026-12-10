#!/bin/sh
# Crash phase 3 smoke test: protected plugins stay isolated, hang/crash do not take tinydaw down,
# and the offline export through a protected instance is byte-identical to the native one.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
TMP=${TMPDIR:-/tmp}/tinydaw-protected-test-$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT INT TERM
export TMPDIR="$TMP" HOME="$TMP/home" XDG_CONFIG_HOME="$TMP/config" XDG_DATA_HOME="$TMP/data"
mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"
export CLAP_PATH="$ROOT/build"
export TINYDAW_SCAN_TIMEOUT_MS=2000

fail() { echo "FAIL: $*" >&2; exit 1; }
say() { printf '%s\n' "$*"; }

[ -x ./tinydaw ] || fail "build tinydaw first (make)"
[ -f build/tinydaw-protected.clap ] || fail "build the protected fixture first"

project() {
    id=$1; protected=$2; state=$3; file=$4
    {
        printf 'tinydaw-project 1\nsaved-by test title protected smoke\nrate 48000\nbpm 120\na4 440\nmaster 0.8\n'
        printf 'loop 0 0 0\nplayhead 0\ninstrument -1 60 0\n'
        printf 'plugin 0 %s tinydaw protected test\n' "$id"
        [ -n "$protected" ] && printf 'plugprotected 0 1\n'
        [ -n "$state" ] && printf 'plugstate 0 %s\n' "$state"
        printf 'track 0.8 0 0 Track\nrack 100 1 0 0 0 0 0 0\ntrackfx 0 0 1200 0.2 0 0 0 0 0 0 0\n'
        printf 'track 0.5 0 0 Other\n'
        printf 'sample gen 0\ngen 0 60 1 0.8 5 60 440 120\nend\n'
        printf 'clip 0 0 0 0 24000 0 0 0 1 60\nnote 1 60 0 24000 0.8\n'
        printf 'clip 0 1 0 0 24000 0 0 0 0 60\n'
    } > "$file"
}

say "selftest (includes the protected bridge tests)…"
./tinydaw --selftest > "$TMP/selftest.log" 2>&1 || { tail -20 "$TMP/selftest.log"; fail "selftest"; }
grep -q '^0 failed' "$TMP/selftest.log" || { tail -20 "$TMP/selftest.log"; fail "selftest reported failures"; }
say "  ok"

# The same state (gain -6.0206 dB) through native and protected must be byte-identical.
project org.tinydaw.protected-gain '' Z2FpbiAtNi4wMjA2 "$TMP/native.tdaw"
project org.tinydaw.protected-gain 1 Z2FpbiAtNi4wMjA2 "$TMP/protected.tdaw"
say "offline export: native vs protected…"
./tinydaw "$TMP/native.tdaw" --export "$TMP/native.wav" > "$TMP/native.log" 2>&1 || fail "native export"
./tinydaw "$TMP/protected.tdaw" --export "$TMP/protected.wav" > "$TMP/protected.log" 2>&1 || fail "protected export"
cmp "$TMP/native.wav" "$TMP/protected.wav" || fail "protected export differs from native"
say "  ok (identical)"

say "crash in process()…"
project org.tinydaw.protected-crash-process 1 '' "$TMP/crash.tdaw"
start=$(date +%s%N)
./tinydaw "$TMP/crash.tdaw" --export "$TMP/crash.wav" > "$TMP/crash.log" 2>&1 || fail "tinydaw died on a plugin crash"
end=$(date +%s%N)
python3 - "$TMP/crash.wav" <<'PY'
import sys, wave, struct
w = wave.open(sys.argv[1]); d = w.readframes(w.getnframes()); w.close()
peak = max((abs(x) for x in struct.unpack('<%dh' % (len(d) // 2), d)), default=0)
if not peak: raise SystemExit('the other track went silent too')
PY
grep -q 'crashed during export' "$TMP/crash.log" || fail "no export warning for the crashed plugin"
say "  ok (parent survived, warning printed, other track playing, $(( (end-start)/1000000 )) ms)"

say "hang in process()…"
project org.tinydaw.protected-hang-process 1 '' "$TMP/hang.tdaw"
start=$(date +%s%N)
timeout 15 ./tinydaw "$TMP/hang.tdaw" --export "$TMP/hang.wav" > "$TMP/hang.log" 2>&1 || fail "tinydaw did not survive a plugin hang"
end=$(date +%s%N)
say "  ok (parent survived, $(( (end-start)/1000000 )) ms)"

say "orphan check: kill -9 the parent…"
CLAP_PATH="$ROOT/build" TINYDAW_SCAN_TIMEOUT_MS=2000 TINYDAW_STRESS_ONLY='tinydaw protected gain:clap,tinydaw protected gain:clap' \
TINYDAW_STRESS_PROTECTED=1 TINYDAW_AUDIO_FRAMES=256 SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
./tinydaw --stress-plugins 30 > "$TMP/orphan.log" 2>&1 &
parent=$!
children=""
for _ in $(seq 1 150); do
    children=$(pgrep -P "$parent" 2>/dev/null || true)
    [ "$(printf '%s\n' "$children" | grep -c .)" -ge 2 ] && break
    sleep 0.1
done
nchild=$(printf '%s\n' "$children" | grep -c .)
[ "$nchild" -ge 2 ] || { kill -9 "$parent" 2>/dev/null || true; fail "orphan check: no protected children started"; }
kill -9 "$parent" 2>/dev/null || true
wait "$parent" 2>/dev/null || true
sleep 1
alive=0
for pid in $children; do kill -0 "$pid" 2>/dev/null && alive=$((alive + 1)); done
[ "$alive" -eq 0 ] || { for pid in $children; do kill -9 "$pid" 2>/dev/null || true; done; fail "orphan check: $alive protected child(ren) outlived the parent"; }
say "  ok ($nchild children died with the parent)"
say "all protected-plugin smoke checks passed"
