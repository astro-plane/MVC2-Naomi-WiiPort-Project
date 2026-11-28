#!/bin/bash
# Print the end of the game's log from Dolphin's SD card image (Dolphin must be closed, or the log may be stale).
SD="$HOME/Library/Application Support/Dolphin/Wii/sd.raw"
mkdir -p /tmp/sdv
hdiutil attach "$SD" -mountpoint /tmp/sdv -nobrowse >/dev/null && grep -v "^heartbeat\|^present\|^gd " /tmp/sdv/mvc2/mvc2.log | tail -${1:-40}
hdiutil detach /tmp/sdv >/dev/null
