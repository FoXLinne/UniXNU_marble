/* SPDX-License-Identifier: GPL-2.0-only */
#include "MarbleVideoCc.h"

/* GCC branches (gcc-sm8450.c / cape-gcc): video AHB and XO are critical clocks; AXI0 is the VPU's bus clock and
 * carries GCC_VIDEO_AXI0_CLK_ARES in bit 2 (udelay 1000). */
enum {
    GccVideoAhbCbcr = 0x42004,
    GccVideoXoCbcr = 0x42028,
    GccVideoAxi0Cbcr = 0x42018,
};
/* videocc-sm8450.c (qcom,sm8475-videocc / qcom,cape-videocc) */
enum {
    Pll0 = 0x0000,
    Pll1 = 0x1000,
    Mvs0Rcg = 0x8000,       /* video_cc_mvs0_clk_src */
    Mvs0cGdscr = 0x804c,    /* video_cc_mvs0c_gdsc */
    Mvs0cCbcr = 0x8064,     /* video_cc_mvs0c_clk */
    Mvs0cDiv = 0x806c,      /* video_cc_mvs0c_div2_div_clk_src */
    Mvs0Bcr = 0x8098,       /* cvp_video_cc_mvs0_bcr */
    Mvs0Gdscr = 0x809c,     /* video_cc_mvs0_gdsc */
    Mvs0Cbcr = 0x80b0,      /* video_cc_mvs0_clk */
    Mvs0Div = 0x80b8,       /* video_cc_mvs0_div_clk_src */
    AhbCbcr = 0x80e4,       /* video_cc_ahb_clk */
    XoCbcr = 0x8114,        /* video_cc_xo_clk */
    SleepCbcr = 0x8130,     /* video_cc_sleep_clk */
};
/* clk-alpha-pll, Lucid OLE layout (qcom,sm8475-videocc) */
enum {
    PllMode = 0x00, PllOpmode = 0x04, PllLVal = 0x10, PllAlpha = 0x14, PllUserCtl = 0x18, PllUserCtlU = 0x1c,
    PllConfigCtl = 0x20, PllConfigCtlU = 0x24, PllConfigCtlU1 = 0x28, PllTestCtl = 0x2c, PllTestCtlU = 0x30,
    PllTestCtlU1 = 0x34, PllTestCtlU2 = 0x38,
};
#define PLL_OUTCTRL (1u << 0)
#define PLL_RESET_N (1u << 2)
#define PLL_LOCK_DET (1u << 31)
#define PLL_STANDBY 0u
#define PLL_RUN 1u
#define PLL_OUT_MASK 7u
#define LUCID_EVO_ENABLE_VOTE_RUN (1u << 25)
#define TRION_PLL_CAL_VAL 0x44u
#define LUCID_EVO_PLL_CAL_L_VAL_SHIFT 16
#define LUCID_OLE_PLL_RINGOSC_CAL_L_VAL_SHIFT 24
/* clk-rcg2 */
#define RCG_CMD_UPDATE (1u << 0)
#define RCG_CMD_ROOT_EN (1u << 1)
#define RCG_CMD_ROOT_OFF (1u << 31)
#define RCG_CFG 0x4u
#define RCG_CFG_SRC_SEL_SHIFT 8
#define RCG_CFG_MASK (0x1fu | (7u << 8) | (3u << 12) | (1u << 20))
/* clk-branch */
#define CBCR_ENABLE (1u << 0)
#define CBCR_HWCG (1u << 1)
#define CBCR_ARES (1u << 2)
#define CBCR_CLK_OFF (1u << 31)
/* gdsc */
#define GDSC_SW_COLLAPSE (1u << 0)
#define GDSC_HW_CONTROL (1u << 1)
#define GDSC_SW_OVERRIDE (1u << 2)
#define GDSC_RETAIN_FF_ENABLE (1u << 11)
#define GDSC_WAIT_MASK ((0xfu << 20) | (0xfu << 16) | (0xfu << 12))
#define GDSC_CFG 0x4u
#define GDSC_POWER_UP_COMPLETE (1u << 16)
#define GDSC_POWER_DOWN_COMPLETE (1u << 15)
#define GDSC_POLL_US 2000u

