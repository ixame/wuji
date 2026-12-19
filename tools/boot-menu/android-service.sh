#!/system/bin/sh
# Optional Magisk service.d wrapper, only after the first manual round trip.
(
    dir=/data/adb/wuji-menu
    [ -f "$dir/enabled" ] || exit 0
    for i in $(seq 1 90); do
        [ "$(getprop sys.boot_completed)" = 1 ] && break
        sleep 2
    done
    sleep 30
    /system/bin/sh "$dir/android-return.sh" --arm >"$dir/last.log" 2>&1
) &
