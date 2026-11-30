#!/bin/bash
# Builds the MVC2 channel: ~/mvc2-wii/channel/MVC2.wad (and a copy on the WII SD card's wad folder when it is plugged in)
#   cd ~/mvc2-wii/MVC2-Naomi-WiiPort-Project && bash wii/channel/build.sh
set -e
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
OUT="$HOME/mvc2-wii/channel"
mkdir -p "$OUT"
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
export DEVKITPPC=${DEVKITPPC:-$DEVKITPRO/devkitPPC}

# the forwarder: a small program that loads apps/mvc2/boot.dol from the SD card
cmake -S wii/channel/forwarder -B build-channel -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/devkitPPC.cmake >/dev/null
cmake --build build-channel
[ -f build-channel/boot.dol ] || { echo "the forwarder was not built"; exit 1; }

# libWiiPy needs Python 3.11 or newer
PY=""
for p in python3.13 python3.12 python3.11 python3; do
  if command -v $p >/dev/null && $p -c 'import sys; sys.exit(sys.version_info < (3, 11))' 2>/dev/null; then PY=$p; break; fi
done
[ -n "$PY" ] || { echo "need Python 3.11+ (brew install python)"; exit 1; }
VENV="$HOME/mvc2-wii/.venv-channel"
[ -d "$VENV" ] || $PY -m venv "$VENV"
"$VENV/bin/pip" install -q libWiiPy

SOUND="$OUT/banner_sound_32k.wav"
[ -f "$SOUND" ] || { echo "missing $SOUND"; exit 1; }
"$VENV/bin/python" wii/channel/make_wad.py build-channel/boot.dol "$SOUND" "$OUT/MVC2.wad"
if [ -d "/Volumes/WII SD" ]; then
  mkdir -p "/Volumes/WII SD/wad" && cp "$OUT/MVC2.wad" "/Volumes/WII SD/wad/MVC2.wad" && echo "copied to WII SD: wad/MVC2.wad"
fi
echo "done: $OUT/MVC2.wad"