#define XO_HZ 19200000u

static uint32_t rd(const struct marble_video_cc_io *io, enum marble_video_cc_window w, uint32_t offset)
{
    return io->read(io->context, w, offset);
}
static void wr(const struct marble_video_cc_io *io, enum marble_video_cc_window w, uint32_t offset, uint32_t value)
{
    io->write(io->context, w, offset, value);
}
static void update(const struct marble_video_cc_io *io, enum marble_video_cc_window w, uint32_t offset, uint32_t mask, uint32_t value)
{
    wr(io, w, offset, (rd(io, w, offset) & ~mask) | (value & mask));
}
static bool fail(struct marble_video_cc_state *s, enum marble_video_cc_step step, uint32_t value)
{
    s->failed_step = (uint32_t)step;
    s->failed_value = value;
    return false;
}

/* ftbl_video_cc_mvs0_clk_src (videocc-sm8450.c): PLL0 direct, divider 1; mvs0_div (/3) produces 240/338/366/444 MHz. */
static const uint32_t mvs0_rates[] = {576000000u, 720000000u, 1014000000u, 1098000000u, 1332000000u};
bool marble_video_cc_mvs0_rate_supported(uint32_t hz)
{
    for (unsigned i = 0; i < sizeof mvs0_rates / sizeof mvs0_rates[0]; ++i)
        if (mvs0_rates[i] == hz) return true;
    return false;
}

struct pll_config {
    uint32_t l, alpha, config_ctl, config_ctl_hi, config_ctl_hi1, test_ctl, test_ctl_hi, test_ctl_hi1, test_ctl_hi2,
        user_ctl, user_ctl_hi;
};
/* sm8475_video_cc_pll0_config / sm8475_video_cc_pll1_config (videocc-sm8450.c) */
static struct pll_config pll_config(uint32_t hz)
{
    const uint64_t l = hz / XO_HZ, rest = hz % XO_HZ;
    struct pll_config c = {(uint32_t)l, (uint32_t)((rest << 16) / XO_HZ), 0x20485699, 0x00182261, 0x82aa299c, 0x00000000,
                           0x00000003, 0x00009000, 0x00000034, 0x00000000, 0x00000005};
    return c;
}

static void pll_configure(const struct marble_video_cc_io *io, uint32_t pll, const struct pll_config *c)
{
    const uint32_t lval = c->l | TRION_PLL_CAL_VAL << LUCID_EVO_PLL_CAL_L_VAL_SHIFT | TRION_PLL_CAL_VAL << LUCID_OLE_PLL_RINGOSC_CAL_L_VAL_SHIFT;
    const struct {uint32_t offset, value;} writes[] = {
        {PllLVal, lval}, {PllAlpha, c->alpha}, {PllConfigCtl, c->config_ctl}, {PllConfigCtlU, c->config_ctl_hi},
        {PllConfigCtlU1, c->config_ctl_hi1}, {PllUserCtl, c->user_ctl}, {PllUserCtlU, c->user_ctl_hi}, {PllTestCtl, c->test_ctl},
        {PllTestCtlU, c->test_ctl_hi}, {PllTestCtlU1, c->test_ctl_hi1}, {PllTestCtlU2, c->test_ctl_hi2},
    };
    for (unsigned i = 0; i < sizeof writes / sizeof writes[0]; ++i)
        if (writes[i].value) wr(io, MarbleVideoCc, pll + writes[i].offset, writes[i].value);
    update(io, MarbleVideoCc, pll + PllMode, PLL_OUTCTRL, 0);
    wr(io, MarbleVideoCc, pll + PllOpmode, PLL_STANDBY);
    update(io, MarbleVideoCc, pll + PllMode, PLL_RESET_N, PLL_RESET_N);
}

