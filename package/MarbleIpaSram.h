#pragma once
#include <stddef.h>
#include <stdint.h>

// IPA 5.1 only, unrestricted SRAM. The two words BEFORE each region are
// reserved by ipa_5_1_mem_part. Do not initialize uC RAM or table contents here.
static inline int marble_ipa_sram_guards(volatile uint32_t *ram, size_t bytes,
                                         uint32_t flavor, uint32_t shared, int install)
{
    static const uint16_t starts[] = {
        0x1288,0x1308,0x1388,0x1408,0x1488,0x1528,0x15c8,0x1668,
        0x1708,0x1b40,0x2868,0x3898,0x4ee8
    };
    if (!ram || ((uintptr_t)ram & 3) || bytes!=0x5000 ||
        flavor!=0x10141024 || shared!=0xa00) return -1;
    for (unsigned i=0;i<sizeof starts/sizeof *starts;++i) {
        unsigned word=starts[i]/4;
        for (unsigned k=2;k;k--) {
            if (install) ram[word-k]=0xdeadbeef;
            if (ram[word-k]!=0xdeadbeef) return (int)((word-k)*4);
        }
    }
    return 0;
}
