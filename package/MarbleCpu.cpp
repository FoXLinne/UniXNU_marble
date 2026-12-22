// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 EPSS layout from marble DT and MiCode qcom-cpufreq-hw.c.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <arm/machine_routines.h>
#include <kern/thread.h>
extern "C" void native_marble_boot_record(unsigned, uint64_t, uint64_t);
#include <pexpert/pexpert.h>
#include "MarbleCpuIdlePolicy.h"
#include "MarblePower17.h"
#include "MarbleResidency.h"
#include "MarbleThermalProbe.h"

extern "C" {
extern volatile uint32_t armcpu_smp_running, armcpu_smp_requested;
extern volatile uint32_t armcpu_smp_step[8], armcpu_smp_fail[8];
extern volatile int32_t armcpu_smp_psci_rc[8];
extern volatile uint32_t armcpu_core_timer[8], armcpu_core_sgi[8];
extern volatile uint64_t armcpu_ipi_sent, armcpu_ipi_interrupts;
extern volatile uint32_t armcpu_gic_boot[8];
extern unsigned int vm_page_free_count;
}
static unsigned domainFrequency[3], domainState[3];
extern "C" { volatile uint32_t marble_cpu_l3[4]; }
static MarbleCpuIdlePolicy idlePolicy;
static IOMemoryMap *frequencyMap, *voteMemoryMap;
static volatile uint32_t *frequencyRegisters, *voteRegisters;
static unsigned minimumState[3], lowState[3], midState[3], peakState[3], screenOffState[3], configuredDomains;
static unsigned l3Minimum, l3MidState, l3Maximum, l3CurrentState;
static unsigned voteLock, votesReady;
static MarbleResidency l3Residency;
static uint64_t l3Miss, mismatchPair[3], mismatchRecovered[3], mismatchTime[3];
static bool mismatchPending[3];
static unsigned l3Tier(unsigned state) {
    return state == l3Minimum ? 0 : state == l3Maximum ? 3 : state == l3MidState ? 1 : 2;
}
static bool policySuspended = false;
static bool displayOn = true, l3Low = false, dvfsEnabled = true;
static bool l3Available = false;
static uint64_t idleSince[8], idleElapsed[8], idleExits[8];
static uint64_t l3SampleTicks, l3LastSample, l3PreviousIdle[8];
static uint64_t dvfsSampleTicks, dvfsLastSample, dvfsPreviousIdle[8];
static MarbleL3IdlePolicy l3Policy;
static MarbleCpuDvfsPolicy dvfsPolicy;
static MarbleBackgroundPolicy background;
static MarbleTouchBudget touchBudget;
static uint64_t touchTicks;
static unsigned lightState[3], touchState[3], lastRequest[3], l3TouchState;
extern "C" volatile uint32_t native_touch_dispatch_state[8];
// 0..2 light kHz, 3..5 touch floor kHz, 6..8 off ceiling kHz,
// 9..11 light requests, 12..14 off ceiling requests, 15..17 actual writes,
// 18..20 redundant requests, 21 hint starts, 22 expirations, 23 L3 hint kHz,
// 24..26 boosted requests, 27..29 readback mismatches.
extern "C" { volatile uint64_t marble_cpu_policy12[30]; }
extern "C" {
volatile uint32_t marble_cpu_screen_budget[8];
volatile uint64_t marble_cpu_idle_power[24], marble_cpu_l3_power[8];
}
extern "C" void native_marble_system_sleep_configure(void) __attribute__((weak_import));

// 0 enabled, 1..3 last active tiers, 4..12 per-domain active vote
// counts by tier. 13..15 count screen-off active votes. USB read-only.
extern "C" { volatile uint64_t marble_cpu_dvfs_stats[16]; }

// The submission lock serializes the writers. A hash collision only loses a
// scheduling hint. Never retain a thread or acquire voteLock in the scheduler.
static uint64_t counterTicks();
static uint64_t primeBit, renderTicks, lastRender, primeHints, siblingHints;
static uint64_t renderTid[8], renderTime[8];
static uint64_t minSince[3], minTicks[3], quietTicks, quietEntries;
static bool atFloor[3], quiet;
static MarbleDomain17 domains17[3];
static MarbleQuiet17 quiet17;

extern "C" void marble_render_submit(void)
{
    if (!__atomic_load_n(&votesReady, __ATOMIC_ACQUIRE)) return;
    const uint64_t tid = thread_tid(current_thread()), now = counterTicks();
    const unsigned i = tid & 7;
    __atomic_store_n(&renderTid[i], tid, __ATOMIC_RELAXED);
    __atomic_store_n(&renderTime[i], now, __ATOMIC_RELEASE);
    __atomic_store_n(&lastRender, now, __ATOMIC_RELEASE);
}

static bool rendering(uint64_t now) {
    const uint64_t last = __atomic_load_n(&lastRender, __ATOMIC_ACQUIRE);
    return last && (last > now || now - last < renderTicks);
}

