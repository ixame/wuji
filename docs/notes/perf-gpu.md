# wuji GPU (Adreno 840): frequency, bandwidth, fence polling, submit latency, power

Read-only audit. Sources: `wuji-align/package/WujiGpu.c`, `WujiGpuPerf.c` and `WujiAdrenoUserClient.cpp`; `board.toml`; the DT in `captures/wuji-gpu/wuji.dts`; the live replay `scratchpad/usb-live127.txt`; `captures/apfs-127-stale-1/console-wuji.txt`; the DCVS runs `captures/apfs-89..92/console-wuji.txt`; and the references: pudding `scripts/pudding_gpu.c`, myron `package/MyronGpuPower.cpp` (official SM8850/A840), sheng `package/GpuPowerProbe.cpp` and `ShengGmuVotes.c`, data-a-live `docs/GPU_PLAN.md`, `PLAN.md` and `HANDOFF.md`, UniXNU `drivers/Adreno740` and Turnip `tu_knl_darwin.cc`.

## TL;DR (中文)

- **The GPU is pinned at one level. There is no frequency scaling (DCVS).** `pandora_gpu_perf=9` holds the GPU at 500 MHz (RPMh corner 0x50 = LOW_SVS_L1) for the whole boot. When this boot-arg is set, `gpu_thread` never starts the DCVS thread, so this boot also has no GPU busy statistics and no GPU thermal cap. This is a deliberate workaround: on wuji, crossing from ≤500 to ≥578 MHz hard-reset the tablet, and fixed 500 MHz is the setting that proved stable.
- **Bug 1: the DDR bandwidth vote is far too low.** On the fixed path the bandwidth vote defaults to `pandora_gpu_bw=1`, which is 2,136,718 KBps (≈2.1 GB/s). The tablet's own DT pairs 500 MHz with bus-freq 3 (6.07 GB/s), with an allowed range of bus-min 2 (5.29 GB/s) to bus-max 5. So the current vote is below Android's own minimum for this level. The official myron (same SoC) and sheng both make the bandwidth follow the level. This is a likely cause of jank in memory-bound composition.
- **Is 500 MHz too high or too low?** For everyday UI it is too high, which wastes power. In the earlier wuji DCVS runs (apfs-89..92, levels 160..500), the GPU was 0–24 % busy, mostly at 160–222 MHz; only a few heavy 10 s windows reached 35–44 % busy with 500 MHz used 61–88 % of the time. Android's own initial level for this speed bin is 222 MHz. So 500 MHz is about right as a ceiling. As a constant level it keeps the GPU 2–3× faster than the work needs, around the clock. On top of that, OOB GPU_SET is held forever, there is no IFPC/slumber and hardware clock gating is off, so the GPU never powers down, even with the screen off.
- **The fence-poll "timeouts" are not errors.** Turnip's retire sweep makes non-blocking checks (timeout 0) on whether a fence is done. That is about 960 checks a second during 120 Hz animation, 4 per submission, each one a system call. The GPU interrupt itself is healthy: 19,997 of 20,000 fences were completed by interrupt, and a waiter woke at the 2 ms timeout to find its fence already done only 47 times. The official fix is the shared read-only status page (`NativeAdrenoParamsStatusPage`), which wuji does not offer yet.
- **Bug 2: submission takes too long (535–934 µs).** It grew from about 100 µs at 90 s to about 800 µs after 340 s. Almost all of it is the per-submission walk over every page of every IOSurface the client has imported (`gpu_flush_all`, `pmap_is_modified` on each page), and the log shows "flushed 0 MiB", so the walk finds nothing to do. At 240 submissions a second that costs about 20 % of one little core, inside the global GPU lock. The official fix is the scoped submit manifest (`NativeAdrenoParamsSubmitManifest`).
- **Power:** the ≈5 W input at 36–40 s was measured before the GPU had any client (backboardd opened at 63.6 s), so it says nothing about the GPU. GPU temperature peaks at 69 °C, and only from heat spreading over from the CPU; it is about 40 °C in steady use, far below the 95 °C trip. The GPU is not thermally limited. The GPU-side saving is in idle power.

