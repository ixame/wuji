# WCN7860 ("Peach v2") Wi-Fi firmware inputs

The tablet's own files from `/vendor/firmware_mnt/image/peach/` (Android). They are proprietary and stay local: the repository
holds only `manifest.json` (names, sizes, SHA-256) and the packaging code. Peach is not in linux-firmware, so there is no URL fallback.

`scripts/stage-wifi-firmware.py OUT [--firmware DIR]` checks the files against the manifest and lays them out as
`OUT/firmware/qcom/peach/` for the Data addon (`UniXNU/scripts/addon-add-dir.py IN.bin OUT.bin firmware OUT/firmware`).
`package/WifiFirmware.h` names the same prefix; the kernel reads `/private/var/ngpu/firmware/qcom/peach/<name>`, and
`package/WujiWifiProbe.cpp` (fwAlias) serves them to Ath12kWifi under the ath12k names in the manifest (`ath12k_name`).

The factory `wlan_mac.bin` (peach_v2) is the device's hardware identity: never staged by the script, never committed. Without it the
board uses UniXNU-sheng's address made from `/chosen/unique-chip-id`.
