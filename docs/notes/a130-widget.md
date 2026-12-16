# apfs-130 (B): LauncherControlExtension Swift trap at ~101 s

Everything here was read-only. adb ran only `getprop`, `uptime`, `ls` and one 4 KiB `pinfile rawreadat` of the store header. The unified log comes from the apfs-130 Data pull another agent had just made (`scratchpad/wdpull130`, exported to `scratchpad/d130.ndjson`; seed-reset-1 is `scratchpad/dreset.ndjson`). I re-read the apfs-126 store (`captures/apfs-126-nobt-1/reports/var/db`) with `logshow-boot.sh`. No seed, serial, MAC or BD address appears below.

## Answer

The crash is **not a Data, container, keychain or data-protection fault**. It comes from two things together:

1. **`lite=1` disables `com.apple.siriactionsd`.** This is wuji `package/BootWatchdogPolicy.c:44`, copied verbatim from the sheng and aston `lite_jobs`, where it is marked "Temporarily disabled to measure". siriactionsd is the only job that serves the Mach service `com.apple.siri.VoiceShortcuts.xpc` (checked in `mnt-ncm/System/Library/LaunchDaemons/com.apple.siriactionsd.plist`, MachServices).
2. **Camera's Control Center / Lock Screen control needs that service to build its button.**
   - `LauncherControlExtension` builds a `ControlWidgetButton(action: LaunchAppIntent())`.
   - WidgetKit's `ControlAction.init` converts the intent with `[[INAppIntent alloc] initWithAppBundleIdentifier:linkAction:linkActionMetadata:]`.
   - That call asks `VCVoiceShortcutClient` for `serializedParametersForLinkAction:actionMetadata:error:` over `com.apple.siri.VoiceShortcuts.xpc`.
   - The bootstrap lookup fails, so INAppIntent returns nil and WidgetKit calls `fatalError`.

The crash only happens in a boot where chronod treats Camera's extension as a known, launchable extension. In apfs-95…129 it was hidden, and apfs-130 un-hid it (see "Why apfs-130 and not apfs-95…129"). **It is not a one-time first-boot artifact. Expect it on every boot from now on**, about 3 exits around 100 s, unless siriactionsd is enabled.

## Symbolized stack (24A446 cache, `ipsw dyld a2s`)

The WidgetKit `__TEXT` starts at 0x18bbac000 and libswiftCore at 0x181ca2000.

| frame | address | symbol |
|---|---|---|
| pc | libswiftCore+0x238f54 | `_assertionFailure(_:_:file:line:flags:)` + 208 |
| #0 | WidgetKit+0x1c8b14 | `WidgetKit.ControlAction.init<A: AppIntent>(_:)` + 596 (`$s9WidgetKit13ControlActionVyACxc10AppIntents0E6IntentRzlufC`) |
| #1 | WidgetKit+0x1e8e7c | `ControlWidgetButton.init(action:label:)` (DefaultActionLabel variant) + 212 |
| #2 | LauncherControlExtension+0x21d4 | Camera's control body |
| #3 | WidgetKit+0x1c2fc4 | func_18bd6ef68 (control template task) |

Disassembly of the path:
- `ControlAction.init` calls func_18bd75ea8. That function:
  - reads `AppIntent.lnAction` and `lnMetadata`;
  - takes the bundle id from the `com.apple.private.appintents.attribution.bundle-identifier` entitlement, or from `NSBundle.mainBundle.bundleIdentifier`;
  - calls `[INAppIntent initWithAppBundleIdentifier:linkAction:linkActionMetadata:]` (Intents, 0x18d530ed4).
- A nil result becomes `"Can't create CHSIntentReference from " + type + ": nilError"` at ControlAction.swift:58.
- `-[INAppIntent initWith...]` gets a `voiceShortcutClient` and calls `serializedParametersForLinkAction:actionMetadata:error:`:
  - It retries once on `isRetryableError:`.
  - Its other outcomes are the log lines "No VoiceShortcutClient; completing with nil" and "Unable to get serialized parameters for %@; returning nil".
  - **Every failure path returns nil.**

The unified log shows the same thing (apfs-130, pid 306; times are kernel seconds):