---

## 1. What `pandora_gpu_perf=9` actually does

`WujiGpu.c` `gpu_level8()`, at boot level 8:

```c
uint32_t perf = 1, bwi = 1;
(void)PE_parse_boot_argn("pandora_gpu_perf", &perf, sizeof(perf));
(void)PE_parse_boot_argn("pandora_gpu_bw", &bwi, sizeof(bwi));
...
vote[2] = perf;  vote[3] = bwi;     /* HFI_H2F_MSG_GX_BW_PERF_VOTE */
```

The log line `[PUGPU]: HFI GX vote 500 MHz, 2136718 KBps ACKED` (36.68 s) shows this vote: perf index 9 is `gpu_opps[8]` = 500 MHz at RPMh level 0x50, and bandwidth index 1 is `gpu_ddr_kbps[1]` = 2,136,718 KBps.

`gpu_thread()`, at level 14:

```c
if (u && !PE_parse_boot_argn("pandora_gpu_perf", &fixed, sizeof(fixed))) {
    kernel_thread_start(gpu_dcvs_thread, ...);   /* only without pandora_gpu_perf */
}
```

Consequences while `pandora_gpu_perf` is set:
- **No DCVS.** There is no `[PUGPU] DCVS:` line in usb-live127 or console-wuji, and the 500 MHz / 2.1 GB/s vote holds for the whole boot.
- **No GPU busy counter.** The busy counter (GMU XO power counter 0) is set up only by the DCVS thread, so this boot cannot say how loaded the GPU was.
- **No GPU thermal cap.** `pandora_gpu_thermal_top` and `pandora_gpu_body_top`, which `wuji_cpu.c` writes, are read only inside `gpu_dcvs_thread`. Today's logs show "gpu cap 0" and the GPU peaked at 69.4 °C, so nothing is lost yet. A heavy GPU app (WebKit.GPU, games) would have no thermal protection.
- **No `[PUGPU] GMU:` health line** (printed every 2 s by the DCVS thread).

`WujiGpuPerf.c`, despite its name, contains no performance code. It only attaches the GPU interrupt (SPI 300 / INTID 332, as sheng and myron do). Its header says so: "DCVS is not touched here: pandora_gpu_perf stays the GPU's level."

Turned on and working: ACD (`ACD: ... table (15 levels, mask 7fff0) ACKED`) and CLX/IFF_PCLX (`CLX: ... ACKED`), both as KGSL does on wuji's Android. ACD also reduces voltage margin, which is a power win.

Not done: IFPC (the power-up list has no IFPC registers), GMU slumber/power collapse (OOB GPU_SET is held for good from level 14), hardware clock gating (`gw(0x3c00, gr(0x3c00) & ~1u)`, "clock gating stays off"), and any bandwidth scaling.

## 2. Bandwidth: the fixed path votes below Android's own minimum

wuji DT, `qcom,gpu-pwrlevels-2` (speed bin 0x111, the one `WujiGpu.c` header names):

| level | MHz | RPMh | bus-freq (default) | bus-min | bus-max |
|---|---|---|---|---|---|
| @10 | 500 | 0x50 LOW_SVS_L1 | **3 (6.07 GB/s)** | 2 (5.29 GB/s) | 5 (8.17 GB/s) |
| @16 | 222 | 0x34 | 1 | – | – |

The bin's `qcom,initial-pwrlevel = <0x10>` is 222 MHz, which is also what `DCVS_INITIAL` uses.

`gpu_opp_bw[]` in `WujiGpu.c` (from the same DT) already maps level 9 to index 3, but only `gpu_vote()` in the DCVS thread uses that table. The fixed path ignores it and votes index 1, which is **below the DT's bus-min for 500 MHz**.

