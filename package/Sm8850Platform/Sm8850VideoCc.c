/* SPDX-License-Identifier: GPL-2.0-only */
#include "Sm8850VideoCc.h"

/* gcc-kaanapali.c */
enum {GccVideoAhb = 0x32004, GccVideoAxi0 = 0x32018, GccVideoAxi1 = 0x3202c, GccVideoXo = 0x32040};
/* videocc-kaanapali.c */
enum {
    Pll0 = 0x0000, Pll1 = 0x1000, Pll2 = 0x2000, Pll3 = 0x3000,
    Mvs0aRcg = 0x8000, Mvs0bRcg = 0x8018, Mvs0Rcg = 0x8030, Mvs0cRcg = 0x8048,
    Mvs0aGdsc = 0x807c, Mvs0Gdsc = 0x80a8, Vpp1Gdsc = 0x80f4, Vpp0Gdsc = 0x8120, Mvs0cGdsc = 0x814c,
    Mvs0aCbcr = 0x8090, Mvs0bCbcr = 0x80bc, Mvs0Cbcr = 0x80d0, Mvs0FreerunCbcr = 0x80e0, Mvs0FreerunMem = 0x80e4,
    Vpp1Cbcr = 0x8108, Vpp0Cbcr = 0x8134, Mvs0cCbcr = 0x8164, Mvs0cFreerunCbcr = 0x8174,
    AhbCbcr = 0x817c, XoCbcr = 0x81ac, TsXoCbcr = 0x81b0, SleepCbcr = 0x81bc, Spare1 = 0x9f24,
};
/* clk-alpha-pll.c, the Lucid OLE layout Taycan EKO_T shares */
enum {PllMode = 0x00, PllOpmode = 0x04, PllL = 0x10, PllAlpha = 0x14, PllUser = 0x18, PllUserU = 0x1c, PllConfig = 0x20,
      PllConfigU = 0x24, PllConfigU1 = 0x28};
#define PLL_OUTCTRL (1u << 0)
#define PLL_RESET_N (1u << 2)
#define PLL_MODE_ON 0x104u                 /* reset released with bit 8, as the tablet's driver writes it */
#define PLL_LOCK (1u << 31)
#define PLL_CAL_L (0x44u << 16)            /* what L reads back with on the tablet */
#define RCG_UPDATE (1u << 0)
#define RCG_ROOT_EN (1u << 1)
#define RCG_ROOT_OFF (1u << 31)
#define RCG_HWCG (1u << 20)
#define RCG_PLL (1u << 8)
#define CBCR_ENABLE (1u << 0)
#define CBCR_ARES (1u << 2)
#define CBCR_OFF (1u << 31)
#define GDSC_COLLAPSE (1u << 0)
#define GDSC_HW (1u << 1)
#define GDSC_SW_OVERRIDE (1u << 2)
#define GDSC_RETAIN (1u << 11)
#define GDSC_WAITS (0xfffu << 12)
#define GDSC_UP (1u << 16)                 /* in the CFG register, +4 */
#define GDSC_DOWN (1u << 15)
#define MEM_CORE_OFF (1u << 3)             /* MVS0 freerun's memory enable, inverted */
#define MEM_ACK (3u << 10)
#define ACCU_DONE (0x1fu << 21)
#define XO_HZ 19200000u

typedef struct sm8850_video_cc_io io_t;
typedef struct sm8850_video_cc_state state_t;
static uint32_t rd(const io_t *io, uint32_t o) {return io->read(io->context, Sm8850VideoCc, o);}
static void wr(const io_t *io, uint32_t o, uint32_t v) {io->write(io->context, Sm8850VideoCc, o, v);}
static void upd(const io_t *io, uint32_t o, uint32_t mask, uint32_t v) {wr(io, o, (rd(io, o) & ~mask) | v);}
static bool wait(const io_t *io, enum sm8850_video_cc_window w, uint32_t o, uint32_t mask, uint32_t v, unsigned us)
{
    for (unsigned i = 0;; ++i) {
        if ((io->read(io->context, w, o) & mask) == v) return true;
        if (i >= us) return false;
        io->delay_us(io->context, 1);
    }
}
static bool bad(const io_t *io, state_t *s, enum sm8850_video_cc_window w, uint32_t o)
{
    s->failed_at = o | (w == Sm8850VideoGcc ? 1u << 31 : 0);
    s->failed_value = io->read(io->context, w, o);
    return false;
}

