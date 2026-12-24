// SPDX-License-Identifier: BSD-2-Clause-Patent
// ASan+UBSan host unit tests for Wave 3 R3-1 (NativeLatchSchedule.h: 2-stage PLL-aware latchTimer):
//   1. Stage 1 coarse sleep bounds across refresh rates (60/120/240 Hz) and timebases (24 MHz / 1 GHz)
//   2. Stage 2 fine poll handoff (within 450 us, stale >16 frames, initial==false, phase==0, cold start, pollAbs==0)
//   3. Multi-frame closed-loop simulation & coarse overshoot 1-frame self-heal (never locks PLL on late coarse wake)
//   4. 50 ms late timeout handling (never corrupts PLL anchor, always clears latchCoarseWake)
//   5. Boot-arg kill-switches (gop-latch-2stage=0 and gop-vsync-pll=0) & A/B IRQ reduction check
//   6. Clean resets on directToBoot(), stopVsync(), cancelSwapsAfterTimeout(), and stop()
#include "../NativeLatchSchedule.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

namespace {

using native_latch::Config;
using native_latch::LatchOutcome;
using native_latch::Mode;
using native_latch::Plan;
using native_latch::finishLatch;
using native_latch::planArm;

// 24 MHz Mach timebase helpers (1 us = 24 ticks, exact on Apple Silicon / SM8550).
constexpr uint64_t usTo24MHz(uint64_t us) { return us * 24ull; }
constexpr uint64_t kPeriod120Hz = 200000ull;  // 8333.33 us at 24 MHz
constexpr uint64_t kPeriod60Hz  = 400000ull;  // 16666.67 us at 24 MHz
constexpr uint64_t kPeriod240Hz = 100000ull;  // 4166.67 us at 24 MHz
constexpr uint64_t kLeadAbs     = usTo24MHz(300);  // 7200 ticks (300 us)
constexpr uint64_t kPollAbs     = usTo24MHz(150);  // 3600 ticks (150 us)
constexpr uint64_t kMinCoarse   = kLeadAbs + kPollAbs;  // 10800 ticks (450 us)

void testStage1CoarseSleepBounds()
{
    const uint64_t periods[] = {kPeriod60Hz, kPeriod120Hz, kPeriod240Hz};
    for (uint64_t P : periods) {
        const Config cfg{true, true, P, kLeadAbs, kPollAbs};
        const uint64_t anchor = 10000000ull;
        const uint64_t maxSleep = P - kLeadAbs;

        // phase == 0 (rem == P): must NOT coarse-sleep (could be right at VBLANK edge).
        {
            const Plan p = planArm(cfg, anchor, anchor, true);
            assert(p.mode == Mode::FineWakeAt && !p.coarseWake && p.deadline == anchor + kPollAbs);
            const Plan pNext = planArm(cfg, anchor, anchor + P, true);
            assert(pNext.mode == Mode::FineWakeAt && !pNext.coarseWake && pNext.deadline == anchor + P + kPollAbs);
        }

        // phase == 1 (rem == P - 1): upper bound of Stage 1 sleep.
        {
            const uint64_t now = anchor + 1;
            const Plan p = planArm(cfg, anchor, now, true);
            assert(p.mode == Mode::CoarseWakeAt && p.coarseWake);
            const uint64_t sleepAbs = p.deadline - now;
            assert(sleepAbs == P - 1 - kLeadAbs);
            assert(sleepAbs > kPollAbs && sleepAbs <= maxSleep);
            assert(p.deadline == anchor + P - kLeadAbs);
        }

        // Exact 450 us threshold boundary:
        //   rem == 450 us (minCoarse)     -> Stage 2 fine poll
        //   rem == 450 us + 1 tick        -> Stage 1 coarse sleep of (150 us + 1 tick)
        {
            const uint64_t nowAtBoundary = anchor + (P - kMinCoarse);
            const Plan pEq = planArm(cfg, anchor, nowAtBoundary, true);
            assert(pEq.mode == Mode::FineWakeAt && !pEq.coarseWake);
            assert(pEq.deadline == nowAtBoundary + kPollAbs);

            const uint64_t nowJustBefore = anchor + (P - kMinCoarse - 1);
            const Plan pGt = planArm(cfg, anchor, nowJustBefore, true);
            assert(pGt.mode == Mode::CoarseWakeAt && pGt.coarseWake);
            assert(pGt.deadline - nowJustBefore == kPollAbs + 1);
            assert(pGt.deadline == anchor + P - kLeadAbs);
        }

        // Dense phase sweep across full period (stride ~13 us): verify strict bounds and exact VBLANK - 300 us target.
        for (uint64_t phase = 1; phase < P; phase += 317) {
            const uint64_t now = anchor + 3 * P + phase;  // 3 frames after anchor (fresh <= 16 frames)
            const uint64_t rem = P - phase;
            const Plan p = planArm(cfg, anchor, now, true);
            if (rem > kMinCoarse) {
                assert(p.mode == Mode::CoarseWakeAt && p.coarseWake);
                const uint64_t sleepAbs = p.deadline - now;
                assert(sleepAbs > kPollAbs && sleepAbs <= maxSleep);
                assert(p.deadline == anchor + 4 * P - kLeadAbs);
            } else {
                assert(p.mode == Mode::FineWakeAt && !p.coarseWake);
                assert(p.deadline == now + kPollAbs);
            }
        }
    }

    // 1 GHz timebase (1 tick = 1 ns) — timebase-invariant verification.
    {
        constexpr uint64_t P_1G = 8333333ull;
        constexpr uint64_t lead_1G = 300000ull;
        constexpr uint64_t poll_1G = 150000ull;
        const Config cfg{true, true, P_1G, lead_1G, poll_1G};
        const uint64_t anchor = 500000000ull;
        const uint64_t now = anchor + 2000000ull;  // 2 ms after VBLANK
        const Plan p = planArm(cfg, anchor, now, true);
        assert(p.mode == Mode::CoarseWakeAt && p.coarseWake);
        assert(p.deadline == anchor + P_1G - lead_1G);
        assert(p.deadline - now == P_1G - 2000000ull - lead_1G);
    }

    // Pathological / extreme / UBSan safety cases: never underflow, overflow, or spin at 0 ticks.
    {
        // Period <= minCoarse (450 us): must never coarse sleep.
        const Config tinyP{true, true, kMinCoarse, kLeadAbs, kPollAbs};
        Plan p = planArm(tinyP, 1000, 1100, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake && p.deadline == 1100 + kPollAbs);

        const Config superTinyP{true, true, 100, kLeadAbs, kPollAbs};
        p = planArm(superTinyP, 1000, 1050, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake);

        // Zero interval or zero leadAbs: skips Stage 1, uses Stage 2 fine wakeAtTime.
        const Config zeroInt{true, true, 0, kLeadAbs, kPollAbs};
        p = planArm(zeroInt, 1000, 5000, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake && p.deadline == 5000 + kPollAbs);

        const Config zeroLead{true, true, kPeriod120Hz, 0, kPollAbs};
        p = planArm(zeroLead, 1000, 5000, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake && p.deadline == 5000 + kPollAbs);

        // Zero pollAbs (e.g., startVsync() never ran): falls back to FineTimeout150US (never 0-tick spin!).
        const Config zeroPoll{true, true, kPeriod120Hz, kLeadAbs, 0};
        p = planArm(zeroPoll, 1000, 5000, true);
        assert(p.mode == Mode::FineTimeout150US && !p.coarseWake && p.deadline == 0);

        // Clock anomaly: now < vsyncPllAnchor -> safely falls back to Stage 2.
        const Config normal{true, true, kPeriod120Hz, kLeadAbs, kPollAbs};
        p = planArm(normal, 500000, 400000, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake && p.deadline == 400000 + kPollAbs);

        // Extreme UINT64_MAX inputs: no unsigned wrap or UBSan fault.
        const Config hugeInt{true, true, UINT64_MAX / 4, kLeadAbs, kPollAbs};
        p = planArm(hugeInt, 1000, 5000, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake);

        const Config hugeLead{true, true, kPeriod120Hz, UINT64_MAX - 10, kPollAbs};
        p = planArm(hugeLead, 1000, 5000, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake);

        p = planArm(normal, UINT64_MAX - 1000, UINT64_MAX - 50, true);
        assert(p.mode == Mode::FineTimeout150US && !p.coarseWake);
    }
}

void testStage2FinePollHandoff()
{
    const Config cfg{true, true, kPeriod120Hz, kLeadAbs, kPollAbs};
    const uint64_t anchor = 20000000ull;

    // 1. Unknown anchor (anchor == 0): Stage 2 fine poll.
    {
        const Plan p = planArm(cfg, 0, anchor + usTo24MHz(2000), true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake);
        assert(p.deadline == anchor + usTo24MHz(2000) + kPollAbs);
    }

    // 2. Within final 450 us before next VBLANK: Stage 2 fine poll.
    const uint64_t remCases[] = {450ull, 400ull, 300ull, 150ull, 10ull, 1ull};
    for (uint64_t remUs : remCases) {
        const uint64_t now = anchor + kPeriod120Hz - usTo24MHz(remUs);
        const Plan p = planArm(cfg, anchor, now, true);
        assert(p.mode == Mode::FineWakeAt && !p.coarseWake);
        assert(p.deadline == now + kPollAbs);
    }

    // 3. Stale anchor boundary (> 16 frames old):
    //    - 15 frames + 2 ms (< 16 * P, rem = 6.33 ms > 450 us) -> Stage 1 coarse sleep!
    //    - exactly 16 * P -> phase == 0 -> Stage 2 fine poll.
    //    - 16 * P + 1 tick -> stale -> Stage 2 fine poll.
    //    - 16 * P + 2 ms (stale, even though rem = 6.33 ms > 450 us!) -> Stage 2 fine poll!
    {
        const uint64_t freshNow = anchor + 15 * kPeriod120Hz + usTo24MHz(2000);
        const Plan pFresh = planArm(cfg, anchor, freshNow, true);
        assert(pFresh.mode == Mode::CoarseWakeAt && pFresh.coarseWake);
        assert(pFresh.deadline == anchor + 16 * kPeriod120Hz - kLeadAbs);

        const uint64_t exact16 = anchor + 16 * kPeriod120Hz;
        const Plan p16 = planArm(cfg, anchor, exact16, true);
        assert(p16.mode == Mode::FineWakeAt && !p16.coarseWake);

        const uint64_t stale1 = anchor + 16 * kPeriod120Hz + 1;
        const Plan pStale1 = planArm(cfg, anchor, stale1, true);
        assert(pStale1.mode == Mode::FineWakeAt && !pStale1.coarseWake);
        assert(pStale1.deadline == stale1 + kPollAbs);

        const uint64_t staleMid = anchor + 16 * kPeriod120Hz + usTo24MHz(2000);
        const Plan pStaleMid = planArm(cfg, anchor, staleMid, true);
        assert(pStaleMid.mode == Mode::FineWakeAt && !pStaleMid.coarseWake);
        assert(pStaleMid.deadline == staleMid + kPollAbs);
    }

    // 4. initial == false (post-wake re-arm inside latchTick when pending && !late):
    //    MUST ALWAYS choose Stage 2 fine poll and clear coarseWake, even if anchor is fresh & rem >> 450 us!
    {
        const uint64_t now = anchor + usTo24MHz(1000);  // 7.33 ms before next VBLANK!
        const Plan pInit = planArm(cfg, anchor, now, true);
        assert(pInit.mode == Mode::CoarseWakeAt && pInit.coarseWake);

        const Plan pFollow = planArm(cfg, anchor, now, false);
        assert(pFollow.mode == Mode::FineWakeAt && !pFollow.coarseWake);
        assert(pFollow.deadline == now + kPollAbs);
    }
}

// Faithful closed-loop simulator mirroring NativeLegacyDisplay latchTimer and reset paths.
struct FakeLatchDisplay {
    // Config
    bool gopVsyncPll = true;
    bool gopLatch2Stage = true;
    uint64_t vsyncInterval = kPeriod120Hz;
    uint64_t latchLeadAbs = kLeadAbs;
    uint64_t latchPollAbs = kPollAbs;

