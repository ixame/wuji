# b6: why the Wi-Fi 96 MiB arena waited from 94 s to 127 s, and what to change

This was a read-only study (no repo edits, no adb, no boot).
Sources:
- the apfs-122-b5b-1 console (console-wuji.txt and `strings con.bin`) and its decoded BootLog slots
- apfs-121-b5-1, plus the older Wi-Fi boots apfs-114, 117 and 119 for comparison
- the XNU tree in out/.../xnu-work
- package/WujiWifi.c, WujiWifiProbe.cpp, WujiGpu.c and LegacyDisplayProbe.cpp at 3dd3730
- refs/UniXNU-sheng drivers/ShengUfs/NativeUfs.cpp
- UniXNU docs

## 1. Answer in short

- **It was not short of memory overall, only short of *free* pages.** The kernel manages 4.75 GiB. At 94 s about 1.74 GiB of that was wired and about 3.0 GiB was not. That 3.0 GiB is mostly reclaimable page cache and process memory.
- `KMA_NOPAGEWAIT` only succeeds when the free list already holds all 24,576 pages, plus the 128-page reserve, at the moment of the call. With native 4K pages, XNU's iOS pageout daemon keeps only **2,000 free pages (7.8 MiB)**. That is `VM_PAGE_FREE_TARGET_LIMIT`, a page count sized for 16K-page iOS, where it means 31 MiB.
- So a 96 MiB no-wait request fails whenever the system is in its normal state. It only works after a bulk release of memory, or after the retries themselves have pumped the pageout daemon (section 4).
- **The biggest single holder is the GPU buffer pool: 1024 MiB of contiguous wired memory, reserved at 36.58 s.** That is 22% of the RAM XNU manages and 58% of the wired count at 94 s.
- Next comes about 756 MiB of other wired memory:
  - boot-time wired (kernel collection, payload, vm_page array): 185 MiB
  - zones, page tables and stacks for about 350 processes, and the native-4K code-signature hash arrays: the rest
  - of that, about 75 MiB is zone free-element cache, which `zone_gc` gave back on apfs-121.
- **sheng reserves its Wi-Fi window in early boot**, inside NativeUfs storage start, before root/launchd. It is physically contiguous and 2 MiB-aligned: (96+1)/2 = 48 blocks of 2 MiB. wuji already follows the same rule for the GPU pool ("Reserve contiguous GPU buffer pool before launchd starts and fragments physical memory", WujiGpu.c:4891).
- **Recommendation:**
  1. Reserve the arena at boot, right after `pudding_gpu_init()`. Try contiguous and 2 MiB-aligned first; fall back to the page list, with page-wait allowed.
  2. Until then, drop `KMA_NOPAGEWAIT` (one-flag change).
  3. Do not shrink to 64 MiB as a fix.
  4. "Free something big" means moving the GPU pool outside XNU's window. That is a larger, loader-side project.

## 2. Memory facts (measured vs inferred)