```
100.746 LauncherControlExtension[306] Generating control template [isPreview=false]...
100.782 ... activating connection: name=com.apple.siri.VoiceShortcuts.xpc
100.782 ... failed to do a bootstrap look-up: xpc_error=[3: No such process]
100.785 E [com.apple.shortcuts:VoiceShortcutClient] Client connection invalidated to VoiceShortcut server XPC interface
100.791 E [com.apple.siri:Intents] -[INAppIntent initWithAppBundleIdentifier:linkAction:linkActionMetadata:] Unable to get serialized parameters for LaunchAppIntent due to XPC interruption ... Code=4099 - attempting a retry
100.792 E ... Unable to get serialized parameters for LaunchAppIntent; returning nil. Error: ... Code=4099
100.797 WidgetKit/ControlAction.swift:58: Fatal error: Can't create CHSIntentReference from LaunchAppIntent: nilError
```

chronod then retries:
- pid 314 at 100.896 and pid 318 at 101.090;
- each attempt fails with `CHSErrorDomain 1500 controlReloadFailed`;
- the last one ends "Reload failed; next attempt due at …".

That gives 3 exits × 11 `wuji-fault` lines = the 33 lines seen.

Things that work in this extension:
- its container;
- the static AppIntents metadata (`Metadata.appintents/extract.actionsdata`, 6 intents found);
- the descriptor fetch (`getAllDescriptors`: "query returned 0 widget descriptors, 1 controls" at 99.884);
- the link metadata. The linkd XPC cache miss falls back to the static cache, which is benign.

Only the template step fails. No sandbox, group-container, data-protection or keychain errors appear for pid 306/314/318.

## What launched it at 99.7 s in apfs-130

1. **96.1-96.5 s:** chronod logs "Ignoring restricted or unknown extension com.apple.camera.LauncherControlExtension". This is the same state as every apfs-95…129 boot: Camera is registered as an incomplete app. lsd logs "Placeholder detected - Flagging bundle com.apple.camera incomplete" at 72.6 and 84.2 s.
2. **98.11-98.41 s:** installcoordinationd's `_DoFirstRunCleanup` finds no coordinator for Camera. It then logs `IXUninstallIdentityWithOptions: Uninstalling orphaned parallel placeholder for [com.apple.camera/P/[system-defined]]`.
3. **99.31 s:** installd removes the placeholder bundle `/private/var/containers/Bundle/Application/29CDCA37-…`. This is the `Camera.app/*.lproj` deletions in the wuji-strace snapshot.
4. **99.54 s:** lsd broadcasts `applicationsDidInstall com.apple.camera <installed>`.
5. **99.64-99.72 s:** chronod gets the wake event `application-installed`, then logs "Unable to find … cached, attempting to locate directly", "Found … Adding to cache", "No metadata", "Requesting descriptor fetch" and launches the extension. pid 306 is spawned at 99.729.
6. **100.72 s:** SpringBoard's live control session for `com.apple.camera.deeplink.button` (the Lock Screen / Control Center camera control) has no archived template. chronod reloads it: `getControlTemplates` → crash.

## Why apfs-130 and not apfs-95…129: what the migration did and did not recreate

The migration never "fixed" this crash. It hid Camera's extension by leaving Camera as a placeholder. The fresh Data from seed-reset-1 changed how that placeholder ended.

- **apfs-94 era** (apfs-126 store):
  - installcoordinationd keeps a persistent coordinator for Camera: `[G] identifier:[com.apple.camera/…] … state:IXAppCoordinationStateAppAssetNotSet`. It is found again by `_DoFirstRunCleanup` every boot.
  - The app asset never arrives, so the placeholder is never orphaned and Camera stays "incomplete".
  - chronod logs "Ignoring restricted or unknown extension", control reloads fail harmlessly with "Unknown extension process", and nothing is launched.
- **seed-reset-1** (data-reset=1 + sheng-rerun-migration=1):
  - The migration (SystemAppMigrator in migrationpluginwrapper[273]) created an `IXRestoringDemotedAppInstallCoordinator` for Camera at 107.17 s.
  - It installed the placeholder (journal "DidRegisterWithLS"), and at 107.70 s logged "**Coordinator completed successfully**" and unregistered it.
  - So the migration did recreate its state, and it finished. Before that point Camera was a placeholder, chronod's descriptor fetch for Camera stayed pending (93.8 s), and nothing was launched: 0 exits in seed-reset-1.
- **apfs-130:**
  - A parallel placeholder with no coordinator is "orphaned" by design, and first-run cleanup removed it.
  - Camera is now a complete app, and its extension is visible to chronod.
  - The descriptor was fetched and stored (99.884 s). Only the template build crashes.

Exit history (`wuji-exit: LauncherControlExtension` count in console-wuji.txt):

