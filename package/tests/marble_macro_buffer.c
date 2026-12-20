// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleMacroBuffer.h"
#include "ArmSmmu4KAudit.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint64_t table[MarbleRawTablePages*512];
static const uint64_t pool=0x110000000ull, pa=0x120000000ull, io=0x1000000;
static int read_descriptor(void *cookie,uint64_t addr,uint64_t *value) {
    if (addr<pool || addr-pool>=sizeof(table) || (addr&7)) return 1;
    *value=((const uint64_t *)cookie)[(addr-pool)/8];
    return 0;
}
static void check(uint32_t stride,unsigned count) {
    struct MarbleRawPlan p;
    assert(marble_raw_plan(&p,io,pa,0x400000,pool,stride));
    assert(p.range.bytes==count*4096 && p.frame_bytes==stride*1200);
    assert(p.allocation_bytes%16384==0 && p.allocation_bytes>=p.range.bytes);
    ArmSmmu4KResult result;
    memset(table,0xaa,sizeof(table));
    assert(!ArmSmmu4KBuild(&p.config,&p.range,1,table,4,&result));
    assert(result.leaf_pages==count && result.table_pages==4);
    unsigned char seen[4];
    ArmSmmu4KTableIo bus={table,read_descriptor};
    ArmSmmu4KAuditRegion region={&p.range,1,4,2048,seen,4};
    ArmSmmu4KTableAuditResult audit;
    assert(!ArmSmmu4KAuditTables(&bus,&p.config,&result,&region,pool,&audit));
    assert(audit.complete && audit.descriptor_reads==2048 && audit.leaf_pages==count);
    // Mutate every slot, including unused and guard leaves, one at a time.
    for (unsigned i=0;i<2048;++i) {
        table[i]^=1;
        assert(ArmSmmu4KAuditTables(&bus,&p.config,&result,&region,pool,&audit)!=0);
        table[i]^=1;
    }
    assert(!marble_raw_plan(&p,io,pa,p.allocation_bytes-1,pool,stride));
    assert(!marble_raw_plan(&p,io,pa,0x400000,pa,stride));
    assert(!marble_raw_plan(&p,io,pa,0x400000,pa+0x10000,stride));
    assert(!marble_raw_plan(&p,io,pa+4096,0x400000,pool,stride));
    assert(!marble_raw_plan(&p,0xffe00000,pa,0x400000,pool,stride));
    assert(!marble_raw_plan(&p,io,UINT64_MAX-16383,0x400000,pool,stride));
    assert(!marble_raw_plan(&p,io,pa,0x400000,pool,1999));
}
int main(void) {
    check(2000,586);check(2048,600);
    puts("PASS isolated RAW10 host tables, 586/600 leaves, 4096 descriptor mutations, bounds and guards");
}
