#!/system/bin/sh
# TB324ZC only. Run without arguments to inspect. --arm selects a previously
# verified menu on A for the next boot. Never flash, mark successful or reboot.
set -eu
PATH=/system/bin:/system/xbin
bn=/dev/block/by-name
dir=/data/adb/wuji-menu
hal=android.hardware.boot.IBootControl/default
stop() { echo "wuji-menu: $*" >&2; exit 1; }
value() {
    service call "$hal" "$@" | sed -n 's/^Result: Parcel([[:space:]]*00000000 \(0000000[012]\)[[:space:]].*$/\1/p'
}
ready() {
    [ "$(getprop ro.product.device)" = TB324ZC ] &&
    [ "$(getprop ro.boot.slot_suffix)" = _b ] &&
    [ "$(getprop sys.boot_completed)" = 1 ] &&
    [ "$(value 3)" = 00000002 ] && [ "$(value 2)" = 00000001 ] &&
    [ "$(value 1)" = 00000001 ] && [ "$(value 4)" = 00000000 ] &&
    [ "$(value 6 i32 1)" = 00000001 ] && [ "$(value 7 i32 1)" = 00000001 ] &&
    [ -d /metadata/ota/snapshots ] && [ -f /metadata/ota/state ] &&
    [ ! -s /metadata/ota/state ] && snapshots=$(ls -A /metadata/ota/snapshots) &&
    [ -z "$snapshots" ] && [ ! -e /data/adb/wuji-menu.off ] &&
    case "$(getprop init.svc.update_engine)" in stopped|'') true;; *) false;; esac
}
[ "$(id -u)" = 0 ] || stop "root required"
case "${1:---check}" in --check|--arm) ;; *) stop "use --check or --arm";; esac
ready || stop "unconfirmed Android B, update pending, disabled, or HAL unavailable"
echo "Android B confirmed, no snapshot merge"
# ios-hyper setup core list, plus its companion images present on this board.
for part in xbl xbl_config abl tz hyp uefi uefisecapp aop aop_config devcfg keymaster qupfw cpucp shrm tz_qti_config tz_ac_config hyp_ac_config xbl_ac_config secretkeeper soccp tme_fw tme_config tme_seq_patch featenabler imagefv modem dsp bluetooth pdp_cdb vendor_boot init_boot dtbo recovery vbmeta; do
    a=$bn/${part}_a
    b=$bn/${part}_b
    [ -b "$a" ] && [ -b "$b" ] || stop "missing $part"
    ha=$(sha256sum "$a") || stop "cannot read $a"
    hb=$(sha256sum "$b") || stop "cannot read $b"
    [ "${ha%% *}" = "${hb%% *}" ] || stop "different firmware: $part"
done
# Provision these full-partition digests only after hardware validation.
for part in boot_a boot_b; do
    want=$(cat "$dir/$part.sha256") || stop "missing approved $part digest"
    got=$(sha256sum "$bn/$part") || stop "cannot read $part"
    [ "${#want}" = 64 ] && [ "$want" = "${got%% *}" ] || stop "$part changed"
done
[ "${1:---check}" = --arm ] || { echo "checks passed, no change"; exit 0; }
[ -f "$dir/enabled" ] && ready || stop "not enabled or state changed"
/data/adb/magisk/bootctl set-active-boot-slot 0 || stop "activation failed"
[ "$(value 1)" = 00000000 ] || stop "A not confirmed active"
echo "menu A selected for next boot"