static bool pll_enabled(const struct marble_video_cc_io *io, uint32_t pll)
{
    return (rd(io, MarbleVideoCc, pll + PllOpmode) & PLL_RUN) && (rd(io, MarbleVideoCc, pll + PllMode) & PLL_OUTCTRL);
}

static bool pll_wait_lock(const struct marble_video_cc_io *io, uint32_t pll)
{
    for (unsigned i = 0; i < 1500; ++i) {
        if (rd(io, MarbleVideoCc, pll + PllMode) & PLL_LOCK_DET) return true;
        io->delay_us(io->context, 1);
    }
    return (rd(io, MarbleVideoCc, pll + PllMode) & PLL_LOCK_DET) != 0;
}

static bool pll_enable(const struct marble_video_cc_io *io, uint32_t pll)
{
    if (rd(io, MarbleVideoCc, pll + PllUserCtl) & LUCID_EVO_ENABLE_VOTE_RUN) return false;
    if (pll_enabled(io, pll)) return true;
    update(io, MarbleVideoCc, pll + PllMode, PLL_RESET_N, PLL_RESET_N);
    wr(io, MarbleVideoCc, pll + PllOpmode, PLL_RUN);
    if (!pll_wait_lock(io, pll)) return false;
    update(io, MarbleVideoCc, pll + PllUserCtl, PLL_OUT_MASK, PLL_OUT_MASK);
    update(io, MarbleVideoCc, pll + PllMode, PLL_OUTCTRL, PLL_OUTCTRL);
    return true;
}

static void pll_disable(const struct marble_video_cc_io *io, uint32_t pll)
{
    if (rd(io, MarbleVideoCc, pll + PllUserCtl) & LUCID_EVO_ENABLE_VOTE_RUN) return;
    update(io, MarbleVideoCc, pll + PllMode, PLL_OUTCTRL, 0);
    io->delay_us(io->context, 1);
    update(io, MarbleVideoCc, pll + PllUserCtl, PLL_OUT_MASK, 0);
    wr(io, MarbleVideoCc, pll + PllOpmode, PLL_STANDBY);
}

static bool rcg_wait(const struct marble_video_cc_io *io, uint32_t rcg, uint32_t mask, uint32_t value)
{
    for (unsigned i = 0; i < 500; ++i) {
        if ((rd(io, MarbleVideoCc, rcg) & mask) == value) return true;
        io->delay_us(io->context, 1);
    }
    return (rd(io, MarbleVideoCc, rcg) & mask) == value;
}

static bool rcg_shared_set(const struct marble_video_cc_io *io, uint32_t rcg, uint32_t cfg)
{
    update(io, MarbleVideoCc, rcg, RCG_CMD_ROOT_EN, RCG_CMD_ROOT_EN);
    bool ok = rcg_wait(io, rcg, RCG_CMD_ROOT_OFF, 0);
    if (ok) {
        update(io, MarbleVideoCc, rcg + RCG_CFG, RCG_CFG_MASK, cfg);
        update(io, MarbleVideoCc, rcg, RCG_CMD_UPDATE, RCG_CMD_UPDATE);
        ok = rcg_wait(io, rcg, RCG_CMD_UPDATE, 0);
    }
    update(io, MarbleVideoCc, rcg, RCG_CMD_ROOT_EN, 0);
    return ok;
}

static bool rcg_configure(const struct marble_video_cc_io *io, uint32_t rcg, uint32_t source, uint32_t pre_div)
{
    return rcg_shared_set(io, rcg, source << RCG_CFG_SRC_SEL_SHIFT | (2 * pre_div - 1));
}

static void rcg_park(const struct marble_video_cc_io *io, uint32_t rcg)
{
    rcg_shared_set(io, rcg, 0);
}

