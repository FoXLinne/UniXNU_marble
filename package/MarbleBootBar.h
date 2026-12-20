// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared by MarbleBootstrap and the kernel. Only the 1080x2400 GOP is eligible.
// 16 rows, centred below the UniXNU wordmark. Values are XRGB8888.
#pragma once
#define MARBLE_BAR_Y 1504u
#define MARBLE_BAR_X 300u
#define MARBLE_BAR_WIDTH 480u
#define MARBLE_BAR_TRACK 0x00272b32u
#define MARBLE_BAR_INK 0x00e3e7efu
static inline void marbleBootBar(volatile unsigned *strip,unsigned stage) {
    if (!strip || !stage || stage>8) return;
    for (unsigned y=0;y<12;++y) {
        for (unsigned x=0;x<MARBLE_BAR_WIDTH;++x) {
            const unsigned dx=x<6?5-x:x>=474?x-474:0,dy=y<6?5-y:y-6;
            if (dx*dx+dy*dy>30) continue;
            strip[y*1080+MARBLE_BAR_X+x]=x<stage*60?MARBLE_BAR_INK:MARBLE_BAR_TRACK;
        }
    }
}
