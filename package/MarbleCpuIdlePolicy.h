// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

class MarbleCpuIdlePolicy {
    uint32_t enabled_ = 0;
    uint32_t active_[3] = {};

public:
    static unsigned domain(unsigned physical) { return physical < 4 ? 0 : physical < 7 ? 1 : 2; }

    void configure(uint32_t enabled)
    {
        enabled_ = enabled;
        active_[0] = enabled & 0x0f;
        active_[1] = enabled & 0x70;
        active_[2] = enabled & 0x80;
    }

    bool owns(unsigned physical) const
    {
        return physical < 8 && (enabled_ & (1u << physical));
    }

    uint32_t active(unsigned domain) const { return active_[domain]; }
    bool allIdle() const { return !(active_[0] | active_[1] | active_[2]); }

    // Return true when the domain needs an EPSS vote for its first wake or last idle entry.
    bool change(unsigned physical, bool enteringIdle)
    {
        const unsigned index = domain(physical);
        const uint32_t bit = 1u << physical;
        const bool wasActive = active_[index] != 0;
        if (enteringIdle) active_[index] &= ~bit;
        else active_[index] |= bit;
        return wasActive != (active_[index] != 0);
    }
};

// Sample the busiest XNU-owned CPU. A brief interruption between 20% and
// 35% resets the quiet streak without toggling an already-low L3 vote.
class MarbleL3IdlePolicy {
    unsigned quiet_ = 0;
    bool low_ = false;
public:
    bool update(bool panelOn, unsigned busiest)
    {
        if (panelOn || busiest >= 35) {
            quiet_ = 0;
            low_ = false;
        } else if (busiest >= 20) {
            quiet_ = 0;
        } else if (quiet_ < 4 && ++quiet_ == 4) {
            low_ = true;
        }
        return low_;
    }
    unsigned quietSamples() const { return quiet_; }
};

// Per-domain bright-screen 3-tier EPSS governor (0=low ~45%, 1=mid ~75%, 2=peak 100%).
// Instant step-up under load avoids 120 Hz frame drops; 4-sample (~64 ms) hysteresis
// prevents oscillation while cutting V^2*f heat on idle and moderate workloads.
class MarbleCpuDvfsPolicy {
    uint8_t tier_[3] = {2, 2, 2};
    uint8_t quiet_[3] = {};
    uint8_t l3Quiet_ = 0;
    bool l3Mid_ = false;
public:
    void reset(uint8_t tier = 2)
    {
        const uint8_t clamped = tier > 2 ? 2 : tier;
        for (unsigned d = 0; d < 3; ++d) {
            tier_[d] = clamped;
            quiet_[d] = 0;
        }
        l3Quiet_ = 0;
        l3Mid_ = false;
    }

    uint8_t tier(unsigned domain) const { return domain < 3 ? tier_[domain] : 2; }
    bool l3Mid() const { return l3Mid_; }
    bool anyElevated() const { return tier_[0] > 0 || tier_[1] > 0 || tier_[2] > 0; }

    bool updateDomain(unsigned domain, unsigned busiest)
    {
        if (domain >= 3) return false;
        const uint8_t prev = tier_[domain];
        if (busiest >= 60) {
            tier_[domain] = 2;
            quiet_[domain] = 0;
        } else if (busiest >= 30) {
            if (tier_[domain] < 1) {
                tier_[domain] = 1;
                quiet_[domain] = 0;
            } else if (tier_[domain] == 2) {
                if (busiest < 45) {
                    if (++quiet_[domain] >= 4) { tier_[domain] = 1; quiet_[domain] = 0; }
                } else {
                    quiet_[domain] = 0;
                }
            } else {
                quiet_[domain] = 0;
            }
        } else {
            if (tier_[domain] == 2) {
                if (++quiet_[domain] >= 4) { tier_[domain] = 1; quiet_[domain] = 0; }
            } else if (tier_[domain] == 1 && busiest < 20) {
                if (++quiet_[domain] >= 4) { tier_[domain] = 0; quiet_[domain] = 0; }
            } else {
                quiet_[domain] = 0;
            }
        }
        return tier_[domain] != prev;
    }

    bool updateActiveL3(unsigned maxBusiest)
    {
        const bool prev = l3Mid_;
        if (anyElevated() || maxBusiest >= 30) {
            l3Quiet_ = 0;
            l3Mid_ = false;
        } else if (maxBusiest >= 20) {
            l3Quiet_ = 0;
        } else if (l3Quiet_ < 4 && ++l3Quiet_ == 4) {
            l3Mid_ = true;
        }
        return l3Mid_ != prev;
    }
};