extern "C" uint64_t marble_idle_preference(uint64_t map, uint64_t tid, bool backgroundTask)
{
    if (!__atomic_load_n(&votesReady, __ATOMIC_ACQUIRE) || !(map & primeBit)) return map;
    const uint64_t now = counterTicks();
    const bool recent = rendering(now);
    const unsigned i = tid & 7;
    const uint64_t stamp = __atomic_load_n(&renderTime[i], __ATOMIC_ACQUIRE);
    const bool renderer = recent && stamp && now - stamp < renderTicks &&
        __atomic_load_n(&renderTid[i], __ATOMIC_RELAXED) == tid;
    const uint64_t result = marbleIdleTie(map, primeBit, backgroundTask, renderer, recent);
    if (result != map)
        __atomic_fetch_add(result == primeBit ? &primeHints : &siblingHints, 1ull, __ATOMIC_RELAXED);
    return result;
}

static unsigned activeStateForDomain(unsigned domain)
{
    if (!displayOn) {
        ++marble_cpu_dvfs_stats[13 + domain];
        const bool light = dvfsEnabled && background.light(domain);
        ++marble_cpu_policy12[(light ? 9 : 12) + domain];
        return light ? lightState[domain] : screenOffState[domain];
    }
    const uint8_t tier = dvfsEnabled ? dvfsPolicy.tier(domain) : 2;
    marble_cpu_dvfs_stats[1 + domain] = tier;
    ++marble_cpu_dvfs_stats[4 + 3 * domain + tier];
    if (!tier && touchBudget.active()) {
        ++marble_cpu_policy12[24 + domain];
        return touchState[domain];
    }
    return tier == 0 ? lowState[domain] : tier == 1 ? midState[domain] : peakState[domain];
}

static MarbleThermal::Lut thermalLut[3];
static uint64_t thermalVote[3];
extern "C" { volatile uint32_t marble_thermal_cpu[9],marble_thermal_pairs[48],marble_epss_observer[24]; }
extern "C" { volatile uint64_t marble_prime_activity[18]; }
static void primeActivity(unsigned state,unsigned running,bool panelOff) {
    // Take a non-blocking, consistent sample of existing idle accounting.
    // No extra wakeups and no clock or scheduler policy changes.
    const bool interrupts=ml_set_interrupts_enabled(false);
    unsigned expected=0;
    if(!__atomic_compare_exchange_n(&voteLock,&expected,1u,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)){
        ml_set_interrupts_enabled(interrupts);
        ++marble_prime_activity[11];return;
    }
    const uint64_t now=counterTicks(),idle=idleElapsed[7]+(idleSince[7]?now-idleSince[7]:0);
    const uint64_t exits=idleExits[7],active=idlePolicy.active(2);
    const uint64_t floor=minTicks[2]+(minSince[2]?now-minSince[2]:0);
    const uint64_t age=dvfsLastSample && now>=dvfsLastSample?now-dvfsLastSample:UINT64_MAX;
    const unsigned floorPolicy=atFloor[2],tier=dvfsPolicy.tier(2);
    const uint64_t writes=marble_cpu_policy12[17],same=marble_cpu_policy12[20];
    const bool valid=lastRequest[2]==state && displayOn!=panelOff;
    __atomic_store_n(&voteLock,0u,__ATOMIC_RELEASE);
    ml_set_interrupts_enabled(interrupts);
    if(!valid)return;
    auto *p=marble_prime_activity;
    const uint64_t seq=p[0]+1;
    p[0]=seq;p[1]=now;p[2]=idle;p[3]=exits;p[4]=active;
    p[5]=floor;p[6]=state;p[7]=running;p[8]=panelOff;
    p[9]=state<40?thermalLut[2].khz[state]:0;
    p[12]=age;p[13]=dvfsSampleTicks;p[14]=floorPolicy;p[15]=tier;p[16]=writes;p[17]=same;
    __asm__ volatile("dmb ishst" ::: "memory");
    p[10]=seq;
}
extern "C" void marble_thermal_update_ex(unsigned d,int32_t mc,int32_t cpuss,int32_t pHotMc,
                                         bool memThermalActive,uint64_t expiry,bool panelOff)
{
    if (d>=3 || !(configuredDomains&(1u<<d))) return;
    const auto &lut=thermalLut[d];
    const unsigned floor=minimumState[d];
    const unsigned limit=MarbleThermal::capKHzWithContext(
        d,domainFrequency[d],lut.khz[floor],mc,cpuss,pHotMc,memThermalActive,0);
    const unsigned row=lut.ceiling(peakState[d],floor,limit);
    const uint64_t vote=row==peakState[d]?0:(expiry<<8)|(row+1u);
    __atomic_store_n(&thermalVote[d],vote,__ATOMIC_RELEASE);
    marble_thermal_cpu[d]=lut.khz[row];
    const unsigned state=__atomic_load_n(&domainState[d],__ATOMIC_RELAXED);
    marble_thermal_cpu[3+d]=state<40?lut.khz[state]:0;
    auto *regs=frequencyRegisters+(d+1)*0x400;
    const unsigned before=regs[0x320/4];
    const unsigned running=(regs[0x20/4]&255u)*19200u;
    const unsigned after=regs[0x320/4];
    marble_thermal_cpu[6+d]=running;
    if(d==2 && before==state && after==state && running && state<40)
        primeActivity(state,running,panelOff);
    // Mirror the domain and PDMEM requests. On a per-core configuration
    // observe the remaining rows, with no votes to the firmware USB core.
    auto *diag=marble_epss_observer+8*d;
    const unsigned ctrl=regs[0xb0/4];
    diag[0]=ctrl;diag[1]=before;diag[2]=after;diag[3]=voteRegisters[0x804/4+d];
    const unsigned count=d==0?4:d==1?3:1;
    for(unsigned i=1;i<4;++i)
        diag[3+i]=(ctrl!=UINT32_MAX && (ctrl&1) && i<count)?regs[0x320/4+i]:UINT32_MAX;
    diag[7]=regs[0x20/4];
    MarbleThermal::track(marble_thermal_pairs+(panelOff?24:0)+8*d,
                         state<40?lut.khz[state]:0,running,
                         before==state && after==state,state==floor);
}
extern "C" void marble_thermal_update(unsigned d,int32_t mc,int32_t cpuss,uint64_t expiry,bool panelOff)
{
    marble_thermal_update_ex(d,mc,cpuss,MarbleThermal::kNone,false,expiry,panelOff);
}

