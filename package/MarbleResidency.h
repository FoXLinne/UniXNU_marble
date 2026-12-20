// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Serialized by voteLock. Charge time to the last requested LUT row, even
// across long intervals with no polls. A read must not change the counters.
class MarbleResidency {
    uint64_t since_ = 0, ticks_[4] = {}, changes_ = 0;
    unsigned tier_ = 0;
public:
    void start(uint64_t now, unsigned tier) {
        since_ = now;
        tier_ = tier;
    }
    void change(uint64_t now, unsigned tier) {
        ticks_[tier_] += now - since_;
        ++changes_;
        start(now, tier);
    }
    void read(uint64_t now, uint64_t *out) const {
        for (unsigned i = 0; i < 4; ++i)
            out[i] = ticks_[i] + (i == tier_ ? now - since_ : 0);
        out[4] = changes_;
    }
};
