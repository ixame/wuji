/* SPDX-License-Identifier: MIT
 * wuji (Lenovo TB324ZC, SM8850) hardware profile for the QcomXnuUsbDebug core (WujiUsbCdc.c). The profile is data-a-live's
 * wsl/qcomusb/soc/Sm8850.h (pandora, Xiaomi 17 Pro, SM8850) with the GCC window narrowed to the USB30_PRIM block, as UniXNU-pudding
 * scripts/pudding_usb.c (PU_GCC_PA 0x00139000) and data-a-live wsl/pandora_usb.c read it; everything after the profile is
 * QcomUsbSoc.h (UniXNU-pudding scripts/vendor/qcomusb/include/QcomUsbSoc.h) verbatim.
 *
 * wuji evidence:
 *   captures/wuji-gpu/wuji.dts ssusb@a600000 (qcom,dwc-usb3-msm): core_base <0xa600000 0x100000>; dwc3@a600000 iommus
 *     <&apps_smmu 0x40 0>, dr_mode otg, snps,dis_u2_susphy_quirk; clocks core/iface/bus_aggr/utmi/sleep, GCC reset 0x1a,
 *     power domain 4: the same node as pandora's. hsphy@88e3000 qcom,usb-m31-eusb2-phy with an NXP eusb2_repeater@4f (I2C):
 *     neither is touched here, ABL's fastboot leaves both trained (as on pandora, whose bootloader is the same).
 *   captures/apfs-100-touch-1/console-wuji.txt (TouchProbe smmuDump, 56.5 s): "smr ... 5:40/0>4" = SMR 5 matches stream 0x40
 *     exactly and selects bank 4; "cb4 cbar=0x1f000 cba2r=0x1 sctlr=0xe0": S1_TRANS_S2_BYPASS with SCTLR.M clear, so the
 *     controller's DMA reaches physical addresses and QcomUsbBypassPlan (WujiUsbBypass.c) plans no write at all. sCR0 0x2f0406
 *     (USFCFG 1: an unmatched stream would fault; pudding's free-slot claim covers that case should a later ABL drop SMR 5).
 */
#ifndef WUJI_USB_SOC_H
#define WUJI_USB_SOC_H

#define QUD_SOC_NAME "sm8850-wuji"

/* Development IDs inherited from m1n1 through the module, not a product allocation (Sm8850.h). */
#define QUD_USB_VID 0x1209u
#define QUD_USB_PID 0x316du
#define QUD_USB_SERIAL "WujiXnuUsbDebug"
#define QUD_USB_PRODUCT "Lenovo TB324ZC XNU Debug"

/* wuji: the USB30_PRIM block only (gcc-kaanapali.c offsets 0x39000.. as in Sm8850.h, minus the 0x39000 the window starts at). */
#define QUD_GCC_BASE 0x00139000ULL
#define QUD_GCC_BYTES 0x1000u
#define QUD_DWC3_BASE 0x0a600000ULL           /* DT core_base <0xa600000 0x100000> */
#define QUD_DWC3_BYTES 0x100000u
#define QUD_SMMU_BASE 0x15000000ULL
#define QUD_SMMU_BYTES 0x100000ULL
#define QUD_STREAM_ID 0x40u

/* core = usb30_prim_master, iface = cfg_noc_usb3_prim_axi, aggregate = aggre_usb3_prim_axi, UTMI = usb30_prim_mock_utmi,
 * sleep = usb30_prim_sleep (Sm8850.h, relative to 0x139000). */
#define QUD_GCC_CBCR_OFFSETS {0x018u, 0x090u, 0x094u, 0x02cu, 0x028u}
#define QUD_GCC_BCR_OFFSET 0x000u             /* GCC_USB30_PRIM_BCR */
#define QUD_GCC_GDSCR_OFFSET 0x004u           /* usb30_prim_gdsc */
#define QUD_GCC_CFG_GDSCR_OFFSET 0x008u       /* gdscr + 4: POWER_UP_COMPLETE bit 16 */

/* dwc3-msm QSCRATCH at 0xf8800: HS_PHY_CTRL's software VBUS valid (20) and session valid select (28) (Sm8850.h). */
#define QUD_QSCRATCH_HS_PHY_CTRL_OFFSET 0xf8810u
#define QUD_QSCRATCH_VBUS_MASK ((1u << 20) | (1u << 28))

/* As pandora: the stream already reaches a pass-through bank, and a TYPE=BYPASS S2CR reads back as FAULT on this firmware. */
#define QUD_DMA_PREFER_IDENTITY 1
#define QUD_DMA_BYPASS_BANK 1
#define QUD_DMA_IOVA 0x90000000ULL            /* the DT's dwc3_mem_region window start; unused on the bypass route */

/* Started from a running kernel (WujiUsb.cpp's thread polls): no interrupts-masked wait for enumeration. */
#define QUD_INIT_ENUM_WAIT_MS 0u

/* No module reset hook on wuji. */
#define QUD_PSCI_SMC_RESET 0

/* ---- QcomUsbSoc.h (UniXNU-pudding scripts/vendor/qcomusb/include/QcomUsbSoc.h), verbatim from here on ---- */
/* SM8550 (and other live GDSCs with qcom,support-cfg-gdscr) use
 * CFG_GDSCR.POWER_UP_COMPLETE bit16; older blocks without that property
 * expose the state in GDSCR.PWR_ON bit31 instead. */
/* Optional HS-PHY window for the device-mode prepare step; a profile that
 * does not define it cannot run QcomUsbPrepare (it returns QPREP_ARG). */
