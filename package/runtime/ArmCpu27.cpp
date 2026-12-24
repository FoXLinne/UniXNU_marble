// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../../shared/sources/ArmCpu/ArmCpu.cpp"

// AppleARMPlatform on 24B119 also sends an IPI by physical MPIDR.
extern "C" __attribute__((used)) void armcpu_signal_mpidr(unsigned physical)
{
    const int logical = ml_get_cpu_number(physical);
    if (logical < 0 || logical >= ARMCPU_SMP_SLOTS || (physical & 0xff) >= 16)
        panic("ArmCpu: invalid physical IPI target %x", physical);
    const uint64_t aff = physical;
    const uint64_t sgi = ((aff & 0xff0000) << 16) | ((aff & 0xff00) << 8) | (1ULL << (aff & 0xff));
    armcpu_ipi_sent = armcpu_ipi_sent + 1;
    if (gSpiIpi) {
        spiIpiSend(gDist, static_cast<uint32_t>(logical));
        return;
    }
    __asm__ volatile ("dsb ishst\n\tmsr icc_sgi1r_el1, %0\n\tisb" :: "r" (sgi) : "memory");
}
