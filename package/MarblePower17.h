// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Adapted from UniXNU-sheng 6631a6b9, CpuFreqSnapshot.h bright_quiet_step.
// Busiest CPU and aggregate load are in percent of one core. No new timer.
class MarbleQuiet17 {
    uint64_t elapsed_ = 0;
    bool burst_ = false;
public:
    void reset() { elapsed_ = 0; burst_ = false; }
    bool update(uint64_t dt, uint64_t hold, unsigned peak, unsigned sum, bool interaction) {
        if (interaction || peak >= 50 || sum >= 55) reset();
        else if (peak >= 25 || sum >= 40) {
            if (burst_) reset();
            else burst_ = true;
        } else {
            burst_ = false;
            if (elapsed_ < hold) elapsed_ += dt < hold - elapsed_ ? dt : hold - elapsed_;
        }
        return elapsed_ >= hold;
    }
};

// A quiet domain can stay at the actual LUT minimum through short wakeups.
// No device-specific OPP index or register from SM8550 is assumed here.
class MarbleDomain17 {
    unsigned light_ = 0;
public:
    void reset() { light_ = 0; }
    bool update(unsigned peak, bool interaction) {
        if (interaction || peak >= 15) reset();
        else if (peak < 10 && light_ < 4) ++light_;
        else if (light_ < 4) reset();
        return light_ == 4;
    }
};

// #177 render preference, restricted to already eligible idle siblings.
static inline uint64_t marbleIdleTie(uint64_t map, uint64_t prime, bool background,
                                     bool render, bool recent) {
    if (!(map & prime) || !(map & ~prime)) return map;
    if (background) return map & ~prime;
    if (!recent) return map;
    return render ? prime : map & ~prime;
}