static void pll_rate(const io_t *io, uint32_t pll, uint32_t hz)
{
    wr(io, pll + PllL, hz / XO_HZ | PLL_CAL_L);
    wr(io, pll + PllAlpha, (uint32_t)(((uint64_t)(hz % XO_HZ) << 16) / XO_HZ));
}
static void pll_configure(const io_t *io, uint32_t pll, uint32_t hz)
{
    pll_rate(io, pll, hz);
    wr(io, pll + PllConfig, 0x25c400e7);
    wr(io, pll + PllConfigU, 0x0a8062e0);
    wr(io, pll + PllConfigU1, 0xf51dea20);
    wr(io, pll + PllUser, 0x00000008);
    wr(io, pll + PllUserU, 0x00000002);
    upd(io, pll + PllMode, PLL_OUTCTRL, 0);
    wr(io, pll + PllOpmode, 0);
    upd(io, pll + PllMode, PLL_RESET_N, PLL_RESET_N);
}
static void pll_off(const io_t *io, uint32_t pll)
{
    upd(io, pll + PllMode, PLL_OUTCTRL, 0);
    io->delay_us(io->context, 1);
    wr(io, pll + PllOpmode, 0);
    wr(io, pll + PllMode, 0);
}
static bool pll_start(const io_t *io, uint32_t pll)
{
    wr(io, pll + PllMode, PLL_MODE_ON);
    wr(io, pll + PllOpmode, 1);
    if (!wait(io, Sm8850VideoCc, pll + PllMode, PLL_LOCK, PLL_LOCK, 1500)) return false;
    upd(io, pll + PllUser, 7, 7);
    upd(io, pll + PllMode, PLL_OUTCTRL, PLL_OUTCTRL);
    return true;
}
/* Android's driver starts each PLL, resets it and starts it again at every power-on. */
static bool pll_on(const io_t *io, state_t *s, uint32_t pll)
{
    if (!pll_start(io, pll)) return bad(io, s, Sm8850VideoCc, pll);
    pll_off(io, pll);
    io->delay_us(io->context, 5);
    return pll_start(io, pll) ? true : bad(io, s, Sm8850VideoCc, pll);
}

static bool rcg(const io_t *io, state_t *s, uint32_t root, uint32_t config)
{
    upd(io, root, RCG_ROOT_EN, RCG_ROOT_EN);
    bool ok = wait(io, Sm8850VideoCc, root, RCG_ROOT_OFF, 0, 500);
    if (ok) {
        wr(io, root + 4, config);
        upd(io, root, RCG_UPDATE, RCG_UPDATE);
        ok = wait(io, Sm8850VideoCc, root, RCG_UPDATE, 0, 500);
    }
    if (!ok) bad(io, s, Sm8850VideoCc, root);
    upd(io, root, RCG_ROOT_EN, 0);
    return ok;
}
static bool rcg_pll(const io_t *io, state_t *s, uint32_t root, unsigned divide) {return rcg(io, s, root, RCG_HWCG | RCG_PLL | (2 * divide - 1));}
static void rcg_park(const io_t *io, uint32_t root) {state_t ignored; (void)rcg(io, &ignored, root, RCG_HWCG | 1);}

static bool branch(const io_t *io, state_t *s, enum sm8850_video_cc_window w, uint32_t o, bool on)
{
    const uint32_t v = io->read(io->context, w, o);
    io->write(io->context, w, o, on ? v | CBCR_ENABLE : v & ~CBCR_ENABLE);
    if (!on) {io->delay_us(io->context, 1); return true;}
    return wait(io, w, o, CBCR_OFF, 0, 200) ? true : bad(io, s, w, o);
}
static void ares(const io_t *io, enum sm8850_video_cc_window w, uint32_t o, bool on)
{
    const uint32_t v = io->read(io->context, w, o);
    io->write(io->context, w, o, on ? v | CBCR_ARES : v & ~CBCR_ARES);
}

static bool gdsc(const io_t *io, state_t *s, uint32_t o, bool on)
{
    upd(io, o, GDSC_COLLAPSE, on ? 0 : GDSC_COLLAPSE);
    const uint32_t bit = on ? GDSC_UP : GDSC_DOWN;
    if (!wait(io, Sm8850VideoCc, o + 4, bit, bit, 2000)) {
        if (s) bad(io, s, Sm8850VideoCc, o + 4);
        return false;
    }
    if (on) {
        io->delay_us(io->context, 1);
        upd(io, o, GDSC_RETAIN, GDSC_RETAIN);
    }
    return true;
}