#ifndef QUD_GCC_CLOCK_OFFSETS
#define QUD_GCC_CLOCK_OFFSETS QUD_GCC_CBCR_OFFSETS
#define QUD_GCC_CLOCK_NO_POLL_OFFSETS {0u}
#define QUD_GCC_QUSB2PHY_BCR_OFFSET 0u
#define QUD_GCC_AHB2PHY_BCR_OFFSET 0u
#endif

#ifndef QUD_PHY_BASE
#define QUD_PHY_BASE 0ULL
#endif
#ifndef QUD_PHY_BYTES
#define QUD_PHY_BYTES 0u
#endif

#ifndef QUD_GDSC_LEGACY_PWR_ON
#define QUD_GDSC_LEGACY_PWR_ON 0
#endif
_Static_assert(QUD_GDSC_LEGACY_PWR_ON == 0 || QUD_GDSC_LEGACY_PWR_ON == 1,
               "GDSC power-state source must be 0 (CFG_GDSCR) or 1 (GDSCR)");
/* Boards whose bootloader already routes the USB SID through the SMMU cannot
 * install a private translated domain: the stream slot is taken. Selecting
 * this uses the module's audited identity lease instead (inherited bypass is
 * reused, a translated entry becomes TYPE-only bypass with the original pair
 * saved, and DMA uses physical addresses). */
#ifndef QUD_DMA_PREFER_IDENTITY
#define QUD_DMA_PREFER_IDENTITY 0
#endif
_Static_assert(QUD_DMA_PREFER_IDENTITY == 0 || QUD_DMA_PREFER_IDENTITY == 1,
               "identity DMA preference must be 0 or 1");
/* Firmware whose SMMU rejects a TYPE=BYPASS S2CR (it reads back as FAULT, as on
 * SM8150) needs the bypass context-bank route instead: SCTLR=0, CBAR
 * S1_TRANS_S2_BYPASS, CBA2R.VA64=1, and an ordinary TYPE=TRANSLATE S2CR that
 * holds the bank number. Selecting this uses soc/QcomUsbBypass.c. */
/* Data A Live: how long qcom_usb_debug_init waits, interrupts masked, for the
 * host to enumerate (the original 5 s); 0 leaves it to the caller's polling. */
#ifndef QUD_INIT_ENUM_WAIT_MS
#define QUD_INIT_ENUM_WAIT_MS 5000u
#endif
#ifndef QUD_DMA_BYPASS_BANK
#define QUD_DMA_BYPASS_BANK 0
#endif
_Static_assert(QUD_DMA_BYPASS_BANK == 0 || QUD_DMA_BYPASS_BANK == 1,
               "bypass-bank selection must be 0 or 1");
_Static_assert(QUD_PSCI_SMC_RESET == 0 || QUD_PSCI_SMC_RESET == 1,
               "declare whether the board qualifies PSCI reset via SMC");
_Static_assert(QUD_USB_VID > 0 && QUD_USB_VID <= 65535 &&
               QUD_USB_PID > 0 && QUD_USB_PID <= 65535, "USB IDs must fit 16 bits");
_Static_assert(QUD_STREAM_ID <= 0x7fffu, "legacy/extended SID must fit 15 bits");
_Static_assert(QUD_DMA_IOVA > 0 && QUD_DMA_IOVA <= 0xffe00000ULL &&
               (QUD_DMA_IOVA & 0x1fffffULL) == 0,
               "private three-page table builder needs a 2MiB-aligned 32-bit IOVA");
_Static_assert(QUD_GCC_BASE != 0 && QUD_DWC3_BASE != 0 && QUD_SMMU_BASE != 0 &&
               ((QUD_GCC_BASE | QUD_DWC3_BASE | QUD_SMMU_BASE) & 4095u) == 0,
               "MMIO bases must be nonzero and page aligned");
_Static_assert(QUD_GCC_BYTES >= 4 && QUD_DWC3_BYTES >= 0xc800u &&
               QUD_SMMU_BYTES >= 0x10000u, "MMIO windows too small");
_Static_assert(QUD_GCC_BASE + QUD_GCC_BYTES > QUD_GCC_BASE &&
               QUD_DWC3_BASE + QUD_DWC3_BYTES > QUD_DWC3_BASE &&
               QUD_SMMU_BASE + QUD_SMMU_BYTES > QUD_SMMU_BASE,
               "MMIO window overflow");
#define QUD_DISJOINT(a, n, b, m) ((a) + (n) <= (b) || (b) + (m) <= (a))
_Static_assert(QUD_DISJOINT(QUD_GCC_BASE, QUD_GCC_BYTES, QUD_DWC3_BASE, QUD_DWC3_BYTES) &&
               QUD_DISJOINT(QUD_GCC_BASE, QUD_GCC_BYTES, QUD_SMMU_BASE, QUD_SMMU_BYTES) &&
               QUD_DISJOINT(QUD_DWC3_BASE, QUD_DWC3_BYTES, QUD_SMMU_BASE, QUD_SMMU_BYTES),
               "MMIO windows overlap");
#define QUD_OFFSET_OK(o, n) (((o) & 3u) == 0 && (o) <= (n) - 4)
_Static_assert(QUD_OFFSET_OK(QUD_GCC_BCR_OFFSET, QUD_GCC_BYTES) &&
               QUD_OFFSET_OK(QUD_GCC_GDSCR_OFFSET, QUD_GCC_BYTES) &&
               QUD_OFFSET_OK(QUD_GCC_CFG_GDSCR_OFFSET, QUD_GCC_BYTES) &&
               QUD_OFFSET_OK(QUD_QSCRATCH_HS_PHY_CTRL_OFFSET, QUD_DWC3_BYTES),
               "platform register outside MMIO window");
#endif
