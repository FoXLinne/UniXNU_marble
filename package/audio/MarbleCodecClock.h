// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Capture belongs to an active system input stream, never to a bare mapping.
// Client positions are evidence of reads only, never offsets into kernel memory.
namespace marble_codec {
struct Stream {
    bool running,mapped,explicitState,selected,reading,denied;
    uint64_t position,frames;
    void start(uint64_t pos) {
        if (running) return;
        running=true;reading=denied=false;position=pos;frames=0;
    }
    void stop() {
        running=reading=selected=explicitState=denied=false;position=frames=0;
    }
    void activate(bool on) {
        explicitState=true;selected=on;
        if (!on) reading=false;
    }
    bool sample(uint64_t pos) {
        if (!running || !mapped || denied) return false;
        if (pos!=position) {
            if (pos && pos!=UINT64_MAX) reading=true;
            position=pos;
        }
        return explicitState?selected:reading;
    }
    // A client that lost the microphone to a call must start a new engine.
    void revoke() { denied=true; }
};
struct Period {
    uint64_t first;
    unsigned count;
    bool reset;
};
inline Period advance(Stream &s,uint64_t current,unsigned limit) {
    if (!s.running || current<=s.frames || !limit) return {};
    const uint64_t gap=current-s.frames;
    const unsigned n=gap>limit?limit:unsigned(gap);
    s.frames=current;
    return {current-n,n,gap>limit};
}
}
