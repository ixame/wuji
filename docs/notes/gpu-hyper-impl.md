# gpu-hyper: raising wuji's GPU above 500 MHz (ios-hyper's table and governor)

Worktree ~/code/unixnu/wuji-align, branch align/official at 9cf57b0. **Not committed.** Changed files: `package/WujiGpu.c`
(+464/-42) and `porting.toml` (wuji-f bit map, gpu area findings, credit). No patch, board.toml or kernel-argument change (the
command line stays at 992/1000). Build log: <scratchpad>/gpu-build.log ("seed: device",
EXIT 0). Nothing was booted or flashed.

## 1. Comparison with ios-hyper, and the most likely cause

| item | ios-hyper (adreno_gen8.c, runs 160..1050 MHz) | UniXNU-myron (official, same SoC) | wuji before | wuji now (default) |
|---|---|---|---|---|
| GX perf entries | 15 + off (191/282/461 dropped; bin 0xdd has 539) | 18 + off | 18 + off | 15 + off (160..1200, 191/282/461 dropped) |
| GMU (CX) entries | 475/0x38, 700/0x80 + off | 475, 700 + off | DT's 475/575/700/750 + off (5 entries; a6xx_hfi.h `cx_votes[4]`) | 475, 700 + off |
| ACV BCM perfmode | only from 10687500 KBps | n/a | every level | only from 10687500 KBps (bus index 6+) |
| ACD / CLX+IFF_PCLX | none | none | on | on (unchanged; Android has them) |
| bus vote with a level | DT bus-freq | DT bus-freq | fixed: bus-min; DCVS: bus-freq | same (fixed: bus-min; governor: bus-freq) |
| GX_BW_PERF_VOTE layout | {hdr, 1, idx, bw} | same | same | same |
| dep vote / arc votes | mx index, gfx+gmxc | same | same | same |
| GMU clock | PLL0 even 475 MHz | PLL0 | PLL0 even 475 MHz | same |
| vote serialisation | own mutex, not against submits | none | none | none (as ios-hyper) |

The captures point at **votes as the trigger, not the 578 MHz corner**: a fixed 578 MHz ran 360 s to autoreset (apfs-85),
DCVS confined to 578..1200 MHz ran 360 s (apfs-86), while DCVS runs died at 97 s (apfs-88, last line a GX_BW_PERF_VOTE ack),
563 s (apfs-87) and even at <= 500 MHz after 1567 s (apfs-92); fixed 500 ran 1800 s. Each DCVS vote moves GX *and* DDR.
Most likely cause, ranked:
1. **GMU perf table out of KGSL's shape**: 5 CX entries against `cx_votes[4]` (upstream a6xx_hfi.h; GMU_MAX_CX_FREQS 4) and 19 GX
   entries against legacy `gx_votes[16]`. Only the *CX overflow* is well supported: Android's KGSL on this tablet does use 18-19
   GX levels with this GMU build, so the GX cap is probably not required on gen8 (I could not fetch gen8 KGSL offline to check).
   An overflowing CX table would corrupt GMU firmware state that is consulted on each level vote, which fits "hang a few seconds
   after a vote, probability per vote rising with level". Both working references send off + 2 GMU levels.
2. **DDR/BCM transition with ACV perfmode held on at every level** (KGSL/upstream/ios-hyper set it only at high bandwidth).
3. Something not in the table at all (Gunyah/GMU firmware build difference; the second, non-GPU reset source of apfs-100).
None is proven. The staged test separates GX-only votes from GX+DDR votes, so a failure names its class.

## 2. What was implemented (package/WujiGpu.c)

