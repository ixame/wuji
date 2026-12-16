# UniXNU-wuji

UniXNU Format 2 device repository for **Lenovo Legion Y700 AI Infinite 5G** (`TB324ZC`, codename `wuji`, Qualcomm `SM8850-AC` / Kaanapali / Canoe).

**24A446 requires the TB324ZC 16 GB RAM layout and matching uefi-wuji 3975a26.** The 12 GiB XNU window must not be used on the 12 GB model. Start the RAM boot cycle from Android so the script can verify its memory map. Manually running fastboot skips this check.

The local 27 build keeps the [GPU at fixed 500 MHz](docs/WUJI_GPU_NATIVE.md) by default. The optional governor is capped at 500 MHz by the image helper. The 578 MHz trial lost contact.

`scripts/build/package27.sh` uses a private copy of XnuPrelink and eight corecrypto workers with UniXNU c425162. Set `WUJI_FAST_PRELINK=0 UNIXNU_CORECRYPTO_JOBS=4` for the original build path.

AppSync is off by default. The [offline test suite and coverage map](package/tests/README.md) include the 24A446 board configuration, driver fixtures and optional component tests.

## Targets
- **Primary OS Profile (`27`)**: `ipados-27.0.1-24A446` (`arm64e`, built via GitHub Actions `macos-26` runner)
- **Local Bring-Up Profile (`17`)**: `ipados-17.7.11-21H461` (`arm64`, builds natively on Linux/WSL via `/opt/unixnu-linux`)

## Verified TB324ZC Hardware Facts
- **SoC**: Qualcomm **SM8850-AC** (`paca` + `pacg` PAC enabled; 6x Performance Oryon `Aff2=0` + 2x Prime 4.74 GHz `Aff2=1`)
- **Memory**: **16 GB RAM** SKU (`MemTotal: 15,584,684 kB`)
- **Panel**: Tianma `RM693A0` AMOLED (`1600x2560`, 32bpp GOP, stride `6400`), `Display_Reserved` @ `0xFC800000` (`0x02B00000`)
- **Verified UEFI Memory Map (`uefi-wuji`)**:
  - `UEFI_FD`: `0xC6900000` (`0x00300000`)
  - `TZ_XPU_Gap`: `0xD8800000`–`0xE0000000` (TZ XPU protected)
  - `HLOS_XNU`: `0xE0000000`–`0xF3800000` (`0x13800000` = **312 MiB** free kernel load window)
- **Boot Image Header**: `header_version = 0` (`boot_image` v4 drops ramdisk on TB324ZC ABL)
- **Peripherals**: `ufshc@1d84000` + `apps-smmu@15000000` (SID `0x60`), Adreno 840v2 (`chipid 0x44050a01`, GMU `0x3d37000`), Goodix `gt9976n_thp`, `vol_up` GPIO 101

## Current Hardware Status
- **Verified on live TB324ZC**: Pure open-source `uefi-wuji` -> `SimpleFbDxe` -> `UniXNURamDiskDxe` -> `DarwinBoot` v2 -> native XNU entry + MMU enable (**Green + Blue + Magenta** probe squares confirmed on panel).
- **Added in this tree**: Live screen framebuffer console (`wuji_fbcon`, `1600x2560` scale 2x), DT interrupt null guards, SM8850 Oryon `Aff2` `#0xFFFFFF` SMP patches (`patches/xnu/` and `patches/xnu-12377/`), enabled `apps_smmu` in `dts/wuji.dts`, and `macos-26` GitHub Actions workflow.

## Build iPadOS 27 (`arm64e`) on GitHub Actions
1. Push `UniXNU-wuji` and `uefi-wuji` to your GitHub account.
2. Add repository secret `UNIXNU_UNIQUE_CHIP_ID` (8-16 hex digits, e.g. `0000000000000001`) in `UniXNU-wuji`.
3. Run **Actions -> package -> Run workflow** (`os: 27`), download **`wuji-ipados-27-images`**, and test via RAM-only `fastboot boot boot.img`.

See [docs/PORTING_ROADMAP.md](docs/PORTING_ROADMAP.md) and [proprietary-files.txt](proprietary-files.txt) for full memory map, GPU (`Adreno 840v2`), and CPU frequency porting details.

## Sibling Repositories
- Framework: `../UniXNU`
- SoC common: `../UniXNU-sm8850-common`
- UEFI firmware: `../uefi-wuji`
