#include "../MarbleMacroId.h"
#include <cassert>
#include <cstdio>
#include <vector>
struct Lines {
    bool data=true,clock=true,lease=true,stuck=false;
    unsigned calls=0,starts=0,stops=0,nack=0,arbitrate=0;
    uint16_t chip=0x02e0;
    std::vector<int> bits;
    bool leasedAndPowered(){return lease;}
    void delayUs(unsigned u){calls++;assert(u==5 || u==2);}
    void releaseSda(){if (!data && clock) ++stops;data=true;}
    void lowSda(){if(data && clock) ++starts;data=false;}
    void lowScl(){clock=false;}
    void releaseScl(){if(!clock && !stuck)bits.push_back(data);clock=!stuck;}
    bool scl(){return clock;}
    bool sda(){
        unsigned n=unsigned(bits.size());
        if(arbitrate && n==arbitrate)return false;
        if(n==9 || n==18 || n==28)return n==nack;
        if(n>=29 && n<=36)return (chip>>(44-n))&1;
        if(n>=38 && n<=45)return (chip>>(45-n))&1;
        return data;
    }
    unsigned byte(unsigned at){unsigned x=0;for(unsigned i=0;i<8;i++)x=x*2+bits.at(i+at);return x;}
};
int main(){
    uint16_t id=0;
    Lines ok;
    assert(MarbleMacroId::Reader<Lines>(ok).identify(id) && id==0x02e0);
    assert(ok.starts==2 && ok.stops==1 && ok.bits.size()==47);
    assert(ok.byte(0)==0x6e && ok.byte(9)==0xf0 && ok.byte(19)==0x6f);
    assert(!ok.bits[36] && ok.bits[45]);
    for(unsigned n:{9u,18u,28u}){
        Lines l;l.nack=n;assert(!MarbleMacroId::Reader<Lines>(l).identify(id));
        assert(l.stops==1 && l.data && l.clock && !id);
    }
    Lines off;off.lease=false;assert(!MarbleMacroId::Reader<Lines>(off).identify(id) && !off.calls);
    Lines busy;busy.arbitrate=2;assert(!MarbleMacroId::Reader<Lines>(busy).identify(id) && !busy.stops);
    Lines stuck;stuck.stuck=true;assert(!MarbleMacroId::Reader<Lines>(stuck).identify(id) && stuck.calls<60);
    Lines mismatch;mismatch.chip=0xabcd;
    assert(!MarbleMacroId::Reader<Lines>(mismatch).identify(id) && id==0xabcd);
    puts("PASS GC02M1 combined read, repeated START, ACK/NACK, wrong chip, no lease, arbitration loss, stuck SCL");
}