static void voteForDomain(unsigned domain)
{
    if (!(configuredDomains & (1u << domain))) return;
    unsigned state = minimumState[domain];
    if (!dvfsEnabled ? idlePolicy.active(domain) != 0 : !atFloor[domain])
        state = activeStateForDomain(domain);
    const uint64_t vote=__atomic_load_n(&thermalVote[domain],__ATOMIC_ACQUIRE);
    if (vote) state=MarbleThermal::apply(vote,counterTicks(),state,thermalLut[domain]);
    // While the panel is off the light state can equal the idle floor.
    // Skip only an identical request with a matching previous readback.
    if (lastRequest[domain] == state &&
        __atomic_load_n(&domainState[domain], __ATOMIC_RELAXED) == state) {
        ++marble_cpu_policy12[18 + domain];
        return;
    }
    uint64_t before, after;
    __asm__ volatile("mrs %0,cntpct_el0" : "=r"(before));
    voteRegisters[0x804 / 4 + domain] = state;
    auto *performance = &frequencyRegisters[(domain + 1) * 0x400 + 0x320 / 4];
    *performance = state;
    __asm__ volatile("dsb sy" ::: "memory");
    const uint32_t readback = *performance;
    __atomic_store_n(&domainState[domain], readback, __ATOMIC_RELAXED);
    if (minSince[domain]) minTicks[domain] += before - minSince[domain];
    minSince[domain] = readback == minimumState[domain] ? before : 0;
    lastRequest[domain] = state;
    ++marble_cpu_policy12[15 + domain];
    if (readback != state) {
        ++marble_cpu_policy12[27 + domain];
        mismatchPair[domain] = (uint64_t(state) << 32) | readback;
        mismatchTime[domain] = before;
        mismatchPending[domain] = true;
    } else if (mismatchPending[domain]) {
        // Subsequent matching vote, possibly for a new target. No forced retry.
        ++mismatchRecovered[domain];
        mismatchPending[domain] = false;
    }
    marble_cpu_idle_power[17 + domain] = readback;
    __asm__ volatile("mrs %0,cntpct_el0" : "=r"(after));
    if (after - before > marble_cpu_idle_power[20 + domain])
        marble_cpu_idle_power[20 + domain] = after - before;
}

static uint64_t counterTicks()
{
    uint64_t ticks;
    __asm__ volatile("mrs %0,cntpct_el0" : "=r"(ticks));
    return ticks;
}

// The caller holds voteLock with local interrupts masked.
static void setL3State(unsigned state, bool isLow)
{
    if (!l3Available || l3CurrentState == state) return;
    frequencyRegisters[0x90 / 4] = state;
    __asm__ volatile("dsb sy" ::: "memory");
    l3Residency.change(counterTicks(), l3Tier(state));
    l3CurrentState = state;
    l3Low = isLow;
    ++marble_cpu_l3_power[isLow ? 2 : 3];
    marble_cpu_l3_power[4] = frequencyRegisters[0x90 / 4];
    if (marble_cpu_l3_power[4] != state) ++l3Miss;
    marble_cpu_l3_power[5] = isLow;
}

static void setL3(bool low)
{
    setL3State(low ? l3Minimum : l3Maximum, low);
}

