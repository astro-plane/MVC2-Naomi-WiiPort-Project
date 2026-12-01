#!/bin/bash
# Build for a real Wii: makes ~/mvc2-wii/wii-sd/apps/mvc2/{boot.dol,meta.xml} (separate from the Dolphin build),
# and copies it to the SD card "WII SD" if that is plugged in. Does not start Dolphin.
cd "$(dirname "$0")/../.." || exit 1
git pull -q
git -C upstream checkout . >/dev/null 2>&1
grep -q "CMAKE_TOOLCHAIN_FILE:FILEPATH=/opt" build-wii-real/CMakeCache.txt 2>/dev/null || rm -rf build-wii-real
cmake -S wii -B build-wii-real -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/devkitPPC.cmake -DWII_PROFILE=${WII_PROFILE:-OFF} >/dev/null || exit 1
cmake --build build-wii-real > /tmp/mvc2build-real.log 2>&1
if grep -q "FAILED:" /tmp/mvc2build-real.log; then grep -m1 -A25 "FAILED:" /tmp/mvc2build-real.log | cut -c1-300; echo "BUILD FAILED"; exit 1; fi
tail -1 /tmp/mvc2build-real.log
[ -f build-wii-real/mvc2wii.dol ] || { echo "no .dol made"; exit 1; }
OUT="$HOME/mvc2-wii/wii-sd/apps/mvc2"
mkdir -p "$OUT"
cp build-wii-real/mvc2wii.dol "$OUT/boot.dol"
cp "$(dirname "$0")/icon.png" "$OUT/icon.png"
cat > "$OUT/meta.xml" <<X
<app version="1"><name>MVC2 Wii</name><coder>port</coder><version>$(git rev-parse --short HEAD)</version><short_description>Marvel vs. Capcom 2</short_description><long_description>Marvel vs. Capcom 2 port. Game files go in /mvc2 on the SD card.</long_description></app>
X
echo "built $(git rev-parse --short HEAD): $OUT/boot.dol"
if [ -d "/Volumes/WII SD" ]; then
  mkdir -p "/Volumes/WII SD/apps/mvc2" && cp "$OUT/boot.dol" "$OUT/meta.xml" "$OUT/icon.png" "/Volumes/WII SD/apps/mvc2/" && echo "copied to WII SD (apps/mvc2); eject it, then Homebrew Channel > MVC2 Wii"
else
  echo "WII SD not plugged in: copy $HOME/mvc2-wii/wii-sd/apps/mvc2 to the card's apps folder"
fi
