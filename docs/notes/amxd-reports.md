# audiomxd on apfs-125: what the persisted Data store says

I only read from the device. Android was up (`adb get-state` = device, uptime about 21 min). Nothing was pushed or written:
- I read `/data/unixnu/wuji-data.img` with `pinfile rawreadat` (raw, below Android encryption).
- I checked each transfer with `sha256sum` on the device.

## How the store was read

- The store window is at file block 1983 of wuji-data.img: 2099200 file blocks minus a window of 1 + 64 + 2097152 blocks.
- Its header reads `SHNGDATA`, version 1, 2097152 pages, generation 89.
- The bitmap marks 930741 pages present (3635 MiB) in 47 runs. I pulled them as 3 ranges and all 3 hashes matched.
- The kernel's own `[data]` line in decoded/.../latest.txt says `pres=930741`. So this pull is the state apfs-125 left behind.
- The image was rebuilt as seed `seed/wuji-data-24A446.dbr` + the overlay pages, giving an 8 GiB sparse file at scratchpad `wdpull/data.img`.
- refs/UniXNU-aston/scripts/apfs-read.py reads it: container xid 10110, Data volume unencrypted.
- The kernel console shows `tx_flush disk2 xid 10086` at 574.9 s of apfs-125, so the last checkpoint (xid 10110) belongs to apfs-125.
- `/mobile/Library/Biome/compute/sessions/426ACCE3-...` exists, and 426ACCE3 is the boot UUID of apfs-125.

**The device clock is stuck.** In every boot launchd starts at `2026-12-12 22:44:34/35 -0800` (con.bin of apfs-107, 108, 109, 120, 124 and 125). File names and mtimes therefore cannot tell boots apart. I matched boots by bootSessionUUID, pid and the unified-log boot UUID instead.

## 1. apfs-125 left no CrashReporter, ExcResource or Jetsam file

