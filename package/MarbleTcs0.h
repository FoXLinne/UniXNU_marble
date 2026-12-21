// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Sleepable lock shared with the existing WCN supply driver.
extern "C" bool marble_tcs0_acquire();
extern "C" void marble_tcs0_release();
struct MarbleTcs0 {
    const bool acquired;
    MarbleTcs0():acquired(marble_tcs0_acquire()){}
    ~MarbleTcs0(){if(acquired)marble_tcs0_release();}
    MarbleTcs0(const MarbleTcs0 &)=delete;
};