| Item | Value | Source |
|---|---|---|
| DRAM on the device | 16 GB SKU (MemTotal 15,584,684 kB) | dts/wuji.dts:8, porting.toml:161 |
| RAM XNU manages | `owned_memory_size = 0x130000000` = **4.75 GiB = 1,245,184 pages** of 4 KiB | board.toml `[payload.adt]`; `vm_page_bootstrap: 1197808 free pages, 47376 wired pages` (sum = 1,245,184 exactly) |
| Wired at bootstrap | 47,376 pages = **185 MiB**: kernel.macho 96,583,680 B (92 MiB), the payload pieces behind it (trust caches, GPU addon, Data seed, ADT; the payload image is 128 MiB padded), vm_page array, boot page tables | con.bin line 4; payload/payload.json, kernel/kernel.macho size |
| Wired at about 36 s, before the GPU pool | 51,883 pages = 203 MiB | con.bin:113 |
| GPU buffer pool | **1024 MiB contiguous = 262,144 pages**, reserved at 36.58 s in 295 ms, pa 0x8ceb1c000 | console-wuji.txt:199-201 |
| Wired at 40 s | 332,483 pages = 1,299 MiB. Without the GPU pool: 70,339 pages = 275 MiB | console-wuji.txt:778 |
| Wired at 94 s | **455,756 to 455,796 pages = 1,780 MiB**. Without the GPU pool: about 193,650 pages = **756 MiB**. Growth from 40 to 94 s: +123,313 pages = **482 MiB** | apfs-121 console-wuji.txt:2086-2087; the same number in the task statement for apfs-122 |
| Reclaimable zone cache in that 94 s wired count | `zone_gc` dropped wired 455,796 → 436,614: **19,182 pages = 75 MiB** | apfs-121 console-wuji.txt:2087-2089 |
| Not wired at 94 s | 1,245,184 − 455,796 = **789,388 pages = 3,084 MiB** (file cache + anonymous + compressor + speculative + free) | derived |
| Free at 94-125 s | **below 24,704 pages (96.5 MiB) at all 16 tries.** No counter is in any log (see section 6) | inferred from the 16 failed `KMA_NOPAGEWAIT` tries |
| Free target / min / reserve (iOS, this RAM size) | 15 + free/100 = about 12k pages, **capped to 2,000 pages (7.8 MiB)**; min capped to 1,500; reserve 100 + 28 = 128 | xnu vm_pageout.c:245, 266-272, 4392-4427; vm_compressor_xnu.h:444 |
| How fragmented free memory was at 127 s | 24,565 physical runs for 24,576 pages: almost every page on its own | console-wuji.txt:2309 |
| Contiguous 96 MiB at 94 s | impossible: scanned 1,198,989 pages and found 0 | apfs-121:2086 |

Other wired items checked. None of them explains a 96 MiB gap that comes and goes:

- **Native-4K code-signature hash arrays** (`[cs 4k] files=79 MiB=5690`). These are wired `KMA_KOBJECT` arrays, and they live for the boot.
  - Size: 5,690 MiB is about 1.46 M 4K pages; at 20-32 B per hash that is **about 28-45 MiB**.
  - The pass runs from slot t=0 to t=26 s, which is kernel time 36-62 s.
  - Files over 32 MiB are read with `IO_NOCACHE`, so the 3 GB dyld shared cache does not stay in the page cache (ubc_subr.c, after line 5876; vfs_cluster.c:5249 dumps those pages).
- **Wi-Fi firmware cache** (amss 7.47 MB plus board, m3, aux and regdb): about 8 MB of heap.
- **The Data addon / Data volume is not in RAM**: `data-persist=2` puts Data on UFS through wuji-vud (`disk2s1 Data`). The packed Data seed is a 1.47 MB part of the boot payload, already counted in the 185 MiB above.
- **UFS bounce buffers** are negligible: wuji-vud uses "128 KiB data at 0x8ccb14000, 16 slots", and the USB arena is 53 KiB.
- **mbuf map**: "96 MB total pool size" is address space that fills on demand. It is not wired up front.
- **APFS object caches**: six `nx_mount` caches.
  - disk0/1/4 are opened by NativeUfs probing; disk3/2/5 are the mounted ones.
  - Their limits are 15,360-22,528 4K objects each, about 60-88 MiB each.
  - Those are limits, not usage. Actual use is unknown (unverified).
- **`kt_fixed_zones=120`** only caps the number of kalloc_type fixed zones (kalloc.c:463). It is a reference-board argument, and if anything it lowers fragmentation. It does not hold memory.
- **Where the 482 MiB of wired growth from 40 to 94 s most likely goes:**
  - launching about 350 processes: 4-level user page tables at 4K granularity, kernel stacks, IPC and VM-object / map-entry zones, plus the shared-region unnests logged at "triggered unnest"
  - the cs-4k arrays
  - IOKit/IOSurface wiring for backboardd and SpringBoard
  - about 75 MiB of zone free cache
  
  No per-tag breakdown exists in these logs. Use `zprint`, or the wired-by-tag (`VM_KERN_MEMORY_*`) counters, to confirm.

## 3. Why `KMA_NOPAGEWAIT` fails here (XNU code)

