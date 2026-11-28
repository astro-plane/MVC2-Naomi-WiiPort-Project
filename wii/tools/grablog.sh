#!/bin/bash
# Copy the game's log (heartbeat/present lines left out) from Dolphin's SD card image to ~/mvc2-wii/last.log,
# so it can be read without pasting. Close Dolphin first, or the log may be stale.
SD="$HOME/Library/Application Support/Dolphin/Wii/sd.raw"
mkdir -p /tmp/sdv
hdiutil attach "$SD" -mountpoint /tmp/sdv -nobrowse >/dev/null && grep -v "^heartbeat\|^present\|^gd " /tmp/sdv/mvc2/mvc2.log > "$HOME/mvc2-wii/last.log"
hdiutil detach /tmp/sdv >/dev/null
wc -l "$HOME/mvc2-wii/last.log"