static bool branch(const struct marble_video_cc_io *io, enum marble_video_cc_window w, uint32_t cbcr, bool on, bool skip, bool hwcg)
{
    update(io, w, cbcr, CBCR_ENABLE, on ? CBCR_ENABLE : 0);
    if (skip || (hwcg && (rd(io, w, cbcr) & CBCR_HWCG))) return true;
    for (unsigned i = 0; i < 200; ++i) {
        const bool off = (rd(io, w, cbcr) & CBCR_CLK_OFF) != 0;
        if (off != on) return true;
        io->delay_us(io->context, 1);
    }
    return false;
}

static void ares_pulse(const struct marble_video_cc_io *io, enum marble_video_cc_window w, uint32_t cbcr, unsigned us)
{
    update(io, w, cbcr, CBCR_ARES, CBCR_ARES);
    io->delay_us(io->context, us);
    update(io, w, cbcr, CBCR_ARES, 0);
    io->delay_us(io->context, us);
}

static void gdsc_init(const struct marble_video_cc_io *io, uint32_t gdscr)
{
    update(io, MarbleVideoCc, gdscr, GDSC_HW_CONTROL | GDSC_SW_OVERRIDE | GDSC_WAIT_MASK, 2u << 20 | 2u << 16 | 6u << 12);
}

static bool gdsc_poll(const struct marble_video_cc_io *io, uint32_t gdscr, bool on)
{
    const uint32_t bit = on ? GDSC_POWER_UP_COMPLETE : GDSC_POWER_DOWN_COMPLETE;
    for (unsigned i = 0; i < GDSC_POLL_US; ++i) {
        if (rd(io, MarbleVideoCc, gdscr + GDSC_CFG) & bit) return true;
        io->delay_us(io->context, 1);
    }
    return (rd(io, MarbleVideoCc, gdscr + GDSC_CFG) & bit) != 0;
}

static bool gdsc_on(const struct marble_video_cc_io *io, uint32_t gdscr)
{
    update(io, MarbleVideoCc, gdscr, GDSC_SW_COLLAPSE, 0);
    if (!gdsc_poll(io, gdscr, true)) return false;
    io->delay_us(io->context, 1);
    update(io, MarbleVideoCc, gdscr, GDSC_RETAIN_FF_ENABLE, GDSC_RETAIN_FF_ENABLE);
    return true;
}

static bool gdsc_off(const struct marble_video_cc_io *io, uint32_t gdscr)
{
    update(io, MarbleVideoCc, gdscr, GDSC_SW_COLLAPSE, GDSC_SW_COLLAPSE);
    return gdsc_poll(io, gdscr, false);
}

bool marble_video_cc_configure(const struct marble_video_cc_io *io, struct marble_video_cc_state *s, uint32_t mvs0_hz)
{
    if (!io || !s || !marble_video_cc_mvs0_rate_supported(mvs0_hz)) return false;
    if (s->configured) return s->mvs0_hz == mvs0_hz;
    s->failed_step = MarbleVideoStepNone;
    update(io, MarbleVideoGcc, GccVideoAhbCbcr, CBCR_ENABLE, CBCR_ENABLE);
    update(io, MarbleVideoGcc, GccVideoXoCbcr, CBCR_ENABLE, CBCR_ENABLE);
    const struct pll_config p0 = pll_config(mvs0_hz), p1 = pll_config(840000000u);
    pll_configure(io, Pll0, &p0);
    pll_configure(io, Pll1, &p1);
    update(io, MarbleVideoCc, AhbCbcr, CBCR_ENABLE, CBCR_ENABLE);
    update(io, MarbleVideoCc, XoCbcr, CBCR_ENABLE, CBCR_ENABLE);
    update(io, MarbleVideoCc, SleepCbcr, CBCR_ENABLE, CBCR_ENABLE);
    gdsc_init(io, Mvs0cGdscr);
    gdsc_init(io, Mvs0Gdscr);
    s->mvs0_div = (rd(io, MarbleVideoCc, Mvs0Div) & 0xf) + 1;
    s->mvs0c_div = (rd(io, MarbleVideoCc, Mvs0cDiv) & 0xf) + 1;
    s->mvs0_hz = mvs0_hz;
    s->configured = true;
    return true;
}