    // State (mirrors NativeLegacyDisplay fields)
    bool directOn = true;
    bool directBoot = true;
    bool latchRequest = false;
    bool latchCoarseWake = false;
    uint64_t vsyncPllAnchor = 0;
    uint64_t latchStart = 0;
    uint64_t latchCoarseSleeps = 0;
    uint64_t latchFinePolls = 0;
    uint64_t latchCoarseOvershoots = 0;
    uint64_t legacy500Polls = 0;
    uint64_t lateCount = 0;

    // Timer state
    bool timerArmed = false;
    uint64_t timerDeadline = 0;

    // Simulated hardware clock & VBLANK schedule
    uint64_t nowAbs = 10000000ull;
    uint64_t hwVblankEpoch = 10000000ull;  // hardware VBLANKs occur at hwVblankEpoch + k * vsyncInterval
    uint64_t flipTargetVblank = 0;         // VBLANK at which pending CTL_FLUSH clears
    bool forceStuckFlush = false;          // simulate hardware flush never clearing (for 50 ms late test)

    uint64_t nextHwVblankAfter(uint64_t t) const
    {
        if (t < hwVblankEpoch)
            return hwVblankEpoch;
        const uint64_t k = (t - hwVblankEpoch) / vsyncInterval + 1;
        return hwVblankEpoch + k * vsyncInterval;
    }

