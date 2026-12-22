// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Caller serializes this policy with GPU submission and retirement.
// Supports both 2-state idle collapse (level 1 / bw 1 <-> level 7 / bw 11) and
// multi-tier active DCVS (level 3 / bw 6 eco, level 5 / bw 9 mid, level 7 / bw 11 peak)
// with instant boost under load and hysteresis before stepping down.
class MarbleGpuIdlePolicy {
    bool restore_ = false, low_ = false, disabled_ = false;
    unsigned level_ = 7, bandwidth_ = 11;
    unsigned quietWindows_ = 0;
    uint64_t windowStartUs_ = 0, busyStartUs_ = 0, busyUs_ = 0;
public:
    bool needsRestore() const { return restore_; }
    bool lowConfirmed() const { return low_; }
    bool idleDisabled() const { return disabled_; }
    unsigned currentLevel() const { return level_; }
    unsigned currentBandwidth() const { return bandwidth_; }

    template<class Vote> int setTarget(unsigned level, unsigned bandwidth, Vote vote) {
        if (disabled_) return 0;
        if (level_ == level && bandwidth_ == bandwidth && (!restore_ || level != 7)) return 0;
        if (level < 7) restore_ = true;
        const int status = vote(level, bandwidth);
        if (status) {
            disabled_ = true;
            return status;
        }
        level_ = level;
        bandwidth_ = bandwidth;
        low_ = (level == 1);
        restore_ = (level < 7);
        return 0;
    }

    template<class Vote> int change(bool idle, Vote vote) {
        if (idle) {
            if (disabled_ || (restore_ && low_)) return 0;
            restore_ = true;
            const int status = vote(1, 1);
            if (status) disabled_ = true;
            else { low_ = true; level_ = 1; bandwidth_ = 1; }
            return status;
        }
        if (!restore_) return 0;
        const int status = vote(7, 11);
        if (status) disabled_ = true;
        else { restore_ = false; low_ = false; level_ = 7; bandwidth_ = 11; }
        return status;
    }

    // Track GPU busy duty cycle across 64 ms windows and pick eco (324 MHz),
    // mid (439 MHz), or peak (580 MHz) without timers; instant boost when
    // pending >= 2 or busy >= 55%.
    template<class Vote> int updateActive(uint64_t nowUs, bool panelOn, bool idle, uint64_t pending, Vote vote) {
        if (idle || !panelOn) {
            busyStartUs_ = 0;
            busyUs_ = 0;
            windowStartUs_ = 0;
            quietWindows_ = 0;
            return setTarget(1, 1, vote);
        }
        if (pending) {
            if (!busyStartUs_) busyStartUs_ = nowUs;
        } else if (busyStartUs_) {
            if (nowUs > busyStartUs_) busyUs_ += nowUs - busyStartUs_;
            busyStartUs_ = 0;
        }
        if (pending >= 2) {
            quietWindows_ = 0;
            return setTarget(7, 11, vote);
        }
        if (level_ == 1) {
            quietWindows_ = 0;
            windowStartUs_ = nowUs;
            busyUs_ = 0;
            return setTarget(5, 9, vote);
        }
        if (!windowStartUs_) {
            windowStartUs_ = nowUs;
            return 0;
        }
        if (nowUs < windowStartUs_ || nowUs - windowStartUs_ < 64000ULL) return 0;
        const uint64_t span = nowUs - windowStartUs_;
        uint64_t busy = busyUs_;
        if (busyStartUs_ && nowUs > busyStartUs_) {
            busy += nowUs - busyStartUs_;
            busyStartUs_ = nowUs;
        }
        busyUs_ = 0;
        windowStartUs_ = nowUs;
        const unsigned pct = busy >= span ? 100u : unsigned(busy * 100ULL / span);
        if (pct >= 40) {
            quietWindows_ = 0;
            return setTarget(7, 11, vote);
        }
        if (pct >= 10) {
            if (level_ < 5) {
                quietWindows_ = 0;
                return setTarget(5, 9, vote);
            }
            if (level_ == 7) {
                if (++quietWindows_ >= 2) { quietWindows_ = 0; return setTarget(5, 9, vote); }
            } else {
                quietWindows_ = 0;
            }
            return 0;
        }
        if (level_ == 7) {
            if (++quietWindows_ >= 2) { quietWindows_ = 0; return setTarget(5, 9, vote); }
        } else if (level_ == 5) {
            if (++quietWindows_ >= 2) { quietWindows_ = 0; return setTarget(3, 6, vote); }
        } else if (level_ == 3 && pct < 5) {
            if (++quietWindows_ >= 2) { quietWindows_ = 0; return setTarget(1, 1, vote); }
        } else {
            quietWindows_ = 0;
        }
        return 0;
    }
};