bool marble_video_cc_controller_on(const struct marble_video_cc_io *io, struct marble_video_cc_state *s)
{
    if (!io || !s || !s->configured) return false;
    if (s->controller_on) return true;
    if (!gdsc_on(io, Mvs0cGdscr)) return fail(s, MarbleVideoStepMvs0cGdsc, rd(io, MarbleVideoCc, Mvs0cGdscr + GDSC_CFG));
    ares_pulse(io, MarbleVideoGcc, GccVideoAxi0Cbcr, 1000);
    if (!branch(io, MarbleVideoGcc, GccVideoAxi0Cbcr, true, true, true))
        return fail(s, MarbleVideoStepAxiClock, rd(io, MarbleVideoGcc, GccVideoAxi0Cbcr));
    if (!pll_enable(io, Pll0)) return fail(s, MarbleVideoStepPll0Lock, rd(io, MarbleVideoCc, Pll0 + PllMode));
    if (!rcg_configure(io, Mvs0Rcg, 1, 1)) return fail(s, MarbleVideoStepRcg, rd(io, MarbleVideoCc, Mvs0Rcg));
    if (!branch(io, MarbleVideoCc, Mvs0cCbcr, true, false, false))
        return fail(s, MarbleVideoStepCtrlClock, rd(io, MarbleVideoCc, Mvs0cCbcr));
    s->controller_on = true;
    return true;
}

bool marble_video_cc_hardware_on(const struct marble_video_cc_io *io, struct marble_video_cc_state *s)
{
    if (!io || !s || !s->controller_on) return false;
    if (s->hardware_on) return true;
    if (!gdsc_on(io, Mvs0Gdscr)) return fail(s, MarbleVideoStepMvs0Gdsc, rd(io, MarbleVideoCc, Mvs0Gdscr + GDSC_CFG));
    if (!branch(io, MarbleVideoCc, Mvs0Cbcr, true, true, true))
        return fail(s, MarbleVideoStepHwClock, rd(io, MarbleVideoCc, Mvs0Cbcr));
    s->hardware_on = true;
    return true;
}

bool marble_video_cc_hardware_mode(const struct marble_video_cc_io *io, struct marble_video_cc_state *s, bool hardware)
{
    if (!io || !s || !s->hardware_on) return false;
    update(io, MarbleVideoCc, Mvs0Gdscr, GDSC_HW_CONTROL, hardware ? GDSC_HW_CONTROL : 0);
    io->delay_us(io->context, 1);
    if (!hardware && !gdsc_poll(io, Mvs0Gdscr, true)) return fail(s, MarbleVideoStepHwMode, rd(io, MarbleVideoCc, Mvs0Gdscr + GDSC_CFG));
    return true;
}

void marble_video_cc_hardware_off(const struct marble_video_cc_io *io, struct marble_video_cc_state *s)
{
    if (!io || !s || !s->hardware_on) return;
    marble_video_cc_hardware_mode(io, s, false);
    branch(io, MarbleVideoCc, Mvs0Cbcr, false, true, true);
    gdsc_off(io, Mvs0Gdscr);
    s->hardware_on = false;
}

void marble_video_cc_controller_off(const struct marble_video_cc_io *io, struct marble_video_cc_state *s)
{
    if (!io || !s || !s->controller_on || s->hardware_on) return;
    branch(io, MarbleVideoCc, Mvs0cCbcr, false, false, false);
    branch(io, MarbleVideoGcc, GccVideoAxi0Cbcr, false, true, true);
    rcg_park(io, Mvs0Rcg);
    pll_disable(io, Pll0);
    gdsc_off(io, Mvs0cGdscr);
    s->controller_on = false;
}