    void armLatchTimer(bool initial)
    {
        if (!gopVsyncPll) {
            latchCoarseWake = false;
            ++legacy500Polls;
            timerArmed = true;
            timerDeadline = nowAbs + usTo24MHz(500);
            return;
        }
        const Config cfg{gopVsyncPll, gopLatch2Stage, vsyncInterval, latchLeadAbs, latchPollAbs};
        const Plan plan = planArm(cfg, vsyncPllAnchor, nowAbs, initial);
        latchCoarseWake = plan.coarseWake;
        timerArmed = true;
        switch (plan.mode) {
        case Mode::LegacyTimeout500US:
            ++legacy500Polls;
            timerDeadline = nowAbs + usTo24MHz(500);
            break;
        case Mode::CoarseWakeAt:
            ++latchCoarseSleeps;
            timerDeadline = plan.deadline;
            break;
        case Mode::FineWakeAt:
            ++latchFinePolls;
            timerDeadline = plan.deadline;
            break;
        case Mode::FineTimeout150US:
            ++latchFinePolls;
            timerDeadline = nowAbs + usTo24MHz(150);
            break;
        }
    }

    void submitFlip()
    {
        directBoot = false;
        latchRequest = true;
        latchStart = nowAbs;
        flipTargetVblank = nextHwVblankAfter(nowAbs);
        armLatchTimer(true);
    }