- **Two table profiles** (`struct gpu_opp {hz, level, acd, bw, bw_min}`; ACD values and bus indices now live per level):
  - default "kgsl": 15 GX + off (1 160, 2 222, 3 342, 4 382, 5 422, 6 500, 7 578, 8 646, 9 726, 10 826, 11 902, 12 1000,
    13 1050, 14 1100, 15 1200 MHz), GMU 475/700 + off, ACV perfmode only >= 10687500 KBps, ACD table rebuilt from the active
    table (13 levels, mask 0fff8). `_Static_assert`s pin <= 16 GX and <= 4 CX entries.
  - "legacy" = wuji-f **0x8000000** (WUJI_F_GPU_LEGACY_TABLE): the exact previous tables/ACV/behaviour (incl. the old DCVS path
    when pandora_gpu_perf is absent). One bit = full rollback.
  - `pandora_gpu_perf` keeps its legacy meaning (9 = 500 MHz) in both profiles (mapped to the highest active level at or under
    that frequency), so board.toml stays valid. `pandora_gpu_level_count` (the wuji_cpu thermal ladder) is 15.
- **Governor** = wuji-f **0x10** (WUJI_F_GPU_GOV) with `pandora_gpu_perf` absent; adapted from ios-hyper `gov_thread` with an
  APSL-2.0 attribution comment: 16 ms look, 50 % load target, ceiling at once from 85 %, down after 200 ms to the most any look
  wanted, 4 ms frame rule, 422 MHz floor while drawing, rest 222 MHz after 300 ms idle (thread sleeps until the next submission,
  max 30 s), wake at 902 MHz, 5 s stuck guard, ends on a non-acked vote. wuji changes: busy from the GMU XO busy counter; frame
  time from the fence interrupt (submit stamp per fence; stretch from max(submit, previous retire) to the IRQ; only while the
  governor runs); ceiling 1050 MHz (ios-hyper's top) under `pandora_gpu_thermal_top`/`pandora_gpu_body_top`; bandwidth = DT
  bus-freq per level; logs each 500<->578 crossing (first 200) and a 30 s summary, GMU health every 60 s.
- **Step test** = wuji-f 0x10 *with* `pandora_gpu_perf` (one in-kernel test, one vote at a time, the line logged *before* the
  vote, GMU state after it, heartbeat every 10 s):
  - A (GX only, bandwidth held at the fixed level's index 2): 578 MHz at 120 s, 646 at 180 s, 726 at 240 s, back to 500 at 300 s.
    (There is no 750 MHz GPU level; 750 is a GMU frequency. 726 is the nearest.)
  - B (GX only): 500 <-> 578 every second, 330-390 s (60 votes).
  - C (GX + DDR): 500 (bus 3) <-> 646 (bus 5) every second, 420-480 s (60 votes).
  - then the fixed 500 MHz/bus 2 for good, and the read-only BUSY row. A thermal/body cap under a step holds it back.
- Free bits: grep over package/*.h, all wuji-f readers and patches: 0x10 and 0x8000000 had no reader. 0x200/0x1000/0x10000/0x8000
  are still read (XDCI dry, USB audit, Wi-Fi survey, UI census) and were left alone. **The wuji-f word is now full.**
- Compile: cc1.py recipe (bsd/DEVELOPMENT/wuji_ufs.o.json, -Werror flags of the build): no new warning class (6 warnings, same
  kinds as the original). __TEXT,__text of WujiGpu.o 57464 -> 65400 bytes; the full build (incl. prelink/fix-wuji-prelink and
  splice) succeeded, so the __TEXT hole held. No patch changed, so no fresh-clone `git apply` was needed.

## 3. Images (RAM only: `fastboot boot`, never flash; all autoreset 600)

Built once from the tree above, then same-length byte patches of the command line (1-3 bytes differ):

| dir under ~/code/unixnu/images | wuji-f | other patch | what runs | sha256 (prefix) |
|---|---|---|---|---|
| apfs-135-gpu1-fixed500/boot.img | 0x25a201ae | autoreset 900->600 | kgsl table, fixed 500 MHz (bus 2) | 7865f163d9d2ff33 |
| apfs-135-gpu2-step/boot.img | 0x25a201be | autoreset 600 | kgsl table, step test | f05c31cc280514e9 |
| apfs-135-gpu3-gov/boot.img | 0x25a201be | autoreset 600, `pandora_gpu_perf=9` -> `pandora_gpu_perX=9` | kgsl table, governor | 2b8df121efc8811b |
| apfs-135-gpu0-legacy/boot.img | 0x2da201ae | autoreset 600 | rollback: old table, fixed 500 (= apfs-134 GPU behaviour) | 9cc15288c575623c |

All keep the b11b set (XDCI 0x100, no CDC console). For a live console instead (catches the last 2 s the disk log may lose):
same-length patch 0x...1ae -> 0x...0af (0x100 off, 0x1 on). board.toml itself is unchanged (wuji-autoreset=900, the default
build is the kgsl table at fixed 500).

## 4. Staged boot plan (safest order; stop at the first failure)

During every boot: unlock, scroll the home screen, open/close Settings and Photos a few times, swipe app switcher, especially
during 120-480 s on boot 2. Pull console-wuji.txt as usual.

**Boot 1 - gpu1-fixed500 (new table, no level change; must be no worse than apfs-134).** Expected:
- `[PUGPU] table: kgsl (gpu-hyper), 15 GX levels + off (160..1200 MHz), 2 GMU levels + off, ACV perfmode >= 10687500 KBps (wuji-f 0x25a201ae)`
- `[PUGPU]: perf table 61 dwords: gx[1] 00320201 0fffc2ff 160000, gx[15] 01c01012 0fffcaff 1200000, cx[1] 00380202 475000, cx[2] ... 700000` then `HFI perf table ACKED`
- `bw table: 12 levels ... level 1 6193064c 6193064c 60000000` (ACV without bit 2 now; level 11 still ...60000004), `HFI bandwidth table ACKED`
- `ACD: AOSS told, FEATURE_CTRL ACKED, table (13 levels, mask 0fff8) ACKED`; `CLX: ... ACKED`
- `HFI GX vote 500 MHz, 5285156 KBps ACKED`; level 14 done; `[PUGPU] BUSY:` rows every 30 s.
- Pass: UI as before, `wuji-autoreset: timeout at 600 s`, no earlier reset, no NOT ACKED/HFI error. Fail -> boot gpu0-legacy to
  confirm the baseline; if legacy passes and kgsl fails, the culprit is the GMU table or the ACV change (next A/B: kgsl table with
  ACV on every level, a rebuild).

**Boot 2 - gpu2-step.** Expected `[PUGPU] STEP: test on (...)`, then
`[PUGPU] STEP: 120 s: 500 -> 578 MHz, bw 2 -> 2 (vote 1, caps 0/0)` + `[PUGPU] STEP voted: at 578 MHz; GMU ao_irq 00000000 ... init 00000100 pwr_clk ... rpmh ...`,
the same at 180 s (646), 240 s (726), 300 s (-> 500), toggle lines 330-390 s (bw 2 -> 2) and 420-480 s (bw 3 <-> 5),
`[PUGPU] STEP: N s: at X MHz bw B, busy P%, S submissions, V votes` + `[PUGPU] STEP: at ...` every 10 s.
- Pass: all ~125 votes ACKED and autoreset at 600 s.
- Fail: the last `STEP:` line names it. Reset in A/B (GX-only) -> the GX transition itself; reset only in C -> the DDR/bus
  transition (then try the governor with bandwidth frozen, a rebuild). `the GMU did not ack` -> the test ends at that level
  (logged), not a reset.

**Boot 3 - gpu3-gov** (only if boot 2 passed). Expected
`[PUGPU] gov: on (gpu-hyper, ios-hyper rules): rest 222 MHz, at least 422 while drawing, wake 902, to 1050; look 16 ms, frame 4000 us; from 160 MHz`,
`[PUGPU] gov: 222 -> 902 MHz (crossing N)` lines (first 200), every 30 s
`[PUGPU] gov: 30 s, worked W ms, V votes, C crossings in all, F looks raised for a frame, caps t/b; MHz:ms 222:... 902:...`, and
every 60 s `[PUGPU] gov: at X MHz; GMU ...`. No `[PUGPU] BUSY` rows (the governor replaces them).
- Pass: autoreset at 600 s; smoother Liquid Glass/scroll; mostly 222 MHz at rest. Fail: last crossing/summary line; compare
  with boot 2's class. Then, if passed: a longer soak (board wuji-f |= 0x10 and drop `pandora_gpu_perf=9` from board.toml, which
  frees 19 bytes; autoreset 900 or more) before making it the default.

Rollback at any time: wuji-f |= 0x8000000 (gpu0-legacy).

## 5. Self-review (reset risk)

- GMU/RPMh votes: arc/dep votes unchanged code; only the level list shrinks. The CX list is now off + 475/0x38 + 700/0x80; the
  GMU clock stays 475 MHz from PLL0 (host-set), matching CX level 1. Counter-risk: if this Lenovo GMU build indexes CX levels
  beyond 2 internally, a 3-entry table could misbehave - both references run 3 entries on gen80200 firmware; boot 1 checks it at
  no level change.
- GX rail: corners are the DT's; step test goes to 0xc0 (726) only; the governor to 0x1a0 (1050, ios-hyper's proven top), not
  1100/1200. Thermal: governor and step test obey wuji_cpu's GPU junction and body caps (ladder now 15 levels; in legacy mode the
  ladder starts at legacy 14 = 902 MHz, more conservative). Fixed mode has no cap, as before.
- ACD: table built per active level (13 values, ascending, bits 3..15), same values as before per frequency.
- Bandwidth: fixed 500 keeps bus 2; ACV perfmode now off at low bus levels (a DDR behaviour change in boot 1 - the rollback bit
  covers it). Step A/B keep bus 2 even at 646/726 (below the DT bus-min there: slower, not unsafe).
- Concurrency: only the governor/step thread sends HFI after init (gpu_watch does not run on wuji); votes are not serialised
  with submits (as ios-hyper and myron; KGSL does serialise - the next mitigation if GX+DDR votes fail).
- Fence IRQ: two extra loads/stores and a 16-byte cache op per fence interrupt, only while the governor runs.
- Unverified: gen8 KGSL's real GX/CX limits; the frame-time estimate over-counts when one interrupt retires several fences
  (biases up, i.e. faster).

## 6. Credit / licence

Adapted code carries an attribution comment naming ios-hyper `drivers/board/adreno_gen8.c` (melvincarroz/ios-hyper 37ab547),
"APSL-2.0", its origin in dada's hakios Adreno driver (APSL 2.0) and the APSL URL; porting.toml gpu evidence credits it.
`drivers/board/Peach*` (GPL-2.0-only) was not opened or used.

## 7. Bisect after apfs-135 (fixed500 with the full kgsl profile reset at ~165 s; legacy control ran 600 s)

Source default is legacy again: `WUJI_GPU_VARIANT` (compile time, package/WujiGpu.c) = 0. Parts: 1 = ACV perfmode only
>= 10687500 KBps, 2 = GMU off+475+700, 4 = 15-level GPU table; 7 = the apfs-135 profile. wuji-f 0x8000000 still forces 0.
Each image is a separate build of the same tree with the define changed (logs scratchpad/gpu-bisect-{A,B,C}.log, seed: device),
command line = board's b11b set (wuji-f 0x25a201ae, pandora_gpu_perf=9 fixed 500) with autoreset 900->600:

| image | variant | changes vs legacy | expected table line |
|---|---|---|---|
| ~/code/unixnu/images/apfs-136-gpu-A/boot.img (456547f0) | 1 | ACV perfmode only >= 10687500 KBps (bw level 1 ACV 60000000) | `variant 1 (built 1), 18 GX ..., 4 GMU ..., ACV perfmode >= 10687500 KBps` |
| ~/code/unixnu/images/apfs-136-gpu-B/boot.img (a8ca2398) | 2 | GMU levels off+475+700 | `variant 2 (built 2), 18 GX ..., 2 GMU ..., ACV perfmode every level` |
| ~/code/unixnu/images/apfs-136-gpu-C/boot.img (546b8d2a) | 4 | 15-level GPU table (+ ACD table 13 levels, thermal ladder 15) | `variant 4 (built 4), 15 GX ..., 4 GMU ..., ACV perfmode every level` |