bool sm8850_video_cc_configure(const struct sm8850_video_cc_io *io, struct sm8850_video_cc_state *s, struct sm8850_video_cc_rate rate)
{
    if (!io || !s || rate.core_hz < 125000000u || rate.core_hz > 1000000000u || rate.controller_hz < 250000000u ||
        rate.controller_hz > 1260000000u)
        return false;
    if (s->configured) return s->rate.core_hz == rate.core_hz && s->rate.controller_hz == rate.controller_hz;
    io->write(io->context, Sm8850VideoGcc, GccVideoAhb, io->read(io->context, Sm8850VideoGcc, GccVideoAhb) | CBCR_ENABLE);
    io->write(io->context, Sm8850VideoGcc, GccVideoXo, io->read(io->context, Sm8850VideoGcc, GccVideoXo) | CBCR_ENABLE);
    io->delay_us(io->context, 10);
    static const uint16_t critical[] = {AhbCbcr, SleepCbcr, TsXoCbcr, XoCbcr};
    for (unsigned i = 0; i < 4; ++i) upd(io, critical[i], CBCR_ENABLE, CBCR_ENABLE);
    pll_configure(io, Pll0, rate.controller_hz);
    pll_configure(io, Pll1, 2 * rate.core_hz);
    pll_configure(io, Pll2, 2 * rate.core_hz);
    pll_configure(io, Pll3, 2 * rate.core_hz);
    static const struct {uint16_t gdsc, accu; uint8_t clk_dis;} domains[] = {
        {Mvs0aGdsc, 0x8088, 0xf}, {Mvs0Gdsc, 0x80b4, 6}, {Vpp1Gdsc, 0x8100, 0xf}, {Vpp0Gdsc, 0x812c, 0xf}, {Mvs0cGdsc, 0x8158, 6}};
    upd(io, Spare1, 1, 1);
    for (unsigned i = 0; i < 5; ++i) {
        upd(io, domains[i].gdsc, GDSC_HW | GDSC_SW_OVERRIDE | GDSC_WAITS, 2u << 20 | 2u << 16 | (uint32_t)domains[i].clk_dis << 12);
        upd(io, domains[i].accu, 0, ACCU_DONE);
    }
    s->rate = rate;
    s->configured = true;
    return true;
}

bool sm8850_video_cc_controller_on(const struct sm8850_video_cc_io *io, struct sm8850_video_cc_state *s)
{
    if (!io || !s || !s->configured) return false;
    if (s->controller_on) return true;
    s->controller_on = true;   /* a failure below is undone by controller_off */
    return gdsc(io, s, Mvs0cGdsc, true) && branch(io, s, Sm8850VideoGcc, GccVideoAxi1, true) && pll_on(io, s, Pll0) &&
           rcg_pll(io, s, Mvs0cRcg, 1) && branch(io, s, Sm8850VideoCc, Mvs0cFreerunCbcr, true) &&
           branch(io, s, Sm8850VideoCc, Mvs0cCbcr, true);
}

bool sm8850_video_cc_hardware_on(const struct sm8850_video_cc_io *io, struct sm8850_video_cc_state *s)
{
    if (!io || !s || !s->controller_on) return false;
    if (s->hardware_on) return true;
    s->hardware_on = true;
    if (!gdsc(io, s, Mvs0Gdsc, true) || !gdsc(io, s, Vpp0Gdsc, true) || !gdsc(io, s, Vpp1Gdsc, true) ||
        !branch(io, s, Sm8850VideoGcc, GccVideoAxi0, true) || !pll_on(io, s, Pll1) || !rcg_pll(io, s, Mvs0Rcg, 2))
        return false;
    upd(io, Mvs0FreerunMem, MEM_CORE_OFF, 0);
    (void)wait(io, Sm8850VideoCc, Mvs0FreerunMem, MEM_ACK, MEM_ACK, 200);
    return branch(io, s, Sm8850VideoCc, Mvs0FreerunCbcr, true) && branch(io, s, Sm8850VideoCc, Mvs0Cbcr, true) &&
           pll_on(io, s, Pll2) && rcg_pll(io, s, Mvs0bRcg, 2) && branch(io, s, Sm8850VideoCc, Mvs0bCbcr, true) &&
           branch(io, s, Sm8850VideoCc, Vpp0Cbcr, true) && branch(io, s, Sm8850VideoCc, Vpp1Cbcr, true) &&
           gdsc(io, s, Mvs0aGdsc, true) && pll_on(io, s, Pll3) && rcg_pll(io, s, Mvs0aRcg, 2) &&
           branch(io, s, Sm8850VideoCc, Mvs0aCbcr, true);
}