    // Fire the armed latchTimer at (timerDeadline + jitterTicks). Returns true iff latch completed.
    bool fireLatchTimer(uint64_t jitterTicks = 0)
    {
        assert(timerArmed && latchRequest);
        timerArmed = false;
        nowAbs = timerDeadline + jitterTicks;
        const uint64_t latchNow = nowAbs;
        const uint64_t ns = ((latchNow - latchStart) * 1000ull) / 24ull;  // 24 MHz -> ns
        const bool pending = forceStuckFlush || (latchNow < flipTargetVblank);
        const bool late = ns >= 50000000ull;
        if (pending && !late) {
            armLatchTimer(false);
            return false;
        }
        if (finishLatch(gopVsyncPll, pending, late, latchNow, vsyncPllAnchor, latchCoarseWake)
            == LatchOutcome::CoarseOvershoot) {
            ++latchCoarseOvershoots;
        }
        if (late)
            ++lateCount;
        latchRequest = false;
        return true;
    }

    // Mirrors NativeLegacyDisplay clean state transitions.
    void directToBoot()
    {
        latchCoarseWake = false;
        if (!directOn || directBoot)
            return;
        timerArmed = false;
        vsyncPllAnchor = 0;
        directBoot = true;
    }

    void stopVsync()
    {
        timerArmed = false;
        vsyncPllAnchor = 0;
        latchCoarseWake = false;
    }