How the reference drivers handle a fixed level:
- **myron** (official UniXNU SM8850/A840, `MyronGpuPower.cpp` ~l.387): `myron-gpu-perf=N` "votes that GPU level ... and takes its DDR index" (`m.t.bw_index = mhf_gpu_levels[perf].bw`). Only an explicit `myron-gpu-bw` overrides it. Its comment: "The UI renders in system memory, so the DDR level bounds every frame."
- **sheng** (`GpuPowerProbe.cpp gpuVote` + `ShengGmuVotes.c ShengGmuPerfVote`): every vote, the boot vote included, takes the level's own bandwidth. Its host tests check `sheng_gpu_bandwidths[bw]==sheng_gpu_opps[p].kbps`.
- **pudding / data-a-live** (0196): same code as wuji, with bandwidth 1 by default. But pudding runs DCVS (160–1200 MHz, bandwidth from the DT), so in practice it never uses the fixed path. wuji is the only board running this path in production.

Why it matters: backboardd composites 2560×1600 surfaces (`bytes fa0000` = 16 MiB each) at `vsync=120`. Scanout alone is about 2 GB/s, and composition reads several layers and writes one. The GPU's 2.1 GB/s BCM vote (SH0/MC0) is the only DDR vote this port makes for graphics: there is no CPU memlat/bwmon voter, and the DPU keeps whatever the bootloader left. So the GPU can starve on DDR even at 500 MHz. In apfs-89..92 (DCVS with the DT bandwidth), the GPU was only 4–24 % busy at 160–222 MHz with bandwidth 1–2. Under heavy scenes it saturated at 500 MHz with bandwidth 3. Fixed 500 MHz with bandwidth 1 is a combination no Android level uses.

## 3. Is 500 MHz too low or too high?

There is no busy data for the fixed boots (see §1), so this uses the four wuji boots that ran DCVS capped at 500 (`pandora_gpu_perf_max=9`):

| boot | typical 10 s windows | heavy windows |
|---|---|---|
| apfs-89 | busy 0–8 %, 222 MHz 47–98 % | – |
| apfs-90/91 | busy 4–23 %, mostly 160–222 MHz | 422–500 MHz bursts |
| apfs-92 (1567 s, hands-on) | busy 0–29 % (most) | 35 %, 36 % and 44 % with 500 MHz for 61–88 % of the window |

Other data on the same chip:
- **pudding:** DCVS sits at 222 MHz 95–98 % of the time at UI load ("busy 0%").
- **data-a-live PLAN post22/post28:** busy 5–25 %, mostly at 222 MHz; heavy wallpaper scenes reach 66 % busy at 726 MHz; their HANDOFF lists "DCVS can't keep up" as the stutter cause and plans a frame-deadline governor.

Conclusion: for the iPadOS desktop, 500 MHz has about 2–3× headroom. It is not the cause of jank; the bandwidth vote (§2) and CPU-side submission cost (§5) are more likely. A constant 500 MHz does cost idle power: the GX rail sits at LOW_SVS_L1 instead of LOW_SVS_D2 (0x34, 222 MHz), with ungated clocks running at 2.25× the frequency. Heavy apps would want more than 500 MHz, but ≥578 MHz (RPMh **SVS**, 0x80) is the corner that has reset wuji (memory: apfs-71..88), so 500 stays the ceiling for now.

Note: the comments in `WujiGpu.c` call level 10 the "NOM boundary". In RPMh terms 0x80 is **SVS**, and NOM is 0x100 (902 MHz). The resets therefore happen at the first step out of the LOW_SVS family. That is where the GX→MX/GMXC dependency vote in the perf table (`dep = (0x3fff<<14)|(j<<8)|0xff`, j = first mx level ≥ gx level) changes corner. That makes it a useful lead for the reset hunt: compare the HFI perf table for levels 9 and 10 against the one KGSL sends on Android. The difference from pudding (where DCVS to 1200 MHz is stable) is the Lenovo `gen80200_gmu.bin` build plus Gunyah.

## 4. Fence-poll "timeouts" (`[PUGPU-UC] client N short fence polls timed out ~100k times`)

