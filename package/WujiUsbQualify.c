/* SPDX-License-Identifier: MIT
 * wuji: the read-only qualification of UniXNU-pudding scripts/vendor/qcomusb/soc/QcomUsbQualify.c (pudding 6571dfc) lines 1-64
 * (clear_bytes, supported_dwc3, QcomUsbInspectInherited), verbatim but for the include and the WUJI_USB_CONST on the table. The
 * rest of that file (identity DMA lease, clock resume, result names) is not used on wuji and is left out to keep its strings and
 * tables out of the kernel's full __TEXT. */
#include "WujiUsbQualify.h"   /* wuji: package copy */
#define WUJI_USB_CONST __attribute__((section("__DATA_CONST,__const")))   /* wuji */

static void clear_bytes(void *pointer, unsigned int size)
{
  unsigned char *bytes = (unsigned char *)pointer;
  while (size--) *bytes++ = 0;
}

static int supported_dwc3(QUSB_U32 id)
{
  /* Pinned kernel core.h: DWC3_IP=0x5533, DWC31_IP=0x3331. USB 3.2 and
   * DWC4 are not qualified by the current portable core backend.
   */
  return (id & 0xffff0000U) == 0x55330000U ||
         (id & 0xffff0000U) == 0x33310000U;
}

QUSB_RESULT QcomUsbInspectInherited(QUSB_READ32 read32, void *cookie,
                                   QUSB_INHERITED *state)
{
  static const QUSB_U32 cbcr[] WUJI_USB_CONST = QUD_GCC_CBCR_OFFSETS;   /* wuji: WUJI_USB_CONST */
  unsigned int i;
  if (!read32 || !state) return QusbBadArgument;
  clear_bytes(state, sizeof(*state));
  for (i = 0; i < 5; ++i) {
    if (!QUD_OFFSET_OK(cbcr[i], QUD_GCC_BYTES)) return QusbBadArgument;
    if (!read32(cookie, QUSB_GCC_BASE + cbcr[i], &state->gcc_cbcr[i]))
      return QusbReadFailed;
  }
  if (!read32(cookie, QUSB_GCC_BASE + QUD_GCC_BCR_OFFSET, &state->gcc_bcr))
    return QusbReadFailed;
  if (!read32(cookie, QUSB_GCC_BASE + QUD_GCC_GDSCR_OFFSET, &state->gcc_gdscr))
    return QusbReadFailed;
  if (!read32(cookie, QUSB_GCC_BASE + QUD_GCC_CFG_GDSCR_OFFSET, &state->gcc_cfg_gdscr))
    return QusbReadFailed;
#if QUD_GDSC_LEGACY_PWR_ON
  /* No qcom,support-cfg-gdscr on this block: PWR_ON is GDSCR bit31 and it is
   * stable once SW_COLLAPSE (bit0) has been cleared by the firmware. */
  if (!(state->gcc_gdscr & (1U << 31))) return QusbPowerDomainOff;
#else
  /* Live GDSC has qcom,support-cfg-gdscr. Its driver checks CFG_GDSCR
   * POWER_UP_COMPLETE bit16, not legacy GDSCR.PWR_ON bit31.
   */
  if (!(state->gcc_cfg_gdscr & (1U << 16))) return QusbPowerDomainOff;
#endif
  if (state->gcc_bcr & 1U) return QusbResetAsserted;
  /* CLK_OFF is bit 31 for clk_branch2. A voted clock can be running even
   * when this CPU's enable bit is zero, hence do not require enable bit 0.
   */
  for (i = 0; i < 5; ++i)
    if (state->gcc_cbcr[i] & 0x80000000U) return QusbClockOff;
  if (!read32(cookie, QUSB_DWC3_BASE + 0xc120, &state->gsnpsid))
    return QusbReadFailed;
  if (!supported_dwc3(state->gsnpsid))
    return QusbUnknownDwc3;
  if (!read32(cookie, QUSB_DWC3_BASE + 0xc110, &state->gctl) ||
      !read32(cookie, QUSB_DWC3_BASE + 0xc200, &state->gusb2phycfg) ||
      !read32(cookie, QUSB_DWC3_BASE + 0xc700, &state->dcfg) ||
      !read32(cookie, QUSB_DWC3_BASE + 0xc704, &state->dctl) ||
      !read32(cookie, QUSB_DWC3_BASE + 0xc70c, &state->dsts))
    return QusbReadFailed;
  return QusbQualified;
}
