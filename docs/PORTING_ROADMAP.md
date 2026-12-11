# Lenovo Legion Y700 AI Infinite 5G (TB324ZC / wuji) UniXNU Porting Roadmap

## 1. Verified Hardware Baseline (`TB324ZC` / `wuji`)

| Subsystem | Verified Hardware Value | Verification Source |
| --- | --- | --- |
| SoC | Qualcomm **SM8850-AC** (`qcom,canoe` / Kaanapali, `SOC_TYPE = 0`) | Live `/proc/cpuinfo`, `vendor_dtb_8.dts` |
| CPU Topology | 8x Oryon: `cpu0..cpu5` (`Aff2=0`, `0x0..0x500`) + `cpu6..cpu7` Prime 4.74 GHz (`Aff2=1`, `0x10000`, `0x10100`) | `sm8850.dtsi`, `vendor_dtb_8.dts` |
| PAC / `arm64e` | `paca` + `pacg` active at EL1/EL0 (**capable of iPadOS 27 `arm64e`**) | Live `/proc/cpuinfo` |
| RAM | **16 GB SKU** (`MemTotal: 15,584,684 kB`); high bank mapped `0x8C0000000 + 5 GiB` | Live `/proc/meminfo`, `dts/wuji.dts` |
| Panel | Tianma `RM693A0` AMOLED DSC CMD (`1600x2560`, 360 dpi, 30/60/120/144/165Hz) | `dtbo_wuji_35.dts`, live boot GOP |
| Framebuffer | `Display_Reserved` @ `0xFC800000`, size `0x02B00000`, stride `6400` (32 bpp) | `xbl_config_dtb_3.dtb`, live boot screen |
| UEFI FD | `0xC6900000` (size `0x00300000`, stack `0xC6E0D000` / `0x40000`) | `wuji.toml`, `MemoryMapLib.c` |
| TZ XPU Gap | `0xD8800000` - `0xE0000000` (`TZ_XPU_Gap`, size `0x07800000`, protected) | Live hardware External Abort `FAR 0xD887C000` |
| Kernel RAM (`HLOS_XNU`) | `0xE0000000` - `0xF3800000` (`0x13800000`, **312 MiB** free & unprotected) | Live Green+Blue+Magenta probe boot |
| UFS & SMMU | `ufshc@1d84000`, `ufsphy@1d80000`, `apps-smmu@15000000` (`qcom,qsmmu-v500`, SID `0x60`) | `vendor_dtb_8.dtb`, `sm8850.dtsi` |
| GPU / GMU | **Adreno 840v2** (`qcom,kgsl-3d0@3d00000`, `chipid = 0x44050a01`, `ubwc-mode = 6`), **GMU** (`0x3d37000`, HFI SPI `0x130`, GMU SPI `0x131`, freq `475/575/700/750 MHz`) | `vendor_dtb_8.dts` |
| Touch IC | Goodix `gt9976n_thp` (`vendor=0x27c6`, `product=0x0200` touch / `0x0210` stylus, SPI 30 MHz) | `dtbo_wuji_35.dts` |
| Buttons | `vol_up`: TLMM GPIO `101` (`0x65`, active-low); `power`/`vol_down`: PMK8850 PON | `dtbo_wuji_35.dts` |
| Boot Image Format | `header_version = 0` (`boot_img` v4 drops ramdisk on TB324ZC ABL) | Live ABL boot verification |

## 2. Current Bring-Up Status

1. **Completed & Verified on Live TB324ZC Hardware**:
   - Unlocked bootloader & WinUSB fastboot connectivity (`fastboot boot`, RAM-only).
   - `uefi-wuji` builds clean pure-open-source Mu-Silicium UEFI (`SILICIUM_UEFI.fd`) with `SimpleFbDxe` + `UniXNURamDiskDxe` + `UniXNU` + `DarwinBoot`.
   - `DarwinBoot` v2 (`EL1`) loads `kernel.macho` into `HLOS_XNU` (`0xE007C000`) and enters native XNU `10063` up through MMU enable (**Green + Blue + Magenta** entry-probe squares verified on panel).
2. **Staged Offline (Ready to Test / Build)**:
   - Live framebuffer text console `wuji_fbcon` (`1600x2560`, stride `6400`, scale `2` = 100x80 console) + DT interrupt null guards + SM8850 Oryon `Aff2:Aff1:Aff0` `#0xFFFFFF` SMP patches (`patches/xnu/*` and `patches/xnu-12377/*`).
   - Rebuilt local `iPadOS 17.7.11` (`arm64`) `wuji-xnu-boot.img` with `wuji_fbcon` active.
   - Configured GitHub Actions `macos-26` workflow (`.github/workflows/package.yml`) to build **`iPadOS 27.0.1` (`24A446`, `arm64e`)** on Apple Silicon runners without needing a local Mac.