- `kmem_alloc` → `vm_page_alloc_list` (vm_resident.c:8680). It takes one page at a time. With `KMA_NOPAGEWAIT`, the first `vm_page_grab_options() == NULL` returns `KERN_RESOURCE_SHORTAGE` and frees every page grabbed so far (lines 8703-8718, 8757-8759).
- `vm_page_grab_slow` (line 5069) refills nothing for an unprivileged thread once `vm_page_free_count <= vm_page_free_reserved` (128).
- So the call needs `free_count >= 24,576 + 128` at the start, while the daemon only aims for 2,000. Success depends on luck.
- Without `NOPAGEWAIT`, the same loop calls `VM_PAGE_WAIT()` (line 8735). The pageout daemon then reclaims clean file pages, or compresses, until the request is met.
- The `max_mem/4` guard (8728-8734) does not apply, because 96 MiB is less than about 1.19 GiB.
- This is the normal path for any large wired kernel allocation on iOS.

## 4. What frees it by 127 s

No VM counters are logged, so this is inference. Two mechanisms fit, and they are not exclusive:

1. **The retries pump the pageout daemon.**
   - Each failing no-wait try first drains the free list down to the 128-page reserve. Draining below `free_min` (1,500) wakes the pageout daemon (`thread_wakeup(&vm_page_free_wanted)`, vm_resident.c:5223).
   - The try then fails and gives every page back. Free memory goes back to its old level plus whatever the daemon reclaimed meanwhile.
   - 16 tries that each net about 1,500 pages, starting from about 2,000, is about 26k pages, which is just the 24.7k needed. That matches "after 16 retries" well.
   - **Side effect:** every 2 s for 32 s, all other allocators (touch, GPU, launchd children) found the free list empty and had to page-wait briefly.
2. **The launch storm ending.** When processes exit, their anonymous pages go straight back to the free list, and once launches slow down nothing uses them up.
   - The older single-try code (apfs-114, 117 and 119, with a 25 s sleep) got the arena on the first try at **140.0-145.8 s**.
   - apfs-121 got it at about 151 s.
   - So past about 130-140 s, free memory naturally goes above 96 MiB.

Either way, nothing big and specific is released at 127 s: no jetsam or memorystatus lines, and no large exit in 120-127 s besides the `unixnu-wpa_supplicant` respawns.

## 5. sheng (official) and the docs

- refs/UniXNU-sheng drivers/ShengUfs/NativeUfs.cpp:1279-1380 works like this:
  - It sets up the window **inside the storage host start**, next to the UFS stream, before root mount and launchd.
  - It is gated by boot-arg `wifi>=2`, so it is reserved on every Wi-Fi boot, whether or not Wi-Fi later starts.
  - `wifi-dma-mib`: default 96, clamped to 48..128. It allocates `(MiB+1)/2` blocks of 2 MiB with `IOBufferMemoryDescriptor kIOMemoryPhysicallyContiguous`, aligned to 2 MiB, and retries one block larger if the address is not aligned.
  - It maps the window with **2 MiB L2 block entries**: 48 entries and 2 table pages.
  - It verifies contiguity across XNU's 64 MiB UPL split.
- sheng's comment: "The former 48 MiB window exhausted before HTC startup on WCN7850".
- UniXNU docs zh/drivers/ath12k-wifi.md:38: "Wi-Fi DMA 窗口为 128 MiB" ("the Wi-Fi DMA window is 128 MiB"). LLM-Docs: 96 is `[pending upstream]`, 128 is the upstream default.
- zh/porting/network.md:49 says the reference implementation gets its DMA region from `native_ufs_extra_*`, which is created at storage init. Boards with another DMA implementation must provide an equivalent board service.
- So **early reservation is the official way.** wuji's 94 s reservation is the outlier.

## 6. Options, ranked

### 1. Reserve the arena at boot (best). This is the official pattern and wuji's own GPU pattern.

