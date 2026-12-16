# apfs-130 adversarial check: (A) Bluetooth never powered, (B) LauncherControlExtension traps

Read-only. No adb, flashing, boots, edits to the worktree, or commits. Sources: raw console captures (`apfs-129-combined-1`, `seed-reset-1`, `apfs-130-seed-1` and earlier `apfs-*`), the boot images in `images/`, `package/BootUiTraceProbe.c` (the `[stuck]` reporter), `package/BootWatchdogPolicy.c`, `patches/xnu-12377/0010`, sheng's patch, the decoded unified log extracts in the scratchpad, and the 24A446 launchd plists in `scratchpad/mnt-ncm`. No seed, serial, MAC or BD address appears here.

## Verdicts

| | Verdict | Fix holds? |
|---|---|---|
| (A) securityd dyld-pager deadlock blocks bluetoothd | **Holds, with corrections**: the timing is earlier than claimed, the wait is not uninterruptible, and one boot's row is misattributed. None of these changes the fix. | Yes: port sheng's patch verbatim. |
| (B) `lite=1` disables siriactionsd, so `VoiceShortcuts.xpc` is missing and WidgetKit traps | **Holds.** The direct log chain is present, siriactionsd is the only provider, and the "why now" story is consistent. The "every boot" claim is likely but not certain. | Yes: drop `com.apple.siriactionsd` from `lite_jobs`. |

## (A) Checked against the raw evidence

What was confirmed:
- **No BlueTool in the kernel console.**
  - apfs-130 `console-wuji.txt` has no AMFI `org.unixnu.bluetooth.BlueTool` line; apfs-129 has one at 81.953.
  - apfs-130 logs `wuji bt: hardware step (power request 0 queued)` at 99.485; apfs-129 logs `... 1 queued` at 99.469.
  - The final rows read `[bluetooth stack] power=0 state=0 connect=0 channel=0` and `[bluetooth proc] bluetoothd=86/1 BlueTool=0/0`.
  - The kernel-side hardware sequence (loopback, SPMI, BT_EN) is identical to apfs-129. The kernel transport is not at fault.
- **The `[stuck]` rows match the write-up.** All 1542 SK rows are `p97 securityd`, hint=22.
  - SK0 waits on `pg=37a000`; SK2 and SK5 wait on `pg=378000`.
  - All three are in the same file object (`sh=1 pip=6`, `pf=21`). The frames are identical to the earlier hang boots.
  - SK1/3/4 wait on the pager object's own pages 0x32000/0x30000, which are segment-relative: 0x348000 + 0x30000/0x32000 = 0x378000/0x37a000.
  - This is the expected shape of the deadlock. SK0 serves 0x378000, holds it busy, and peeks 0x37a000. SK2 does the reverse. Waiters on the busy destination pages pile up behind them.
- **The mechanism is in 0010.** `dyld_pager_peek` drops each peeked page as soon as it has copied it (`vm_page_wakeup_done`). The only page held across the peek loop is the current part's source page and its `top_page`, which is exactly what sheng's patch releases. Once no source page is held across peeks, no cycle can form between two threads; destination pages are only ever waited on, never held while waiting.
- **The patch applies.** `patch --dry-run -p1` of `refs/UniXNU-sheng/patches/xnu-12377/vmwait-dyld-pager-source-release.patch` against `UniXNU/out/wuji/.../tree/.cache/xnu-work` reports `patching file 'osfmk/vm/vm_dyld_pager.c'` cleanly. It is identical in `refs/pr-sheng183`. In sheng's series it is line 6, directly after `zzzz-sheng-ipados27-bringup.patch`.
- **Earlier boots with the same hang:**
  - apfs-100, 101 and 112: securityd at 0x378000/0x37a000.
  - apfs-116: securityd at 0x381000/0x382000 (sh=2).
  - apfs-107: securityd at 0x378000/0x37a000, **and backupd** at 0x381000/0x382000.
  - The write-up's table loses the backupd/0x381000 row for 107. This is cosmetic. Note that 0x381000 lies past the `__DATA_CONST` end at 0x380000, so the hang is not specific to one segment, only to 16 KiB fixup pages.
  - None of those boots had Bluetooth instrumentation (no `[bluetooth stack]` row), so they can neither confirm nor refute the Bluetooth effect.

