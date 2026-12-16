# b6: iconservicesagent killed at its 15 MB InactiveHard limit

Read-only analysis. Nothing in the repo was changed, nothing was run on the device.
Inputs: captures apfs-64..apfs-122 (console-wuji.txt, strings of con.bin), the kernel source
(xnu-work osfmk/kern/task.c, vm_map.c, arm/pmap/pmap.c, vm_object.c), the wuji GPU code
(package/WujiGpu.c, package/WujiAdrenoUserClient.cpp), the 24A446 rootfs already mounted read-only
at <scratchpad>/mnt-ncm, and the refs (sheng, aston, myron) plus the UniXNU docs.

## Verdict

**This is benign stock behavior. It is not a wuji-specific inflation.** No fix is needed.

1. **Apple sets this limit on purpose.** In 24A446, com.apple.jetsamproperties.J817/J818/J820/J821.plist all give
   `com.apple.iconservices.iconservicesagent` `ActiveSoftMemoryLimit 1224`, `InactiveHardMemoryLimit 15` and
   `JetsamPriority 140`. Its launchd plist has `EnableTransactions`, `EnablePressuredExit`, `RunAtLoad false` and
   the MachService `com.apple.iconservices`. The agent can grow up to about 1.2 GB while it renders. Once it goes idle
   (no transactions, so the inactive band applies), anything above 15 MB is a fatal per-process-limit kill. launchd
   relaunches it the next time a client sends a message. Apple uses this as the agent's idle exit.
2. **The official port shows the same kill.** sheng (porting.toml and reports/ipados27-touch-frame-gaps.md, boot
   41ee75ce on 24A446): "Launchd recorded a per-process Jetsam termination after 173.752 s". On that boot the Home
   Screen showed complete Settings and App Store icons. UniXNU docs/guide/skip-setup.md describes the same
   15 MiB / 1,224 MiB J820 profile for the agent.
3. **The footprint is not inflated.** The ledger, not the tag scan, decides the kill. The footprint was 15 MB plus a
   few KB in each case:

| run | t (s) | footprint KB | internal | internal_compressed | page_table | SR charged | tag 2 resident | wired | GPU BOs freed |
|---|---|---|---|---|---|---|---|---|---|
| apfs-118 | 398.6 | 15481 | 14732 | 0 | 753 | - | - | - | 223 |
| apfs-120 | 367.6 | 21561 | 18324 | 2500 | 741 | 656 | 38868 | 21224 | 204 |
| apfs-122 | 366.1 | **15361** (limit 15360) | 14616 | 0 | 749 | 680 | 42344 | 23472 | 276 |

   In apfs-122 the agent was 1 KB over the limit. apfs-119 and apfs-121 recorded no kill within 600 s: there the
   agent was still alive at the end of capture. Whether it dies depends on its footprint at the moment it goes idle.

## Why tag 2 = 42 MB when the footprint is only 15 MB

- `memlimit-tags` (task.c `task_memlimit_tags_report` calls vm_map.c `vm_map_internal_by_tag`) counts **every resident
  vm_page in the entry's top internal object**. It does not check the pmap or the ledger. So it also counts
  `vmp_reusable` pages. These are pages that malloc returned with `madvise(MADV_FREE_REUSABLE)`.
  pmap.c (`PMAP_OPTIONS_SET_REUSABLE`) takes those pages off `internal` and so off phys_footprint. They stay resident
  until the pageout daemon takes them back. Wired pages are skipped when pages are marked reusable (vm_object.c
  ~2450: `!VM_PAGE_WIRED(m)`), so the wired pages stay charged.
- Tag 2 resident (42344 KB) minus the internal ledger (14616 KB) leaves about 27.7 MB of resident but uncharged tag-2
  pages. Reusable malloc pages explain this. The deferred-reclaim ring is not the cause: `task_footprint_exceeded`
  drains it before the report is printed. **This is inferred, not measured.** The tag scan does not count reusable
  pages separately; see "Optional diagnostics" below.
