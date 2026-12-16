# b8s: 0070 stale BTAudioHALPlugin.driver removal (implemented, unbooted, uncommitted)

Worktree ~/code/unixnu/wuji-align. No commits, no boots, no adb. The only Data writes are the ones the kernel makes at
boot on the pinned image (as 0050 and 0058 do).

## Files
- NEW `patches/xnu-12377/0070-wuji-audio-stale-bundle.patch`
  - `bsd/kern/kern_exec.c`: `wuji_audio_stale_bundle(proc_t, user_addr_t scratch)` sits directly after `wuji_mgcache_reset` (0058).
  - It is called in `native_owner_data_prepare` as `if (!error) wuji_audio_stale_bundle(p, scratch);`, after `wuji_mgcache_reset` and
    before `native_gpu_addon_prepare` (so before mount4 and the addon install).
  - Steps 0-3 unlink `BTAudioHALPlugin`, `Info.plist`, `SpatialAudio.loctable` and `_CodeSignature/CodeResources` under
    `/private/var/ngpu/audio/BTAudioHALPlugin.driver/`. Step 4 rmdirs `_CodeSignature` and step 5 rmdirs the bundle.
  - Uses `struct unlink_args` / `struct rmdir_args` + copyout, as 0050/0058. `rmdir` is declared in sysproto.h (nm: `U _rmdir`).
  - Each step logs one line: `wuji-data: stale BT bundle %u removal %d` (0 = removed, 2 = ENOENT).
  - No boot-arg gate.
- `patches/xnu-12377/series`: `0070-wuji-audio-stale-bundle.patch` is appended after 0069.
- `scripts/stage-audio-runtime.py` (comments and docstring only; AST parses):
  - The header no longer says BTAudioHALPlugin is carried.
  - The step 2/3 text is generic over AUDIO_SYSTEM_PLUGINS (none on wuji).
  - The 0068 text now says the union keeps the OS plug-ins visible (native-union-readdir-eof), so a carried copy is listed twice.
  - The AUDIO_SYSTEM_PLUGINS comment notes why sheng still lists it (pre-edd7aff), that the extractor never deletes, and that 0070
    removes the copy.
- `porting.toml` audio area (TOML parses with tomllib):
  - 0070 added to `paths`.
  - One new finding: the duplicate, the stale Data copy, and 0070 with its log line and drop condition.
  - Also corrected the stale configuration clause "plus the OS's unchanged audio/BTAudioHALPlugin.driver, addon_hashes with
    BTAudioHALPlugin as a system bundle" to `audio_system_plugins = []` (the union keeps the OS plug-ins visible).

## Scratch offset
- The path slot is 0xc00, the same as 0050 (aston_migration_rerun), 0058 (wuji_mgcache_reset), native_gestalt_cache_drop,
  native_ls_store_drop and native_gpu_addon_parents.
- Every user fills it and consumes it inside one syscall, and nothing persistent lives at or above 0xc00 at this call.
- Other users at that point:
  - the Data mount: 0x100-0x350 (type, path, spec 0x160, data 0x200+0x150);
  - native_gpu_addon_prepare's bindfs mounts: offsets 0x400/0x600/0x800/0xa00 + up to 0x100 + source, so they end at 0xb17
    (audio: data at 0xb00, 24 B);
  - native_staged_apps_mkdir: 0xa00;
  - envp at 0x500/0x600 only when !XNU_OWNER_UNION_SYSTEMOS.
- The longest path is 77 B, so it ends at 0xc4d.
- Conclusion: there is no overlap in space or time.

## Strings
- kern_exec.c's literals are not moved by the build. Only kext objects go through data_const_strings / WujiLog. The kernel's
  __TEXT has to fit the original __PRELINK_TEXT hole.
- 0058 keeps plain literals in __TEXT,__cstring. 0070 instead puts the paths (`char [6][80]`) and the format in
  `__DATA_CONST,__const` with a section attribute, as BootLog.c does.
- Compiled with the build's own recipe (`tree/build/.../bsd/DEVELOPMENT/kern_exec.o.json`, via cc1.py), before and after:

  | Section | Before | After |
  |---|---|---|
  | __TEXT,__cstring | 7685 | 7685 (unchanged) |
  | __TEXT,__const | 880 | 880 (unchanged) |
  | __DATA_CONST,__const | 0 | 522 |
  | __TEXT,__text | | +216 (goes to __TEXT_EXEC) |

- rc 0 both times, with the same 17 warnings (identical list).

## Series verification
- Base: a fresh `git clone --shared` of `~/code/unixnu/UniXNU/out/feeds/xnu-3199e8bc` at ac9718f (xnu-12377.121.6).
- Patch list: the last build's `UniXNU/out/wuji/ipados-27.0.1-24A446/wuji_ipados27/xnu-patches.list` (145 entries; its
  wuji-align device entries equal pre-os-series + series exactly), with 0070 inserted after 0069. That makes 146.
- Applied in order with `git apply -v`, the same command as UniXNU patches.py. All 146 applied.
- 0070 applies with no offset and no fuzz (git apply never fuzzes). The only offsets reported are pre-existing, in upstream and
  earlier patches.
- The result kern_exec.c is byte-identical to the compiled tree. `git apply -R --check` of 0070 passes.
- The clones were removed afterwards. Leftovers in scratchpad/x70: cc1.py, k70.diff, lists, old/new .o and .err.
  - Note: the first compile wrote new.o/old.o one level up in the build obj dir (a relative -o). Both were moved into x70 right
    away, and nothing in the build tree was overwritten.

## Next boot (expected)
- First boot:
  - steps 0-5 print `removal 0`, after `aston-data`/`wuji-data: MobileGestalt` (when asked) and before the addon lines;
  - `A files=95 wr=0 same=95 ... mount4=5/0`;
  - audiomxd shows 10 LoadPlugIns, audioID 1 only, 0 `error = 37`, no InactiveHard kill and one pid.
- Later boots: all six steps print `removal 2`.
- If a step prints anything else, it is a real failure. An unlink error followed by rmdir ENOTEMPTY (66) leaves a partial bundle.
  If only the files are gone and the directories stay (an empty upper bundle), no BT plug-in loads, but the loop still ends.
- Drop 0070 once a Data pull shows `/private/var/ngpu/audio` holding only ShengAudio.driver.
