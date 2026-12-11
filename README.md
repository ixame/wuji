# UniXNU-wuji

UniXNU Format 2 device repository for **Lenovo Legion Y700 AI Infinite 5G** (`TB324ZC`, codename `wuji`, Qualcomm `SM8850-AC` / Kaanapali / Canoe).

## Hardware Facts (Extracted from TB324ZC Firmware)
- **SoC**: Qualcomm SM8850-AC (Snapdragon 8 Elite Gen 5 Leading Version, 8x Oryon, GICv3 @ `0x17000000`)
- **Panel**: Tianma `RM693A0` AMOLED DSC CMD (`1600x2560` @ 32bpp GOP)
- **Display Framebuffer (`Display_Reserved`)**: `0xFC800000` (size `0x02B00000`)
- **UEFI FD**: `0xC6800000` (size `0x00400000` + `0x00200000` reserved)
- **UEFI Stack**: `0xC6E0D000` (size `0x00040000`)
- **Kernel Reserved Window**: `0xC7800000` (size `0x10000000`)
- **PIL Reserved**: `0x8AA00000` (size `0x1D300000`)

## Repositories
- Main framework: `../UniXNU`
- SoC common: `../UniXNU-sm8850-common`
- UEFI firmware: `../uefi-wuji`
