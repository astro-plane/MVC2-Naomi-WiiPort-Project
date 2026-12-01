#!/bin/bash
# Names the addresses of the profiler's lines (gprof self/incl) in a log: bash wii/tools/profsyms.sh [log]
cd "$(dirname "$0")/../.." || exit 1
LOG="${1:-$HOME/mvc2-wii/mvc2.log}"
ELF=build-wii-real/mvc2wii.elf
[ -f "$ELF" ] || ELF=$(ls build-wii-real/*.elf 2>/dev/null | head -1)
A2L=/opt/devkitpro/devkitPPC/bin/powerpc-eabi-addr2line
grep -a "^gprof" "$LOG" | tail -3 | while read -r line; do
  echo "== ${line%%:*}"
  for kv in ${line#*:}; do
    case "$kv" in 0x*=*) a=${kv%%=*}; n=${kv##*=}; printf "%6s  %s\n" "$n" "$($A2L -f -e "$ELF" "$a" | head -1)";; *) echo "$kv";; esac
  done
done
