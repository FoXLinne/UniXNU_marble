// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>

// Sensor-side transaction for marble slot 3. The transport must hold exclusive
// ownership of reset, MCLK0, CCI1/M0 and the PM8008J rails. No I/O at boot.
// A successful begin() guarantees the rails were idle and parent supplies ready.
// Each restore operation must tolerate a partially completed enable.
namespace MarbleGC02M1 {
constexpr unsigned sid=0x37, idReg=0xf0, expected=0x02e0;
constexpr unsigned resetPin=128, clockPin=100, clockHz=19200000;
constexpr unsigned vioLdo=5, vanaLdo=4;
struct Pair { uint8_t reg, value; };
struct Result {
    enum Stage { Busy, Reset, Vio, Vana, Release, Clock, Identify, Mismatch,
                 Receiver, Init, Stream, Frame, Done } stage=Busy;
    uint16_t chip=0;
    unsigned written=0;
    bool cleanup=true;
    bool ok() const {return stage==Done && cleanup;}
};

template<class Board> Result run(Board &b, const Pair *settings=nullptr, size_t count=0) {
    Result r;
    if (!b.begin()) return r;
    bool vio=false,vana=false,clock=false,receiver=false,stream=false;
    auto attempt=[&]() {
        r.stage=Result::Reset;
        if (!b.reset(resetPin,false)) return;
        b.delayMs(1);
        vio=true;r.stage=Result::Vio;
        if (!b.enableLdo(vioLdo,1800)) return;
        b.delayMs(1);
        vana=true;r.stage=Result::Vana;
        if (!b.enableLdo(vanaLdo,2800)) return;
        b.delayMs(1);
        r.stage=Result::Release;
        if (!b.reset(resetPin,true)) return;
        b.delayMs(1);
        clock=true;r.stage=Result::Clock;
        if (!b.enableClock(clockPin,clockHz)) return;
        b.delayMs(5);
        r.stage=Result::Identify;
        uint8_t bytes[2]={};
        if (!b.read(sid,idReg,bytes,2)) return;
        r.chip=uint16_t((uint16_t(bytes[0])<<8)|bytes[1]);
        if (r.chip!=expected) {r.stage=Result::Mismatch;return;}
        if (!settings && !count) {r.stage=Result::Done;return;}
        r.stage=Result::Init;
        // The board validates the complete vendor table against its pinned
        // digest before passing it here. Never accept a start within init.
        if (!settings || count!=201 || !b.authentic(settings,count)) return;
        for (size_t i=0;i<count;++i)
            if (settings[i].reg==0x3e && settings[i].value) return;
        r.stage=Result::Receiver;receiver=true;
        if (!b.armRaw10(1,1,1600,1200)) return;
        r.stage=Result::Init;
        for (size_t i=0;i<count;++i) {
            if (!b.write(sid,settings[i].reg,settings[i].value)) return;
            ++r.written;
        }
        r.stage=Result::Stream;
        stream=true;
        if (!b.write(sid,0xfe,0) || !b.write(sid,0x17,0x83) || !b.write(sid,0x3e,0x90)) return;
        r.stage=Result::Frame;
        if (b.waitFrame(250)) r.stage=Result::Done;
    };
    attempt();
    if (stream) {
        // Don't issue a page-relative write if page selection failed.
        if (!b.write(sid,0xfe,0) || !b.write(sid,0x3e,0)) r.cleanup=false;
    }
    if (receiver && !b.disarm()) r.cleanup=false;
    if (clock) {if (!b.restoreClock()) r.cleanup=false;b.delayMs(5);}
    if (!b.reset(resetPin,false)) r.cleanup=false;
    b.delayMs(1);
    if (vana) {if (!b.restoreLdo(vanaLdo)) r.cleanup=false;b.delayMs(1);}
    if (vio) {if (!b.restoreLdo(vioLdo)) r.cleanup=false;b.delayMs(2);}
    if (!b.end()) r.cleanup=false;
    return r;
}
}
