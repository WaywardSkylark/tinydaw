#!/bin/sh
# make windows-test: the Windows build's full self-test on a real Windows PC, over SSH.
# Builds and packages it here (make windows, win/package.py), copies the zip and the test plugins to the PC,
# runs tinydaw.exe --selftest there and prints what failed. Exits non-zero if anything did.
#   WINTEST_HOST   the PC's ssh name (default: lenovo); its SSH shell must be PowerShell, and someone must be
#                  logged in only for the optional screenshot.
#   WINTEST_DIR    where on the PC (default: tinydaw-test, in the user's home folder)
set -e
cd "$(dirname "$0")/.."
host=${WINTEST_HOST:-lenovo}
dir=${WINTEST_DIR:-tinydaw-test}
version=$(cat VERSION)
name=tinydaw-$version-windows-x64

python3 -I win/package.py > /dev/null
plugins=$(mktemp -d)
cp -r win/build/tinydaw-test.clap win/build/tinydaw-crash.clap win/build/tinydaw-hang.clap win/build/tinydaw-protected.clap win/build/tinydaw-test.vst3 "$plugins/"

echo "windows-test: copying $name to $host:$dir"
ssh -o BatchMode=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=4 "$host" "if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }; New-Item -ItemType Directory $dir | Out-Null" 2>/dev/null
scp -q -o BatchMode=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=4 "win/dist/$name.zip" "$host:$dir/"
ssh -o BatchMode=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=4 "$host" "Expand-Archive -Force $dir\\$name.zip $dir; New-Item -ItemType Directory $dir\\$name\\build | Out-Null" 2>/dev/null
scp -q -o BatchMode=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=4 -r "$plugins"/* "$host:$dir/$name/build/"
scp -q -o BatchMode=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=4 win/test-protected.ps1 "$host:$dir/$name/"
rm -rf "$plugins"

echo "windows-test: running the self-test on $host"
log=$(mktemp)
ssh -o BatchMode=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=4 "$host" "cd $dir\\$name; cmd /c 'tinydaw.exe --selftest > selftest.txt 2>&1'; Get-Content selftest.txt" 2>/dev/null | tr -d '\r' > "$log" || true
passed=$(grep -c '^  pass' "$log" || true)
grep '^  FAIL' "$log" || true
summary=$(grep -E '^[0-9]+ failed$' "$log" | tail -1)
echo "windows-test: $passed checks passed on $host; ${summary:-no summary (it may have crashed): see the log}"
cp "$log" win/selftest-windows.log
rm -f "$log"
echo "windows-test: full log in win/selftest-windows.log"
[ "$summary" = "0 failed" ]

echo "windows-test: protected plugin smoke test"
pslog=$(mktemp)
psraw=$(mktemp)
ssh -o BatchMode=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=4 "$host" \
    "cd $dir\\$name; powershell -NoProfile -ExecutionPolicy Bypass -File test-protected.ps1" 2>/dev/null > "$psraw"
psrc=$?
tr -d '\r' < "$psraw" > "$pslog"
cat "$pslog"
rm -f "$pslog" "$psraw"
[ "$psrc" -eq 0 ] || { echo "windows-test: protected smoke test failed"; exit 1; }