| boots | Data | Camera state | exits |
|---|---|---|---|
| apfs-20 … apfs-93 (data-reset=1 every boot, no migration; verified 20, 45, 68, 86-93) | fresh each boot | complete | 2-8 per boot, 30+ in apfs-68/70; crash text identical (`…from LaunchAppIntent: nilError`) |
| apfs-87, apfs-94 (data-reset=1 + migration) | fresh | placeholder (migration) | 0 |
| apfs-95 … apfs-129 | persistent, from apfs-94 | placeholder held by stuck [G] coordinator | 0 |
| seed-reset-1 (data-reset=1 + migration) | fresh | placeholder until 107.7 s, coordinator completed | 0 |
| apfs-130 | from seed-reset-1 | orphan placeholder removed at 99.3 s, complete | 3 |

apfs-88 ended at 97 s, so it is not evidence either way.

## Does it recur? Yes, expect it every boot

The reasons for each new boot:
- The placeholder is gone, so Camera stays complete.
- chronod now has the extension and its descriptor in its database. It only removes the camera from "pending refetch" after a successful fetch, which happened.
- SpringBoard subscribes to the camera control on every boot.
- The template archive does not exist, because every reload crashed.

Each boot will therefore reload the control, launch the extension and trap the same way. That is the apfs-20…93 pattern: about 3 exits shortly after SpringBoard's control-center connection, and more on longer boots. The "next attempt due at" retry can add more exits later in the boot.

**Unknown:** whether chronod keeps a cross-boot backoff in its reload-state table. That bssqlite table also logged FOREIGN KEY failures at 99.715. The next boot's `wuji-exit: LauncherControlExtension` count settles it.

Another data reset with migration would hide Camera again only by luck: it depends on whether the coordinator stalls (apfs-94) or completes (seed-reset-1). That is not a fix.

## Fix

**Recommended (wuji-local, deliberate deviation from the official lite list):** remove `com.apple.siriactionsd,` from `lite_jobs` in `~/code/unixnu/wuji-align/package/BootWatchdogPolicy.c:44`. Keep the other "advice and statistics" entries (siriinferenced, siriknowledged, duetexpertd, …).

Why deviate from sheng/aston:
- On this OS, siriactionsd is not only "advice and statistics". It hosts `com.apple.siri.VoiceShortcuts.xpc`.
- Every `INAppIntent` built from an AppIntent needs that service: Control Center / Lock Screen AppIntent controls, and PhotosReliveWidget, which also logged VoiceShortcut connection invalidations in apfs-126.
- Without it, INAppIntent returns nil and WidgetKit traps.
- The official comment calls the disable temporary, for a CPU measurement of BackgroundShortcutRunner and duetexpertd.

Why not `enable-jobs=com.apple.siriactionsd` instead:
- The normal kernel_args are already 991/1000 bytes, and the argument costs 35.
- It would write a duplicate key (`<true/>` then `<false/>`) into disabled.plist, and launchd's handling of a duplicate key is untested here.
- For a one-off A/B test it could replace `log-audio=1` + `offline-hid-auto-home=200` (38 bytes).

What the next boot should show:
- No `wuji-exit: LauncherControlExtension`.
- In the log: `VoiceShortcuts.xpc` resolves, no "Unable to get serialized parameters", and chronod logs a successful `getControlTemplates` and archives `com.apple.camera.deeplink.button--none.chrono-controls`.
- Things to watch:
  - siriactionsd and BackgroundShortcutRunner CPU: kernel "burning CPU" lines and the idle counters. This was the reason for the original disable.
  - siriactionsd's DAS task `toolkit.high-prio-deferred-delta-index.fastpass`, which depends on linkd's index build and needs protection class C.

Fallback, if siriactionsd's CPU cost is unacceptable: keep it disabled and accept about 3 harmless exits per boot. The Lock Screen camera button stays, as "keeping button … with nil control descriptor", and wuji has no camera to launch. Hiding Camera.app or its appex would need a change to the system app set and is not recommended.

## Files

- `<scratchpad>/a130w/d130-lce.txt`: apfs-130 log lines for LauncherControlExtension, VoiceShortcut and CHSIntentReference.
- `<scratchpad>/a130w/d130-camera-install.txt`: apfs-130 Camera install, placeholder and LS events.
- `<scratchpad>/a130w/d130-chronod-96-100.txt`: chronod, SpringBoard and lsd events from 97 to 99.72 s.
- `<scratchpad>/a130w/dreset-lce.txt` and `<scratchpad>/a130w/dreset-camera-ix.txt`: seed-reset-1 extension and Camera coordinator lifecycle.
- `<scratchpad>/a130w/q.py`: ndjson filter (kernel s = machTimestamp × 625/12 ns).