    void cancelSwapsAfterTimeout()
    {
        timerArmed = false;
        latchRequest = false;
        vsyncPllAnchor = 0;
        latchCoarseWake = false;
    }

    void stop()
    {
        stopVsync();
        directToBoot();
        latchRequest = false;
        vsyncPllAnchor = 0;
        latchCoarseWake = false;
        timerArmed = false;
        directOn = false;
    }
};

void testSteadyStateAndOvershootSelfHeal()
{
    FakeLatchDisplay d;
    d.hwVblankEpoch = 10000000ull;

    // Frame 1 (cold start, vsyncPllAnchor == 0): must acquire VBLANK via Stage 2 fine polling.
    d.nowAbs = d.hwVblankEpoch + usTo24MHz(3000);  // 3 ms into frame 1
    d.submitFlip();
    assert(!d.latchCoarseWake && d.latchCoarseSleeps == 0 && d.latchFinePolls == 1);
    unsigned ticks = 0;
    while (!d.fireLatchTimer(0)) {
        ++ticks;
        assert(!d.latchCoarseWake);
    }
    ++ticks;
    assert(ticks >= 30 && ticks <= 40);  // ~5.33 ms / 150 us = 36 polls
    assert(d.vsyncPllAnchor >= d.flipTargetVblank);
    assert(d.vsyncPllAnchor - d.flipTargetVblank < kPollAbs);  // locked within [0, 150 us)!
    assert(!d.latchCoarseWake && d.latchCoarseOvershoots == 0);

    // Frames 2..101 (100 steady-state frames with varying flip offsets 20 us .. 5500 us):
    const uint64_t steadyStartCoarse = d.latchCoarseSleeps;
    const uint64_t steadyStartFine = d.latchFinePolls;
    for (unsigned f = 0; f < 100; ++f) {
        const uint64_t prevVblank = d.flipTargetVblank;
        // Alternate pipelined flip (20 us after latchTick completion) and varying mid-frame flips (500..5500 us).
        if (f % 3 == 0) {
            d.nowAbs += usTo24MHz(20);
        } else {
            const uint64_t offsetUs = 500ull + (f * 419ull) % 5000ull;
            d.nowAbs = prevVblank + usTo24MHz(offsetUs);
        }
        const uint64_t coarseBefore = d.latchCoarseSleeps;
        const uint64_t fineBefore = d.latchFinePolls;
        d.submitFlip();
        assert(d.latchCoarseWake && d.latchCoarseSleeps == coarseBefore + 1);
        unsigned polls = 0;
        // Simulate realistic 10 us timer wakeup jitter (never overshoots 300 us lead).
        while (!d.fireLatchTimer(usTo24MHz(10))) {
            ++polls;
            assert(!d.latchCoarseWake);  // cleared immediately on Stage 2 handoff!
        }
        assert(polls >= 1 && polls <= 3);
        assert(d.latchFinePolls - fineBefore == polls);
        assert(!d.latchCoarseWake);
        assert(d.vsyncPllAnchor >= d.flipTargetVblank);
        assert(d.vsyncPllAnchor - d.flipTargetVblank < kPollAbs + usTo24MHz(15));
    }
    assert(d.latchCoarseSleeps - steadyStartCoarse == 100);
    assert(d.latchFinePolls - steadyStartFine <= 300);  // <= 3 fine polls/frame!
    assert(d.latchCoarseOvershoots == 0);

    // --- Inject Coarse Overshoot (late wakeup at VBLANK + 600 us) ---
    {
        const uint64_t prevAnchor = d.vsyncPllAnchor;
        assert(prevAnchor != 0);
        d.nowAbs = d.flipTargetVblank + usTo24MHz(2000);
        d.submitFlip();
        assert(d.latchCoarseWake);
        // Wake 900 us past the coarse deadline (which was ~300 us before VBLANK) -> 600 us AFTER VBLANK!
        const uint64_t overshootJitter = usTo24MHz(900);
        const bool done = d.fireLatchTimer(overshootJitter);
        assert(done);
        // MUST NOT lock PLL onto late coarse timestamp! Must reset anchor to 0 and increment overshoot!
        assert(d.vsyncPllAnchor == 0);
        assert(d.latchCoarseOvershoots == 1);
        assert(!d.latchCoarseWake);

        // Next frame (1-frame self-heal): anchor == 0 -> Stage 2 fine polling re-acquires exact VBLANK!
        const uint64_t coarseBeforeHeal = d.latchCoarseSleeps;
        d.nowAbs = d.flipTargetVblank + usTo24MHz(2000);
        d.submitFlip();
        assert(!d.latchCoarseWake);
        assert(d.latchCoarseSleeps == coarseBeforeHeal);  // no coarse sleep on heal frame!
        while (!d.fireLatchTimer(0))
            assert(!d.latchCoarseWake);
        assert(d.vsyncPllAnchor >= d.flipTargetVblank);
        assert(d.vsyncPllAnchor - d.flipTargetVblank < kPollAbs);  // exact VBLANK edge restored!
        assert(d.latchCoarseOvershoots == 1);

        // Immediately next frame resumes Stage 1 coarse sleep cleanly!
        d.nowAbs = d.flipTargetVblank + usTo24MHz(2000);
        d.submitFlip();
        assert(d.latchCoarseWake);
        assert(d.latchCoarseSleeps == coarseBeforeHeal + 1);
        while (!d.fireLatchTimer(0)) {}
        assert(d.vsyncPllAnchor >= d.flipTargetVblank);
        assert(d.latchCoarseOvershoots == 1);
    }

    // --- Drift / Wake-from-Sleep Overshoot (anchor shifted +1 ms late) ---
    {
        // Corrupt anchor +1 ms ahead of true hardware VBLANK (simulating clock shift).
        d.vsyncPllAnchor = d.flipTargetVblank + usTo24MHz(1000);
        d.nowAbs = d.flipTargetVblank + usTo24MHz(2000);
        d.submitFlip();
        assert(d.latchCoarseWake);  // aims for (V_next + 1000 us) - 300 us = V_next + 700 us -> overshoots!
        const bool done = d.fireLatchTimer(0);
        assert(done);
        assert(d.vsyncPllAnchor == 0);
        assert(d.latchCoarseOvershoots == 2);
        assert(!d.latchCoarseWake);

        // 1-frame self-heal re-acquires true hardware VBLANK!
        d.nowAbs = d.flipTargetVblank + usTo24MHz(1500);
        d.submitFlip();
        assert(!d.latchCoarseWake);
        while (!d.fireLatchTimer(0)) {}
        assert(d.vsyncPllAnchor >= d.flipTargetVblank);
        assert(d.vsyncPllAnchor - d.flipTargetVblank < kPollAbs);
    }
}

void testLateTimeoutHandling()
{
    // Case 1: pending == true && late == true while latchCoarseWake == true.
    {
        uint64_t anchor = 12345678ull;
        bool coarse = true;
        const LatchOutcome out = finishLatch(true, true, true, 99999999ull, anchor, coarse);
        assert(out == LatchOutcome::NoChange);
        assert(anchor == 12345678ull);  // not overwritten with late timestamp
        assert(!coarse);                // always cleared!
    }
    // Case 2: pending == false && late == true while latchCoarseWake == true.
    {
        uint64_t anchor = 12345678ull;
        bool coarse = true;
        const LatchOutcome out = finishLatch(true, false, true, 99999999ull, anchor, coarse);
        assert(out == LatchOutcome::NoChange);
        assert(anchor == 12345678ull);
        assert(!coarse);
    }
    // Case 3: pending == false && late == true while latchCoarseWake == false.
    {
        uint64_t anchor = 12345678ull;
        bool coarse = false;
        const LatchOutcome out = finishLatch(true, false, true, 99999999ull, anchor, coarse);
        assert(out == LatchOutcome::NoChange);
        assert(anchor == 12345678ull);
        assert(!coarse);
    }
    // Case 4: Full simulator 50 ms stuck flush timeout from coarse wake.
    {
        FakeLatchDisplay d;
        d.vsyncPllAnchor = d.hwVblankEpoch;
        d.forceStuckFlush = true;
        d.nowAbs = d.hwVblankEpoch + usTo24MHz(1000);
        d.submitFlip();
        assert(d.latchCoarseWake);
        // Simulate stall > 50 ms on first wake:
        const bool done = d.fireLatchTimer(usTo24MHz(50000));
        assert(done);
        assert(d.lateCount == 1);
        assert(d.latchCoarseOvershoots == 0);
        assert(!d.latchCoarseWake);
        assert(d.vsyncPllAnchor == d.hwVblankEpoch);
    }
}

void testKillSwitchesAndABReduction()
{
    // Run identical 50-frame 120 Hz workload with gop-latch-2stage=1 vs gop-latch-2stage=0.
    auto runWorkload = [](bool pllOn, bool twoStageOn) {
        FakeLatchDisplay d;
        d.gopVsyncPll = pllOn;
        d.gopLatch2Stage = pllOn && twoStageOn;
        d.hwVblankEpoch = 10000000ull;
        d.nowAbs = d.hwVblankEpoch + usTo24MHz(2500);
        for (unsigned f = 0; f < 50; ++f) {
            if (f > 0)
                d.nowAbs = d.flipTargetVblank + usTo24MHz(2000 + (f % 5) * 500ull);
            d.submitFlip();
            while (!d.fireLatchTimer(0)) {}
        }
        return d;
    };

    const FakeLatchDisplay twoStage = runWorkload(true, true);
    const FakeLatchDisplay killSwitchOff = runWorkload(true, false);
    const FakeLatchDisplay pllOff = runWorkload(false, true);

    // gop-latch-2stage=0: zero coarse sleeps, zero overshoots, PLL still locks, uses fine 150 us polling.
    assert(killSwitchOff.latchCoarseSleeps == 0);
    assert(killSwitchOff.latchCoarseOvershoots == 0);
    assert(killSwitchOff.legacy500Polls == 0);
    assert(killSwitchOff.vsyncPllAnchor != 0);
    assert(killSwitchOff.latchFinePolls > 1500);

    // gop-latch-2stage=1: 49 coarse sleeps (frames 2..50), 0 overshoots, >= 8x total timer IRQ reduction!
    assert(twoStage.latchCoarseSleeps == 49);
    assert(twoStage.latchCoarseOvershoots == 0);
    assert(twoStage.vsyncPllAnchor != 0);
    const uint64_t irqs2Stage = twoStage.latchCoarseSleeps + twoStage.latchFinePolls;
    const uint64_t irqs1Stage = killSwitchOff.latchCoarseSleeps + killSwitchOff.latchFinePolls;
    assert(irqs1Stage >= irqs2Stage * 8);

    // gop-vsync-pll=0: legacy 500 us setTimeoutUS, never locks PLL, zero Stage 1/2 counts.
    assert(pllOff.latchCoarseSleeps == 0);
    assert(pllOff.latchFinePolls == 0);
    assert(pllOff.latchCoarseOvershoots == 0);
    assert(pllOff.legacy500Polls > 0);
    assert(pllOff.vsyncPllAnchor == 0);
    assert(!pllOff.latchCoarseWake);
}

void testCleanResets()
{
    auto setupInFlightCoarse = []() {
        FakeLatchDisplay d;
        d.hwVblankEpoch = 10000000ull;
        d.vsyncPllAnchor = d.hwVblankEpoch;
        d.nowAbs = d.hwVblankEpoch + usTo24MHz(2000);
        d.submitFlip();
        assert(d.timerArmed && d.latchRequest && d.latchCoarseWake && d.vsyncPllAnchor != 0);
        return d;
    };

    // 1. directToBoot()
    {
        FakeLatchDisplay d = setupInFlightCoarse();
        d.directToBoot();
        assert(!d.timerArmed && !d.latchCoarseWake && d.vsyncPllAnchor == 0 && d.directBoot);
        // Calling directToBoot() again when directBoot==true still keeps latchCoarseWake==false.
        d.latchCoarseWake = true;
        d.directToBoot();
        assert(!d.latchCoarseWake);
        // Next direct flip re-acquires anchor via Stage 2 fine poll.
        const uint64_t coarseBefore = d.latchCoarseSleeps;
        d.nowAbs = d.hwVblankEpoch + kPeriod120Hz + usTo24MHz(2000);
        d.submitFlip();
        assert(!d.latchCoarseWake && d.latchCoarseSleeps == coarseBefore);
        while (!d.fireLatchTimer(0)) {}
        assert(d.vsyncPllAnchor >= d.flipTargetVblank);
    }

    // 2. stopVsync()
    {
        FakeLatchDisplay d = setupInFlightCoarse();
        d.stopVsync();
        assert(!d.timerArmed && !d.latchCoarseWake && d.vsyncPllAnchor == 0);
    }

    // 3. cancelSwapsAfterTimeout()
    {
        FakeLatchDisplay d = setupInFlightCoarse();
        d.cancelSwapsAfterTimeout();
        assert(!d.timerArmed && !d.latchRequest && !d.latchCoarseWake && d.vsyncPllAnchor == 0);
        // Next flip after timeout must re-acquire phase via Stage 2 fine poll, then resume Stage 1.
        const uint64_t coarseBefore = d.latchCoarseSleeps;
        d.nowAbs = d.hwVblankEpoch + kPeriod120Hz + usTo24MHz(2000);
        d.submitFlip();
        assert(!d.latchCoarseWake && d.latchCoarseSleeps == coarseBefore);
        while (!d.fireLatchTimer(0)) {}
        assert(d.vsyncPllAnchor >= d.flipTargetVblank);
        d.nowAbs = d.flipTargetVblank + usTo24MHz(2000);
        d.submitFlip();
        assert(d.latchCoarseWake && d.latchCoarseSleeps == coarseBefore + 1);
    }

    // 4. stop()
    {
        FakeLatchDisplay d = setupInFlightCoarse();
        d.stop();
        assert(!d.timerArmed && !d.latchRequest && !d.latchCoarseWake && d.vsyncPllAnchor == 0 && !d.directOn);
    }
}

}  // namespace

int main()
{
    testStage1CoarseSleepBounds();
    testStage2FinePollHandoff();
    testSteadyStateAndOvershootSelfHeal();
    testLateTimeoutHandling();
    testKillSwitchesAndABReduction();
    testCleanResets();
    std::puts("PASS test_latch_2stage: Stage 1 bounds (60/120/240Hz, 24MHz/1GHz, overflow-safe), Stage 2 handoff (<=450us, stale >16f, initial=false, pollAbs=0), 100-frame steady-state + 1-frame coarse overshoot self-heal, 50ms late guard, gop-latch-2stage=0/gop-vsync-pll=0 kill-switches (>=8x IRQ drop), clean resets (directToBoot/stopVsync/cancelSwapsAfterTimeout/stop)");
    return 0;
}
