#!/bin/bash
# Wait for the wuji USB serial port, then copy everything it sends to a file (up to 15 min).
# usage: scripts/dev/usbcat.sh [OUT]   (images with wuji-f 0x1 only; 0x1 and 0x100 share the one USB controller)
OUT=${1:-usb-live-$(date +%Y%m%d-%H%M%S).txt}
: > $OUT
end=$((SECONDS+900))
while [ $SECONDS -lt $end ]; do
  for d in /dev/cu.usbmodem*; do
    [ -e "$d" ] || continue
    echo "=== port $d at $(date +%T)" >> $OUT
    # One open (stty and cat share it): a separate stty open raised DTR, took the replay and closed.
    ( stty raw 115200 2>/dev/null; exec timeout $((end-SECONDS)) cat ) < "$d" >> $OUT 2>&1
    echo "=== port closed $(date +%T)" >> $OUT
  done
  sleep 1
done
