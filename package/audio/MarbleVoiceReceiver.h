// SPDX-License-Identifier: BSD-2-Clause-Patent
// Handset overlay selects aw_dev_0, Receiver and spksw-gpio 52. The stock
// ACF differs from Music on this channel only in the volume word at 0x05.
#pragma once
#include <stdint.h>
namespace marble_voice {
constexpr unsigned kReceiverPin=52;
constexpr uint16_t kReceiverGain=0x1429,kMusicGain=0x05a9,kMute=0x10;
template<class Io> static bool receiverSwitchTest(Io &io,volatile uint32_t *s) {
    if (s[0]) return false;
    s[0]=1;
    auto muted=[&]() {
        for (unsigned channel=0;channel<2;++channel) {
            uint16_t power=0,gain=0;
            if (!io.read(channel,4,power) || !io.read(channel,5,gain) ||
                (power&3)!=3 || !(gain&kMute) || power==0xffff || gain==0xffff) return false;
        }
        return true;
    };
    uint16_t before=0,other=0,check=0;
    if (io.route()!=0 || !muted() || !io.read(0,5,before) || !io.read(1,5,other) ||
        before!=(kMusicGain|kMute)) return false;
    s[0]=2;
    if (io.gain(kReceiverGain|kMute) && io.read(0,5,check) && check==(kReceiverGain|kMute) && muted()) {
        s[1]=1;
        io.select(true);
        s[2]=io.route()==3 && muted();
        io.select(false);
    }
    s[3]=io.route()==0;
    s[4]=io.gain(before) && io.read(0,5,check) && check==before;
    s[5]=io.read(1,5,check) && check==other;
    s[6]=muted();
    s[7]=s[1] && s[2] && s[3] && s[4] && s[5] && s[6];
    s[0]=3;
    return s[7];
}
}
