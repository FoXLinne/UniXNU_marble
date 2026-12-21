#include "../MarbleMacroStandby.h"
#include <cassert>
#include <cstdio>
#include <cstring>
struct Sensor {
    unsigned calls=0,fail=0,page=0;
    bool wrong=false;
    bool writeStandby(uint8_t r,uint8_t v) {
        assert(r!=0x3e || !v);
        if (++calls==fail) return false;
        if (r==0xfe) page=v;
        return true;
    }
    bool readByte(uint8_t r,uint8_t &v) {
        if (++calls==fail) return false;
        if (r==0x3e) {assert(!page);v=0;return true;}
        assert(page==1 && r>=0x95 && r<=0x98);
        const uint8_t dim[]={4,0xb0,6,0x40};
        v=dim[r-0x95]^unsigned(wrong);
        return true;
    }
    bool identify(uint16_t &id) {
        assert(!page);id=0x02e0;return ++calls!=fail;
    }
};
int main(int argc,char **argv) {
    assert(argc==2);
    FILE *fp=fopen(argv[1],"rb");assert(fp);
    uint8_t table[402];assert(fread(table,1,sizeof(table),fp)==sizeof(table));
    assert(fgetc(fp)==EOF);fclose(fp);
    uint32_t log[5]={};
    auto apply=[&](Sensor &s) {
        memset(log,0,sizeof(log));
        return MarbleMacroStandby::apply(s,table,sizeof(table),log);
    };
    Sensor ok;
    assert(apply(ok) && log[0]==6 && log[1]==201 && !log[2] &&
           log[3]==0x04b00640 && log[4]==0x02e0 && ok.calls==209);
    for(unsigned i=1;i<=ok.calls;++i) {
        Sensor broken;broken.fail=i;
        assert(!apply(broken) && broken.calls==i && log[0]!=6);
    }
    Sensor bad;bad.wrong=true;assert(!apply(bad) && !bad.page);
    table[12]=0x3e;table[13]=0x90;Sensor stream;
    assert(!apply(stream) && stream.calls==0);
    puts("PASS GC02M1 201 writes, standby, 1600x1200, identity, 209 failure points, stream denied");
}