- `/mobile/Library/Logs/CrashReporter` and `systemgroup.com.apple.osanalytics/DiagnosticReports` hold 111 files. **None is from apfs-125.** There is no ExcResource_audiomxd file in any boot.
- The 4 `audiomxd-2026-12-12-22xxxx.ips` files and the 4 `stacks+audiomxd` files are from **apfs-107**:
  - bootSessionUUID 503A202A;
  - pids 109, 373, 400 and 449 (apfs-107's console has `wuji-exit: audiomxd[449]` at 322.8 s);
  - EXC_BREAKPOINT SIGTRAP at CoreMedia+0x5d820, `#0 CoreMedia+0xf052c`;
  - this is the old routediscoverer XPC-timeout self-termination, not the leak.
- `JetsamEvent-2026-12-12-224806.ips` comes from a kernel built on Dec 14 06:44, an older boot. It is still a useful baseline. Its victim was iconservicesagent (per-process-limit). The audiomxd in it is healthy:
  - pid 114, priority 140;
  - rpages 2182 (about 8.5 MB), lifetimeMax 2934 pages (about 11.5 MB).
  - apfs-125's audiomxd instead had 142 MB resident at each kill.
- In apfs-125, ReportCrash[371] spawned ReportCrashService 374/419/442/463 and ReportMemoryException 379/422/445/465. Each logged `no system group container path found for group "systemgroup.com.apple.osanalytics" ==> temporary-sandbox`, and nothing was saved. The biome `OSAnalytics.Stability.Crash` stream has no audiomxd entry either.
- **So the memory-exception reports cannot be recovered from disk.** The footprint by tag is only what the kernel ledger lines give: tag 2 = 118 MB, and so on (amxd-root.md).

## 2. The unified log on Data finds the cause (`/db/diagnostics` + `/db/uuidtext`, 1202 files, 750 MiB)

- macOS `log show --archive` dies with SIGTRAP (rc 133, `_os_crash` inside /usr/bin/log), so I decoded the logs directly:
  - The chunksets use LZBITMAP (magic `ZBM`), which libcompression decodes with algorithm 0x702.
  - launchd's messages are formatted text in simpledump chunks (0x6004).
  - The continuous time is at body offset 16, in ticks × 625/12 ns.
- The timesync file lists 30 boots. The tracev3 files map one to one onto them. The last boot, 426acce3, is apfs-125: it is 9 boots after apfs-116's 611C1259, and ShengAudio appears only in this boot.

### Finding: inside audiomxd, BTAudioHALPlugin spins in an XPC activation loop

launchd logs about 6,000 failures per second **for each of two names**, for every audiomxd instance, and only in apfs-125:

```
failed activation: name = com.apple.BTAudioHALPluginAccessories, flags = 0x0, requestor = audiomxd[372], error = 37: Operation already in progress
failed activation: name = com.apple.AudioAccessoryCommunication.xpc, flags = 0x0, requestor = audiomxd[372], error = 37: Operation already in progress
```

Both services are served by audioaccessoryd[72].

| audiomxd | spawned | loop first | loop last | kernel memlimit kill | failed activations (per name) | per s |
|---|---|---|---|---|---|---|
| 116 | 60.9 s | 64.3 s | 178.8 s | 178.86 s | 706,813 | ~6,170 |
| 372 | 178.9 | 179.0 | 310.2 | 310.24 | 769,800 | ~5,870 |
| 418 | 310.3 | 310.3 | 441.7 | 441.79 | 755,629 | ~5,750 |
| 441 | 441.8 | 441.9 | 574.5 | 574.51 | 756,010 | ~5,700 |
| 462 | 574.5 | 574.6 | 597.7 (autoreset) | – | 142,441 | ~5,700 |

What the table shows:
- Every loop ends at its pid's kill. Every respawn starts looping within 0.1 s.
- **pid 116 started looping at 64.3 s, before the kernel service was published at 129.9 s.** This matches claim 2 in amxd-root.md: the service, the rings and the clock are not involved.
- The idle growth (about 75 MB in about 131 s, roughly 0.57 MB/s) divided by about 5.8k loop rounds per second gives about 100 bytes kept per round (two failed activations). This fits heap churn plus retention of XPC/dispatch objects, with tag 2 (malloc) dominant.

### Control: the other 29 persisted boots

| boot | failed activations by audiomxd | BTAudioHALPluginAccessories strings | ShengAudio strings |
|---|---|---|---|
| 29 earlier boots (incl. 107-109, 116 and 5f734f06 = apfs-124) | **0** | 2-6 (one normal connect) | 0 |
| 426acce3 = apfs-125 | **6,261,383** (3,130,693 + 3,130,690) | 3,417,945 | 193 |

Every boot logs the same small background of failed activations from other processes (usermanagerd, AudioConverterService, rapportd and so on, 7-11 per boot). Only apfs-125 has audiomxd as a requestor.

### Why this boot: BTAudioHALPlugin is loaded twice

The server side logs one peer connection per client connection: `com.apple.BTAudioHALPlugin.xpc.peer[<audiomxd pid>]`.
- **apfs-124** (5f734f06): **1 per audiomxd** (peer[114]). The previous boot (762f7201) also has 1 (peer[116]).
- **apfs-125**: **2 per audiomxd**: peer[116]×2, [372]×2, [418]×2, [441]×2 ([462]×1 when the log was cut).

So each apfs-125 audiomxd runs two BTAudioHALPlugin instances:
1. the copy the 0068 overlay carries from `/private/var/ngpu/audio/BTAudioHALPlugin.driver`;
2. the OS copy, still visible through the union. Claim 6 in amxd-root.md showed this: 918 images = 917 + ShengAudio, with BTAudioHALPlugin listed twice.

The second instance's activation requests for the two audioaccessoryd services get EALREADY, and it retries without backoff.

That makes the trigger **the overlay's duplicate BTAudioHALPlugin.driver, not the ShengAudio device**. stage-audio-runtime.py stages the bundle (`AUDIO_SYSTEM_PLUGINS = ('BTAudioHALPlugin.driver',)`) on the assumption, true on sheng, that the overlay *hides* the OS plug-ins. On wuji the union adds the bundle instead of hiding the original.

**Inference, not yet proven:** that the second instance is what loops, rather than the two instances racing each other. The peer counts prove two instances. The log alone cannot say which instance spins.

**Next step for the lead:** rebuild the audio addon without BTAudioHALPlugin.driver (`AUDIO_SYSTEM_PLUGINS = ()`), keeping ShengAudio and 0068. Expected result: 1 BTAudioHALPlugin.xpc peer per audiomxd, no `failed activation ... audiomxd`, and no memlimit kill. This costs no boot argument and no wuji-f bit. If the loop persists with a single instance, the copy's path or signature under /private/var is the next suspect.

## Files (all outside git)

`~/code/unixnu/captures/apfs-125-audsvc-1/reports/`:
- `CrashReporter/`: the 111 persisted reports (none from apfs-125; audiomxd ones from apfs-107);
- `var/db/diagnostics`, `var/db/uuidtext`: the raw unified log store;
- `var/containers/Shared/SystemGroup/systemgroup.com.apple.osanalytics`, `var/mobile/Library/Logs`, `var/db/biome/.../OSAnalytics.Stability.Crash`, `var/mobile/Library/OSAnalytics`;
- `wuji-data.logarchive/`: an archive layout; macOS `log` crashes on it;
- `unified-log/apfs-125-loop-timing.txt` and `unified-log/boots-keyword-table.txt`;
- `tools/`: wdpull.py (read-only pull), wdbuild.py (seed + overlay image), bulkget.py (apfs-read bulk extract), tv3*.py (LZBITMAP chunk decode, keyword and timing scans);
- `runs.json`, `find-all.txt`, `store-header.bin`.

The rebuilt Data image is at `<scratchpad>/wdpull/data.img` (8 GiB sparse, plus the range*.bin pulls).
