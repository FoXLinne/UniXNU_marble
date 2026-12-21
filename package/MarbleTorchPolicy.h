// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace MarbleTorch {
// PM8350C, camera switch 0x628. Only the two steady light channels.
// 12.5 mA steps, no more than 50 mA/channel. No camera strobe API.
constexpr uint8_t leds=9;
inline bool allowed(uint8_t reg) {
    return reg==0x3e || reg==0x41 || reg==0x42 || reg==0x45 || reg==0x46 ||
           reg==0x49 || reg==0x4a || reg==0x4d || reg==0x4e;
}
inline bool healthy(int temp, uint8_t faults, uint8_t status, uint8_t rt) {
    return temp>0 && temp<4200 && !faults && !(status&0x7f) && !(rt&1);
}
template<class Bus> bool dark(Bus &b) {
    bool channels=b.update(0x4e,leds,0);
    bool module=b.update(0x46,0x80,0);
    return channels && module;
}
template<class Bus> bool light(Bus &b,unsigned step) {
    if (!step || step>4) return false;
    const uint8_t target=uint8_t(step-1);
    if (b.update(0x3e,0xff,0) && b.update(0x41,0xff,0) &&
        b.update(0x49,leds,0) && b.update(0x42,0x7f,target) && b.update(0x45,0x7f,target) &&
        b.update(0x4a,0x77,1) && b.update(0x4d,0x77,1) &&
        b.update(0x46,0x80,0x80) && b.update(0x4e,leds,leds)) return true;
    dark(b);
    return false;
}
}
