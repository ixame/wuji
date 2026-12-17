/* SPDX-License-Identifier: GPL-2.0-only */
/* SM8850 video clock controller (videocc at 0x020f0000) and the GCC video branches iris (VPU 4, "vpu40_2v") needs, in the shape of
 * UniXNU-sm8550-common's Sm8550VideoCc: four Taycan EKO_T PLLs, the MVS0C, MVS0, MVS0B (bitstream engine) and MVS0A (APV) roots and
 * the five power domains. The offsets and the static PLL configuration follow the mainline videocc-kaanapali.c; the order of the
 * writes is the one Android's driver made on this tablet (regmap trace of a codec session, 2026-12-17). */
#ifndef SM8850_VIDEO_CC_H
#define SM8850_VIDEO_CC_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SM8850_GCC_BASE 0x00100000ULL
#define SM8850_GCC_VIDEO_SIZE 0x00040000ULL      /* the video branches sit at 0x32000 */
#define SM8850_VIDEO_CC_BASE 0x020f0000ULL
#define SM8850_VIDEO_CC_SIZE 0x00010000ULL

enum sm8850_video_cc_window {Sm8850VideoGcc = 0, Sm8850VideoCc = 1};
struct sm8850_video_cc_io {
    void *context;
    uint32_t (*read)(void *context, enum sm8850_video_cc_window window, uint32_t offset);
    void (*write)(void *context, enum sm8850_video_cc_window window, uint32_t offset, uint32_t value);  /* completes the store */
    void (*delay_us)(void *context, unsigned us);
};
/* An operating point: the core (MVS0, MVS0A, MVS0B run at half of their PLL) and the controller (MVS0C, at its PLL). */
struct sm8850_video_cc_rate {uint32_t core_hz, controller_hz;};

struct sm8850_video_cc_state {
    bool configured, controller_on, hardware_on, hardware_mode;
    struct sm8850_video_cc_rate rate;
    uint32_t failed_at;      /* the register offset of the step that failed (GCC offsets have bit 31 set) */
    uint32_t failed_value;   /* its value then */
};
bool sm8850_video_cc_configure(const struct sm8850_video_cc_io *, struct sm8850_video_cc_state *, struct sm8850_video_cc_rate);
/* MVS0C domain, AXI1, PLL0, the MVS0C root, its freerun and controller branches. */
bool sm8850_video_cc_controller_on(const struct sm8850_video_cc_io *, struct sm8850_video_cc_state *);
/* MVS0, VPP0, VPP1 domains, AXI0, PLL1 and PLL2 with their roots and branches, then the APV domain, PLL3 and its branch. */
bool sm8850_video_cc_hardware_on(const struct sm8850_video_cc_io *, struct sm8850_video_cc_state *);
/* The four core domains under hardware control or back under software control (polled on). */
bool sm8850_video_cc_hardware_mode(const struct sm8850_video_cc_io *, struct sm8850_video_cc_state *, bool hardware);
void sm8850_video_cc_apv_off(const struct sm8850_video_cc_io *, struct sm8850_video_cc_state *);
void sm8850_video_cc_hardware_off(const struct sm8850_video_cc_io *, struct sm8850_video_cc_state *);
void sm8850_video_cc_controller_off(const struct sm8850_video_cc_io *, struct sm8850_video_cc_state *);
#ifdef __cplusplus
}
#endif
#endif