bool sm8850_video_cc_hardware_mode(const struct sm8850_video_cc_io *io, struct sm8850_video_cc_state *s, bool hardware)
{
    if (!io || !s || !s->hardware_on) return false;
    if (s->hardware_mode == hardware) return true;
    static const uint16_t domains[] = {Mvs0Gdsc, Vpp0Gdsc, Vpp1Gdsc, Mvs0aGdsc};
    bool ok = true;
    for (unsigned i = 0; i < 4; ++i) {
        upd(io, domains[i], GDSC_HW, hardware ? GDSC_HW : 0);
        io->delay_us(io->context, 1);
        if (!hardware && !wait(io, Sm8850VideoCc, domains[i] + 4, GDSC_UP, GDSC_UP, 2000)) ok = bad(io, s, Sm8850VideoCc, domains[i] + 4);
    }
    s->hardware_mode = hardware;
    return ok;
}

static void domain_off(const io_t *io, uint32_t domain, uint32_t cbcr)
{
    (void)gdsc(io, 0, domain, false);
    (void)branch(io, 0, Sm8850VideoCc, cbcr, false);
}
void sm8850_video_cc_apv_off(const struct sm8850_video_cc_io *io, struct sm8850_video_cc_state *s)
{
    if (!io || !s || !s->hardware_on) return;
    domain_off(io, Mvs0aGdsc, Mvs0aCbcr);
    rcg_park(io, Mvs0aRcg);
    pll_off(io, Pll3);
}
void sm8850_video_cc_hardware_off(const struct sm8850_video_cc_io *io, struct sm8850_video_cc_state *s)
{
    if (!io || !s || !s->hardware_on) return;
    domain_off(io, Vpp1Gdsc, Vpp1Cbcr);
    domain_off(io, Vpp0Gdsc, Vpp0Cbcr);
    domain_off(io, Mvs0Gdsc, Mvs0Cbcr);
    (void)branch(io, 0, Sm8850VideoCc, Mvs0bCbcr, false);
    rcg_park(io, Mvs0bRcg);
    pll_off(io, Pll2);
    s->hardware_on = s->hardware_mode = false;
}
/* The MVS0 freerun branch and its PLL go last, with the controller, as on the tablet. */
void sm8850_video_cc_controller_off(const struct sm8850_video_cc_io *io, struct sm8850_video_cc_state *s)
{
    if (!io || !s || !s->controller_on || s->hardware_on) return;
    (void)gdsc(io, 0, Mvs0cGdsc, false);
    static const struct {uint8_t window; uint32_t offset;} resets[] = {
        {Sm8850VideoGcc, GccVideoAxi1}, {Sm8850VideoGcc, GccVideoAxi0}, {Sm8850VideoCc, Mvs0cFreerunCbcr}, {Sm8850VideoCc, Mvs0FreerunCbcr}};
    (void)branch(io, 0, Sm8850VideoGcc, GccVideoAxi1, false);
    (void)branch(io, 0, Sm8850VideoGcc, GccVideoAxi0, false);
    (void)branch(io, 0, Sm8850VideoCc, Mvs0cFreerunCbcr, false);
    upd(io, Mvs0FreerunMem, 0, MEM_CORE_OFF);
    (void)branch(io, 0, Sm8850VideoCc, Mvs0FreerunCbcr, false);
    rcg_park(io, Mvs0Rcg);
    pll_off(io, Pll1);
    (void)branch(io, 0, Sm8850VideoCc, Mvs0cCbcr, false);
    rcg_park(io, Mvs0cRcg);
    pll_off(io, Pll0);
    for (unsigned i = 0; i < 4; ++i) ares(io, (enum sm8850_video_cc_window)resets[i].window, resets[i].offset, true);
    io->delay_us(io->context, 10);
    for (unsigned i = 0; i < 4; ++i) ares(io, (enum sm8850_video_cc_window)resets[i].window, resets[i].offset, false);
    s->controller_on = false;
}
