# b10-verify: apfs-131 unified log, read-only check of Wi-Fi row, Bluetooth state and audio

This check was read-only. Over adb I used only `pinfile rawreadat` and `sha256sum`, with the tablet in Android. Nothing was flashed, booted, edited in the worktree or committed. The seed, MACs and BD address are not printed here: bluetoothd's `HWAd` field and every resolved-identity address are left out.

## How the log was obtained

- **Pull:** `scratchpad/wdpull131/` (`wdpull.py`, `wdbuild.py`, `store-header.bin`, `bitmap.bin`, `range0-5.bin`, `data.img`).
  - The header is byte-identical to wdpull130 (gen 90). The bitmap has 440,398 pages present; apfs-130 had 390,031.
  - All 6 ranges matched on size and sha256.
- **Extract:** `scratchpad/v131/` (bulkget: `db/diagnostics`, `db/uuidtext`, preferences, SystemGroup containers).
- **Boots in the store:** 1683c57b (seed-reset-1), c51bc2c2 (apfs-130) and **e011a2b9 (apfs-131)**. apfs-131 is the newest: Persist 4, Special 9-a, Signpost 2.
- **Decode:** `logshow-boot.sh v131/db e011a2b9 d131 --style ndjson --info --debug` gives `d131.ndjson`: 349,781 events running to 573.1 s.
- **Compact form:** `d131.txt` (kernel seconds = machTimestamp × 625/12 ns).
- **Comparison boots:** `d126`, `d130`, `d-426acce3`, `d-5f734f06`, `d-762f7201` and `dreset`.

## Verdicts

| | Verdict |
|---|---|
| (1) Wi-Fi capability and Settings row | **Holds.** The address is in the DT before launchd, MobileGestalt never fails, wifid adopts en0 as 802.11 and powers it, and SpringBoard's GET POWER succeeds. |
| (2) Bluetooth after taking the transport | **Up and usable.** The chip is identified (THIRD_PARTY_DONGLE over UART, not APPLE_VIRTUAL), BlSt is PoweredOn from 102.8 s, LE scan runs to the end of the log, and real advertisements arrive. The Settings toggle should work; off→on has never been exercised. |
| (3a) No StartIO for the 260 s lock press | **The press never reached backboardd/SpringBoard.** Consumer Power (0xC/0x30) from NativeHidInput report 2 produces no button event, while Home (0xC/0x40) in the same report does. Audio routing, mute, ringer and the lock-sound setting are **not** the cause. |
| (3b) The 4 requests at about 87 s | **SpringBoard's "connected to power" chime (SSID 1106).** It was routed to ShengAudioDevice as the default output, but audiomxd's IO thread was **refused real-time scheduling** (`thread_policy_set failed`). The IO context failed to initialize and stopped after 0 frames, 6 ms later. This is a second, independent blocker for every system sound. |

## (1) Wi-Fi: the MobileGestalt `wifi` capability and the Settings row

- **Kernel:** `[36.043] wuji wifi: address published before launchd (chosen 1, wlan 1)` (console-wuji.txt:150). launchd starts at 37.7 s.
- **MobileGestalt:**
  - `Could not get wifi address` appears **0 times**. apfs-126 had 313.
  - MobileGestaltHelper[103] spawns at 60.18. It logs `MGCache was not valid. Writing new cache.` at 61.253 and asks `WifiAddressData` and `WifiAddress` at 61.95 and 64.95 with no error.
  - The cache file exists on Data afterwards: `systemgroup.com.apple.mobilegestaltcache/.../com.apple.MobileGestalt.plist`, CacheVersion 24A446, 36 CacheExtra entries.
  - The `wifi` key itself is in the packed CacheData and is not decoded here. The "true" verdict therefore rests on the code path in settings-wifi.md (WifiAddressData of 6 or more non-zero bytes → `wifi` = true) plus zero failures.
- **wifid:**
  - Before en0 existed, wifid logged `Did NOT find matching WiFi interface` 36 times, the last at 93.518.
  - 95.786: `kevent: intf=en0 event=if_attached`, then `Now attempting to add AirPort Interface with BSDName en0`, `Apple80211GetIfListCopy exit 0 ifCount[1]` and `WiFiDeviceCreate`/`WiFiDeviceManagerCreate`.
  - 95.851: `Device power state = ON`.
  - Auto-join runs and ends with `EmptyKnownNetworksList` (expected: fresh Data, no saved networks).
- **SpringBoard:**
  - `END REQ [GET POWER] ... err=45` at 85.39-87.06, before en0 existed.
  - `err=0 reply=<redacted>` 5 times at 95.895-95.950.
  - SpringBoard also registered for `WIFI UI SCAN RESULTS`.
