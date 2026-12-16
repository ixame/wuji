# gap-cellular: wuji (TB324ZC, SM8850) cellular deep dive

This was a read-only study on 2026-12-16. It made no device writes, no flashing and no commits. It builds on the earlier scratch study `<scratchpad>/wish-cell.md`. That study has the hardware details, the iPadOS 27 KC/DSC inventory and a staged plan. This file adds the official baseline, the other boards, the identity rules, corrections and a revised plan.

## 0. Conclusions first

1. **wuji's modem is integrated in the SoC. It is not PCIe/MHI.**
   - The modem is the Q6 MPSS: `modem_pas: remoteproc-mss@04080000`, `compatible = "qcom,canoe-modem-pas"`, `firmware-name = "modem.mdt", "modem_dtb.mdt"` (`~/code/unixnu/captures/wuji-gpu/wuji.dts:11931-11946`).
   - Control goes over SMEM GLINK. The edge is `glink-label = "mpss"` (11961) and QMI runs over QRTR on its IPCRTR channel.
   - Data goes through IPA: `qcom,ipa-hw-ver = <0x18>` (32102), with GSI firmware `ipa_fws` and `pas-ids = <0x0f>` (32107).
   - The only MHI device on wuji is the WCN7860 Wi-Fi (PCIe0, `mhi_110e`). The modem's path has the same shape as Coachz (SC7180): GLINK/QRTR plus IPA. Only the IPA generation differs: Coachz is v4.2, wuji is v5.x.
2. **The official reference is `QcomBaseband`.**
   - It is pinned at `dd0199c`. Its `os_abi` lists only ipados-17.7.11-21H461 and `verified_devices = []` (`UniXNU/components.toml:555-572`).
   - Only Coachz (SC7180, iOS 17, outside the official device records) shows the full path: IMEI/ICCID, LTE registration, signal bars and IPv4 data.
   - Among official device records, only **pong** (SM8475, iOS 18.6.2, native iPhone17,2 identity) reports "real SIM identities, network registration, IPv4/IPv6 WAN and cellular-only HTTP200". Its calls, SMS and call audio are not done. Its source repository returned 404 at check time (raw.githubusercontent and the API both), so only the record text is available.
   - No other board has gone beyond "planned". That includes nuwa, a sibling SM8550 board with the component selected, and enuma.
   - Nobody has eSIM profile provisioning, calls or SMS.
3. **The iPadOS 27 / iPad17 target makes this harder.**
   - The cellular models of the IPSW (j818ap/j821ap) use Apple's own modem. In j818: `/product baseband-chipset = "int1"`, `/baseband compatible = "baseband,int1"`, a PCIe `baseband-pcie-leda` node, and SPMI `baseband-heb`/`baseband-idc`.
   - The IPSW carries only `Firmware/c4000j818/Release/patched/ftab.bin` and no Qualcomm `.bbfw`. The KC has no MAV kext.
   - The DSC still has the QMI/Mav command drivers (`Mav20QMI*CommandDriver`, `libBasebandCommandDriversQMI` and others). So the Qualcomm branch of CommCenter probably still exists on 27.
   - Not proven: whether ABM/BBUpdater on 27 still has a complete Mav boot path. That is the biggest unknown of the official route on wuji.
4. **iPadOS has no carrier calls or SMS.** Cellular iPads are data-only. So "calls/SMS" is outside the target on wuji. GNSS sits inside the MPSS (the QMI LOC service), so it depends on the modem booting first.
5. **Realistic goals and effort:**
   - Modem running, registered, IMEI/ICCID readable: about 4-6 weeks, chance about 60%.
   - Plus IPv4 data over IPA v5: another 5-8 weeks, about 40%.
   - Settings > Cellular / signal bars (official QcomBaseband route on 27): another 3-6 weeks, about 30-40%, mostly the ABM Mav-path risk.
   - eSIM, IPv6 and APN editing come later. Nobody has done them; uncertain.

## 1. Sources and versions

