#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the display's actual fence-wait and cancellation methods with a fake GPU."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / 'NativeLegacyDisplay.cpp'
text = source.read_text()
methods = []
# The cancellation method ends at its closing brace: it answers differently on macOS inside its own conditional block.
for start, end, keep in [('    void cancelFenceWait()', '    void stopFenceWake()', ''),
                         ('    bool gpuWrote(', '    static void fenceFired(', ''),
                         ('    bool cancelSwapsAfterTimeout()', '\n    }\n#endif', '\n    }')]:
    at = text.index(start)
    methods.append(text[at:text.index(end, at)].replace(' override', '') + keep)

harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
struct OriginalLegacySwapRequest {};
static uint64_t clockNow=1000000;
static uint64_t mach_absolute_time() { return clockNow; }
static void absolutetime_to_nanoseconds(uint64_t time,uint64_t *out) { *out=time; }
static uint32_t native_legacy_direct[14];
static uint64_t native_legacy_swap_timeouts;
static bool queryKnown;
static uint32_t querySubmitted,queryRetired,queryReason;
static bool detail(uint32_t *submitted,uint32_t *retired,uint32_t *extra) {
    extra[2]=queryReason;
    if(queryKnown){*submitted=querySubmitted;*retired=queryRetired;}
    return queryKnown;
}
static bool legacy(uint32_t *submitted,uint32_t *retired) {
    uint32_t extra[3]={};return detail(submitted,retired,extra);
}
static bool (*queryDetail)(uint32_t *,uint32_t *,uint32_t *)=detail;
static bool (*queryLegacy)(uint32_t *,uint32_t *)=legacy;
static bool ownerKnown;
static unsigned native_legacy_owner_idle_swaps;
static uint32_t ownerSubmitted,ownerRetired;
static bool ownerDetail(int32_t owner,uint32_t *submitted,uint32_t *retired,uint32_t *extra) {
    (void)owner;
    extra[2]=2;
    if(ownerKnown){*submitted=ownerSubmitted;*retired=ownerRetired;}
    return ownerKnown;
}
static bool (*queryOwner)(int32_t,uint32_t *,uint32_t *,uint32_t *)=nullptr;
static void (*swapCancelled)()=nullptr;
#define native_adreno_fences_detail (*queryDetail)
#define native_adreno_fences (*queryLegacy)
#define native_adreno_owner_fences (*queryOwner)
#define native_marble_input_swap_cancelled (*swapCancelled)
enum {GpuTraceDisplayFence=22};
static unsigned lastReason;
template<class... Args> static void gpuTraceEvent(unsigned,unsigned,uint64_t,unsigned reason,Args...) {lastReason=reason;}
struct Timer {
    unsigned delay=0,polls=0;
    void setTimeoutUS(unsigned us) {delay=us;++polls;}
    void cancelTimeout() {delay=0;}
};
struct OSObject {};
struct IOMemoryDescriptor {};
struct NativeAdrenoSurfaceFenceInfo {
    uint32_t detail_state,ring_done[2],recovery_epoch,flags,surf_target[2];
};
static uint32_t native_legacy_fence_fast[4],native_legacy_surf_fences[4];
static NativeAdrenoSurfaceFenceInfo sample{};
static bool sampleSurface(uint64_t,uint64_t,uint64_t,NativeAdrenoSurfaceFenceInfo *out) {
    *out=sample;return sample.detail_state==2;
}
static auto querySurface=&sampleSurface;
#define native_adreno_surface_fence (*querySurface)
static uint32_t watch[2],ringState[4];
static bool ringKnown;
static bool native_adreno_both_rings_fences(uint32_t *s0,uint32_t *d0,uint32_t *s1,uint32_t *d1) {
    *s0=ringState[0];*d0=ringState[1];*s1=ringState[2];*d1=ringState[3];return ringKnown;
}
static bool native_adreno_ring_done_lockfree(uint32_t *done,uint32_t *epoch) {
    done[0]=sample.ring_done[0];done[1]=sample.ring_done[1];*epoch=sample.recovery_epoch;
    return ringKnown;
}
static void native_adreno_arm_display_watch(uint32_t a,uint32_t b,uint32_t,bool) {watch[0]=a;watch[1]=b;}
static void native_adreno_disarm_display_watch() {watch[0]=watch[1]=0;}
struct Display {
    uint32_t fenceSurfTarget[2]{},fenceSurfEpoch=0;
    uint64_t fenceFirstPa=0,fenceMidPa=0,fenceLastPa=0;
    bool fenceSurfMode=false,fenceWakeSource=false;
    const OriginalLegacySwapRequest *observedFenceFor=nullptr;
    void lookupSurfaceKeys(OSObject *,IOMemoryDescriptor *,uint64_t &first,uint64_t &,uint64_t &) {first=4096;}
    uint64_t sinceValidated(const OriginalLegacySwapRequest *) {return (clockNow-1000000)/1000;}
    const OriginalLegacySwapRequest *fenceFor=nullptr,*gpuRequest=nullptr,*validated[8]={};
    const OriginalLegacySwapRequest *latchRequest=nullptr;
    uint32_t validatedFences[8]={};
    bool validatedFenceCaptured[8]={};
    uint32_t fenceTarget=0;
    uint64_t fenceSince=0;
    bool fenceCaptured=false,fenceSlow=false,traceGpuComplete=false,gpuRetired=false,transferred=false;
    Timer timer;
    Timer *fenceTimer=&timer;
    unsigned waits=0,passed=0;
    int32_t requestOwner(const OriginalLegacySwapRequest *) {return queryOwner==ownerDetail?17:0;}
    uint64_t traceId(const OriginalLegacySwapRequest *) {return 1;}
    void stat(unsigned) {}
    void note(unsigned event,int,const OriginalLegacySwapRequest *) {if(event==2)++waits;if(event==3)++passed;}
#include "methods.inc"
};
static void query(bool known,uint32_t submitted=0,uint32_t retired=0,uint32_t reason=2) {
    queryKnown=known;querySubmitted=submitted;queryRetired=retired;queryReason=reason;
}
int main() {
    OriginalLegacySwapRequest a,b;
    Display d;
    // Reproduce request 41: known pending target, then a busy query.
    query(true,89,88);
    assert(!d.gpuWrote(&a) && d.fenceTarget==89 && d.timer.delay==200);
    query(false,0,0,1);
    assert(!d.gpuWrote(&a) && !d.traceGpuComplete && lastReason==4);
    assert(d.fenceFor==&a && d.fenceTarget==89 && d.waits==1);
    // A later submission must not move this frame's target.
    query(true,99,88);assert(!d.gpuWrote(&a) && d.fenceTarget==89);
    query(true,99,89);assert(d.gpuWrote(&a) && d.traceGpuComplete && d.passed==1);

    // Initial busy polls have no valid target, including zero.
    query(false,0,0,1);assert(!d.gpuWrote(&b) && !d.fenceCaptured && !d.traceGpuComplete);
    query(true,100,99);assert(!d.gpuWrote(&b) && d.fenceTarget==100);
    query(false,0,0,3);assert(!d.gpuWrote(&b) && d.fenceTarget==100);
    query(true,101,100);assert(d.gpuWrote(&b));
    query(false,0,0,0);assert(!d.gpuWrote(&a)); // Provider not yet published.
    query(true,0,0);assert(d.gpuWrote(&a)); // A successful empty snapshot is complete.

    // An owner-specific query may be valid before that process submits the frame.
    // Fence zero must remain pending until the first real owner fence appears.
    OriginalLegacySwapRequest c;
    queryOwner=ownerDetail;ownerKnown=true;ownerSubmitted=0;ownerRetired=0;
    assert(!d.gpuWrote(&c) && !d.fenceCaptured && d.timer.delay==2000);
    ownerSubmitted=55;ownerRetired=54;
    assert(!d.gpuWrote(&c) && d.fenceCaptured && d.fenceTarget==55);
    ownerRetired=55;
    assert(d.gpuWrote(&c) && d.traceGpuComplete);
    // A process with no queued GPU jobs (including already reaped jobs) must
    // release the queue head after the brief grace window.
    ownerSubmitted=0;ownerRetired=55;
    assert(!d.gpuWrote(&c) && d.timer.delay==2000);
    clockNow+=1999999;
    assert(!d.gpuWrote(&c) && d.timer.delay==1);
    clockNow+=1;
    assert(d.gpuWrote(&c) && native_legacy_owner_idle_swaps==1);
    // A captured real fence keeps its target even if its owner is now idle.
    ownerSubmitted=56;assert(!d.gpuWrote(&c));
    ownerSubmitted=0;
    clockNow+=250000000;
    assert(!d.gpuWrote(&c) && d.fenceTarget==56 && d.timer.delay==8000);
    ownerRetired=56;assert(d.gpuWrote(&c));
    queryOwner=nullptr;

    // Passing 250 ms records the slow wait once, without presenting the frame.
    query(true,120,119);assert(!d.gpuWrote(&a));
    const uint32_t slow=native_legacy_direct[12];
    clockNow+=250000000;
    assert(!d.gpuWrote(&a) && !d.traceGpuComplete && native_legacy_direct[12]==slow+1);
    query(false,0,0,1);clockNow+=250000000;
    assert(!d.gpuWrote(&a) && native_legacy_direct[12]==slow+1 && d.fenceTarget==120);
    query(true,130,120);assert(d.gpuWrote(&a) && d.traceGpuComplete);

    // A new head discards the previous head's target and elapsed time.
    query(true,140,139);assert(!d.gpuWrote(&a));
    query(false,0,0,1);assert(!d.gpuWrote(&b) && !d.fenceCaptured && !d.fenceTarget && !d.fenceSlow);
    query(true,150,149);assert(!d.gpuWrote(&b) && d.fenceTarget==150);
    d.validated[0]=&b;d.gpuRequest=&b;d.latchRequest=&b;d.transferred=true;d.gpuRetired=true;
    assert(d.cancelSwapsAfterTimeout() && !d.timer.delay && !d.fenceFor && !d.fenceCaptured);
    assert(!d.validated[0] && !d.gpuRequest && !d.latchRequest && !d.transferred && !d.gpuRetired && !d.traceGpuComplete);
    // The family may reuse the cancelled request address.
    query(true,160,159);assert(!d.gpuWrote(&b) && d.fenceTarget==160);
    query(true,161,160);assert(d.gpuWrote(&b));

    // Completion comparison retains the GPU's wrapping 32-bit fence semantics.
    query(true,UINT32_MAX,UINT32_MAX-1);assert(!d.gpuWrote(&a));
    query(true,0,0);assert(d.gpuWrote(&a));
    query(true,0,UINT32_MAX);assert(!d.gpuWrote(&b));
    query(true,1,0);assert(d.gpuWrote(&b));

    // A pending low-priority writer blocks presentation, including during lock contention.
    OSObject surface;IOMemoryDescriptor memory;
    d.fenceWakeSource=true;ringKnown=true;
    sample={2,{40,36},7,0,{40,38}};
    assert(!d.gpuWrote(&a,&surface,&memory) && watch[0]==0 && watch[1]==38 && d.timer.delay==8000);
    sample.detail_state=1;sample.ring_done[1]=37;
    assert(!d.gpuWrote(&a) && d.fenceSurfMode);
    sample.ring_done[1]=38;sample.recovery_epoch=8;
    assert(!d.gpuWrote(&a) && d.fenceSurfEpoch==7);
    sample.recovery_epoch=7;
    assert(d.gpuWrote(&a) && !watch[1] && !d.fenceFor && native_legacy_fence_fast[0]==2);
    d.fenceWakeSource=false;
    query(true,70,69);assert(!d.gpuWrote(&a));
    ringState[0]=ringState[1]=70;ringState[2]=71;ringState[3]=69;
    query(false,0,0,1);assert(!d.gpuWrote(&a));
    ringState[3]=71;query(false,0,0,3);assert(!d.gpuWrote(&a));
    query(false,0,0,1);assert(d.gpuWrote(&a) && native_legacy_fence_fast[2]==1);
    ringKnown=false;
    // Legacy providers also defer failed queries. CPU-only builds keep their path.
    queryDetail=nullptr;
    query(false,0,0,1);assert(!d.gpuWrote(&a));
    query(true,170,169);assert(!d.gpuWrote(&a));
    query(true,171,170);assert(d.gpuWrote(&a));
    queryLegacy=nullptr;assert(d.gpuWrote(&b) && !d.traceGpuComplete && lastReason==0);
    std::puts("PASS: actual display methods defer busy/unknown/slow fences, preserve targets and clear cancelled waits");
}
'''

with tempfile.TemporaryDirectory(prefix='gop-fence-wait-') as directory:
    root = Path(directory)
    (root / 'methods.inc').write_text('\n'.join(methods))
    (root / 'test.cpp').write_text(harness)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    str(root / 'test.cpp'), '-o', str(root / 'test')], check=True)
    subprocess.run([str(root / 'test')], check=True)