- **Settings row:** Settings (Preferences) never ran in this boot, so the row was not observed directly. The row's condition (MobileGestalt `wifi`) and its state watcher (an en0 that is 802.11 and powered) are both met. Expect the Wi-Fi row with the toggle on and an SSID list.

## (2) Bluetooth: the state after bluetoothd took the transport

**Timeline (bluetoothd pid 87, BlueTool pid 260 spawned once):**

| Time (s) | Event |
|---|---|
| 62.93 | `DeviceTree transport = 0x00000001`, `HCI Transport is set to H4` |
| 81.759 | `Beginning asynchronous power init` / `Booting chipset`. BlueTool is AMFI'd at 81.77 and the power request is queued. |
| 81.79-90.47 | `GetControllerInfo: BlSt Unknown, Chip THIRD_PARTY_DONGLE, HCIT UART, LMPv 0`. Callers get `kBluetoothPoweredOffErr`. |
| 99.557 | Kernel: `wuji bt: hardware step (power request 1 queued)`. The wuji-f feature step releases the hardware gate. Then BT_EN, the UART at 3.2 Mbaud, and the QCA SOC 0x40210200 firmware download. |
| 102.187 | `Powering on chipset`, `Default power state : 1` |
| 102.823 | `CBStackController Power state changed: PoweredOn`, `managerState:5`, 30 sessions notified. `CBServer Bluetooth state changed: PoweredOn`. FindMy offline advertising gets `SPBluetoothPowerStateOn`. |
| 102.883 | `GetControllerInfo: BlSt PoweredOn, Chip THIRD_PARTY_DONGLE, FrmV v36724, HCIT UART, LMPv 14 (6.0)`, services HFP AVRCP A2DP HID MAP LEA GATT SCO and others |
| 102.818-102.841 | `Scan state change: Stopped → Idle → Starting → Scanning`, then `Scanning started successfully`: active scan, 30/40 ms, duplicate filter on |
| 102.8 to 561 | 99 scan state changes in total. The `Rescan - reset rescan timer` cycle runs about every 21 s, and the last change is `Starting → Scanning` at 561.079. |
| 103.8 to 540 | Real advertisements arrive. There are 22 `Failed to parse AD response ... Invalid size 49 for serviceData` lines (a nearby device's AD payload; harmless) and `Identities resolve added` lines. |

**After power-on:**
- No power-off, reset, HCI timeout or hardware-error lines.
- The kernel's final rows are:
  - `[bluetooth] state=2 error=0 ... power=3 owners=3`
  - `[bluetooth stack] power=2 state=0 connect=1 channel=1`
  - `[bluetooth proc] bluetoothd=87/1 BlueTool=260/1`

**Non-fatal errors (once or twice each):**
- `Stack.VSC Invalid chipset 65535`, `VSC failed STATUS 3601`, `Failed to register VSC AE`: Apple vendor commands that a non-Apple controller does not support.
- `HCI HostFlowControl unsupported (ignoring)`.
- `Cannot generate local random address when the IRK is set to 0's`, which falls back to a non-resolvable address.
- 23 × `addScanFilterByUUID failed` / `Failed to add rule`: no hardware scan filters, so scanning uses the software path.
- None of these stops power or scanning.

**Kernel `[bluetooth scan]` row (all zeros):** this is not evidence against scanning. WujiBt.cpp never writes `native_bluetooth_discovery[]`. Only sheng's BluetoothProbe.cpp:494-503 copies `qbt_stats.discovery` into it, and BootLog reads the symbol as a weak import. `[bluetooth ibs]` has the same gap.

**Would the Settings toggle work?** Very likely yes.
- bluetoothd reaches managerState 5 (PoweredOn), so Settings sees Bluetooth as on.
- WujiBt's worker handles both power directions:
  - CAS 1 = on and 2 = off (WujiBt.cpp:988).
  - It powers off 0.5 s after bluetoothd closes the transport, or on qbt state 3 (:998-1015).
  - A failed power-on is followed by powerOff (:982, :989).
- A later power-on does not wait for the boot-time feature gate, because gHardware is already set. It should take about 0.5 s (BT_EN cycle plus firmware), not 20 s.
- Two things are untested:
  - No boot has yet exercised off→on, so it is the one thing to watch: a second BlueTool spawn, `[bluetooth proc] BlueTool=<pid>/2`, and `power request 2` then `1`.
  - Bluetooth is "off" to the UI until about 102.8 s, because the power request waits for the 99.6 s hardware step.

## (3) Audio

### Default output: ShengAudio is chosen, and nothing is muted

- **Routing:**
  - 86.514 SpringBoard MediaRemote: `SharedAudioOutputContextOutputDevices` and `SystemAudioOutputContextOutputDevices` both = `"Speaker" uid="ShengAudioDevice"`.
  - audiomxd FigRouteDiscoverer: `Available routes for clientName=SpringBoard: [0].Speaker`.
  - `VirtualAudioDevice_Default` (VAD id 66) → aggregate `VAD [vdef] AggDev 2` (id 74) → HAL device 35 `ShengAudioDevice` (`route: Thunderbolt`).
  - audiomxd is a single instance (pid 113 from 61.07 to the end, no respawn loop).
- **Mute and silent state:**
  - `This device DOES NOT have a hardware ringer switch`, and `MX starting up with silentMode = NO`.
  - Per sound: `suppressesAudio = NO ... returning OutVolume = 1.000`, `Unmuting`, volume 0.40 = -21.6 dB on ShengAudioDevice.
- **Lock-sound preference:** `com.apple.preferences-sounds.plist` holds only `routesupportsenhancedialogue`, so lock sounds are at their default (on).
- **Unrelated preference:** `com.apple.springboard` has `SBDontDimOrLockOnAC = true`. This affects only auto-lock on AC, not a button lock.
- **Conclusion:** mute, the ringer switch, the lock-sound setting and the route are all ruled out.

### (3b) What the 4 early requests were (`[audio-requests] 87126:0 87126:2 87132:1 87132:3`)

The selectors are 0 StartOutput, 2 StartInput, 1 StopOutput and 3 StopInput. All four come from one system sound.

| Time (s) | Event |
|---|---|
| 87.094 | SpringBoard UIKit Feedback plays a discrete feedback with `_UIFeedbackSystemSoundEngine`. |
| 87.103 | audiomxd SystemSoundServer: `Incoming Request : actionID 1106, inClientPID 30(SpringBoard)`. 87.105: `Request to play SSID = 1106 with systemSoundCategory = ConnectedToPower`. This is the charging chime (the tablet was on USB power). |
| 87.107 | CMSession sets the buffer for the system sound: `duration = 0.080 ... NearestPowerOf2 = 4096`. Then `Setting buffer frame size of 4096 on aggregate device 74`. |
| 87.122 | `Server_Internal_StartIOProcID: 78 ShengAudioDevice (VAD [vdef] AggDev 2)`. 87.126: `HALS_IOEngine2::StartIO`. These are the plug-in's start-out and start-in (Default-InputOutput aggregate). |
| **87.131** | **`E AMCP Thread_Utilities.cpp:96 Throwing Exception: ... configure_thread_for_realtime - thread_policy_set failed. Cycle Size: 1638400  Thread Parameters: 1638400 1200000 1638400 1`** |
| 87.132-87.154 | `StopIO`, then `IO Stopped Context 78 after 0 frames`, `An Exception was thrown during Init`, `Initialize failed`. These are the plug-in's stop-out and stop-in. |

**Why the kernel refused the policy:**
- Wuji's xnu `thread_policy_set(THREAD_TIME_CONSTRAINT_POLICY)` returns KERN_INVALID_ARGUMENT when `computation > max_rt_quantum` (osfmk/kern/thread_policy.c:407-412).
- `max_rt_quantum` is 50 ms of absolute time (sched_rt.c:89-93), which is 960,000 ticks at wuji's 19.2 MHz timebase.
- The period is 1,638,400 ticks = 4096 frames / 48 kHz × 19.2 MHz, which is correct now that the plug-in's host-clock fix works (`[audio-thread] clock=19200000/0`).
- The computation CoreAudio asks for, 1,200,000 ticks, is 62.5 ms here. It is exactly 50 ms at Apple's 24 MHz. CoreAudio seems to cap the computation at a fixed 1,200,000 ticks, but that is inferred from this single data point.
- On Apple hardware that cap equals the limit. On a 19.2 MHz board it is 25 % over, so every 80 ms system-sound IO cycle is refused.
- Sheng's 1024-frame playback (period 409,600) stays under the limit, which is why music and Voice Memos work there.
- Sheng (also 19.2 MHz) and aston have no fix for this in `refs/`: neither has a max_rt_quantum change, and their plug-ins only differ in macOS guards and mlock.

**Kernel side at 87 s:**
- The service was published (52.5 s) but not yet serving: SPF was ready at 125.55 and serving started at 130.37 with `4 requests before, want 0`.
- The start was remembered and then cleared by the stop 6 ms later, which gives `starts=0`.
- Even with real-time scheduling granted, this chime would have played only if the IO had stayed up until 130 s. With the default 5 s keep it would not have.

### (3a) Why the 260 s lock-sound press produced no StartIO

**Kernel evidence:**
- `[260.152] audio: lock-sound press: 1`. The sink existed, `sheng_buttons_press(1<<1, 150)` ran, and `wuji buttons` went from 0 to 2 reports.
- At 260.002 (down) and 260.151 (up), AppleUserHIDEventDriver 0x1000001bd logs 10 × `createEventForDigitizerCollection generates null event: dispatched input report not present in digitizer collection` each. So report 2 (`[2, 0x02]`, Consumer Power) reached the dext.

**What backboardd and SpringBoard did:**
- Nothing between 259.9 and 263. There is no `HID activity`, no `[BackBoard:Button] 0xC/0x30 ... began`, no `handlePhysicalButtonEvent` and no lock transition. aonsensed spawns and SpringBoard's 1 s CommCenter retry are unrelated.
- **Contrast: the offline-hid-auto-home press at 265.6 goes through the same dext, the same report 2 and the same 10 null-event lines.** For it backboardd logs:
  - `HID activity: 0 -> 1 (service:0x1000001bd event:3)`
  - `0xC/0x40/1000001BD began ... destinations:<system; display: builtin; pid: 30>`
  - SpringBoard logs `EMU down count:1 senderID:1000001BD` and `via handlePhysicalButtonEvent: C/40 down:YES`.
- **Every earlier decoded boot is the same:** apfs-126, apfs-130, d-426acce3, d-5f734f06, d-762f7201 and seed-reset. Each shows only `0xC/0x40` button events and **never `0xC/0x30`**.

**What this changes:**
- The lock button has never reached SpringBoard on wuji, so the dry-boot `press=1, requests=0` results never tested audio routing at all.
- amxd-root.md's reading ("audiomxd did not route the lock sound") rests on that untested premise and should be withdrawn.
- SpringBoard is configured for the lock button. At 84.76 it logs `reconfigured lock button` and backboardd logs `long press timeouts for pid 30 set to {786480 = 0.4; 786846 = 0.75}`, that is 0xC0030 Power and 0xC019E AL Terminal Lock. The drop therefore happens before backboardd's button tracking.

**Where the event is lost (not determined from the log alone):**
- The dext does not turn Consumer Power from this service into a keyboard event, or the event system filters it before any client.
- The descriptor is the same as sheng's: wuji's NativeHidInput is identical, `0x85,0x02,0x05,0x0c,0x09,0x40,0x09,0x30,0x09,0xe9,0x09,0xea`, 1-bit fields.
- I found no evidence in the official records that sheng's lock press reaches SpringBoard either. Its records say only "8 runs the lock sound test".

## Fixes needed (ranked)

1. **Real-time IO thread refused for system sounds (blocks every UI or system sound, including the lock sound).**
   - Make `thread_policy_set` accept CoreAudio's request on a 19.2 MHz timebase. Two options:
     - Clamp `computation` to `max_rt_quantum` instead of returning KERN_INVALID_ARGUMENT when `constraint >= computation`, with a wuji xnu patch at thread_policy.c:407.
     - Set `max_rt_quantum` to at least 1,200,000 ticks (62.5 ms here) in `sched_realtime_timebase_init`.
   - Clamping is the smaller and safer change: the scheduler already clamps the half-constraint case on the next lines.
   - Neither change adds a boot argument. Both are a few bytes of __TEXT and no __DATA.
   - Before choosing, check sheng/aston/elden once more for a real-time quantum change. There is none in refs/ today.
   - Verify with: no `thread_policy_set failed` line, `IO Stopped Context ... after N>0 frames`, and `[audio-io] writes>0` for the charging chime or lock sound.
2. **The lock press (Consumer Power 0xC/0x30) never reaches SpringBoard.**
   - Diagnose on the next boot. Read-only now: dump the dext's elements, or the `IOHIDEventService` properties of 0x1000001bd (`DeviceUsagePairs`, `Built-In`), with `ioreg` in the snapshot.
   - Options:
     - Have the synthetic lock test also send 0xC/0x19E (AL Terminal Lock), which SpringBoard registers. This needs a report-2 descriptor change (official file).
     - Publish the power key from a separate built-in consumer service, as Apple's button service does.
   - Until this is fixed, the 260 s press cannot test audio. A physical power press goes through the same sink and will fail the same way: `wuji buttons` has never counted a physical report in any capture.
3. **Optional, the official way:** port sheng BluetoothProbe.cpp:494-503 into WujiBt.cpp's health tick, so that `[bluetooth scan]` and `[bluetooth ibs]` show real numbers. That is 72 + 64 bytes of __DATA (they are already weak-imported) and needs no new boot argument.
4. **Observation, no fix yet:** Bluetooth power-on waits for the feature step (request queued at 81.77, hardware at 99.56). The user sees Bluetooth off until about 103 s.

## Files

- `<scratchpad>/b10-verify.md` (this file)
- `<scratchpad>/wdpull131/` (pull and rebuilt `data.img`), `<scratchpad>/v131/` (extract), `<scratchpad>/d131/`, `d131.ndjson`, `d131.txt` (decoded apfs-131 log, kernel-seconds column)