- **Where:** in LegacyDisplayProbe.cpp, right after `pudding_gpu_init()` (line 658, about 36.6 s, before launchd at 57.9 s). Expose something like `wuji_wifi_reserve_early()` from WujiWifi.c and call it only when `wuji-f` has the Wi-Fi stack bit (0x20000) without the survey bit.
- **What:** about 900k pages are free at that time. A 1 GiB contiguous request succeeded there in 295 ms, so a 96 MiB one should be fast.
  - Allocate it with `kmem_alloc_contig(..., 2 MiB alignment)`, as sheng does, without NOPAGEWAIT.
  - Fall back to the current `kmem_alloc` page list if that fails.
  - Also allocate the 320 KiB contiguous table pages (`wifi_contig(WIFI_TABLE_BYTES)`) there.
  - `wuji_wifi_board_dma` then only takes the stored arena (`d->arena` is already designed to arrive pre-reserved: `wifi_arena_alloc`'s first branch).
  - Keep it out of the apps-SMMU lock. Only memory moves earlier: SMMU slot and bank selection, the WCOMB attributes (`wifi_nocache`) and bus mastering stay at 94 s.
- **Gains:**
  - The 33 s wait is gone, and Wi-Fi starts at about 94.8 s instead of 127.5 s.
  - No free-list draining every 2 s.
  - One physical run instead of 24,565, so the 375 ms `ArmSmmu4KBuild` for 24,565 ranges becomes trivial.
  - 2 MiB blocks become possible later, as in sheng.
- **Cost:** 96 MiB is wired from 36 s instead of 127 s, while about 3 GiB is still pageable. It is wired for the rest of the boot anyway.
- **Middle option:** reserve at 56 s (launchd start, the start of the late probe). It probably works too, but it is unproven: the cs-4k pass runs until about 62 s and the launch storm starts at 58 s. 36.6 s is the only time with proven room.

### 2. Allow page-wait immediately (quickest; do it now, and keep it as option 1's fallback)

- In `wifi_dma_setup`, make the first `kmem_alloc` use `KMA_DATA | KMA_ZERO` (no `KMA_NOPAGEWAIT`). The loop already does this at its 31st try, after 60 s.
- Expected result: the pageout daemon reclaims about 24k clean pages out of about 3 GiB that is not wired. That should take well under a second at 94 s.
- **Risk:** it blocks only the Wi-Fi thread, which runs outside the SMMU lock. Under real memory pressure it could push the compressor or jetsam. That is the normal iOS cost of a wired allocation, and smaller than the current 16 drains.
- If you want a guard, wait first through `vm_page_wait(THREAD_INTERRUPTIBLE)`, or put a timeout around the call.

### 3. Shrink to 64 MiB (do not use it as the fix)

- 64 MiB is 16,384 pages, which is still 8 times the 2,000-page free target. `NOPAGEWAIT` would still fail at 94 s.
- The measured peak of 53.7 MB comes from an **unassociated** en0. apfs-117, 119 and 122 all show 53,690,304-53,699,008 B, with no link and no traffic. 64 MiB leaves about 12 MB of headroom.
- The arena is the stack's general DMA allocator, so TX/RX buffers and per-peer REO queues grow it after association.
- sheng saw 48 MiB run out on WCN7850, and the docs say 128.
- Consider 64 MiB only after measuring the peak under association and traffic. Its only benefit is 32 MiB of RAM.

### 4. Free something big earlier (no quick candidate)

- **GPU pool, 1 GiB.** It is needed and its usage is not reported.
  - The real lever is a **loader carve outside XNU's window**. `gpu_pool_reserve` already accepts `/chosen/pandora-gpu-pool`, pudding's carved pool; about 11 GB of DRAM on this SKU is unused by XNU.
  - That would free 1 GiB of XNU-managed RAM, and the Wi-Fi window could be carved the same way.
  - It needs a UniXNU payload/ADT feature, which pudding's mkadt has and UniXNU's wuji payload does not.
  - It also needs proof that the target DRAM is free of Android, TZ and Gunyah carve-outs.
  - This is a longer-term project.
- **Zone cache, about 75 MiB:** calling `zone_gc` before the request would only help a no-wait try. Page-wait makes it unnecessary.
- **Boot payload and Data:** fixed at 185 MiB from t=0, including the 92 MiB kernel. Nothing in it is freeable at 94 s, and the Data volume is on UFS.

## 7. Instrumentation for the next Wi-Fi boot

WujiWifi.c is built into the kernel (bsd recipe), so it can read the globals directly.

- On every failed try, log these:
  - `vm_page_free_count`
  - `vm_page_free_target`
  - `vm_page_free_reserved`
  - `vm_page_speculative_count`
  - `vm_page_active_count`
  - `vm_page_inactive_count`
  - `vm_page_wire_count`
  - `VM_PAGE_COMPRESSOR_COUNT`
  - `vm_page_pageable_external_count`
- Log them again once at the early reservation.
- This decides section 4, mechanism 1 versus mechanism 2.
- BootLog.c's `[mem]` row (BootLog.c:2657) never shows up in the apfs-120/121/122 slots. Its weak imports (`max_mem`, `sane_size`, `vm_page_free_count`) apparently do not resolve, so that row cannot be relied on today.

## 8. Risks / caveats

- Free page counts were never logged, so "free < 96.5 MiB at 94-125 s" is inferred from the allocator's behaviour, not measured.
- The breakdown of the 482 MiB of wired growth is an estimate. Only the GPU pool, the bootstrap figure, the zone_gc amount and the cs-4k byte count are measured.
- An early contiguous reservation takes 96 MiB right after the 1 GiB GPU pool. If DarwinBoot's window or the GPU pool ever grows, check that the contiguous try still succeeds; the page-list fallback covers a failure.
- An early reservation must not be freed if the later Wi-Fi bring-up fails after bus mastering. pudding's rule already keeps `d` and the arena for the boot.
- Removing `NOPAGEWAIT` makes the Wi-Fi thread wait under real memory pressure. It runs outside the apps-SMMU lock, so touch and audio are not affected.

## Critic

I checked every claim against the apfs-120, 121 and 122 consoles, `strings con.bin`, the decoded BootLog slot, xnu-work, wuji-align at 3dd3730 and refs/UniXNU-sheng. This was read-only: no repo edits, no adb, no boot.

### Confirmed (with evidence)

- **4K free-page limits.** On iOS, VM_PAGE_FREE_TARGET_LIMIT is 2000, MIN_LIMIT is 1500 and RESERVED_LIMIT is 100 (vm_pageout.c:266-268). COMPRESSOR_FREE_RESERVED_LIMIT is 28 (vm_compressor_xnu.h:444), so the reserve is 128.
- **KMA_NOPAGEWAIT.** It fails on the first NULL grab and frees the partial list (vm_resident.c:8703-8718, 8757-8759).
- **Waking the pageout daemon.** The grab slow path gives an unprivileged thread nothing once free <= reserved, and wakes the daemon below free_min (5129-5137, 5222-5224).
- **The loop.** In wifi_dma_setup, NOPAGEWAIT is used for t<30 with a 2 s sleep, and the try at t=30 is allowed to wait (WujiWifi.c:884-891).
- **apfs-122 timeline.**
  - Wi-Fi starts at 94.291 s.
  - "wired arena after 16 retries" at 127.071 s.
  - 24,565 runs, and the table build takes 375 ms (127.460 s).
  - The peak is 53,690,304 B with no association (158-428 s).
- **Wired counts and GPU pool.** Wired is 332,483 at 39.99 s. The GPU pool is 1024 MiB, reserved in 295 ms at 36.581 s, pa 0x8ceb1c000. Bootstrap is 1,197,808 free + 47,376 wired = 0x130000000/4K.
- **apfs-121 at 94.5 s.** A contiguous scan of 1,198,989 pages found 0 runs and stole 0 pages. zone_gc then went from 455,796 to 436,614, which is 19,182 pages.
- **GPU pool allocation.** It uses kmem_alloc_contig with no NOPAGEWAIT (WujiGpu.c:792, gpu_pool_reserve 2562+), so a contiguous allocation that early is proven to work.
- **sheng's window.** NativeUfs.cpp:1279-1395 matches the description:
  - default 96 MiB, clamped to 48..128
  - (MiB+1)/2 blocks of 2 MiB, with one extra block if the address is misaligned
  - 2 table pages
  - a contiguity walk across the 64 MiB UPL split
  - reserved at storage start

### Refuted or corrected

1. **"apfs-121 got it at about 151 s" is false.**
   - apfs-121 never got the arena. The NOPAGEWAIT try and the contiguous fallback both failed under the lock. The log shows "stopped in own SMMU context for SID 0x1401 (phase 3): 12" (ENOMEM) at 94.592 s, and there is no later DMA arena line up to the 600 s autoreset.
   - The "(it worked at 151 s)" comment in WujiWifi.c:879 is not backed by this capture.
   - Single tries that succeeded on the first attempt: apfs-120 at 137.5 s (start 118.98 s), apfs-119 at 140.0 s, apfs-117 at 145.4 s, apfs-114 at 145.8 s.
2. **"Fails whenever the system is in its normal state" is overstated.**
   - Four boots had at least 24.7k free pages at 137-146 s on the first try. So "free pinned at the 2,000-page target" is a transient during the launch period (roughly 37-130 s), not the steady state.
   - The conclusion still holds: a 96 MiB NOPAGEWAIT allocation is a gamble on timing.
3. **The pump arithmetic is not supported.**
   - A failing try holds the drained pages only until its next grab returns NULL, which takes microseconds to milliseconds. Then it gives them back, so the daemon finds free >= target almost at once and stops.
   - Nothing ratchets the surplus up across the 2 s sleeps.
   - A more credible bulk source is the GC thread (vm_pageout.c:5540-5605). compute_pageout_gc_throttle wakes it whenever the daemon has considered pages, and it runs stack_collect, buffer-cache collect and zone_gc(TRIM).
   - The only bulk free measured is zone_gc's 19,182 pages, about 78% of the 24.7k needed.
   - Still unproven either way. Only instrumentation can decide.
4. **"24,565 runs shows how fragmented free memory was" is wrong.**
   - vm_page_alloc_list builds the list by prepending pages from per-CPU magazines and free queues. The run count reflects the allocator's order, not physical fragmentation; apfs-113/114/117/119/120 all show 24,564-24,573 runs.
   - The real fragmentation evidence is apfs-121's contiguous scan at 94.5 s, which found 0 runs.
5. **The launchd time is wrong.**
   - load_init_program runs at 37.429 s (apfs-122 console:642). The 57.96 s line is launchd's own syslog output.
   - The early slot after pudding_gpu_init (36.58 s) is still before launchd, but only by about 0.85 s.
   - The "middle option at 56 s" is about 19 s into userspace, not "launchd start".
   - "The launch storm starts at 58 s" should read about 37.4 s.
6. **Physical 2 MiB alignment needs pnum_mask.**
   - kmem_alloc_contig(map, &va, size, mask, max_pnum, pnum_mask, flags, tag): `mask` is VA alignment, and physical alignment is `pnum_mask` (vm_kern_xnu.h:565-588, cpm_allocate → vm_page_find_contiguous).
   - The existing wifi_contig passes (PAGE_MASK, 0, 0), so reusing it gives no 2 MiB physical alignment. Use pnum_mask = 0x1FF.
   - Never pass max_pnum. apfs-122 console:113-116 and 778-781 show requests limited to low pages (low=997375 / 1048575) failing after scanning 1-2 pages, because all of XNU's RAM sits at pa >= 0x8_0000_0000.
7. **The gate is wrong.**
   - The stack needs wuji-f bit 0x2 and 0x20000, without 0x10000 (WujiWifi.c:20-27).
   - The size must come from the same wifi-dma-mib parse and clamp that wuji_wifi_board_dma uses (WUJI_WIFI_DMA_MIB_MIN/MAX).
   - The boot command line is full (978 chars), so in practice the size is 96.
8. **The [mem] row diagnosis is wrong.**
   - BootLogDefaults.c:92-94 (build/sheng-source-storage) gives weak hidden defaults for max_mem, sane_size, vm_page_wire_count and vm_page_free_count. Their addresses are never NULL.
   - The format string is compiled into BootLog.o.
   - The [memory outside] row just before it does print, from a default, because the iPadOS kernel lacks ml_outside_memory_pages. Why [mem] is missing is unknown.
   - Practical fix: log the VM counters with WUJI_LOG from WujiWifi.c. WujiWifi.o is in build/native-legacy-display, not a "bsd recipe", but it links the private kmem_alloc_contig_guard, so it is kernel-linked and can read the globals.
9. **The 94 s wired count for apfs-122 was not measured.**
   - apfs-122 logs no contiguous scan at 94 s, because the loop reserved the arena before the lock. The 455,7xx figure is apfs-121's.
10. **The 16 GB figure is not from these logs.**
    - It comes only from porting.toml:161. The apfs-122 android-dmesg and console have no MemTotal or Memory: line.
    - XNU's 4.75 GiB is measured (board.toml:112 and the bootstrap sum).

### Missed: official lever for "free something big"

- UniXNU has profiles/os/macos-27.3-26C5035r/patches/xnu-12377/window-outside-memory-adoption.patch (sheng dlc16, docs/zh/devices/sheng-dlc16.md:59,262).
  - DarwinBoot lists free DRAM outside XNU's window, and the kernel adopts it as ordinary VM pages after a probe load.
- wuji already logs "[memory outside] adopted 0 pages", but the iPadOS 27 profile does not carry the patch.
- On a 16 GB SKU with a 4.75 GiB window, this is a far bigger lever than carving the 1 GiB GPU pool. It is an official component, so evaluate it before a wuji-specific carve.
- The same Gunyah, TZ and Android carve-out caveat applies.

### Corrected, evidence-ranked plan

1. **Early reservation** (proven feasible: 1 GiB contiguous in 295 ms at 36.58 s through the same API).
   - Add wuji_wifi_reserve_early() to WujiWifi.c and call it right after pudding_gpu_init() (LegacyDisplayProbe.cpp:658), before load_init_program at 37.43 s.
   - Gate: wuji-f has 0x2 and 0x20000 and not 0x10000.
   - Arena: kmem_alloc_contig(kernel_map, &va, mib<<20, PAGE_MASK, 0, 0x1FF, KMA_DATA|KMA_ZERO, VM_KERN_MEMORY_IOKIT), with no NOPAGEWAIT and no max_pnum. Fallback: kmem_alloc of a page list without NOPAGEWAIT.
   - Tables: also reserve the 320 KiB via wifi_contig.
   - wifi_dma_setup uses the stored arena if present. The existing `if (!d->arena)` branch in wifi_arena_alloc already supports that. The SMR/bank choice, wifi_nocache and bus mastering stay at 94 s under the apps-SMMU lock.
   - Expected: 1 range instead of about 24.5k, a trivial table build, and Wi-Fi at about 94.8 s.
2. **Interim and fallback (one flag).**
   - Drop KMA_NOPAGEWAIT from the first try in wifi_dma_setup and from the single try in wifi_arena_alloc.
   - Keep the no-wait try only if you want a non-blocking probe, and then without the 2 s drain loop.
3. **Instrumentation on the same boot.**
   - Log these with WUJI_LOG at each failed try (if any remain) and at the early reservation:
     - vm_page_free_count, free_target, free_min, free_reserved
     - speculative, active, inactive and wire counts
     - VM_PAGE_COMPRESSOR_COUNT
     - vm_page_purgeable_count
   - Add a zprint-style zone total if it is cheap.
   - This decides the GC-thread versus launch-settling question.
4. **Keep 96 MiB.** 64 MiB fixes nothing (16k pages is still 8 times the target), and the 53.7 MB peak is from an unassociated en0.
5. **Longer term.** Evaluate porting window-outside-memory-adoption to the iPadOS profile, or the /chosen/pandora-gpu-pool carve (gpu_pool_reserve already honours it), to take the 1 GiB GPU pool out of the window. Either one needs a DRAM map with no Gunyah, TZ or Android owners.

### Remaining risks

- Free counts are still unmeasured, and the mechanism that releases memory between 95 and 127 s is unproven.
- The early slot is only about 0.85 s before launchd, and it is on the probe path. The contiguous scan and zeroing of 96 MiB should take about 30 ms (scaled from 295 ms for 1 GiB), but that is an estimate.
- If the early reservation is wasted (Wi-Fi later bails before bus mastering), that is 96 MiB per boot. Free it only on failure paths before any SMMU mapping (existing rule: d->ranges == 0).
- A page-wait allocation can block the Wi-Fi thread under real pressure. It runs outside the apps-SMMU lock, so touch and audio are unaffected.
- Adopting outside memory is a macOS-profile patch. Porting it to iPadOS 27 xnu is unproven work.