Corrections:
1. **The timing is earlier than "about 66 s".** `stuck_age` counts from the first scan that saw the thread in the wait. Scans run about every 6 s, and the age of 534 s at about 600.6 s puts that first scan at about 66.6 s. So the wait began somewhere between about 60.6 and 66.6 s.
   - bluetoothd's last sign of life is its securityd peer opening at 62.466 (`d130-86.txt`). After that there is nothing: no powerd, tccd or runningboard peers, which follow within 0.13 s in seed-reset-1. Only `containermanagerd ... client (pid 86) cancelled` at 66.705 appears.
   - The write-up's "readRootKeys at about 65.9" has no log line behind it. The 65.867 UserEventAgent entry is an echo of bluetoothd's earlier mobileassets call.
   - The more consistent reading: the securityd thread serving bluetoothd's first SecItem call, at about 62.47, was one of the first two threads in the deadlock. Other securityd threads kept answering (peer 187 at 65.59, akd at 65.907) until they also touched the page.
   - This strengthens the causal link rather than weakening it.
2. **The wait is not uninterruptible.** The rows show `st=1` and `st=41` (TH_WAIT, TH_WAIT|TH_WAIT_REPORT), with no TH_UNINT (0x08). The reporter lists them because hint 22 is a VM hint, not because of TH_UNINT.
   - It is still a permanent deadlock, because nothing aborts securityd. A SIGKILL to securityd would probably clear it; launchd would respawn it.
   - This is not proposed as the fix. It is only a manual triage lever.
   - Sheng's text calls the vm_object_upl_request variant uninterruptible; that is a different wait site from the one seen here.
3. **The stuck rows do not show everything.**
   - `stuck threads now 17 (shown 6)`, with `BT_STUCK=6`. Slots are first-come in `proc_iterate` order, and VM waits are never displaced.
   - The other 11 stuck threads are unseen. They could be more securityd workers, or another process, including bluetoothd itself in a VM wait.
   - "bluetoothd blocked inside securityd" is therefore inferred, not observed. Its log tail is lost and its threads are not in the rows.
   - The fix is the same either way, because the only hang mechanism in evidence is the dyld pager.
4. **The mechanism differs from sheng's description.** Sheng's patch text describes a single-thread self-wait in vm_object_upl_request (APFS verification-block UPL). apfs-130 shows a two-thread wait in vm_fault_page → vm_page_sleep under the peek. Both come from the same held source page, and the patch removes the hold, so it covers both. Sheng marks it "Not run on hardware", so the next boot is also its first hardware test.

Not contradicted: seed, AKS and power preference are not the cause. The same pager hang occurs with the example seed and old Data, and the Bluetooth sequence in the reset boot under the device seed completed.

## (B) Checked against the raw evidence

What was confirmed:
- **The crash text.** `console-wuji.txt` shows 3 `wuji-exit: LauncherControlExtension` (306/314/318), each with pc plus #0..#9, so 11 `wuji-fault` lines × 3 = 33. Each has `wuji-crash ... ControlAction.swift:58: Fatal error: Can't create CHSIntentReference from LaunchAppIntent: nilError`.
- **The log chain for pid 306** (`a130w/d130-lce.txt`):
  - 100.782: launchd logs `failed lookup: name = com.apple.siri.VoiceShortcuts.xpc ... error = 3: No such process`.
  - INAppIntent logs "Unable to get serialized parameters ...; returning nil".
  - 100.797: fatalError.
  - This is direct, not inferred.
- **siriactionsd is the only provider.** Every LaunchDaemon and LaunchAgent plist in `mnt-ncm` was converted with plutil and searched. Only `com.apple.siriactionsd.plist` lists `com.apple.siri.VoiceShortcuts.xpc` (UserName mobile, ProcessType Adaptive).
- **siriactionsd was disabled in every boot, not just 130.**
  - Every boot image checked (apfs-20, 45, 68, 70, 86, 93, 94, 95, 129, 130) has `lite=1` on its embedded command line.
  - Every kernel checked (20, 45, 68, 93, 129, 130) contains the `...siriknowledged,com.apple.siriactionsd,...` lite string.
  - So the crashing apfs-20…93 boots and the quiet apfs-94…129 boots differ in Camera's install state, not in siriactionsd. This is consistent with the claim.