- The counter (`WujiAdrenoUserClient.cpp` ~l.649) counts `WaitFence` calls with `timeout_ns ≤ 2 ms` that returned `kIOReturnTimeout`. It is one static counter for all clients; the client number shown is whoever hit the 1000th poll.
- Who calls it: Turnip `tu_knl_darwin.cc darwin_collect_retired()` → `dw_wait_fence_raw(dev, bo->fence, 0)`, a non-blocking "is it done?" check for each pending BO-retire entry. A timeout here only means the fence is still in flight; nothing hung.
- Rate: about 960 a second during the steady 344–369 s stretch (240 submissions a second = 120 Hz × 2) is 4 checks per submission, about 1–1.5 k a second during interaction, and about 3 a second when idle. There are no `fence ... timeout ... ms` long-wait lines anywhere, so there are no GPU hangs.
- The interrupt path is healthy: `20000 submits; irq attached 1 (0): 19997 (fences 19997, empty 0, storms 0, state 2) ; waits slept 29620, missed 47`.
- Cost: each check is one IOKit trap (≈3–10 µs), so about 0.5–1 % of a core. Minor.
- **Official fix:** Turnip already has a no-trap path (`dw_read_shared_status`, "M4.9 R2-1: 0-trap userspace fast path via RO shared fence/status page"). It is used only when the kernel advertises `NativeAdrenoParamsStatusPage` (32) and serves `clientMemoryForType(NativeAdrenoStatusPageType 'STAT')`, a 64-byte `NativeAdrenoSharedStatus` updated under a seqlock (UniXNU `drivers/Adreno740/NativeAdrenoPublish.cpp` `gStatusPage` / `publishSharedStatus`). wuji's `Query` returns only `HostImport | OwnedCoherent`. Porting it means: one wired page; update `submitted`, `global_retired`, `ring_retired[0]`, `fault_epoch`, `flags = IrqRetire` from `pandora_gpu_submit` and `pandora_gpu_irq`'s fence path; map it read-only. The retire sweep's checks then cost nothing.
- Optional log hygiene: count only timeouts with `timeout_ns != 0`, or label the line "non-blocking checks still pending", so the number stops looking like an error.

## 5. Submission latency: SUBMIT average 535–934 µs, max 5.2 ms

From usb-live127:

| time | submits/line | avg | max | IBs each |
|---|---|---|---|---|
| 89–92 s | 500 | 96–112 µs | 0.8–1.4 ms | 2 |
| 143–267 s | 500 | 256–416 µs | up to 2.0 ms | 3–4 |
| 297–340 s | 500 | 365–778 µs | up to 3.9 ms | 3–9 |
| 344–369 s (steady 120 Hz) | 500 per 2.083 s | **780–814 µs** | 0.9–2.1 ms | 2 |
| 655–687 s | 500 | 535–934 µs | up to 5.2 ms | 3–6 |

Every line reads `flushed 0 MiB each (flushall 1)`.

What `pandora_gpu_submit()` does under `gpu_lock`:
1. IB lookup over `gpu_bos[4096]` (with a hint). Cheap.
2. Reads the first dword of IB0 (pool BO; this pool is kernel memory, "reserved (297 ms)", so `gpu_pool_map` costs nothing).
3. Waits for ring room. Cheap.
4. **`gpu_flush_all()`** is forced on because `gpu_coherent && !gpu_hw_coherent` (wuji: no hardware IO coherence). For each of the client's imported BOs, for each 4 KiB entry of `b->pages` (a 16 MiB surface is 4000 entries, about 1000 16 KiB kernel pages): `pmap_valid_address` + `pmap_is_modified`, and `pmap_clear_modify` + `flush_dcache64` only if dirty.
5. `gpu_reuse_check` (16 history entries × IBs) and `gpu_submit` ring writes plus the fenced WPTR. Cheap.

With 10–20 live 16 MiB imports (18 large imports were logged; smaller ones are not), step 4 makes 40–80 k loop iterations and 10–20 k `pmap_is_modified` calls per submission. That fits about 800 µs, and it grows with the number of imports over the session, which matches the 100→800 µs drift. "flushed 0 MiB" shows that in steady state nothing was dirty, so the walk is pure overhead. At 240 submissions a second it is about 190 ms of CPU a second (≈20 % of one little core at 1670 MHz). It also runs inside the global GPU lock, which serialises every other client's submit, map, free and fence check, and it lands on backboardd's render thread (≈1.6 ms of each 8.3 ms 120 Hz frame).

