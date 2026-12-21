#include "../MarbleGC02M1.h"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace MarbleGC02M1;
struct Board {
    Pair vendor[201]={};
    unsigned op=0, fault=0, writes=0, us=0;
    bool taken=false,vio=false,vana=false,mclk=false,release=false,armed=false,active=false;
    unsigned chip=expected;
    bool step(){return ++op!=fault;}
    bool begin(){return taken=step();}
    bool reset(unsigned pin,bool v){assert(pin==128 && taken);release=v;return step();}
    void delayMs(unsigned ms){us+=ms*1000;}
    bool enableLdo(unsigned l,unsigned mv){
        if (l==5) {assert(!release && !vana && mv==1800);vio=true;}
        else {assert(l==4 && vio && mv==2800);vana=true;}
        return step();
    }
    bool restoreLdo(unsigned l){assert(!mclk && !release);if(l==4)vana=false;else{assert(!vana);vio=false;}return step();}
    bool enableClock(unsigned pin,unsigned hz){assert(release && vio && vana && pin==100 && hz==19200000);mclk=true;return step();}
    bool restoreClock(){mclk=false;active=false;return step();}
    bool read(unsigned a,unsigned reg,uint8_t *data,unsigned len){
        assert(mclk && us==9000 && a==0x37 && reg==0xf0 && len==2);
        data[0]=chip>>8;data[1]=chip&255;return step();
    }
    bool authentic(const Pair *p,size_t n){return !memcmp(p,vendor,n*sizeof(Pair)) && step();}
    bool armRaw10(unsigned phy,unsigned lanes,unsigned w,unsigned h){
        assert(phy==1 && lanes==1 && w==1600 && h==1200); armed=true;return step();
    }
    bool write(unsigned a,uint8_t reg,uint8_t value){
        assert(a==0x37 && mclk && armed && chip==expected);
        if(reg==0x3e){if(value)assert(writes==203 && value==0x90);active=value!=0;}
        ++writes;return step();
    }
    bool waitFrame(unsigned ms){assert(ms==250 && active);return step();}
    bool disarm(){armed=false;return step();}
    bool end(){taken=false;return step();}
    void idle(){assert(!taken && !release && !mclk && !vio && !vana && !armed && !active);}
};
int main(int argc,char **argv){
    assert(argc==2);
    Board b;FILE *f=fopen(argv[1],"rb");assert(f);
    assert(fread(b.vendor,sizeof(Pair),201,f)==201 && fgetc(f)==EOF);fclose(f);
    Board probe;assert(run(probe).ok() && probe.writes==0);probe.idle();
    Board bad=b;bad.chip=0xe002;
    assert(run(bad,b.vendor,201).stage==Result::Mismatch && !bad.writes);bad.idle();
    Board corrupt=b;corrupt.vendor[1].value^=1;
    assert(!run(corrupt,b.vendor,201).ok() && !corrupt.writes);corrupt.idle();
    Board full=b;auto r=run(full,b.vendor,201);assert(r.ok() && r.written==201);full.idle();
    for(unsigned i=1;i<=full.op;++i){
        Board fail=b;fail.fault=i;
        auto result=run(fail,b.vendor,201);assert(!result.ok());fail.idle();
    }
    printf("PASS GC02M1 actual vendor table, probe-only, wrong chip, corrupt table, %u simulated transaction failures\n",full.op);
}