- **Removing the entry does re-enable the job.** `disabled.plist` is rewritten with O_TRUNC on every boot (BootWatchdogPolicy.c), so the `<true/>` from earlier boots does not linger.
- **The "why now" story matches.**
  - `a130w/d130-camera-install.txt`: "Placeholder detected" at 72.654 and 84.246; chronod "Ignoring restricted or unknown extension" at 96.1-96.5; "orphaned parallel placeholder" uninstall at 98.410; `applicationsDidInstall com.apple.camera` at 99.542.
  - `console-wuji.txt`: AMFI `com.apple.camera.LauncherControlExtension` at 99.728.
  - Per-boot exit counts: 0 in apfs-94…129 and seed-reset-1; 2-8 in most of apfs-20…93 (33 in 68, 30 in 70); 3 in apfs-130.
- **Independent of (A).** apfs-20…93 crashed the same way without any securityd hang. (A)'s "possibly related" remark is ruled out.

Corrections:
1. **"Almost every boot" in apfs-20…93 overstates it.** About 23 of those boots have 0 exits.
   - Some died early: apfs-48 ended at 68 s.
   - Others ran past 120 s with chronod up but the extension never spawned (apfs-22 at 121 s, apfs-25 at 130 s, no AMFI LauncherControlExtension line).
   - So the "expect it every boot" recurrence is likely but not certain. chronod and SpringBoard do not always ask for the control.
2. **A zero count alone proves nothing.** The proof needs the AMFI spawn line for `com.apple.camera.LauncherControlExtension` together with no `wuji-exit`.

## The next test boot

Two changes, one image. Keep Data as it is: no data-reset and no migration, so Camera stays complete and (B) is exercised. Keep the boot args unchanged: `lite=1` stays.

1. **Kernel.** Copy `refs/UniXNU-sheng/patches/xnu-12377/vmwait-dyld-pager-source-release.patch` byte for byte to `patches/xnu-12377/0072-sheng-vmwait-dyld-pager-source-release.patch`, and append that name to the end of `patches/xnu-12377/series`, after 0071. 0010 is the only other patch that touches `vm_dyld_pager.c`.
2. **Policy.** In `package/BootWatchdogPolicy.c:44`, change `"com.apple.siriknowledged,com.apple.siriactionsd,com.apple.duetexpertd,com.apple.modelcatalogd,"` to `"com.apple.siriknowledged,com.apple.duetexpertd,com.apple.modelcatalogd,"`. Add a one-line comment saying why wuji deviates from sheng and aston: siriactionsd hosts `com.apple.siri.VoiceShortcuts.xpc`, which every AppIntent control needs.

Pass/fail criteria (console, no pull needed):

**(A)**
- No `SK.. securityd ... hint=22` rows at any point.
- `wuji bt: hardware step (power request 1 queued)` and the AMFI `org.unixnu.bluetooth.BlueTool` line.
- `[bluetooth sk] connect unit=1`, then `bluetoothd has the transport`.
- `[bluetooth stack] power=2 connect=1`, then `BlueTool=<pid>/1`.
- The AKS X1 row shows non-trivial 10/11 counts.
- One clean boot is weak proof, because the race hit about 1 in 5 boots. Keep counting securityd and backupd `[stuck]` rows on later boots.
- If the hang still appears, the patch is incomplete. Check for a new wait site in the rows: `vm_object_upl_request` or `vm_object_copy_delayed` (hint 0x19).

**(B)**
- The AMFI `com.apple.camera.LauncherControlExtension` line is present and `wuji-exit: LauncherControlExtension` is 0. That is a pass.
- If the AMFI line is absent, (B) is inconclusive.
- Watch siriactionsd and BackgroundShortcutRunner for "burning CPU" or idle-counter regressions; that CPU cost was the original reason for the lite entry.
- On the next Data pull, confirm `VoiceShortcuts.xpc` resolves and chronod archives `com.apple.camera.deeplink.button--none.chrono-controls`.

Interaction risk: enabling siriactionsd adds another early keychain and XPC client. Without change 1 that would raise the chance of hitting the pager race, which is a reason to ship the two changes together, not (B) alone.
