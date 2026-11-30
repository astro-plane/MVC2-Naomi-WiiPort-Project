#!/bin/bash
# Hands-off run: build, run in Dolphin for N seconds (default 900) with Dolphin's frame dump on, quit it,
# then copy the video to ~/mvc2-wii/dump/ and the log to ~/mvc2-wii/last.log. Nobody has to watch.
cd "$(dirname "$0")/../.." || exit 1
SECS=${1:-900}
git pull -q
git -C upstream checkout . >/dev/null 2>&1
cmake -S wii -B build-wii >/dev/null || exit 1
cmake --build build-wii > /tmp/mvc2build.log 2>&1
if grep -q "FAILED:" /tmp/mvc2build.log; then grep -m1 -A25 "FAILED:" /tmp/mvc2build.log | cut -c1-300; echo "BUILD FAILED - not running Dolphin"; exit 1; fi
tail -1 /tmp/mvc2build.log
[ -f build-wii/mvc2wii.dol ] || exit 1
# loopfights = N (seconds per attract fight; FL=15 bash autorun.sh 300; default 0 = off): written into the SD image's config
FL=${FL:-0}
SD="$HOME/Library/Application Support/Dolphin/Wii/sd.raw"
mkdir -p /tmp/sdv
hdiutil attach "$SD" -mountpoint /tmp/sdv -nobrowse >/dev/null || exit 1
CFG=/tmp/sdv/mvc2/mvc2.cfg
grep -v "^loopfights" "$CFG" > /tmp/mvc2.cfg.new; [ "$FL" != 0 ] \&\& echo "loopfights = $FL" >> /tmp/mvc2.cfg.new; cp /tmp/mvc2.cfg.new "$CFG"
grep loopfights "$CFG"
hdiutil detach /tmp/sdv >/dev/null
DUMP="$HOME/Library/Application Support/Dolphin/Dump/Frames"
mkdir -p "$DUMP" "$HOME/mvc2-wii/dump"
touch /tmp/mvc2.start
/Applications/Dolphin.app/Contents/MacOS/Dolphin -e "$PWD/build-wii/mvc2wii.dol" \
    -C Dolphin.Movie.DumpFrames=True -C Dolphin.Movie.DumpFramesSilent=True -C Dolphin.Interface.ConfirmStop=False &
DPID=$!
sleep "$SECS"
osascript -e 'tell application "Dolphin" to quit' >/dev/null 2>&1
sleep 8
kill "$DPID" >/dev/null 2>&1
wait "$DPID" 2>/dev/null
sleep 2
N=0
while IFS= read -r f; do
  cp "$f" "$HOME/mvc2-wii/dump/" && N=$((N+1))
done < <(find "$DUMP" -type f -newer /tmp/mvc2.start 2>/dev/null)
echo "frame dump files copied: $N"
ls -la "$HOME/mvc2-wii/dump" | tail -5
bash "$PWD/wii/tools/grablog.sh"