// Sample per-domain utilization every ~16 ms without extra timers.
static void updateDvfs(uint64_t now)
{
    if (!dvfsEnabled) return;
    // Expiry is checked before the sample gate, including the first wake
    // after a long idle period. Do not wake a core just to cancel the hint.
    if (displayOn && touchBudget.update(native_touch_dispatch_state[6], now, touchTicks)) {
        ++marble_cpu_policy12[touchBudget.active() ? 21 : 22];
        if (touchBudget.active()) {
            quiet17.reset();
            quiet = false;
            for (unsigned d = 0; d < 3; ++d) {
                domains17[d].reset();
                atFloor[d] = false;
                voteForDomain(d);
            }
            setL3State(dvfsPolicy.l3Mid() ? l3TouchState : l3Maximum, dvfsPolicy.l3Mid());
        }
    }
    const bool render = displayOn && rendering(now);
    const uint64_t period = quiet && !render ? 2 * dvfsSampleTicks : dvfsSampleTicks;
    if (!marbleActiveSampleDue(now, dvfsLastSample, period)) return;
    unsigned totalBusy = 0;
    unsigned domainBusiest[3] = {};
    unsigned overallBusiest = 0;
    const uint64_t span = (dvfsLastSample && now > dvfsLastSample) ? (now - dvfsLastSample) : 0;
    for (unsigned cpu = 0; cpu < 8; ++cpu) {
        if (!idlePolicy.owns(cpu)) continue;
        const uint64_t elapsed = idleElapsed[cpu] + (idleSince[cpu] ? now - idleSince[cpu] : 0);
        if (span) {
            const uint64_t delta = elapsed >= dvfsPreviousIdle[cpu] ? (elapsed - dvfsPreviousIdle[cpu]) : 0;
            const unsigned busy = delta >= span ? 0 : unsigned((span - delta) * 100 / span);
            totalBusy += busy;
            const unsigned dom = idlePolicy.domain(cpu);
            if (busy > domainBusiest[dom]) domainBusiest[dom] = busy;
            if (busy > overallBusiest) overallBusiest = busy;
        }
        dvfsPreviousIdle[cpu] = elapsed;
    }
    if (span) {
        const bool interactive = touchBudget.active() || render;
        const bool wasQuiet = quiet;
        quiet = quiet17.update(span, quietTicks, overallBusiest, totalBusy, !displayOn || interactive);
        if (quiet && !wasQuiet) ++quietEntries;
        for (unsigned d = 0; d < 3; ++d) {
            if (displayOn) dvfsPolicy.updateDomain(d, domainBusiest[d]);
            else background.update(d, domainBusiest[d]);
            atFloor[d] = domains17[d].update(domainBusiest[d], interactive);
            voteForDomain(d);
        }
        if (displayOn && l3Available) {
            (void)dvfsPolicy.updateActiveL3(overallBusiest);
            const unsigned target = quiet && overallBusiest < 15 ? l3Minimum :
                dvfsPolicy.l3Mid() ? (interactive ? l3TouchState : l3MidState) : l3Maximum;
            setL3State(target, target != l3Maximum);
        }
    } else if (displayOn && l3Available && l3CurrentState == l3Minimum) {
        setL3State(l3Maximum, false);
    }
    dvfsLastSample = now;
}

// Normally the idle path has just handled this window. If all cores
// remain active, service the same governor after the TSENS votes arrive.
extern "C" { volatile uint64_t marble_dvfs_recheck[8]; }
extern "C" void marble_thermal_recheck(bool panelOff) {
    if(!__atomic_load_n(&votesReady,__ATOMIC_ACQUIRE))return;
    const bool interrupts=ml_set_interrupts_enabled(false);
    unsigned expected=0;
    if(!__atomic_compare_exchange_n(&voteLock,&expected,1u,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)){
        ml_set_interrupts_enabled(interrupts);
        ++marble_dvfs_recheck[1];return;
    }
    const uint64_t now=counterTicks();
    ++marble_dvfs_recheck[0];
    if(MarbleThermal::staleDecision(now,dvfsLastSample,dvfsSampleTicks,policySuspended,
                                    displayOn!=panelOff,dvfsEnabled)){
        auto *d=marble_dvfs_recheck;
        const uint64_t age=dvfsLastSample?now-dvfsLastSample:0;
        ++d[2+unsigned(panelOff)];
        if(age>d[4])d[4]=age;
        const unsigned before=lastRequest[2];
        updateDvfs(now);
        if(lastRequest[2]!=before)++d[5];
        if(dvfsLastSample!=now)++d[6];
        d[7]=dvfsSampleTicks;
    }
    __atomic_store_n(&voteLock,0u,__ATOMIC_RELEASE);
    ml_set_interrupts_enabled(interrupts);
}