- `internal_compressed` is 0 in apfs-122 and apfs-118. In apfs-120 it is 2500 KB, after the compressor had run. So the
  footprint is not mostly compressed memory. It is mostly uncharged reusable residency.
- `resident 93 MB` is the phys_mem ledger. It includes shared-cache and file pages and the reusable pages above.
  `wired 23 MB` is user memory that the agent imports as Metal buffers. WujiAdrenoUserClient.cpp `NativeAdrenoMethodBoImport`
  calls `IOMemoryDescriptor::withAddressRange(...).prepare()` and keeps the pages wired while the buffer object is
  alive. These pages are ordinary charged internal pages, so they do not add to the footprint beyond their own size.

## Wuji-specific hypotheses, checked one by one

- **Removable or virtual volume, so CoreFoundation reads files into malloc (the widget bug fixed in 3dd3730 by
  "Apple Fabric"): ruled out.** The widgets showed tag 3 (MALLOC_LARGE) = 41972 KB charged, with footprints of
  46-51 MB. The agent shows tag 2 with only about 15 MB charged. The footprint before the fix (apfs-118: 15481) and
  after it (apfs-122: 15361) is the same. The fix also did not stop this kill in apfs-122.
- **Missing GPU, so the CPU renders: ruled out.** The agent opens AGXAccelerator through PUGPU (`client 2 opened by
  iconservicesagent ... NativeAdreno ABI v2`). It holds 200-400 GPU buffer objects when it dies ("276 buffers
  freed"). No iconservicesagent crash or abnormal exit appears in any wuji capture. Unlike sheng, wuji does not need
  `CI_ENABLE_METAL_GPU=0`. sheng set it because of CoreImage SIGSEGVs.
- **GPU memory: wuji charges less than stock, not more.** graphics_footprint is 0/0, because GPU pool buffers come
  from the carved 1 GiB pool and are mapped as physical memory. On stock AGX, IOSurface and GPU memory is charged to
  the graphics ledger, which is part of phys_footprint. So on stock the same work would show a footprint that is
  equal or higher.
- **4K pages and the shared region: small effects, about 1.4 MB in total.** page_table is 749 KB (with a 4K granule,
  an L3 table covers 2 MB; with 16K it covers 32 MB). Charged pages in the unnested shared region are 680 KB. Every
  process has about 12-13 MB unnested, so this is not specific to iconservicesagent. Without these two items,
  apfs-122 (1 KB over) would have stayed just under the limit at that moment. apfs-120 (6 MB over) would still have
  been killed. On 16K-page stock, malloc's dirty-page granularity is coarser, which usually raises the footprint. So
  4K pages do not explain the kill. They decide only whether a borderline case dies.

## What happens when it is killed

- The kill takes effect at once: `[PUGPU] client 2 closed, N buffers freed` follows the EXC_RESOURCE by 5-8 ms.
- launchd relaunches the agent when it is next needed, and the relaunch works on wuji. Earlier captures show a new
  PUGPU client from iconservicesagent 60-170 ms after a kill, then later kills again:
  - apfs-64: 241.5 → 241.66
  - apfs-92: 268.3 → 268.39
  - apfs-95: 263.2 → 263.30
  - apfs-101: 314.7 → 314.76
  - apfs-107: 234.7 → 234.72, killed again at 362.7
  - apfs-99: killed at 116.5, back at 142.7, killed again at 365.4
  - apfs-89: killed at 717.9, back at 752.2

  In apfs-118, apfs-120 and apfs-122 no request came before the 600 s autoreset, so the agent was not relaunched.
- **Icons do not go blank.** SpringBoard already holds the rendered icons, and the agent's icon cache is on disk.
  Icons would be missing only if the agent never ran at all: sheng's lite=2 test, which disables the job, showed
  "All app icon artwork was missing". On wuji the job is enabled (lite=1).
- **Cost:** each kill and relaunch cycle means a cold start of the agent (834 images, a new Metal device, cache
  reload). SpringBoard can wait on it synchronously. sheng measured a 4.4 s flip gap when the agent was restarting
  after a crash. A jetsam relaunch on wuji takes about 0.1 s before the GPU client opens again, so the effect should be
  minor. This boot has no SpringBoard wait measurement to confirm it.

## Recommendation

- **Make no change.** Do not raise the limit or disable the job: both would move away from stock and from sheng.
  Record this kill as expected in the porting record, under user space / memory.
- Optional diagnostics, only if more proof is wanted (each is a small change to the 0067 report, still diagnostics
  only):
  - In `vm_map_internal_by_tag`, count `m->vmp_reusable` pages and `VM_PAGE_WIRED(m)` pages separately. This would
    show directly that roughly 27 MB of tag 2 is reusable.
  - Print the agent's footprint when it moves to the idle band, for example from the memorystatus band transition.
    This would show how close apfs-119 and apfs-121 came to the limit.
- RAM: the logs checked here do not state it. board.toml has `owned_memory_size = "0x130000000"` (4.75 GiB owned by
  the kernel). It does not matter for this per-process limit.

## Critic

Re-checked against console.txt / console-wuji.txt / strings(con.bin) of apfs-118..122 (plus spot checks of 64, 70, 89, 99, 107, 109),
the xnu-work tree, the 0067 patch, the 24A446 rootfs (mnt-ncm), refs/UniXNU-sheng and UniXNU docs.

### Confirmed
- jetsamproperties J817/J820: iconservicesagent ActiveSoft 1224 / InactiveHard 15 / JetsamPriority 140. launchd plist:
  EnableTransactions, EnablePressuredExit, RunAtLoad false, MachService com.apple.iconservices, **POSIXSpawnType Adaptive**
  (the note left this out; it matters, see below).
- Ledger numbers in the table (118: 15481/753; 120: 21561, compressed 2500, SR 656, tag2 38868, wired 21224; 122: 15361,
  page_table 749, SR 680, tag2 42344, wired 23472). apfs-120's kill is only in con.bin/console.txt, not console-wuji.txt.
- task_footprint_exceeded drains the deferred-reclaim ring before the 0067 report (task.c 7610-7653). vm_map_internal_by_tag
  counts every non-fictitious resident page of the top internal object, no pmap/ledger check (0067 lines 316-360).
- sheng 41ee75ce "per-process Jetsam termination after 173.752 s"; skip-setup.md 15 / 1,224 MiB; lite=2 removes artwork;
  4.444 s SpringBoard wait followed a Core Image SIGSEGV of the agent. Relaunch timings spot-checked (64, 89, 99, 107) match.
- No system pressure at the kill: memorystatus_available_pages 455928 (~1.7 GiB) in 122; "per-process-limit", priority 0.

### Corrections
1. **Mechanism is the "stuck" demotion path, not a clean idle exit.** In every run (118, 119, 120, 121, 122) the kernel logs
   `memorystatus_perform_idle_demotion() timed out stuck process <pid> [iconservicesagent], moving to idle band` at
   ~303 s (~219 s after launch at ~84 s). That branch (kern_memorystatus.c 2611-2633) runs only when the process still holds
   **importance assertions** (Adaptive daemon kept boosted by clients). The kill is then the next ledger credit above 15 MB:
   95 s later in 118, 64 s in 120, 62 s in 122. In 119/121 the agent was re-boosted and stuck-demoted again at ~400 s and
   never crossed. So "Apple uses this as the agent's idle exit" is an overreach: Apple's designed idle exit for this job is
   launchd's EnablePressuredExit; the fatal limit kill produces EXC_RESOURCE + corpse. What is proven is "same as the official
   port (sheng)", not "same as a stock iPad". Also note many other daemons take the same stuck path on wuji (appleaccountd,
   featureaccessd, networkserviceproxy, mediaremoted, syncdefaultsd ...), so this is port-wide, not agent-specific.