Fixes:
- **Official way:** the scoped submit manifest. Turnip sends the exact BOs a job touches (`NativeAdrenoAbiSubmitManifest`, method SubmitManifest, enabled by `NativeAdrenoParamsSubmitManifest`), and UniXNU `NativeAdrenoSubmit.cpp` maintains only those (`acquireImportedScoped`, `collectAcquireScoped`, `publishMappedScoped`). wuji's method table has SubmitManifest set to `0xffff` (unsupported). Supporting it means: accept the manifest; for each listed import with CPU access, do the dirty-page clean on that BO only; fall back to the full walk when `!manifest.complete`.
- **Short-term, low-risk:**
  1. Split the SUBMIT line into lookup / ring-room / flush / frame times, so the walk's share is measured rather than inferred.
  2. Step the inner loop by kernel page: skip the remaining 4 KiB entries of a 16 KiB page in one jump instead of `continue` per entry. This removes about 3/4 of the iterations; the `pmap_is_modified` calls stay.
  3. Keep a per-import `last_dirty_check_seq` and skip an import already checked since the last time any CPU view of it changed.
- Related: the little cluster stays at level 11 (1670 MHz) at 399 s. A faster CPU would shorten the walk, but that treats the symptom; see the CPU report.

## 6. Power

### Measured
- **Input power** (`usbuV=4782000 usbuA=1041000` ≈ 4.98 W, at 39.7 s; battery 100 %, status 4 = full, `uA=-34000`). Across all captures USB input sits at 0.99–1.09 A at 4.7–4.8 V (probably current-limited near 1 A; `icl=1500000`). Battery current switches between about −0.58 A (charging) and +0.2 A (full, topping up). Total system draw is roughly USB in + battery discharge, about 4.8–5.7 W. **All of these readings are from 36–64 s**, while the CPU governor was starting both domains at their top levels (27/26) and before the first GPU client (backboardd opened at 63.6 s). They do not measure GPU power. There are no battery lines after 40 s in usb-live127 (only 4 cycles logged).
- **GPU temperature:** 34.9 °C at 39.9 s; 64.7–69.4 °C during the CPU heat spikes at 65–88 s (little cores at 105 °C; the GPU sensors show heat from the CPU, not GPU load); 42.6 °C at 99.9 s; 39.5 °C at 399.9 s. `gpu cap 0` throughout. The GPU is not thermally limited.

### Expected (estimates, not measured)
- **GPU idle floor:** GX on, at 500 MHz / LOW_SVS_L1, with hardware clock gating off and no IFPC or slumber. This draws constantly, screen on or off. data-a-live `GPU_PLAN.md` item 7 lists the same gap: "GPU 开机后一直全开（OOB 不放、没有 IFPC），熄屏也不断电" (after boot the GPU stays fully on: OOB is never released, there is no IFPC, and it stays powered even with the screen off). Rough size: one to a few hundred mW. Clock-tree power scales with f·V², so going from 500 MHz at 0x50 to 222 MHz at 0x34 should cut idle clock power to roughly a third. The bandwidth fix (§2) adds DDR power only while the vote is held; voting bandwidth 1 at idle and 3 at 500 MHz, as DCVS does, keeps it low.
- The two CPU-side items (§4 and §5) cost about 20 % of a little core during animation. On this chip that is likely more power than the GPU's own active power at UI load.

## 7. Recommended changes (ordered by value/risk)

**1. Fixed level → DT bandwidth by default** (myron/sheng behaviour; one line, no new frequency). In `gpu_level8()`, when `pandora_gpu_perf` is given and `pandora_gpu_bw` is not, use the level's `gpu_opp_bw` entry (move the `gpu_opp_bw[]` table above level 8):

```c
uint32_t perf = 1, bwi = 0;
(void)PE_parse_boot_argn("pandora_gpu_perf", &perf, sizeof(perf));
perf = MAX(1u, MIN(perf, (uint32_t)NGPU - 1));
if (!PE_parse_boot_argn("pandora_gpu_bw", &bwi, sizeof(bwi))) bwi = gpu_opp_bw[perf - 1];   /* DT bus-freq, as myron/sheng */
bwi = MAX(1u, MIN(bwi, (uint32_t)NBW - 1));
```