// Existing CPU idle transitions carry the workload signal. The last idle
// CPU can release the vote immediately without scheduling a timer.
static void updateIdleL3(uint64_t now)
{
    if (displayOn || !l3Available) return;
    const bool allIdle = idlePolicy.allIdle();
    if (!allIdle && l3LastSample && now - l3LastSample < l3SampleTicks) return;
    unsigned busiest = 0;
    for (unsigned cpu = 0; cpu < 8; ++cpu) {
        if (!idlePolicy.owns(cpu)) continue;
        const uint64_t elapsed = idleElapsed[cpu] + (idleSince[cpu] ? now - idleSince[cpu] : 0);
        if (l3LastSample && now > l3LastSample) {
            const uint64_t span = now - l3LastSample;
            const uint64_t delta = elapsed - l3PreviousIdle[cpu];
            const unsigned busy = delta >= span ? 0 : unsigned((span - delta) * 100 / span);
            if (busy > busiest) busiest = busy;
        }
        l3PreviousIdle[cpu] = elapsed;
    }
    if (allIdle) setL3(true);
    else if (l3LastSample) setL3(l3Policy.update(false, busiest));
    l3LastSample = now;
    marble_cpu_l3_power[6] = allIdle ? 0 : busiest;
    marble_cpu_l3_power[7] = l3Policy.quietSamples();
}