2. **UniXNU's own `arm64-memorystatus-idle-warn.patch` is in this kernel** (UniXNU 06e5e42, series line 74): at demotion it
   sends a limit warning if footprint >= inactive limit (P_MEMSTAT_INACTIVE_WARNED). The official answer to idle overruns is
   "warn so the daemon trims", not "raise the limit". The note did not mention it; it supports "no limit change".
3. **The wired-memory claim is arithmetically wrong as stated.** wired 23472 KB > internal 14616 + compressed 0 KB, so at
   least ~8.9 MB of the wired PTEs (wired_mem is credited per wired PTE in pmap.c ~6024, any object type) are NOT charged
   internal pages. Candidates: BoImport of file-backed/non-internal ranges (e.g. mmapped icon cache), or other non-internal
   wired mappings. Pool CPU views (clientMemoryForType -> withPhysicalAddress, device pager, !internal) are uncharged anyway
   (iokit_mapped only counts internal objects, vm_map.c 3748-3765). Conclusion unchanged, but the sentence "wired pages are
   ordinary charged internal pages" must go.
4. **The 27.7 MB tag-2 gap is not uniquely "reusable".** The scan also counts resident pages of the agent's objects that are
   not mapped in its pmap (e.g. memory shared to clients and faulted only there). Keep it explicitly as inferred; the
   diagnostic must split reusable / wired / pmapped-in-this-task, not only reusable / wired.
