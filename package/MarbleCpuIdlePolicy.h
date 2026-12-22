// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

struct MarbleCpuIdleDecision { unsigned domain; int vote; };
class MarbleCpuIdlePolicy {
    // Fall back to the resident layout until the boot topology is known.
    uint32_t enabled_ = 0xfd;
    uint32_t active_[3]={0x0d,0x70,0x80};
    bool low_[3]={false,false,false};
public:
    static unsigned domain(unsigned physical) {return physical<4?0:physical<7?1:2;}
    void configure(uint32_t enabled) {
        enabled_ = enabled & 0xff;
        active_[0]=enabled_ & 0x0f;
        active_[1]=enabled_ & 0x70;
        active_[2]=enabled_ & 0x80;
        for(unsigned d=0; d<3; ++d) low_[d]=!active_[d];
    }
    bool owns(unsigned cpu) const { return cpu < 8 && (enabled_ & (1u << cpu)); }
    uint32_t active(unsigned d) const {return active_[d];}
    bool allIdle() const {return !(active_[0]|active_[1]|active_[2]);}
    // The caller serializes each domain. A wake restores the selected active vote
    // before the kernel handles the interrupt or schedules runnable work.
    MarbleCpuIdleDecision change(unsigned physical,bool enter) {
        if(!owns(physical))return {0,-1};
        const unsigned d=domain(physical),bit=1u<<physical;
        if(enter)active_[d]&=~bit;else active_[d]|=bit;
        const bool low=active_[d]==0;
        if(low==low_[d])return {d,-1};
        low_[d]=low;
        return {d,low?0:1};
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

// Bright-screen votes are sampled on CPU transitions. WFI episodes can be
// much shorter than a frame. Avoid writing both L3 states on every short nap.
static inline bool marbleActiveSampleDue(uint64_t now, uint64_t last, uint64_t interval)
{
    return !last || now - last >= interval;
}

// Per-domain bright-screen 3-tier EPSS governor (0=low <=38%, 1=mid <=72%, 2=peak 100%).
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
        // Keep a moderate burst at the midpoint. Peak is reserved for a
        // genuinely heavy window, while touch/render hints use touchState.
        if (busiest >= 80) {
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
        // Retain the midpoint through light and moderate work. A peak L3
        // vote is reserved for a heavy window.
        if (maxBusiest >= 55) {
            l3Quiet_ = 0;
            l3Mid_ = false;
        } else if (maxBusiest >= 20 || anyElevated()) {
            l3Quiet_ = 0;
        } else if (l3Quiet_ < 4 && ++l3Quiet_ == 4) {
            l3Mid_ = true;
        }
        return l3Mid_ != prev;
    }
};

// Board policy for the screen-off work budget. Never request more than the
// original off ceiling. No timer: evaluate on existing idle transitions.
class MarbleBackgroundPolicy {
    uint8_t quiet_[3] = {};
    bool light_[3] = {};
public:
    void reset() {
        for (unsigned d = 0; d < 3; ++d) { quiet_[d] = 0; light_[d] = false; }
    }
    bool light(unsigned d) const { return d < 3 && light_[d]; }
    bool update(unsigned d, unsigned busy) {
        if (d >= 3) return false;
        const bool old = light_[d];
        if (busy >= 35) {
            quiet_[d] = 0;
            light_[d] = false;
        } else if (busy >= 20) {
            quiet_[d] = 0;
        } else if (quiet_[d] < 4 && ++quiet_[d] == 4) {
            light_[d] = true;
        }
        return light_[d] != old;
    }
};

// Ukee 120 Hz prefling hint, expressed in counter ticks. HID supplies only
// an event sequence, so this is a bounded touch hint, not fling detection.
class MarbleTouchBudget {
    uint32_t seq_ = 0;
    uint64_t last_ = 0;
    bool active_ = false;
public:
    void reset(uint32_t seq) { seq_ = seq; last_ = 0; active_ = false; }
    bool active() const { return active_; }
    bool update(uint32_t seq, uint64_t now, uint64_t hold) {
        const bool old = active_;
        if (seq != seq_) {
            seq_ = seq;
            last_ = now;
            active_ = true;
        } else if (active_ && now - last_ >= hold) {
            active_ = false;
        }
        return old != active_;
    }
};
