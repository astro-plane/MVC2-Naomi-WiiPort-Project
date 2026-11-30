#!/bin/bash
# Build, run in Dolphin, then print the end of the game's log from the SD card image (close Dolphin to see it).
cd "$(dirname "$0")/../.." || exit 1
git pull -q
git -C upstream checkout . >/dev/null 2>&1
grep -q "CMAKE_TOOLCHAIN_FILE:FILEPATH=/opt" build-wii/CMakeCache.txt 2>/dev/null || rm -rf build-wii
cmake -S wii -B build-wii -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/devkitPPC.cmake >/dev/null || exit 1
cmake --build build-wii > /tmp/mvc2build.log 2>&1
if grep -q "FAILED:" /tmp/mvc2build.log; then grep -m1 -A25 "FAILED:" /tmp/mvc2build.log | cut -c1-300; echo "BUILD FAILED - not running Dolphin"; exit 1; fi
tail -1 /tmp/mvc2build.log
[ -f build-wii/mvc2wii.dol ] || exit 1
trap "" INT
/Applications/Dolphin.app/Contents/MacOS/Dolphin -e "$PWD/build-wii/mvc2wii.dol"
SD="$HOME/Library/Application Support/Dolphin/Wii/sd.raw"
hdiutil attach "$SD" -mountpoint /tmp/sdv -nobrowse >/dev/null && tail -${1:-30} /tmp/sdv/mvc2/mvc2.log
hdiutil detach /tmp/sdv >/dev/null