5. **"No agent crash in any capture" needs qualifying.** Non-fatal EXC_GUARD lightweight corpses for iconservicesagent exist
   (apfs-70: five at 320-356 s and "Corpse failure, too many 6 ... Process[139] crashed" on the jetsam EXC_RESOURCE at
   32413 KB; apfs-109 at 84.25 s). These are guard reports (corpse.c 588-613, etype EXC_GUARD), not SIGSEGV exits; no
   SIGSEGV/abnormal exit of the agent found in 110-122. So "no sheng-style Core Image crash" stands.
6. **RAM.** The logs do state XNU's managed size: console-wuji.txt line 3 `vm_page_bootstrap: 1197808 free pages, 47376 wired
   pages` = 1,245,184 x 4 KiB = 4.75 GiB, exactly board.toml owned_memory_size 0x130000000. Total device DRAM is not printed.
7. Minor: in 122 the second report (#2) shows footprint 15245 KB (< limit) and memorystatus logs the kill at 15245 KB: the
   kill was triggered by a ~1 KB transient overshoot (purgeable_nonvolatile 180 -> 32 KB right after). Borderline as stated.

### Evidence-ranked plan
1. (High confidence, no code) Record the kill as "matches official sheng, not a wuji regression; port-wide stuck-demotion
   pattern". Cite jetsamproperties J8xx, sheng 41ee75ce, and the per-run demotion->kill timings above. Do not raise the
   limit, do not lite=2.
2. (Medium, diagnostic only, 0067) Extend vm_map_internal_by_tag per tag with: vmp_reusable, VM_PAGE_WIRED, and
   pmapped-in-this-pmap counts; and log wired_mem by object type (internal vs non-internal). Resolves corrections 3-4.
3. (Medium, diagnostic) Log the agent's footprint and task_has_assertions() source at stuck demotion (the idle-warn patch
   already computes footprint there) to see whether it was over 15 MB at 303 s or grew later while doing un-boosted work.
4. (Low priority) Investigate why so many Adaptive daemons hold importance assertions for ~220 s (stuck path) on wuji vs
   sheng; only if a stock or sheng capture shows clean demotion instead.
5. Do not copy sheng's CI_ENABLE_METAL_GPU=0 / FORCE_SOFTWARE_RENDERER=0 (sheng board.toml
   [payload.runtime.launchd_job_environment]) unless wuji shows a Core Image SIGSEGV of the agent; none found.