## 3. GitHub Actions: Building `iPadOS 27.0.1` (`arm64e`)

Because `xnu-12377` (`arm64e`) requires Apple Clang (`__ptrauth(..., "authenticates-null-values")`), build OS profile `27` via GitHub Actions:

1. Push `UniXNU-wuji` and `uefi-wuji` under your GitHub account (making sure both repositories' submodules resolve cleanly; if `uefi-wuji` lives under another owner, pass it via the workflow's `uefi_repo` input).
2. In your GitHub `UniXNU-wuji` repository, go to **Settings -> Secrets and variables -> Actions -> New repository secret**:
   - Name: `UNIXNU_UNIQUE_CHIP_ID`
   - Value: 8-16 hex digits (e.g. `0000000000000001` or the tablet's 8-hex platform seed).
3. Go to **Actions -> package -> Run workflow**, choose `os = 27` (default), wait for `macos-26` completion (~35-55 min first run), download artifact **`wuji-ipados-27-images`** (`boot.img`, `payload.img`, `kernel.macho`, `package.manifest.json`), and test via RAM-only `fastboot boot boot.img`.

## 4. Next Stages (`userdata` Storage + Adreno 840 GPU + Oryon CPU Freq)

Reference implementation for SM8850 (`PANDORA`) in `~/unixnu-wuji/data-a-live` (`yechenan/data-a-live`):

### Stage A: Early XNU `kprintf` Console & Secondary Cores
- Boot the rebuilt `wuji-xnu-boot.img` (iPadOS 17) or GitHub Actions `iPadOS 27` `boot.img` via `fastboot boot`.
- Read live `wuji_fbcon` boot log on the 8.4" screen; remove `cpus=1` in `board.toml` once CPU0 boots past IOKit/PSCI to enable all 8 Oryon cores (`0003-wuji-smp-oryon-aff2.patch`).

### Stage B: UFS Storage & `userdata` APFS Rootfs (`iPadOS 27`)
- Enable `apps-smmu@15000000` (SID `0x60`) and `ufshc@1d84000` driver bring-up on `xnu-12377` / UniXNU `ShengUfs` + `ArmSmmu4K` to mount the iPadOS `userdata` / `Cryptex1,SystemOS` root image.

### Stage C: Adreno 840v2 GPU (`0x44050a01`) + GMU/HFI + NativeMetal
Port the SM8850 GPU & GMU stack from `~/unixnu-wuji/data-a-live/xnu/patches/` onto `xnu-12377` / `NativeAdreno`:
- **GMU & HFI bring-up** (`0162`–`0172`): `0167-pandora-gpu-hfi-perf.patch`, `0168-pandora-gpu-hfi-start.patch`, `0169-pandora-gpu-gx-on.patch`, `0170-pandora-gpu-gx-vote-first.patch`, `0171-pandora-gpu-smmu-sqe.patch`, `0172-pandora-gpu-cp.patch`, plus TB324ZC `gen80200_gmu.bin` / `gen80200_sqe.fw` / `gen80200_aqe.fw` / `gen80200_zap.mbn`.
- **ZAP, IB submission & IOKit user client** (`0173`–`0188`): `0173-pandora-gpu-zap.patch` through `0188-pandora-fb-gpu-coherent.patch` (`IOGPUFamily` / `AGX` user-client shim & BO pool).
- **Display scanout sync, DCVS & stability** (`0189`–`0198`, `0216`–`0224`, `0316`–`0332`): `0196-pandora-gpu-perf-vote.patch`, `0197-pandora-gpu-dcvs.patch`, `0216-pandora-gic-gpu-interrupt.patch`, `0217-pandora-scanout.patch`, `0316-gpu-smmu-hupcf.patch`–`0332-gpu-15-clients.patch`.

### Stage D: Oryon CPU Frequency Scaling, Thermal & Touch Input
- **Oryon CPU frequency / PerfCtl** (`0200`–`0207` in `data-a-live`): `0200-pandora-cpu-probe.patch` through `0207-pandora-perfctl-table.patch` for `Aff2=0` Perf + `Aff2=1` Prime 4.74 GHz OPP tables.
- **Touch (`gt9976n_thp`) & Buttons**: Goodix SPI HID driver on QUPv3 SPI (30 MHz) + TLMM GPIO 101 `vol_up`.
