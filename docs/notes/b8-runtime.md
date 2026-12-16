# b8 runtime (host side of the official audio service) - wuji-align, not booted

## Files (worktree ~/code/unixnu/wuji-align, uncommitted)
- hal/ShengAudioPlugIn.c, hal/Info.plist, scripts/build-sheng-audio-hal.py: UniXNU-sheng 639d6a0 verbatim (cmp identical, mode 644
  as sheng). package/ShengAudioAbi.h already identical to sheng.
- scripts/stage-audio-runtime.py (new): build-boot-runtime.py's payload.runtime audio path (370-382, 560-583) by hand, the twin of
  stage-wifi-runtime.py. Imports os_mount/addon_hashes/bundle_cdhash/run/script from UniXNU build-boot-runtime.py unchanged; the
  official addon-add-dir.py and trust-append-module.py write.
  1. build-sheng-audio-hal.py WORK/audio arm64e-apple-ios27.0
  2. addon-add-dir IN/gpuaddon.bin: audio/ShengAudio.driver + audio/BTAudioHALPlugin.driver (from the mounted 24A446 OS image)
  3. addon_hashes(addon, work, ('BTAudioHALPlugin.driver',))  -> Apple bundle hashed only, everything else codesign --verify --strict
  4. append only CDHashes missing from IN/owner-trust.bundle
  Checks before OUT is written: NGPUADD2 header, size field == file size, < 64 MiB, entries end exactly at the size; the audio/
  entries equal exactly the staged bundle files; every non-audio entry unchanged in name/order; no join.txt / wlan_mac; codesign
  --verify --strict + CDHash identity on ShengAudio.driver as extracted from the addon; every trust module re-parsed (version
  0/1/2 stride), < 16 MiB, holds all addon + all original hashes, module count +1 only if something was appended.
  OUT also gets IN's *.json (wifi-service.json, wifi-launchd-cache.json) and audio-hal.json.
- board.toml: dormant `[payload.runtime] enabled = false` with audio_tool / audio_target / audio_system_plugins (sheng 71-73).
  enabled=false -> runtime.prepare() and cli.py skip it; only kernel.py preflight looks at audio_tool (the path exists). Parsed
  with tomllib. Backup: b8-orig/board.toml.pre-runtime.
- porting.toml audio area: paths += hal/**, scripts/build-sheng-audio-hal.py, scripts/stage-audio-runtime.py; one configuration
  line for the iOS side; limits line updated. Backup: b8-orig/porting.toml.pre-runtime.

## Run
    cd ~/code/unixnu/wuji-align
    python3 scripts/stage-audio-runtime.py <scratchpad>/addon8 \
        <scratchpad>/addon9 \
        --os-image ~/code/unixnu/ipsw-24A446/fs/043-68950-668.dmg
(the image was already attached read-only at scratchpad/mnt-ncm; os_mount reused it and left it attached)

## Result: <scratchpad>/addon9
- gpuaddon.bin 29502352 bytes (28.1 MiB; addon8 29187872), 99 files = addon8's 92 byte-identical + 7 new:
  audio/ShengAudio.driver/{Info.plist, ShengAudio 0755 86640 B, _CodeSignature/CodeResources}
  audio/BTAudioHALPlugin.driver/{BTAudioHALPlugin 0755, Info.plist, SpatialAudio.loctable, _CodeSignature/CodeResources}
  (the OS bundle's *.lproj dirs are empty on 24A446; addon-add-dir carries files only, as the official path)
- ShengAudio.driver CDHash 3335fd92d28f892255f1390081932e0e49496df4 (arm64e, LC_BUILD_VERSION iOS minos 27.0, sdk 27.2)
- BTAudioHALPlugin.driver CDHash d7dd6e26a9c1fdf5852cdcf1fd52bd28a25c25c9: already in the original trust (IPSW modules), not appended
- owner-trust.bundle 88460 -> 88512 bytes, 4 -> 5 modules (last: v2, 1 hash = ShengAudio); the 4 original modules byte-identical;
  every module parses, hashes sorted
- codesign --verify --strict on the extracted audio/ShengAudio.driver: valid on disk, satisfies its DR
- no join.txt / wlan_mac entries
- work/ keeps the build (work/audio, work/signed-addon)

## Boot use (not done here)
WUJI_GPU_ADDON=<scratchpad>/addon9 with the b8 kernel (0068 mount, ShengAudioService,
serve loop) and the board.toml args (wuji-f 0x42200af + log-audio=1). Expect mount4=5 and audiomxd loading ShengAudio.driver
(ad-hoc, trusted via module 5). A HAL rebuild changes the CDHash: rerun the script from addon8 (not from addon9) so no stale hash
module piles up (the script itself tolerates reruns: same-named audio/ files are replaced and the file set is checked).
