// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave 3 R3-1: Adaptive 2-stage PLL-aware latchTimer scheduling and self-healing anchor update.
//   - Stage 1 (coarse sleep): on initial flip with a fresh PLL anchor (<= 16 frames old) when predicted
//     next VBLANK is more than (lead + poll = 450 us) away, sleeps once to (next VBLANK - 300 us),
//     strictly bounded to (pollAbs, vsyncInterval - leadAbs].
//   - Stage 2 (fine 150 us poll): unknown/stale phase, within final 450 us, post-wake (initial == false),
//     kill-switch off (gop-latch-2stage=0), or after an overshoot.
//   - Self-healing finishLatch(): locks vsyncPllAnchor ONLY on Stage 2 fine polls (!latchCoarseWake).
//     On coarse overshoot (latchCoarseWake && !pending && !late), resets vsyncPllAnchor = 0 so the very
//     next frame re-acquires the exact VBLANK edge via Stage 2 fine polling in 1 frame.
#pragma once
#include <stdint.h>

namespace native_latch {

constexpr unsigned kPeriodSpanFrames = 64;

// Telescoping multi-frame span estimator (ported from ios-on-switch-lmao a7bb323b):
// intermediate IRQ latencies cancel out so a 64-frame span estimates the true panel period within ~2 us.
struct PeriodEstimator {
    uint64_t spanStart = 0;
    uint32_t spanCount = 0;
    uint64_t measured = 0;

    void reset()
    {
        spanStart = 0;
        spanCount = 0;
        measured = 0;
    }

    bool observe(uint64_t now, uint64_t last, uint64_t nominal)
    {
        if (!last || now <= last || !nominal) {
            spanStart = now;
            spanCount = 0;
            return false;
        }
        const uint64_t delta = now - last;
        if (delta < nominal - nominal / 8 || delta > nominal + nominal / 8) {
            spanStart = now;
            spanCount = 0;
            return false;
        }
        if (spanCount == 0) {
            spanStart = last;
            spanCount = 1;
            return false;
        }
        if (++spanCount < kPeriodSpanFrames)
            return false;
        const uint64_t spanAvg = (now - spanStart + spanCount / 2) / spanCount;
        measured = measured ? (measured * 3 + spanAvg + 2) / 4 : spanAvg;
        spanStart = now;
        spanCount = 0;
        return true;
    }
};



struct Config {
    bool pllEnabled = false;
    bool twoStageEnabled = false;
    uint64_t vsyncInterval = 0;  // frame period in mach absolute units
    uint64_t leadAbs = 0;        // 300 us in mach absolute units
    uint64_t pollAbs = 0;        // 150 us in mach absolute units
};

enum class Mode : uint8_t {
    LegacyTimeout500US,  // !pllEnabled: setTimeoutUS(500)
    CoarseWakeAt,        // Stage 1: wakeAtTime(deadline)
    FineWakeAt,          // Stage 2: wakeAtTime(deadline)
    FineTimeout150US,    // Stage 2 fallback when pollAbs == 0 (startVsync not active): setTimeoutUS(150)
};

struct Plan {
    Mode mode = Mode::LegacyTimeout500US;
    uint64_t deadline = 0;
    bool coarseWake = false;
};

inline Plan planArm(const Config &cfg, uint64_t vsyncPllAnchor, uint64_t now, bool initial)
{
    if (!cfg.pllEnabled)
        return {Mode::LegacyTimeout500US, 0, false};

    // Stage 1 (coarse sleep): ONLY on initial flip when PLL anchor is fresh (<= 16 frames old)
    // and predicted next VBLANK is more than (lead + poll = 450 us) away.
    if (initial && cfg.twoStageEnabled && cfg.vsyncInterval && cfg.leadAbs && cfg.pollAbs &&
        vsyncPllAnchor && now >= vsyncPllAnchor &&
        cfg.vsyncInterval <= UINT64_MAX / 16ull &&
        (now - vsyncPllAnchor) <= cfg.vsyncInterval * 16ull &&
        cfg.leadAbs <= UINT64_MAX - cfg.pollAbs) {
        const uint64_t phase = (now - vsyncPllAnchor) % cfg.vsyncInterval;
        const uint64_t rem = cfg.vsyncInterval - phase;
        const uint64_t minCoarse = cfg.leadAbs + cfg.pollAbs;  // 450 us
        if (rem > minCoarse && rem < cfg.vsyncInterval) {
            uint64_t sleepAbs = rem - cfg.leadAbs;
            const uint64_t maxSleep = cfg.vsyncInterval > cfg.leadAbs ? cfg.vsyncInterval - cfg.leadAbs : cfg.pollAbs;
            if (sleepAbs > maxSleep)
                sleepAbs = maxSleep;
            if (sleepAbs > cfg.pollAbs && sleepAbs <= UINT64_MAX - now)
                return {Mode::CoarseWakeAt, now + sleepAbs, true};
        }
    }

    // Stage 2 (fine 150 us poll): unknown phase, within final 450 us, post-wake, or after overshoot.
    if (cfg.pollAbs && cfg.pollAbs <= UINT64_MAX - now)
        return {Mode::FineWakeAt, now + cfg.pollAbs, false};
    return {Mode::FineTimeout150US, 0, false};
}

enum class LatchOutcome : uint8_t {
    NoChange,         // !pllEnabled || pending || late
    AnchorLocked,     // Stage 2 fine poll confirmed true VBLANK edge: vsyncPllAnchor = latchNow
    CoarseOvershoot,  // Stage 1 coarse wake overshot VBLANK: vsyncPllAnchor = 0 (1-frame self-heal)
};

// Called on latch completion (when !(pending && !late)).
// Always clears latchCoarseWake = false.
inline LatchOutcome finishLatch(bool pllEnabled, bool pending, bool late, uint64_t latchNow,
                                uint64_t &vsyncPllAnchor, bool &latchCoarseWake)
{
    LatchOutcome outcome = LatchOutcome::NoChange;
    if (pllEnabled && !pending && !late) {
        if (!latchCoarseWake) {
            // Confirmed true VBLANK edge within [0, 150 us] via Stage 2 fine poll.
            vsyncPllAnchor = latchNow;
            outcome = LatchOutcome::AnchorLocked;
        } else {
            // Coarse wakeup overshot VBLANK (clock drift / wake-from-sleep / jitter):
            // do NOT lock PLL onto a late coarse timestamp; reset anchor so next frame
            // re-acquires the exact VBLANK edge via Stage 2 fine polling in 1 frame.
            vsyncPllAnchor = 0;
            outcome = LatchOutcome::CoarseOvershoot;
        }
    }
    latchCoarseWake = false;
    return outcome;
}

}  // namespace native_latch