| Source | Path | Version |
| --- | --- | --- |
| Official guide | `~/code/unixnu/UniXNU/docs/porting/baseband.md`, `docs/zh/porting/baseband.md`, `docs/drivers/qcom-baseband.md` | UniXNU 46e7331 (2026-12-12; fetch found nothing new) |
| Official component | `~/code/unixnu/UniXNU/drivers/QcomBaseband` (README, AGENTS, platform/coachz/README, baseband/*, ipa/*) | dd0199c (2026-11-04; upstream has nothing newer) |
| Official records | `~/code/unixnu/UniXNU/docs/.vitepress/device-records/*.toml`, `docs/devices/pong.md` | same as UniXNU |
| wuji full Android DT | `~/code/unixnu/captures/wuji-gpu/wuji.dts` (43,379 lines) | captured 2026-12 |
| wuji Android dmesg/logcat | `~/code/unixnu/captures/apfs-106-all-1/android-dmesg.txt` and other captures | starts at about 5.2 s |
| Mainline-style SM8850 DT | `~/code/unixnu/refs/xlie-linux/arch/arm64/boot/dts/qcom/kaanapali.dtsi`, `kaanapali-oneplus-infiniti-common.dts` | 0eca928 (2026-12-14) |
| SM8850 phone reference | `~/code/unixnu/refs/data-a-live` (pandora: PLAN.md, docs/EXPERIENCE.md, HANDOFF.md) | local |
| iPadOS 27 target | `~/Downloads/iPad17,1,iPad17,2,iPad17,3,iPad17,4_27.0.1_24A446_Restore.ipsw` (zip listing + DeviceTree.j818ap); `~/code/unixnu/ipsw-24A446/24A446__iPad17,1_2_3_4/dyld_shared_cache_arm64e*` (string search) | 24A446 |
| wuji | `~/code/unixnu/wuji-align/{porting.toml,board.toml,package/*,patches/xnu-12377/*}` | align/official |

## 2. wuji hardware: what the modem needs

From the Android DT and dmesg. Details are in wish-cell.md §1-2.

| Item | wuji value | Source |
| --- | --- | --- |
| Modem | Integrated MPSS, `qcom,canoe-modem-pas`, PAS DTB + main image, cx/mx supply, `qcom,qmp` (AOSS load_state) | wuji.dts:11931-11946 |
| Memory | mpss@8aa00000 (0xeb00000), q6_mpss_dtb@99500000 (0x80000), dsm_partition_1@84a00000, dsm_partition_2@89f00000, plus a CMA handle | wuji.dts:498-516; mainline uses the same addresses (kaanapali.dtsi:362-380) |
| Control | GLINK "mpss" edge (remote-pid 1). QRTR on IPCRTR. Packet channels: DS (AT port), DATA*, Ims_dc_sub*, and others | wuji.dts:11950-11975, 12308-12380 |
| EFS | rmtfs shared memory, 4 MiB, client-id 1, address chosen at run time in Android. Android's rmt_storage reads `/boot/modem_fs1` and `/boot/modem_fs2`, i.e. modemst1/2 (5.555 s) | wuji.dts:12657; dmesg lines 199-227. The OnePlus 15 mainline DT pins rmtfs at 0xd0d00000 with `qcom,vmid = MSS_MSA` because "the modem firmware expects it" there (kaanapali-oneplus-infiniti-common.dts:87-96) |
| IPA | `qcom,ipa`, ipa-hw-ver 0x18 (IPA v5.x; the exact minor needs the register read). GSI firmware `ipa_fws` via PAS 0xf. SMMU SIDs 0x4a0/0x4a2. IPA SMP2P (`ipa-setup-ready`, `ipa-clock-query`). Mainline: `qcom,kaanapali-ipa` with `qcom,gsi-loader = "self"`, `firmware-name = "ipa_fws.mdt"` | wuji.dts:32047-32110; kaanapali.dtsi:3173-3212; infiniti-common.dts:1556-1560 |
| Android sequence | mss up (5.443 s), then rmtfs reads (5.555 s), then `QMI_IPA_INIT_MODEM_DRIVER_REQ` (5.990 s, reply at 6.013 s), then rmnet_ctl/rmnet_data registered with IPA (6.94-6.99 s) | android-dmesg.txt:120, 199-227, 416, 434, 614-635 |
| SIM | Dual slots. In logcat both subscriptions are READY. Slot 0 takes physical SIM only. Slot 1 `supportedSimType=3` (physical or eSIM), currently a physical card. `checkIsEuiccSupported: false` | captures logcat (RadioConfigResponseAidl / UiccSlot). ICCID/IMSI are not copied here |
| Firmware location | Android `/vendor/firmware_mnt/image` = the device's own `modem_a`/`modem_b` partition (FAT16, UFS LUN 4, `image/`). pandora reads ADSP firmware from there read-only (data-a-live docs/EXPERIENCE.md:77, PLAN.md:294-300). modem.mdt/.bNN, modem_dtb.mdt and ipa_fws.mdt are in the same place | DT firmware-name + pandora experience |
| Wi-Fi dependency | cnss asks DMS for a MAC address and fails, but Wi-Fi works anyway. **Wi-Fi does not depend on the modem** | dmesg 609/1678 |

The answer to "PCIe/MHI/IPA or GLINK QMI?":
- Control is GLINK + QRTR + QMI.
- Data is IPA v5.x (GSI) + QMAP.
- Boot is TZ PAS, the same as wuji's existing ADSP/SoCCP/GPU-zap path.
- There is no BHI/MHI/Sahara hardware layer. QcomBaseband's "PCIe/BHI/Sahara" pieces are protocol shims shown to iOS, not hardware.

## 3. Official coverage vs wuji

### 3.1 The official method (baseband.md)

There are four layers. The component draws a clear line between what the board must provide and what the component provides:

| Layer | Provided by | Contents |
| --- | --- | --- |
| SoC/board | **Board (wuji must write this)** | Power, clocks, reserved memory, MPSS firmware boot, SMEM/SMP2P, GLINK/QRTR, rmtfs, DMA/SMMU |
| Control bridge | QcomBaseband | QMUX framing, QMI CTL client allocation, service discovery and routing (`coachz_bb_qmux.h`, `coachz_bb_control.h`) |
| iOS interface | QcomBaseband | AppleBaseband, AppleBasebandPCIControl and AppleBasebandPCIInterface (one per channel: pbl/sahara/qmux1/qmux2), UserClients, SAHARA sink, BSP/VINYL handling, activation indications (ICCID/IMSI as TLV 0x42/0x43), PRI/GRI acknowledgement |
| Data | QcomBaseband (bridge) + board (IPA) | DPM open port, WDA raw-IP/QMAPv4, WDS/QOS endpoint translation, `pdp_ip0..3` (QMAP mux 1-4, MTU 1492), IPv4/IPv6 tracked separately. IPA/GSI is v4.2 only (`ipa/`, generated from Linux tables by `gen_ipa_data.py`) |

Board interface (`baseband/QcomBaseband.h`):
- `coachz_baseband_configure(send, del_client)`
- `coachz_baseband_new_server/del_server/qrtr/poll`
- `coachz_modem_data_send` and `coachz_modem_data_receiver`, both on the QRTR/IPA owner thread

Integration items:
- ADT `/chosen/coachz-baseband`, `/baseband`, `/product/baseband-chipset = mav16`, root `compatible = J121AP`
- The Apple Mav16 firmware archive (`CZBBFW01`), mounted at the ABM standalone/personalized paths
- Enabling the cellular CommCenter job
- The CommCenter compatibility copy (§5)

### 3.2 Feature matrix

| Feature | Official / other boards | wuji |
| --- | --- | --- |
| Modem boot (PAS/MBA) and QRTR services | Coachz (SC7180, board-specific code in Trogdor-ipadOS); pong (SM8475) | None. PAS, SMEM, SMP2P, GLINK and QMP all exist for ADSP; QRTR is not in the tree |
| rmtfs (EFS/NV) | Coachz reads FSG from the eMMC boot partition and checks its digest. EFS writes stay in RAM | None |
| IMEI/ICCID in About | Coachz | None |
| SIM, registration, operator, signal bars | Coachz (LTE roaming, CS/PS attached); pong (registration) | None |
| Carrier bundle match (PRI/GRI ack) | Coachz | None |
| IPv4 data | Coachz (pdp_ip0); pong | None |
| IPv6 data | Coachz pending; pong record says IPv4/IPv6 WAN | None |
| APN editing, long sessions | Pending on Coachz | None |
| Flight mode, modem SSR recovery | The guide requires them; no device evidence | None |
| eSIM | Coachz shows the eSIM page, incomplete; provisioning unverified | None. wuji slot 1 can take an eSIM |
| SMS, calls, call audio | Nobody. pong incomplete | Outside iPadOS's product scope (data-only) |
| IPA v5.x | **No official or community code** | Required by wuji |
| iPadOS 27 ABI | QcomBaseband only declares 21H461 | wuji's main profile is 24A446 |

The other boards (19 "planned" records: alioth×3, amethyst, cheeseburger, cmi, dodge, enuma, g0345d, mondrian, nuwa, peridot, rodin×2, rothko, starlte, tb710fu, zizhan) mostly stop at "inventory the modem firmware".
- peridot-walymt mentions a HakiOS research stack: mpss/ipa/qmi/nas, with en1 as the data interface. Its own record says it boots and sees the network, but there is **no registration** yet.
- alioth (SM8250) notes "IPA v4.5 with the modem's MHI doorbells".
- No other SM8850 board (pudding, pandora, the OnePlus 15 Linux tree) has cellular work beyond the DT.

## 4. Specific obstacles of iPadOS 27 (24A446)

1. **Product class.**
   - wuji uses J820AP (iPad17,3, Wi-Fi) with product model J120AP. Wi-Fi models have no `/baseband`, so launchd only loads `CommCenter-noncellular`.
   - The cellular model of this IPSW (j818/j821) uses the int1 Apple modem: PCIe Leda plus AOP SPMI HEB/IDC, matched in the KC by `AppleBasebandINT1` and `AppleConvergedPCILedaBB`.
   - To use the Qualcomm branch, follow Coachz: provide a `/baseband` node and set `baseband-chipset` to a Mav value. Whether 27's MobileGestalt/CommCenter will run the Mav branch under an iPad17 product class has to be checked.
2. **ABM/BBUpdater.**
   - The DSC has `libBBUpdaterDynamic` ("Mav16") and `libTelephonyCapabilities` ("/usr/local/standalone/firmware/Baseband/Mav25").
   - ICE has its own `libBasebandManagerICE`, but there is no matching `libBasebandManagerMav`.
   - The IPSW has no Mav `.bbfw`. The Coachz route needs one taken from another IPSW. It is an Apple asset: it may only be used locally, never in git.
   - Whether this path still works on 27 needs disassembly or a boot test. **This is the first go/no-go point of the official route.**
3. **UserClient ABI.** QcomBaseband's `externalMethod` selectors, argument sizes and async shapes (`coachz_baseband.cpp:832-980`) were taken from 21H461. On 27 they have to be read again from libIOABP/libPCITransport. The official AGENTS.md also asks to "keep UserClient names, selectors ... aligned with the selected OS".
4. **Class name collision.**
   - wish-cell.md §5(b) said the KC's AppleIPAppender would collide with QB's own class. **Correction:** wuji's 24A446 prelink uses an explicit include list (`board.toml:197-260`), and AppleIPAppender, ACIPC and AppleBaseband* are not on it. So nothing collides.
   - Just keep them out of the list. Do not add Apple's AppleIPAppender.
5. **launchd and policy.**
   - wuji's `lite=1` disables `com.apple.CommCenter` (`wuji-align/package/BootWatchdogPolicy.c:32`; `patches/xnu-12377/0009-wuji-var-tmpfs.patch:469`). It has to be enabled again behind a switch.
   - pandora's lesson: CommCenter on the non-cellular job still takes the baseband path and crashes on a missing AppleBaseband/AppleIPAppender (data-a-live PLAN.md:68,78). So a cellular build needs both the `/baseband` node and the bridge classes, not one of them.
   - The `Baseband-Data` volume (`/private/var/wireless/baseband_data`, role 128) exists in j818's fstab. wuji's APFS patch already defines `APFS_VOL_ROLE_BASEBAND` (0007-wuji-bsd-apfs.patch:667). Decide whether to create it or redirect it.
6. **The 21H461 fallback.** wuji's board.toml has an `ipados-17.7.11-21H461` override (174-195). That is the exact OS QcomBaseband targets. It could serve as an "ABI-known" intermediate step. But every wuji device result (GPU, touch, audio and so on) is on 27, and the 21H461 profile only boots a minimal build. Using it as a cellular test bed means switching UI stacks. Not recommended as the main line; usable only for bridge cross-checks.

## 5. Identity and "serial number logic"

The rules: record only what the official project does, and whether it stays inside the rules.

| Item | What the official project does (QcomBaseband/Coachz) | Within the rules? | wuji approach |
| --- | --- | --- | --- |
| IMEI | Read by the modem from the unit's own factory FSG/EFS; About shows it. Coachz checks FSG against the device's stored digest | Yes. It is the unit's own identity (a Lenovo/Qualcomm value), not an Apple one | Serve the unit's own modemst1/2 and fsg **read-only, with writes in RAM**. Never write or change the IMEI (NV) and never copy another unit's FSG. Changing an IMEI is also illegal in many jurisdictions |
| ICCID/IMSI | Read from the SIM card (EF_ICCID/EF_IMSI), converted to BCD, published as activation TLV 0x42/0x43 | Yes. Real values of the card in the device | Same. Never commit them or put them in logs that leave the machine |
| Baseband chip ID | BHI/Sahara/BSP 0xb001 return `CBS_CHIP_ID 0x009540e1`, the ChipId from the Mav16 bbfw Info.plist: a **model-class constant** (`coachz_bb_sahara.h:39`) | Yes. Same nature as the AP chip_id 0x8142 | Reuse unchanged |
| Baseband serial | `CBS_SERIAL 0x0c0ac42b`, a **fixed placeholder**, commented "no real serial number leaves this machine" (`coachz_bb_sahara.h:40`; `coachz_baseband.cpp:487`) | Yes. It is not a real Apple device's baseband serial. It must never go to Apple servers such as TSS | Reuse the placeholder. wuji's integrated modem has no BHI register, so the bridge only needs to answer the same placeholder |
| Root model | `compatible = J121AP` (a cellular iPad model class), with the display identity properties kept | Yes. A model-class constant, not one unit's identity. Same nature as wuji's J820AP/J120AP | If needed, use a model-class value with a baseband node. No serial/MLB/ECID is involved |
| CommCenter "postponement ticket" | `coachz_cellular_compat.py` rewrites one conditional branch in the original binary of a pinned version, re-signs it ad hoc and writes a matching trust cache. The original, the copy and the trust cache stay out of git | Does not impersonate any device. It is a local patch to an Apple binary (Apple assets stay out of git) | Under 27 the branch must be located again. A **genuine** postponement/activation ticket needs Apple's activation server and a genuine device identity: **out of scope** |
| bbfw personalization | ABM reads the standalone/personalized paths; the SAHARA endpoint consumes the Apple boot exchange; the Qualcomm modem keeps running its own firmware; nothing is signed through TSS | Yes, as long as there is no TSS request | Any step that requests a ticket from Apple TSS with BbChipID/BbSNUM is **out of scope** |
| eSIM provisioning | VINYL Tape maps to ISD-R APDUs. Provisioning is unverified | The eUICC belongs to the unit itself, but iOS eSIM activation/transfer involves Apple and carrier servers | Not proven yet. Anything that needs an Apple per-device credential is out of scope |

The wider identity question (unique-chip-id seed, MACs, serial not published) is in `<scratchpad>/gap-identity.md`. The baseband side adds no new per-device Apple identity requirement. Nothing on this path needs a real Apple serial, ECID, UDID or IMEI.

## 6. Reuse inventory

| Need | Reuse from | Note |
| --- | --- | --- |
| TZ PAS load/auth/shutdown, AOSS load_state, CX/MX votes | wuji `package/WujiAudioPas.c`, `WujiSoccpStart.c`, `QcomScm.h`, `QcomQmp.c`, `Sm8850Rpmh.c` | ADSP already reaches the tone on wuji, so PAS works under Gunyah. pandora notes that on this SoC generation PAS metadata is bridged by the hypervisor itself; do not build your own SHM bridge (EXPERIENCE.md, 0146). New work: PAS ids (mainline sm8750 analogy: main 4, DTB 0x26, to confirm with `pas_is_supported`), and assigning the DSM regions and rmtfs to MSS with SCM assign_mem |
| SMEM/SMP2P/GLINK | wuji `QcomSmem.c`, `QcomSmp2p.c`, `QcomGlink.c` | The modem SMP2P (smem 435/428, remote-pid 1, entries master-kernel/slave-kernel/ipa) and the mpss GLINK edge are new instances. `QCOM_GLINK_MAX_CHANNELS 6` may be too few |
| QRTR plus the service locator | `~/code/unixnu/refs/UniXNU-sheng/package/QcomQrtr.c`, `ShengQrtr.c` (host test `tests/qrtr_host.c`) | wuji's sensors work already plans to use them (WujiSensors.c:11-17). Bring them into the wuji tree once and share them between ADSP and MPSS |
| rmtfs / TFTP / pd-mapper | No official implementation | Write a small QMI server. rmtfs is QMI service 14; the rest follows the early-dmesg survey. Data comes from wuji's native UFS reads (SourceStorage) |
| QMI client / QMUX bridge | `UniXNU/drivers/QcomBaseband/baseband/*` | Protocol-level code, mostly OS-independent. UserClient ABI needs re-checking for 27 |
| IPA/GSI | Only the method in `QcomBaseband/ipa/gen_ipa_data.py` (tables generated from the Linux `drivers/net/ipa` tables) | Generate a v5.x header the same way (Linux has v5.0/v5.5 data). The v4.2 command, RX and GSI code needs v5 register and endpoint changes. GSI firmware is loaded by the AP itself (`gsi-loader = "self"`, PAS 0xf) |
| Network interface | QcomBaseband `coachz_bb_pdp.cpp` (pdp_ip, with CommCenter); or the sheng `ShengEthernet.cpp` pattern (fallback without CommCenter, see wish-cell §6) | |
| Boot-loop safeguards | wuji `wuji-f` feature bits, boot log and diag-export | Default off; batch with other safe features into one boot |

## 7. Steps

The official route comes first, with the data-only route as fallback. Steps 0-5 are needed by either route.

0. **Read-only survey, no code.** Needs adb read access and the user's own run. It is outside this task. Collect:
   - The file list and hashes of modem.mdt/.bNN, modem_dtb.mdt and ipa_fws.* (record them in proprietary-files.txt; no files in git).
   - The partition names and sizes of modemst1/modemst2/fsg/fsc, and a private backup **made by the user**.
   - An early dmesg from before 5 s: the PAS ids, the actual rmtfs address, and any tftp/pd-mapper/servreg lines.
   - The QRTR service list while Android runs. The IPA_VERSION register.

   Update the cellular area of porting.toml: inputs/findings/next_action (draft in §9).
1. **SCM probe (one boot, batched).** Call `pas_is_supported` on the candidate ids 4/0x26/0xf and log the results. Low risk.
2. **MPSS start.** One wuji-f bit, default off.
   - Do AOSS load_state "modem", the CX/MX/MSS votes and the interconnect vote.
   - Assign DSM/rmtfs to MSS. Load and auth the DTB, then the main image.
   - Wait for SMP2P ready/handover. Log wdog/fatal.
   - Checkpoint: ready, with no fatal within 60 s.
   - Effort 1-2 weeks. Risk is high: assign_mem under Gunyah, and no SSR handling if the modem crashes.
3. **QRTR + AP services.** Open IPCRTR on the mpss edge. Implement rmtfs: modemst1/2 read from UFS, writes in RAM only. Add the service locator, and TFTP if the modem asks for it.
   - Checkpoint: the modem announces DMS/NAS/UIM/WDS/WDA/DPM/IPA services, and DMS returns the IMEI (logged locally only).
   - Effort 1-2 weeks.
4. **Kernel QMI smoke test** (no iOS involved): UIM card status, NAS registration/serving system, WDS profile.
   - Checkpoint: SIM READY and registered.
   - Effort about 1 week. This alone answers "can the modem register under XNU?". It also gives GNSS (the LOC service) a starting point.
5. **IPA v5.x.**
   - Generate the v5 tables. Do the GSI firmware PAS 0xf, the SMMU context for SIDs 0x4a0/0x4a2, `ipa-setup-ready`, INIT_MODEM_DRIVER/INIT_COMPLETE, DPM open port and WDA QMAP.
   - Checkpoint: a kernel test pings through the modem's mux 1.
   - Effort 4-6 weeks. Risk is high: there is no official or community v5 implementation.
6. **Official bridge on 27** (only after the step 6a go/no-go):
   - 6a. Check whether 27's ABM/BBUpdater/CommCenter still has the full Mav path: disassembly plus a test boot with the `/baseband` node and `baseband-chipset` set. Re-derive the UserClient selectors. **If it does not, stop here and take route B.**
   - 6b. Bring QcomBaseband into the wuji component selection: `/chosen/coachz-baseband`, `/baseband`, the CommCenter switch, and the bbfw archive (Apple asset, local only). Find the postponement branch again for 27 and patch it locally.
   - Checkpoint, in order: ABM boot, QMUX clients, About IMEI/ICCID, signal bars, carrier bundle, pdp_ip0 web pages.
   - Effort 3-6 weeks.
   - **Route B (fallback):** CommCenter stays off, and data goes through an Ethernet-style interface with local ARP/DHCP (wish-cell §6). Effort about 1 week. No Settings > Cellular and no signal bars.
7. **Polish:** flight mode, modem SSR/restart, IPv6, APN, DSDS slot mapping, SAR. Without Android's SAR policy, keep transmit tests short. eSIM comes later. Calls and SMS are N/A on iPadOS.

Batching: steps 1-2 can share a boot with Wi-Fi/BT/audio features, each behind its own wuji-f bit (following the batch-feature-tests habit). From step 3 on, more of each boot goes to the modem.

## 8. Effort and feasibility

| Milestone | Cumulative effort | Feasibility | Main risk |
| --- | --- | --- | --- |
| Modem boot + QRTR + IMEI/SIM/registration (kernel logs) | 4-6 weeks | About 60% | assign_mem under Gunyah, AP services not yet identified (tftp/pd-mapper), rmtfs address |
| + IPv4 data (route B, en interface) | +5-8 weeks | About 40% | IPA v5 has no reference implementation, SMMU, GSI |
| + Settings > Cellular / signal bars / About (official route on 27) | +3-6 weeks | About 30-40% | Whether ABM's Mav boot path survives on 27; UserClient ABI; the postponement branch |
| eSIM, IPv6, APN, long sessions | Open-ended | Low | Nobody has done them |
| SMS / calls | — | N/A (data-only on iPadOS) | — |

Priority: these milestones come after Wi-Fi in Settings, BT, the audio service and sleep. But the QRTR port (shared with sensors) and the PAS generalization (shared with ADSP) can come first and get reused.

## 9. Proposed porting.toml cellular update (not applied)

- `status`: stays `planned`.
- `components`: keep empty until QcomBaseband is selected.
- `inputs`:
  - "TB324ZC 5G SKU: integrated MPSS `qcom,canoe-modem-pas` @0x4080000 (modem.mdt + modem_dtb.mdt via PAS), GLINK edge mpss (remote-pid 1) with IPCRTR, rmtfs sharedmem 4 MiB client-id 1 (modemst1/2), IPA `ipa-hw-ver 0x18` (v5.x) with GSI firmware ipa_fws via PAS 0xf, two SIM slots (slot 1 physical/eSIM). No MHI modem; MHI is only the WCN7860."
- `findings`:
  - "Official QcomBaseband (dd0199c) targets SC7180 IPA v4.2 and the 21H461 ABI; there is no IPA v5 implementation."
  - "iPadOS 27 iPad17 cellular models use int1 (Apple modem) and the IPSW ships no Mav bbfw, while the DSC still has the QMI/Mav20 command drivers; the ABM Mav path on 27 is unverified."
  - "CommCenter is disabled by lite=1."
- `next_action`: "Record the modem firmware list and hashes, modemst/fsg partitions, the early-boot PAS ids and rmtfs address, and the QRTR service list from Android (read-only)."
- `limits`:
  - "No IMEI/ICCID/IMSI or EFS images are published."
  - "EFS writes stay in RAM."
  - "Carrier voice/SMS are outside iPadOS's scope."
  - "Anything that requires Apple activation/TSS tickets or real Apple device identities is out of scope."

## 10. Open questions (to be settled before coding)

1. Does the 27 ABM still have the Mav boot path (`libBBUpdaterDynamic`/ABM main binary)? Does CommCenter run the QMI branch under an iPad17 product class?
2. The real PAS ids of MPSS on SM8850, and whether the DSM/rmtfs regions must be assigned by AP SCM calls or are already set up by Gunyah/the boot chain.
3. Whether the modem needs TFTP (mcfg/carrier MBN) or pd-mapper. Check the early dmesg and the QRTR service list.
4. The exact IPA v5 minor version (register read), and whether the GSI firmware must be loaded by the AP.
5. Where the iOS side places pdp_ip/Skywalk on 27, and whether QB's `patches/pdp-mbuf-kpi.patch` applies to XNU 12377.
