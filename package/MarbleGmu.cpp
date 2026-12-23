// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 register and firmware layout: MiCode marble-s-oss KGSL gen7.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include "ArmSmmu4K.h"
#include "ArmSmmu4KMmio.h"
#include "ArmSmmu4KProgram.h"
#include "AdrenoFirmware.h"
#include "AdrenoHfi.h"
#include "AdrenoHfiVotes.h"
#include "MarbleGpu.h"
#include "MarbleGpuIdlePolicy.h"
#include "MarbleGpuDcvsPolicy.h"
#include "MarbleGpuThermal.h"
extern "C" uint64_t marbleLastTouch;
extern "C" { uint64_t marbleGpuDisplayWaitAbs; }
#include <kern/clock.h>
#include <pexpert/pexpert.h>

extern "C" const uint8_t marble_gmu_firmware[];
extern "C" const uint64_t marble_gmu_firmware_size;
extern "C" { volatile uint32_t native_gpu_dcvs[15] = {0, 7}; }
extern "C" {volatile uint64_t marble_gpu_idle_power[16];extern volatile uint32_t marble_backlight_stats[8];}

namespace {
struct Registers {
    IOMemoryMap *mapping = nullptr;
    volatile uint32_t *words = nullptr;
    bool map(uint64_t physical, size_t bytes) {
        auto *memory = IODeviceMemory::withRange(physical, bytes);
        mapping = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(memory);
        words = mapping ? reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress()) : nullptr;
        return words != nullptr;
    }
    uint32_t read(unsigned offset) const { return words[offset / 4]; }
    void write(unsigned offset, uint32_t value) {
        words[offset / 4] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};
struct Memory {
    IOBufferMemoryDescriptor *descriptor = nullptr;
    IOMemoryMap *mapping = nullptr;
    uint8_t *cpu = nullptr;
    uint64_t physical = 0;
    bool allocate(size_t bytes, bool uncached = true) {
        descriptor = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous | (uncached ? kIOMapInhibitCache : 0), bytes, 0xffffff000ULL);
        if (!descriptor || descriptor->prepare() != kIOReturnSuccess) return false;
        mapping = descriptor->map(kIOMapAnywhere | (uncached ? kIOMapInhibitCache : kIOMapCopybackCache));
        if (!mapping) return false;
        cpu = reinterpret_cast<uint8_t *>(mapping->getVirtualAddress());
        addr64_t span = 0;
        physical = descriptor->getPhysicalSegment(0, &span);
        if (span < bytes) return false;
        if (uncached) {
            auto *words = reinterpret_cast<volatile uint64_t *>(cpu);
            for (size_t i = 0; i < bytes / 8; ++i) words[i] = 0;
        } else memset(cpu, 0, bytes);
        return true;
    }
};
struct Gmu {
    Registers core, rscc, pdc, gpu, smmu, database, clocks;
    Memory cache, scratch, tables;
    ArmSmmu4KIo smmuIo = {};
    ArmSmmu4KMmio smmuMmio = {};
    ArmSmmu4KProgramResult programmed = {};
    AdrenoHfi hfi = {};
    unsigned bank = 0, slot = 0;
    unsigned offset(uint32_t word) const { return word * 4 - 0x68000; }
    uint32_t read(uint32_t word) const { return core.read(offset(word)); }
    void write(uint32_t word, uint32_t value) { core.write(offset(word), value); }
    static int notify(void *cookie) {
        static_cast<Gmu *>(cookie)->write(0x1f994, 1);
        return 0;
    }
    struct Resource { const uint8_t *data = nullptr; unsigned bytes = 0; uint32_t address = 0; };
    Resource resource(const char *name) const {
        auto *db = reinterpret_cast<const uint8_t *>(database.mapping->getVirtualAddress());
        auto u16 = [](const uint8_t *p) { return unsigned(p[0]) | unsigned(p[1]) << 8; };
        auto u32 = [](const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
        if (u32(db + 4) != 0x0c0330db) return {};
        for (unsigned group = 0; group < 8; ++group) {
            const uint8_t *header = db + 8 + group * 16;
            unsigned entries = 144 + u16(header + 2), aux = 144 + u16(header + 4), count = u16(header + 6);
            if (entries + count * 24 > 0x20000) return {};
            for (unsigned index = 0; index < count; ++index) {
                const uint8_t *entry = db + entries + index * 24;
                if (strncmp(reinterpret_cast<const char *>(entry), name, 8)) continue;
                unsigned bytes = u16(entry + 20), offset = aux + u16(entry + 22);
                if (offset + bytes > 0x20000) return {};
                return {db + offset, bytes, u32(entry + 16)};
            }
        }
        return {};
    }
    int exchange(unsigned command, const uint32_t *payload, size_t words,uint32_t *firmwareError=nullptr,bool quick=false) {
        uint32_t header = 0, error = 0, reply[16] = {};
        size_t replyWords = 0;
        auto status = AdrenoHfiSend(&hfi, command, payload, words, &header);
        if (status) return -5;
        unsigned elapsed = 0,fastPolls=quick?100:0;
        for (; elapsed < 100;) {
            // Match KGSL's inline reply path: acknowledge MSGQ before consuming it.
            write(0x1f991, 1);
            status = AdrenoHfiPoll(&hfi, reply, 16, &replyWords, &error);
            if (status != AdrenoHfiEmpty) break;
            // Runtime wake votes normally acknowledge within microseconds.
            // Keep them inside a 1 ms polling window before the sleep path;
            // startup and slow firmware retain the existing sleep budget.
            if(fastPolls) {--fastPolls;IODelay(10);}
            else {++elapsed;IOSleep(1);}
        }
        if (!quick || status || error)
            IOLog("MarbleGPU: HFI command=%u header=%x status=%u error=%x reply_words=%lu elapsed=%u skipped=%x/%x/%x\n",
                command, header, status, error, replyWords, elapsed, hfi.skipped_header, hfi.skipped_ret, hfi.skipped_code);
        if(firmwareError)*firmwareError=error;
        if (status) {
            volatile uint32_t *queues = hfi.shared;
            IOLog("MarbleGPU: HFI timeout queues cmd=%u/%u reply=%u/%u debug=%u/%u AO=%x CM3=%x init=%x HFI=%x FSR=%x\n",
                queues[16], queues[17], queues[28], queues[29], queues[40], queues[41],
                read(0x23b05), read(0x1f992), read(0x1f81c), read(0x1f980),
                smmu.read(programmed.context_offset + 0x58));
            unsigned debugRead = queues[40], debugWrite = queues[41];
            for (unsigned at = debugRead; at != debugWrite && at - debugRead < 32; at = (at + 4) & 1023)
                IOLog("MarbleGPU: HFI debug[%u]=%08x %08x %08x %08x\n", at,
                    queues[3072 + at], queues[3072 + ((at + 1) & 1023)],
                    queues[3072 + ((at + 2) & 1023)], queues[3072 + ((at + 3) & 1023)]);
        }
        return status ? -5 : 0;
    }
    int performance() {
        native_marble_gpu_checkpoint(MarbleGpuVotes);
        if (!database.map(0x80860000, 0x20000)) return -12;
        Resource gfx = resource("gfx.lvl"), mx = resource("mx.lvl"), cx = resource("cx.lvl");
        IOLog("MarbleGPU: ARC gfx=%x/%u mx=%x/%u cx=%x/%u\n",
            gfx.address, gfx.bytes, mx.address, mx.bytes, cx.address, cx.bytes);
        const uint32_t gpuHz[] = {0, 220000000, 285000000, 324000000, 364000000, 439000000, 515000000, 580000000};
        const uint32_t gpuLevels[] = {0, 0x30, 0x38, 0x40, 0x50, 0x60, 0x80, 0x90};
        const uint32_t dependentCx[] = {0, 0x40, 0x40, 0x40, 0x80, 0x80, 0x80, 0xc0};
        const uint32_t gmuHz[] = {0, 200000000, 500000000}, gmuLevels[] = {0, 0x40, 0x80};
        uint32_t gpuVotes[8], gmuVotes[3];
        if (AdrenoHfiArcVotes(gpuLevels, 8, gfx.data, gfx.bytes, mx.data, mx.bytes, gpuVotes, 8) ||
            AdrenoHfiArcVotes(gmuLevels, 3, cx.data, cx.bytes, mx.data, mx.bytes, gmuVotes, 3)) return -22;
        uint32_t payload[58] = {8, 3};
        for (unsigned i = 0; i < 8; ++i) {
            payload[2 + i * 3] = gpuVotes[i];
            unsigned index = 0;
            for (; index < cx.bytes / 2; ++index) {
                unsigned level = unsigned(cx.data[index * 2]) | unsigned(cx.data[index * 2 + 1]) << 8;
                if (level >= dependentCx[i]) break;
            }
            if (index == cx.bytes / 2) return -22;
            payload[3 + i * 3] = index;
            payload[4 + i * 3] = gpuHz[i] / 1000;
        }
        for (unsigned i = 0; i < 3; ++i) {
            payload[50 + i * 2] = gmuVotes[i];
            payload[51 + i * 2] = gmuHz[i] / 1000;
        }
        int result = exchange(4, payload, 58);
        if (result) return result;
        return bandwidth();
    }
    int bandwidth() {
        Resource resources[] = {resource("SH0"), resource("MC0"), resource("ACV"), resource("CN0")};
        AdrenoHfiBcm buses[4] = {};
        const unsigned widths[] = {16, 4, 0, 4};
        for (unsigned i = 0; i < 4; ++i) {
            buses[i].address = resources[i].address;
            buses[i].buswidth = widths[i];
            buses[i].fixed = i == 2;
            if (!buses[i].address || AdrenoHfiBcmAux(&buses[i], resources[i].data, resources[i].bytes)) return -22;
            IOLog("MarbleGPU: BCM=%u address=%x unit=%u width=%u vcd=%u\n", i,
                buses[i].address, buses[i].unit, buses[i].width, buses[i].vcd);
        }
        const uint32_t rates[] = {0, 0xbebc2, 0x1ae1b6, 0x209a8e, 0x28973c, 0x2dc6c0,
            0x5caf6a, 0x65ce03, 0x7cb163, 0xa3140c, 0xbe7f17, 0xc7acf1};
        uint32_t payload[159] = {12, 1, 3, 1, 0};
        auto vote = [](const AdrenoHfiBcm &bus, uint32_t rate, bool commit) {
            uint64_t peak = bus.fixed ? (rate ? 8 : 0) :
                uint64_t(rate) * bus.width / bus.buswidth * 1000 / bus.unit;
            if (rate && !peak) peak = 1;
            if (peak > 0x3fff) peak = 0x3fff;
            return (commit ? 1U << 30 : 0) | (rate ? 1U << 29 : 0) | uint32_t(peak);
        };
        payload[5] = buses[3].address;
        payload[11] = vote(buses[3], 0, true);
        payload[17] = vote(buses[3], 100, true);
        for (unsigned j = 0; j < 3; ++j) {
            payload[23 + j] = buses[j].address;
            bool commit = j == 2 || buses[j].vcd != buses[j + 1].vcd;
            if (commit) payload[4] |= 1U << j;
            for (unsigned i = 0; i < 12; ++i) payload[31 + i * 8 + j] = vote(buses[j], rates[i], commit);
        }
        int result = exchange(3, payload, 159);
        if (result) return result;
        const uint32_t handle = 0;
        result = exchange(14, &handle, 1);
        if (result) return result;
        return powerGpu();
    }
    int powerGpu() {
        native_marble_gpu_checkpoint(MarbleGpuGx);
        // KGSL gen7: blocking DCVS vote, OOB GPU request, then HFI START.
        const uint32_t vote[] = {1, 7, 11}; // DT pwrlevel 0: 580 MHz and DDR table level 11.
        int result = exchange(30, vote, 3);
        if (result) return result;
        IOLog("MarbleGPU: performance gpu_hz=580000000 bandwidth_index=11\n");
        write(0x1f994, 1U << 30);
        unsigned elapsed = 0;
        for (; elapsed < 100 && !(read(0x1f992) & (1U << 31)); ++elapsed) IOSleep(1);
        uint32_t response = read(0x1f992), power = read(0x1f8d0), state = read(0x1f8ec);
        IOLog("MarbleGPU: GX OOB response=%x power=%x state=%x elapsed=%u\n",
            response, power, state, elapsed);
        write(0x1f991, 1U << 31);
        if (elapsed == 100 || (power & 3)) {
            write(0x1f994, 1U << 31);
            return -110;
        }
        result = exchange(10, nullptr, 0);
        if (!result) IOLog("MarbleGPU: GX RBBM status=%x secure=%x\n",
            gpu.read(0x210 * 4), gpu.read(0xf400 * 4));
        // Hold the GPU OOB vote while the command processor is being brought up.
        return result;
    }
    int mapMemory() {
        if (!smmu.map(0x3da0000, 0x40000)) return -12;
        uint32_t id0 = smmu.read(0x20), id1 = smmu.read(0x24), id2 = smmu.read(0x28);
        unsigned banks = id1 & 255, slots = id0 & 255;
        unsigned page = (id1 & (1U << 31)) ? 0x10000 : 0x1000;
        unsigned contextBase = page << (((id1 >> 28) & 7) + 1);
        IOLog("MarbleGPU: SMMU banks=%u slots=%u context_base=%x\n", banks, slots, contextBase);
        // Reuse a route for the stopped GMU, or select an unused hardware slot.
        bool found = false;
        for (unsigned i = 0; i < slots; ++i) {
            uint32_t match = smmu.read(0x800 + i * 4);
            if (match & (1U << 31)) IOLog("MarbleGPU: inherited route=%u SMR=%x S2CR=%x\n",
                i, match, smmu.read(0xc00 + i * 4));
            if ((match & 0x8000ffffU) == 0x80000005U) {
                slot = i;
                bank = smmu.read(0xc00 + i * 4) & 255;
                found = true;
                smmu.write(0xc00 + slot * 4, 2U << 16);
                smmu.write(contextBase + bank * page, 0);
                break;
            }
        }
        if (!found) {
            for (slot = 0; slot < slots; ++slot)
                if (!(smmu.read(0x800 + slot * 4) & (1U << 31))) break;
            if (slot == slots) { IOLog("MarbleGPU: SMMU stream slots occupied\n"); return -28; }
            for (bank = banks; bank > 0; --bank) {
                if (smmu.read(contextBase + (bank - 1) * page) & 1) continue;
                bool routed = false;
                for (unsigned i = 0; i < slots; ++i) {
                    uint32_t match = smmu.read(0x800 + i * 4), route = smmu.read(0xc00 + i * 4);
                    if ((match & (1U << 31)) && !(route & (3U << 16)) && (route & 255) == bank - 1) routed = true;
                }
                if (!routed) break;
            }
            if (!bank) { IOLog("MarbleGPU: SMMU context banks occupied\n"); return -28; }
            --bank;
        }
        if (!cache.allocate(0xffc000) || !scratch.allocate(0x13000) || !tables.allocate(32 * 4096, false)) return -12;
        static const unsigned outputBits[] = {32, 36, 40, 42, 44, 48};
        unsigned output = (id2 >> 4) & 15;
        if (output >= 6) return -22;
        ArmSmmu4KConfig config = {32, outputBits[output], tables.physical, 8192};
        const ArmSmmu4KRange ranges[] = {
            {0x4000, cache.physical, 0xffc000, 15, 0, 2},
            {0x60000000, scratch.physical, 0xc000, 3, 0, 2},
            {0x60400000, scratch.physical + 0xc000, 0x7000, 3, 0, 2}
        };
        ArmSmmu4KResult built = {};
        auto result = ArmSmmu4KBuild(&config, ranges, 3,
            reinterpret_cast<uint64_t *>(tables.cpu), 32, &built);
        IOLog("MarbleGPU: GMU tables status=%u pages=%lu root=%llx bank=%u slot=%u\n",
            result, built.table_pages, built.root_physical, bank, slot);
        if (result) return -22;
        uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        size_t line = 4U << ((ctr >> 16) & 15);
        for (uintptr_t at = reinterpret_cast<uintptr_t>(tables.cpu);
             at < reinterpret_cast<uintptr_t>(tables.cpu) + built.table_pages * 4096; at += line)
            __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
        __asm__ volatile("dsb sy" ::: "memory");
        smmuMmio = {reinterpret_cast<volatile unsigned char *>(smmu.words), 0x40000};
        if (ArmSmmu4KBindMmio(&smmuMmio, &smmuIo)) return -22;
        ArmSmmu4KContextConfig context = {&config, nullptr, &built, nullptr,
            id0, id2, bank + 1, 0, 0, 0};
        __asm__ volatile("dsb sy" ::: "memory");
        result = ArmSmmu4KProgramDisabledContext(&smmuIo, bank, &context, 10000, &programmed);
        IOLog("MarbleGPU: GMU SMMU status=%u phase=%u context=%llx SCTLR=%x TTBR=%llx\n",
            result, programmed.phase, programmed.context_offset, programmed.readback.sctlr, programmed.readback.ttbr0);
        if (result) return -5;
        // The live DT masks SID bit 10 for privileged and unprivileged GMU accesses.
        smmu.write(0xc00 + slot * 4, bank);
        smmu.write(0x800 + slot * 4, 0x84000005);
        IOLog("MarbleGPU: GMU route SMR=%x S2CR=%x\n", smmu.read(0x800 + slot * 4), smmu.read(0xc00 + slot * 4));
        return 0;
    }
    int loadFirmware() {
        const AdrenoFirmwareRegion regions[] = {{0, 0x4000, 1}, {0x4000, 0xffc000, 2}, {0x10004000, 0x4000, 3}};
        AdrenoFirmwareBlock blocks[32];
        size_t count = 0;
        auto plan = AdrenoFirmwarePlanGmu(marble_gmu_firmware, marble_gmu_firmware_size,
            regions, 3, blocks, 32, &count);
        if (plan) return -22;
        for (size_t i = 0; i < count; ++i) {
            const auto &block = blocks[i];
            for (unsigned at = 0; at < block.bytes; at += 4) {
                uint32_t value;
                memcpy(&value, marble_gmu_firmware + block.payload_offset + at, 4);
                if (block.region_identifier == 2)
                    *reinterpret_cast<volatile uint32_t *>(cache.cpu + block.address - 0x4000 + at) = value;
                else write((block.region_identifier == 1 ? 0x1b400 : 0x1c400) +
                    ((block.address - (block.region_identifier == 1 ? 0 : 0x10004000)) + at) / 4, value);
            }
        }
        __asm__ volatile("dsb sy" ::: "memory");
        for (size_t i = 0; i < count; ++i) {
            const auto &block = blocks[i];
            for (unsigned at = 0; at < block.bytes; at += 4) {
                uint32_t expected;
                memcpy(&expected, marble_gmu_firmware + block.payload_offset + at, 4);
                uint32_t observed = block.region_identifier == 2 ?
                    *reinterpret_cast<volatile uint32_t *>(cache.cpu + block.address - 0x4000 + at) :
                    read((block.region_identifier == 1 ? 0x1b400 : 0x1c400) +
                        ((block.address - (block.region_identifier == 1 ? 0 : 0x10004000)) + at) / 4);
                if (observed != expected) return -5;
            }
        }
        IOLog("MarbleGPU: GMU firmware blocks=%lu bytes=%llu version=%x readback=passed\n",
            count, marble_gmu_firmware_size, read(0x1d3f8));
        return 0;
    }
    int start() {
        if (!core.map(0x3d68000, 0x37000) || !rscc.map(0x3d50000, 0x10000) ||
            !pdc.map(0xb290000, 0x10000) || !gpu.map(0x3d00000, 0x40000)) return -12;
        write(0x1f800, 1);
        IODelay(100);
        // CORE_FW_START requires GX off, including after a runtime kernel return.
        if (!clocks.map(0x3d90000, 0xa000)) return -12;
        uint32_t gxControl = clocks.read(0x905c);
        clocks.write(0x905c, (gxControl & ~6U) | 1U);
        unsigned gxElapsed = 0;
        for (; gxElapsed < 100 && !(clocks.read(0x9060) & (1U << 15)); ++gxElapsed) IOSleep(1);
        IOLog("MarbleGPU: GX cold state control=%x/%x status=%x power=%x elapsed=%u\n",
            gxControl, clocks.read(0x905c), clocks.read(0x9060), read(0x1f8d0), gxElapsed);
        if (gxElapsed == 100) return -110;
        clocks.write(0x9504, clocks.read(0x9504) | 1U);
        native_marble_gpu_checkpoint(MarbleGpuGmuMemory);
        int result = mapMemory();
        if (result) return result;
        const uint32_t setup[][2] = {
            {0x4, 1U << 24}, {0xb, 1}, {0xe, 0}, {0xd, 0},
            {0x10, 0}, {0xf, 0}, {0x12, 0x80000000}, {0x11, 0},
            {0x100, 0}, {0x8, 0x4520}, {0x9, 0x4510}, {0xa, 0x4514}
        };
        for (const auto &entry:setup) rscc.write(entry[0] * 4, entry[1]);
        const uint32_t sequence[] = {0xeaaae5a0, 0xe1a1ebab, 0xa2e0a581, 0xecac82e2, 0x0020edad};
        for (unsigned i = 0; i < 5; ++i) rscc.write((0x180 + i) * 4, sequence[i]);
        pdc.write(0x1148 * 4, 0);
        pdc.write(0x1140 * 4, 0x80000001);
        native_marble_gpu_checkpoint(MarbleGpuGmuFirmware);
        result = loadFirmware();
        if (result) return result;
        if (AdrenoHfiInitializeStopped(&hfi, reinterpret_cast<volatile uint32_t *>(scratch.cpu + 0x8000),
            0x4000, 0x60008000, this, notify)) return -22;
        write(0x1f8f1, 1);
        write(0x1f8f0, 1);
        write(0x1f81c, 0);
        write(0x1f801, 2);
        write(0x1f985, 0x60008000);
        write(0x1f984, 1);
        write(0x23b11, 0x80c808a0);
        write(0x1f82d, 0x4052);
        for (unsigned i = 0; i < 4; ++i) gpu.write((0x3c03 + i) * 4, 0x71620);
        gpu.write(0x3c45 * 4, 0);
        write(0x1f9ce, 0);
        write(0x1f9cf, 0x07030200);
        write(0x1f9cd, 0x60004003);
        write(0x1f40f, 1);
        write(0x1f400, 1);
        write(0x1f401, 1);
        // Runtime polls replies; keep host IRQs masked and clear retained status.
        write(0x1f993, UINT32_MAX);
        write(0x23b06, UINT32_MAX);
        write(0x1f991, UINT32_MAX);
        write(0x23b04, UINT32_MAX);
        IOLog("MarbleGPU: HFI interrupt lifecycle v1 AO=%x CM3=%x\n",
            read(0x23b05), read(0x1f992));
        native_marble_gpu_checkpoint(MarbleGpuGmuBoot);
        write(0x1f800, 0);
        unsigned elapsed = 0;
        for (; elapsed < 100 && (read(0x1f81c) & 0x1ff) != 0x100; ++elapsed) IOSleep(1);
        IOLog("MarbleGPU: GMU init=%x elapsed=%u AO=%x CM3=%x FSR=%x\n", read(0x1f81c),
            elapsed, read(0x23b05), read(0x1f992), smmu.read(programmed.context_offset + 0x58));
        if (elapsed == 100) { write(0x1f800, 1); return -110; }
        native_marble_gpu_checkpoint(MarbleGpuHfi);
        write(0x1f986, 1);
        for (elapsed = 0; elapsed < 100 && !(read(0x1f980) & 1); ++elapsed) IOSleep(1);
        IOLog("MarbleGPU: HFI status=%x elapsed=%u\n", read(0x1f980), elapsed);
        if (elapsed == 100) { write(0x1f800, 1); return -110; }
        return performance();
    }
};
Gmu *device;
bool ready;
bool activeIdleEnabled = true;
uint64_t lastActiveSubmitUs;
// The submission lock serializes reads of the Gen7 GMU XO busy counter.
struct GpuDcvs {
    uint64_t lastTicks, lastUs, lastWork, wakeUntil, runNs;
    uint64_t busy[3], span[3], work[3], kept[16];
    unsigned pos, keep, activeMask, hold;
    bool submitted;
    ShengGpuDcvsState state;
    Registers tm, srot;
    int32_t gpuMc = SHENG_GPU_THERMAL_NONE;
    void sampleTemperature() {
        if (!tm.words || !srot.words) return;
        const int32_t mc = MarbleGpuThermal::hottest(srot.read(4),
            [this](unsigned offset) { return tm.read(offset); });
        if (mc != SHENG_GPU_THERMAL_NONE) gpuMc = mc;
    }
    unsigned limited(unsigned want) const {
        if (state.cooling) return 1;
        return state.warm_cap && want > state.warm_cap ? state.warm_cap : want;
    }
    uint64_t ticks() const {
        const uint32_t hi=device->read(0x1f845);
        uint32_t lo=device->read(0x1f844);
        const uint32_t hi2=device->read(0x1f845);
        if (hi!=hi2) lo=device->read(0x1f844);
        return (uint64_t(hi2)<<32)|lo;
    }
    unsigned decide(uint64_t now, unsigned cur, bool submit, bool panel, uint64_t pending) {
        submitted |= submit;
        const uint64_t at=mach_absolute_time();
        auto age=[at](const uint64_t *p)->uint64_t {
            const uint64_t then=__atomic_load_n(p,__ATOMIC_ACQUIRE);
            if (!then || then>at) return UINT64_MAX;
            uint64_t ns=0;absolutetime_to_nanoseconds(at-then,&ns);return ns;
        };
        const uint64_t waitAge=age(&marbleGpuDisplayWaitAbs);
        const bool touch=age(&marbleLastTouch)<150000000ull;
        if (submit && (!lastWork || now-lastWork>=80000)) wakeUntil=now+50000;
        if (submit || pending) lastWork=now;
        const bool active=submit || pending;
        const bool boost=active && (touch || now<wakeUntil || waitAge<=250000000ull || pending>=2);
        if (!panel && !active) {lastUs=0;return 1;}
        if (!lastUs || now<=lastUs || now-lastUs>1000000ull) {
            lastUs=now;lastTicks=ticks();runNs=0;activeMask=0;
            for(unsigned i=0;i<3;++i)busy[i]=span[i]=work[i]=0;
            for(unsigned i=0;i<16;++i)kept[i]=0;
            sampleTemperature();
            ShengGpuDcvsInput initial{};
            initial.cur = active ? unsigned(SHENG_GPU_TOP) : cur;
            initial.sum_ns = 1;
            initial.gpu_mc = gpuMc;
            const auto cfg = sheng_gpu_dcvs_make_config(1,1,80,true,95,5);
            return sheng_gpu_dcvs_decide(&cfg,&initial,&state).want;
        }
        if (now-lastUs<16000) return limited(boost?unsigned(SHENG_GPU_TOP):cur);
        sampleTemperature();
        const uint64_t t=ticks(),ns=(now-lastUs)*1000ull;
        uint64_t busyNs=t>=lastTicks && t-lastTicks<=19200000ull?(t-lastTicks)*625/12:ns;
        if (busyNs>ns) busyNs=ns;
        lastTicks=t;lastUs=now;
        const bool busyNow=busyNs*100>=ns || pending || submitted;
        const bool busyActive=busyNs*100>=ns*3 || pending || submitted;
        submitted=false;
        busy[pos]=busyNs;span[pos]=ns;work[pos]=busyNs*sheng_gpu_mhz[cur];pos=(pos+1)%3;
        activeMask=((activeMask<<1)|unsigned(busyNow))&7u;
        const uint64_t sumNs=span[0]+span[1]+span[2],sumBusy=busy[0]+busy[1]+busy[2];
        const uint64_t need=(work[0]+work[1]+work[2])*2/sumNs;
        kept[keep]=need;keep=(keep+1)%16;
        uint64_t peak=0;for(auto v:kept)if(v>peak)peak=v;
        runNs=busyNs*100>=ns*95?runNs+ns:0;
        const auto base=sheng_gpu_dcvs_make_config(1,1,80,true,95,5);
        auto cfg=sheng_gpu_dcvs_effective_config(&base,SHENG_GPU_PM_AUTO,false,0);
        const ShengGpuDcvsInput in={cur,hold,activeMask,busyNow,busyActive,sumBusy,sumNs,
            need,peak,runNs,(now-lastWork)*1000ull,waitAge,touch,now<wakeUntil,gpuMc};
        const auto decision=sheng_gpu_dcvs_decide(&cfg,&in,&state);
        const unsigned want=limited(boost?unsigned(SHENG_GPU_TOP):decision.want);
        if(want!=cur){hold=want>cur;state.down=0;}
        return want;
    }
};
GpuDcvs dcvs{};
MarbleGpuIdlePolicy idlePolicy;
uint64_t runtimeMicros() {
    clock_sec_t seconds=0;clock_usec_t micros=0;
    clock_get_system_microtime(&seconds,&micros);
    return uint64_t(seconds)*1000000+micros;
}
}
extern "C" volatile uint64_t marble_gpu_boost_active = 0;
extern "C" volatile uint64_t marble_gpu_last_submit_us = 0;
// Invoked under NativeAdrenoPublish's submission lock on a thread. The
// periodic completion pass supplies the live outstanding-job count; a submit
// requests its high vote before dispatch touches the command processor.
extern "C" IOReturn native_marble_gpu_power_activity(bool mayIdle,uint64_t pending) {
    if (!native_marble_gmu_ready() || !device) return kIOReturnNotReady;
    // Treat an unpublished backlight as lit. With active scaling enabled,
    // 80 ms without outstanding work qualifies a lit screen for idle.
    // The policy also adjusts the active level from measured GPU load.
    const bool panelOn = __atomic_load_n(&marble_backlight_stats[0], __ATOMIC_ACQUIRE) != 3 ||
        __atomic_load_n(&marble_backlight_stats[7], __ATOMIC_ACQUIRE) != 0;
    const uint64_t nowUs = runtimeMicros();
    if (!mayIdle) __atomic_store_n(&marble_gpu_last_submit_us,nowUs,__ATOMIC_RELEASE);
    if (!mayIdle || pending) lastActiveSubmitUs=nowUs;
    const bool screenIdle=activeIdleEnabled && panelOn && !pending && lastActiveSubmitUs &&
        nowUs>=lastActiveSubmitUs && nowUs-lastActiveSubmitUs>=80000ull;
    marble_gpu_idle_power[0]=1;marble_gpu_idle_power[9]=panelOn;
    marble_gpu_idle_power[10]=pending;
    const bool idle=mayIdle && !pending && (!panelOn || screenIdle);
    static const uint32_t kGpuHzTable[8]={0,220000000,285000000,324000000,364000000,439000000,515000000,580000000};
    auto applyVote=[](unsigned level,unsigned bandwidth)->int {
        ++marble_gpu_idle_power[level==1?2:3];
        const uint64_t began=runtimeMicros();
        const uint32_t vote[]={1,level,bandwidth};uint32_t firmwareError=0;
        int result=device->exchange(30,vote,3,&firmwareError,true);
        if(!result && firmwareError)result=-5;
        const uint64_t elapsed=runtimeMicros()-began;
        marble_gpu_idle_power[6]=elapsed;
        if(elapsed>marble_gpu_idle_power[7])marble_gpu_idle_power[7]=elapsed;
        marble_gpu_idle_power[5]=uint32_t(result);marble_gpu_idle_power[12]=firmwareError;
        if(result) {++marble_gpu_idle_power[4];++native_gpu_dcvs[3];}
        else {
            native_gpu_dcvs[1]=level;++native_gpu_dcvs[2];
            marble_gpu_idle_power[8]=bandwidth;
            marble_gpu_idle_power[11]=level<8?kGpuHzTable[level]:580000000;
        }
        return result;
    };
    // HFI indices from marble_live.dts qcom,gpu-pwrlevels, in ascending OPP order.
    static constexpr unsigned bw[]={0,2,2,2,3,6,6,11};
    const unsigned want=activeIdleEnabled ?
        dcvs.decide(nowUs,idlePolicy.currentLevel(),!mayIdle,panelOn,pending) :
        (idle?1u:7u);
    __atomic_store_n(&marble_gpu_boost_active,want==7?1ULL:0ULL,__ATOMIC_RELEASE);
    const int status=idlePolicy.setTarget(want,bw[want],applyVote);
    marble_gpu_idle_power[1]=idlePolicy.lowConfirmed();
    marble_gpu_idle_power[13]=idlePolicy.needsRestore();
    marble_gpu_idle_power[14]=idlePolicy.idleDisabled();
    return status?kIOReturnIOError:kIOReturnSuccess;
}
extern "C" bool native_marble_gmu_ready(void) {
    return __atomic_load_n(&ready, __ATOMIC_ACQUIRE);
}
extern "C" int native_marble_gmu_read(uint32_t reg, uint32_t *value) {
    if (!device || !device->core.words || !value || reg < 0x1a000 || (uint64_t(reg) * 4 - 0x68000) >= 0x37000)
        return -22;
    *value = device->read(reg);
    return 0;
}
extern "C" int native_marble_gmu_write(uint32_t reg, uint32_t value) {
    if (!device || !device->core.words || reg < 0x1a000 || (uint64_t(reg) * 4 - 0x68000) >= 0x37000)
        return -22;
    device->write(reg, value);
    return 0;
}
extern "C" void native_marble_gmu_stop(void) {
    __atomic_store_n(&ready, false, __ATOMIC_RELEASE);
    if (device && device->core.words) {
        device->write(0x1f800, 1);
        IODelay(100);
    }
}
extern "C" int native_marble_gmu_load(void) {
    // Context tables and firmware buffers remain mapped while the GMU owns them.
    if (device) return -16;
    unsigned activeIdleArg = 1;
    PE_parse_boot_argn("marble-gpu-active-idle", &activeIdleArg, sizeof(activeIdleArg));
    activeIdleEnabled = activeIdleArg != 0;
    lastActiveSubmitUs = 0;
    device = new Gmu;
    int status = device ? device->start() : -12;
    if (!status && activeIdleEnabled) {
        dcvs.tm.map(MarbleGpuThermal::tm, 0x1000);
        dcvs.srot.map(MarbleGpuThermal::srot, 0x1000);
        device->write(0x23b0e,0xff000000u);
        device->write(0x1f841,(device->read(0x1f841)&~0xffu)|(1u<<5));
        device->write(0x1f840,1u);
    }
    __atomic_store_n(&ready, status == 0, __ATOMIC_RELEASE);
    native_gpu_dcvs[0] = status == 0;
    return status;
}