extern "C" void native_marble_cpu_idle(unsigned physical, bool entering)
{
    if (!__atomic_load_n(&votesReady, __ATOMIC_ACQUIRE) || !idlePolicy.owns(physical)) return;
    const bool interrupts = ml_set_interrupts_enabled(false);
    while (__atomic_exchange_n(&voteLock, 1u, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    const unsigned domain = idlePolicy.domain(physical);
    const bool wasActive = (idlePolicy.active(domain) & (1u << physical)) != 0;
    const uint64_t now = counterTicks();
    if (entering && wasActive) idleSince[physical] = now;
    if (!entering && !wasActive && idleSince[physical]) {
        ++idleExits[physical];
        idleElapsed[physical] += now - idleSince[physical];
        idleSince[physical] = 0;
    }
    const bool domainTransition = idlePolicy.change(physical, entering).vote >= 0;
    // Expire the hint before issuing a wake vote after a long idle gap.
    if (entering == wasActive) updateDvfs(now);
    if (domainTransition && (configuredDomains & (1u << domain))) {
        // Govern the selected state by utilization windows. voteForDomain
        // suppresses identical writes, while a wake always restores the
        // active vote before the interrupt is handled.
        voteForDomain(domain);
        ++marble_cpu_idle_power[(entering ? 11 : 14) + domain];
    }
    marble_cpu_idle_power[2 + domain] = idlePolicy.active(domain);
    if (entering == wasActive && !displayOn) updateIdleL3(now);
    __atomic_store_n(&voteLock, 0u, __ATOMIC_RELEASE);
    ml_set_interrupts_enabled(interrupts);
}

extern "C" void native_marble_cpu_display_power(bool on)
{
    if (!__atomic_load_n(&votesReady, __ATOMIC_ACQUIRE)) return;
    const bool interrupts = ml_set_interrupts_enabled(false);
    while (__atomic_exchange_n(&voteLock, 1u, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    const bool changed = displayOn != on;
    if (changed) {
        displayOn = on;
        marble_thermal_display(on);
        marble_cpu_screen_budget[0] = on;
        l3LastSample = 0;
        dvfsLastSample = 0;
        background.reset();
        quiet17.reset();
        quiet = false;
        for (unsigned d = 0; d < 3; ++d) {
            domains17[d].reset();
            atFloor[d] = !on && !idlePolicy.active(d);
        }
        touchBudget.reset(native_touch_dispatch_state[6]);
        if (on) {
            // Wake at the bounded tier used for cold boot. Touch/render
            // activity promotes the domains and L3 on demand.
            dvfsPolicy.reset(1);
            setL3State(l3MidState, true);
        } else {
            updateIdleL3(counterTicks());
        }
        for (unsigned domain = 0; domain < 3; ++domain) {
            voteForDomain(domain);
            marble_cpu_screen_budget[4 + domain] = marble_cpu_idle_power[17 + domain];
        }
        ++marble_cpu_screen_budget[7];
    }
    __atomic_store_n(&voteLock, 0u, __ATOMIC_RELEASE);
    ml_set_interrupts_enabled(interrupts);
}

extern "C" void native_marble_cpu_l3_sleep(bool asleep)
{
    if (!__atomic_load_n(&votesReady, __ATOMIC_ACQUIRE)) return;
    const bool interrupts = ml_set_interrupts_enabled(false);
    while (__atomic_exchange_n(&voteLock, 1u, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    // Background wake keeps the retention vote. The workload sampler can
    // raise it for CPU work, and display wake restores it immediately.
    policySuspended=asleep;
    marble_thermal_sleep(asleep);
    if (asleep) {
        for(unsigned d=0;d<3;++d) __atomic_store_n(&thermalVote[d],0ull,__ATOMIC_RELEASE);
        if (dvfsEnabled) for (unsigned d = 0; d < 3; ++d) {
            atFloor[d] = true;
            voteForDomain(d);
        }
        setL3(true);
        l3LastSample = 0;
    } else if (displayOn) setL3(l3Policy.update(true, 0));
    __atomic_store_n(&voteLock, 0u, __ATOMIC_RELEASE);
    ml_set_interrupts_enabled(interrupts);
}

extern "C" void native_marble_cpu_start(void) {
    if (__atomic_load_n(&votesReady, __ATOMIC_ACQUIRE)) return;
    native_marble_boot_record(0x210,0x17d90000,0);
    auto *memory = IODeviceMemory::withRange(0x17d90000, 0x4000);
    auto *mapping = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    auto *votes = IODeviceMemory::withRange(0x17d09000, 0x1000);
    auto *voteMap = votes ? votes->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(votes);
    if (!mapping || !voteMap) {
        IOLog("MarbleCPU: EPSS mapping failed\n");
        OSSafeReleaseNULL(mapping);
        OSSafeReleaseNULL(voteMap);
        return;
    }
    native_marble_boot_record(0x211,0x17d90000,0);
    auto *base = reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
    auto *pdmem = reinterpret_cast<volatile uint32_t *>(voteMap->getVirtualAddress());
    // The third qcom,freq-domain DT cell is 4 for each EPSS domain.
    const unsigned lutCoreCount = 4;
    for (unsigned domain = 0; domain < 3; ++domain) {
        auto *registers = base + (domain + 1) * 0x400;
        native_marble_boot_record(0x212,0x17d91000+domain*0x1000+0x320,domain);
        unsigned previous = registers[0x320 / 4], selected = 0, best = 0, last = 0;
        unsigned floor = UINT32_MAX, floorState = 0, offFrequency = 0, offState = 0;
        for (unsigned index = 0; index < 40; ++index) {
            uint32_t row = registers[0x100 / 4 + index];
            unsigned frequency = row >> 30 ? (row & 255) * 19200 : 300000;
            if (index && frequency == last) break;
            last = frequency;
            if (((row >> 16) & 7) != lutCoreCount) continue;
            thermalLut[domain].khz[index]=frequency;
            if (frequency > best) {
                selected = index;
                best = frequency;
            }
            if (frequency < floor) {
                floor = frequency;
                floorState = index;
            }
            if (frequency <= 1209600 && frequency > offFrequency) {
                offFrequency = frequency;
                offState = index;
            }
        }
        if (!best) {
            IOLog("MarbleCPU: domain=%u has no normal operating point\n",domain);
            continue;
        }
        const unsigned lowTarget = best * 38 / 100;
        const unsigned midTarget = best * 72 / 100;
        unsigned lowFreq = 0, lowIdx = floorState, midFreq = 0, midIdx = selected;
        // Light targets use the marble DT silver/gold/prime frequency
        // points. Select only normal rows within the existing off cap.
        const unsigned lightTarget = domain == 0 ? 556800 : domain == 1 ? 633600 : 787200;
        unsigned lightFreq = floor, lightIdx = floorState;
        unsigned touchFreq = best, touchIdx = selected;
        last = 0;
        for (unsigned index = 0; index < 40; ++index) {
            uint32_t row = registers[0x100 / 4 + index];
            unsigned frequency = row >> 30 ? (row & 255) * 19200 : 300000;
            if (index && frequency == last) break;
            last = frequency;
            if (((row >> 16) & 7) != lutCoreCount) continue;
            if (frequency <= lightTarget && frequency <= offFrequency && frequency > lightFreq) {
                lightFreq = frequency;
                lightIdx = index;
            }
            if (frequency >= 1000000 && frequency < touchFreq) {
                touchFreq = frequency;
                touchIdx = index;
            }
            if (frequency <= lowTarget && frequency > lowFreq) { lowFreq = frequency; lowIdx = index; }
            if (frequency <= midTarget && frequency > midFreq) { midFreq = frequency; midIdx = index; }
        }
        // Match the EPSS driver's paired PDMEM and performance-state votes.
        // Start at the mid OPP (<=72%) instead of peak to avoid a cold-boot
        // thermal spike before the first TSENS sample arrives.
        const unsigned bootState = midIdx;
        native_marble_boot_record(0x213,0x17d09804+4*domain,bootState);
        pdmem[0x804 / 4 + domain] = bootState;
        native_marble_boot_record(0x214,0x17d91320+domain*0x1000,bootState);
        registers[0x320 / 4] = bootState;
        __asm__ volatile("dsb sy" ::: "memory");
        domainFrequency[domain] = best;
        domainState[domain] = registers[0x320 / 4];
        configuredDomains |= 1u << domain;
        lastRequest[domain] = bootState;
        lightState[domain] = lightIdx;
        touchState[domain] = touchFreq > lowFreq ? touchIdx : lowIdx;
        marble_cpu_policy12[domain] = lightFreq;
        marble_cpu_policy12[3 + domain] = touchFreq > lowFreq ? touchFreq : lowFreq;
        marble_cpu_policy12[6 + domain] = offFrequency ? offFrequency : floor;
        minimumState[domain] = floorState;
        lowState[domain] = lowIdx;
        midState[domain] = midIdx;
        peakState[domain] = selected;
        screenOffState[domain] = offFrequency ? offState : floorState;
        marble_cpu_screen_budget[1 + domain] = screenOffState[domain];
        marble_cpu_screen_budget[4 + domain] = domainState[domain];
        marble_cpu_idle_power[5 + domain] = floorState;
        marble_cpu_idle_power[8 + domain] = selected;
        marble_cpu_idle_power[17 + domain] = domainState[domain];
        IOLog("MarbleCPU: domain=%u state=%u->%u frequency_khz=%u low=%u(%u) mid=%u(%u) readback=%u\n",
            domain, previous, selected, best, lowIdx, lowFreq, midIdx, midFreq, registers[0x320 / 4]);
    }
    // marble-s-oss dcvs_epss.c: the L3 LUT starts at 0x100 and the
    // shared vote is at 0x90 in the same EPSS block as the CPU domains.
    native_marble_boot_record(0x215,0x17d90000,0);
    unsigned l3Index=0,l3Frequency=0,l3Previous=0,l3Floor=UINT32_MAX;
    for (unsigned index=0;index<40;++index) {
        const uint32_t row=base[0x100/4+index];
        const unsigned frequency=row>>30 ? (row&255)*19200 : 300000;
        if (index && frequency==l3Previous) break;
        l3Previous=frequency;
        if (frequency>l3Frequency) {l3Frequency=frequency;l3Index=index;}
        if (frequency && frequency < l3Floor) { l3Floor = frequency; l3Minimum = index; }
    }
    l3Maximum = l3Index;
    l3MidState = l3Minimum;
    unsigned l3MidFreq = 0, l3TouchFreq = l3Frequency;
    l3TouchState = l3Maximum;
    l3Previous = 0;
    const unsigned l3MidTarget = l3Frequency / 2;
    for (unsigned index = 0; index < 40; ++index) {
        const uint32_t row = base[0x100 / 4 + index];
        const unsigned frequency = row >> 30 ? (row & 255) * 19200 : 300000;
        if (index && frequency == l3Previous) break;
        l3Previous = frequency;
        // ukee resource 0x43458000 uses 0xd2f00 kHz for prefling.
        if (frequency >= 864000 && frequency < l3TouchFreq) {
            l3TouchState = index;
            l3TouchFreq = frequency;
        }
        if (frequency <= l3MidTarget && frequency > l3MidFreq) { l3MidFreq = frequency; l3MidState = index; }
    }
    if (l3TouchFreq < l3MidFreq) { l3TouchState = l3MidState; l3TouchFreq = l3MidFreq; }
    marble_cpu_policy12[23] = l3TouchFreq;
    l3Available = l3Frequency && l3Floor != UINT32_MAX;
    // Start the shared L3 at its measured midpoint. The old path voted the
    // maximum before the first utilization and TSENS windows, making a cold
    // boot look like a sustained interactive workload.
    l3CurrentState = l3MidState;
    marble_cpu_l3_power[0] = l3Available ? l3Floor : 0;
    marble_cpu_l3_power[1] = l3Frequency;
    marble_cpu_l3[0]=base[0x90/4];
    native_marble_boot_record(0x216,0x17d90090,l3MidState);
    base[0x90/4]=l3MidState;
    __asm__ volatile("dsb sy":::"memory");
    // Report the state actually written at cold start.  l3Index is the
    // highest discovered table entry and is only a capability marker.
    marble_cpu_l3[1]=l3MidState;marble_cpu_l3[2]=l3Frequency;marble_cpu_l3[3]=base[0x90/4];
    IOLog("MarbleCPU: L3 state=%u->%u frequency_khz=%u readback=%u\n",
        marble_cpu_l3[0],l3Index,l3Frequency,marble_cpu_l3[3]);
    const ml_topology_info_t *topology = ml_get_topology_info();
    uint32_t enabled = 0;
    for (unsigned cpu = 0; cpu < topology->num_cpus; ++cpu) {
        const unsigned physical = (topology->cpus[cpu].phys_id >> 8) & 0xff;
        if (physical == 7 && topology->cpus[cpu].cpu_id < 64)
            primeBit = 1ull << topology->cpus[cpu].cpu_id;
        if (physical < 8) enabled |= 1u << physical;
    }
    idlePolicy.configure(enabled);
    for (unsigned domain = 0; domain < 3; ++domain)
        marble_cpu_idle_power[2 + domain] = idlePolicy.active(domain);
    frequencyMap = mapping;
    voteMemoryMap = voteMap;
    frequencyRegisters = base;
    voteRegisters = pdmem;
    marble_cpu_idle_power[0] = marble_cpu_screen_budget[0] = 1;
    unsigned dvfsArg = 1;
    PE_parse_boot_argn("marble-cpu-dvfs", &dvfsArg, sizeof(dvfsArg));
    dvfsEnabled = dvfsArg != 0;
    marble_cpu_dvfs_stats[0] = dvfsEnabled;
    dvfsPolicy.reset(1);
    uint64_t frequency;
    __asm__ volatile("mrs %0,cntfrq_el0" : "=r"(frequency));
    l3SampleTicks = frequency * 64 / 1000;
    dvfsSampleTicks = frequency * 16 / 1000;
    quietTicks = frequency / 5;
    renderTicks = frequency / 4;
    touchTicks = frequency * 80 / 1000;
    touchBudget.reset(native_touch_dispatch_state[6]);
    IOLog("MarbleCPU: bright-screen DVFS=%u sample_ticks=%llu l3_mid=%u\n",
        dvfsEnabled ? 1u : 0u, dvfsSampleTicks, l3MidState);
    l3Residency.start(counterTicks(), l3Tier(l3CurrentState));
    marble_thermal_probe_start(frequency);
    __atomic_store_n(&votesReady, 1u, __ATOMIC_RELEASE);
    if (native_marble_system_sleep_configure) native_marble_system_sleep_configure();
}

extern "C" unsigned native_marble_cpu_report(char *out, unsigned cap) {
    unsigned at = snprintf(out, cap, "CPU smp=%u secondaries=%u free_pages=%u kHz=%u/%u/%u states=%u/%u/%u\n",
        armcpu_smp_requested, armcpu_smp_running, vm_page_free_count,
        domainFrequency[0], domainFrequency[1], domainFrequency[2],
        __atomic_load_n(&domainState[0], __ATOMIC_RELAXED),
        __atomic_load_n(&domainState[1], __ATOMIC_RELAXED),
        __atomic_load_n(&domainState[2], __ATOMIC_RELAXED));
    for (unsigned core = 0; core < 8 && at + 100 < cap; ++core)
        at += snprintf(out + at, cap - at, "CPU%u step=%u failure=%u psci=%d timer=%u ipi=%u\n",
            core, armcpu_smp_step[core], armcpu_smp_fail[core], armcpu_smp_psci_rc[core],
            armcpu_core_timer[core], armcpu_core_sgi[core]);
    at += snprintf(out + at, cap - at, "IPI sent=%llu received=%llu GICD_TYPER=%x\n",
        armcpu_ipi_sent, armcpu_ipi_interrupts, armcpu_gic_boot[3]);
    return at;
}

// Snapshot on demand only. Do not allocate or call IOKit under the vote lock.
extern "C" bool marble_cpu_snapshot(uint64_t out[69])
{
    if (!__atomic_load_n(&votesReady, __ATOMIC_ACQUIRE)) return false;
    const bool interrupts = ml_set_interrupts_enabled(false);
    while (__atomic_exchange_n(&voteLock, 1u, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    const uint64_t now = counterTicks();
    out[0] = now;
    __asm__ volatile("mrs %0,cntfrq_el0" : "=r"(out[1]));
    out[2] = 0;
    out[3] = displayOn;
    for (unsigned i = 0; i < 8; ++i) {
        if (idlePolicy.owns(i)) out[2] |= 1u << i;
        out[4+i] = idleElapsed[i] + (idleSince[i] ? now - idleSince[i] : 0);
        out[12+i] = idleExits[i];
    }
    for (unsigned d = 0; d < 3; ++d) {
        out[20+d] = marble_cpu_idle_power[14+d];
        out[23+d] = marble_cpu_policy12[15+d];
        out[26+d] = minTicks[d] + (minSince[d] ? now - minSince[d] : 0);
        out[29+d] = lastRequest[d];
        out[32+d] = marble_cpu_policy12[27+d];
    }
    out[35] = quietEntries;
    out[36] = quiet;
    out[37] = __atomic_load_n(&primeHints, __ATOMIC_RELAXED);
    out[38] = __atomic_load_n(&siblingHints, __ATOMIC_RELAXED);
    out[39] = l3CurrentState;
    out[40] = primeBit;
    out[41] = marble_cpu_policy12[21];
    // Words 42..46 are appended by USB for V2. V3 adds request residency,
    // not measured clock or energy. No I/O or IPI for observation.
    l3Residency.read(now, out + 47);
    out[52] = l3Miss;
    out[53] = l3Minimum; out[54] = l3MidState;
    out[55] = l3TouchState; out[56] = l3Maximum;
    out[57] = 0;
    for (unsigned d = 0; d < 3; ++d) {
        out[58+d] = mismatchPair[d];
        out[61+d] = mismatchRecovered[d];
        out[64+d] = mismatchTime[d];
        if (mismatchPending[d]) out[57] |= 1u << d;
    }
    out[67] = marble_cpu_screen_budget[7];
    out[68] = l3Available;
    __atomic_store_n(&voteLock, 0u, __ATOMIC_RELEASE);
    ml_set_interrupts_enabled(interrupts);
    return true;
}
