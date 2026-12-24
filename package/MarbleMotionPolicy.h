// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// AP monotonic milliseconds. Input is SSC proper acceleration in milli-g.
namespace MarbleMotion {
struct Policy {
    uint32_t candidate=0, orientation=0, since=0, restAt=0, armedAt=0, raisedAt=0, lastWake=0, offAt=0;
    int armX=0, armY=0, armZ=0;
    bool rest=false, armed=false, raising=false, off=false;
    static int abs(int n) { return n<0?-n:n; }
    static unsigned direction(int x,int y,int z) {
        if (abs(z)>800) return 0;
        if (abs(y)>=710 && abs(y)>abs(x)+170) return y>0?1:2;
        if (abs(x)>=710 && abs(x)>abs(y)+170) return x>0?3:4;
        return 0;
    }
    bool input(uint32_t now,int x,int y,int z,bool on,bool blocked) {
        const int64_t g=int64_t(x)*x+int64_t(y)*y+int64_t(z)*z;
        bool stable=g>=640000 && g<=1440000;
        unsigned next=stable?direction(x,y,z):0;
        if (next!=candidate) {candidate=next;since=now;}
        if (next && now-since>=240) orientation=next;
        if (on || blocked) { rest=armed=raising=off=false;return false; }
        if (!off) {off=true;offAt=now;}
        if (now-offAt<900 || (lastWake && now-lastWake<5000)) return false;
        // A handset can be left in several valid stationary poses. The old
        // fixed-axis rest test rejected the normal ~40 degree desk/hand pose
        // seen on marble, so it never armed lift-to-wake. Arm from any stable
        // one-g state and require a real gravity-vector change before waking.
        if (!armed && stable) {
            if (!rest) {rest=true;restAt=now;}
            if (now-restAt>=340 && !armed) {
                armed=true;armedAt=now;armX=x;armY=y;armZ=z;
            }
            raising=false;return false;
        }
        if (!armed || now-armedAt>2200) {armed=raising=false;return false;}
        const unsigned delta=unsigned(abs(x-armX))+unsigned(abs(y-armY))+unsigned(abs(z-armZ));
        if (delta<260) {raising=false;return false;}
        if (!raising) {raising=true;raisedAt=now;return false;}
        if (now-raisedAt<140) return false;
        armed=raising=false;lastWake=now;return true;
    }
};
struct Proximity {
    bool wanted=false, covered=false;
    uint32_t since=0;
    bool update(uint32_t now,bool receiver,bool near) {
        if (!receiver) {wanted=covered=false;return false;}
        if (wanted!=near) {wanted=near;since=now;}
        if (now-since>=(near?100u:160u)) covered=near;
        return covered;
    }
};
struct RadioIdle {
    unsigned quiet=0;
    uint64_t lastRx=0, lastTx=0;
    void event(uint32_t bits) {
        if (bits) quiet=0;
    }
    unsigned sample(bool configured, bool on, unsigned queued, uint64_t rx,
                    uint64_t produced, uint64_t reclaimed, bool call) {
        const bool busy=queued || produced!=reclaimed || rx!=lastRx || produced!=lastTx || call;
        lastRx=rx;
        lastTx=produced;
        return delay(configured,on,busy);
    }
    unsigned delay(bool configured,bool on,bool busy) {
        if (!configured || on || busy) quiet=0;
        else if (quiet<128) ++quiet;
        return !configured?10:quiet==128?8:2;
    }
};
}