Result: 500 MHz with 6.07 GB/s. This is the only variable that changes relative to apfs-93/127 (no new GPU frequency, no new RPMh GX corner), so it is safe to batch with other features. With the current kernel-args budget (~986/1000), the boot-arg route `pandora_gpu_bw=3` (+16 chars) is tighter than the code change.

**2. "Pinned DCVS" instead of "no DCVS"** (telemetry, thermal cap, idle doze). When `pandora_gpu_perf=N` is set, still start `gpu_dcvs_thread` with `top = lmin = N` (equivalent to `pandora_gpu_perf_max=N wuji-gpu-perf-min=N`, which costs args the board cannot spare). The thread then makes the same single vote (with the DT bandwidth). It prints `DCVS: busy x%` every 10 s and `GMU:` every 2 s, applies `pandora_gpu_thermal_top`/`body_top`, and dozes at 1 tick a second when idle. Nothing switches levels, so it keeps the stability of the fixed level while giving the busy data that is missing today.

**3. Screen-off GPU floor** (cheap power). When `WujiDisplayStandby` blanks the panel, vote level 1 (160 MHz, bandwidth 1); vote back to the pinned level on wake. Both are in the LOW_SVS family, the side wuji has run without resets, and it is one HFI vote each way under `gpu_lock`.

**4. Bring DCVS ≤500 back once the client-exit reset is understood.** apfs-89..92 ran it for 900–1567 s with sensible behaviour (mostly 160–222 MHz). Memory notes that the silent resets follow GPU client exits rather than level changes, so DCVS ≤500 may not be the cause. A gentler variant: two states, 222 MHz when idle or light and 500 MHz when a 16 ms window is ≥50 % busy, with `wuji-gpu-dcvs-step` limiting jumps. For heavy windows, sheng's official governor adds `gpu-dcvs-span` (judge ~50 ms rather than one 16 ms window) and `gpu-dcvs-active-min`/`display-top`. Soak for 1800 s or more, batched with other safe features.

**5. Port the shared status page** (§4) and the **scoped submit manifest** (§5), both from UniXNU `drivers/Adreno740`. Before the manifest, do the instrumentation and loop-stride steps from §5.

**6. Long term:** IFPC or GMU slumber (needs a power-up list with IFPC registers, or a GMU warm-boot path; sheng notes its GMU kit lacks one too) and hardware clock gating (there is no upstream A840 hwcg table; KGSL gen8 would be the reference). These cut the idle GX floor but are larger and riskier. Separately, for the ≥578 MHz resets: compare the perf-table dependency votes for levels 9 and 10 with Android KGSL, and check the speed-bin fuse (`CX_MISC SW_FUSE_FREQ_LIMIT_STATUS`, which myron reads).

## 8. Evidence index

- Vote: usb-live127 l.463 `[36.679] HFI GX vote 500 MHz, 2136718 KBps ACKED`; board.toml `pandora_gpu_perf=9`, no `pandora_gpu_bw`.
- No DCVS line in usb-live127 or console-wuji (127); DCVS stats in `captures/apfs-89-bl-1`, `apfs-90-batt-1`, `apfs-91-touch-1` and `apfs-92-user-1` `console-wuji.txt`.
- DT bus-freq, bus-min and bus-max: `captures/wuji-gpu/wuji.dts` ~l.13790 (bin 0x111), level @10 500 MHz: bus-freq 3, bus-min 2, bus-max 5.
- IRQ health: usb-live127 l.4510 `20000 submits; irq attached 1 (0): 19997 ... missed 47`.
- SUBMIT: usb-live127 l.1797–4644. Fence polls: 100 lines, last at 686.47 s, `99001 times`.
- Thermal: usb-live127 l.1361–1774 (`gpu 64.7–69.4 C ... gpu cap 0`), l.2346 and l.3952.
- Battery: usb-live127 l.187 and l.767; other captures 37–64 s (USB ≈0.99–1.09 A @ 4.7–4.8 V).
