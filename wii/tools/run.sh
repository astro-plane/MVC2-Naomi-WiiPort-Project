#!/bin/bash
# Build, run in Dolphin, then print the end of the game's log from the SD card image (close Dolphin to see it).
cd "$(dirname "$0")/../.." || exit 1
git pull -q
cmake -S wii -B build-wii >/dev/null || exit 1
cmake --build build-wii 2>&1 | tail -3
[ -f build-wii/mvc2wii.dol ] || exit 1
/Applications/Dolphin.app/Contents/MacOS/Dolphin -b -e "$PWD/build-wii/mvc2wii.dol"
SD="$HOME/Library/Application Support/Dolphin/Wii/sd.raw"
hdiutil attach "$SD" -mountpoint /tmp/sdv -nobrowse >/dev/null && tail -${1:-30} /tmp/sdv/mvc2/mvc2.log
hdiutil detach /tmp/sdv >/dev/null
