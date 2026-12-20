#include "MarbleFrameMeter.h"
#include <cassert>
#include <cstdio>
#include <vector>
int main(){
    MarbleFrameMeter m={};
    for(unsigned i=0;i<=240;i++)m.frame(1000000000ULL+i*1000000000ULL/120,3820,true);
    assert(m.fps==120 && m.temperature==3820);
    std::vector<uint32_t> frame(1080*46+2,0);m.draw(frame.data()+1+808,1080);
    for(unsigned y=0;y<46;y++)for(unsigned x=0;x<1080;x++){
        unsigned inset=m.inset(y);
        assert(bool(frame[1+1080*y+x])==(x>=808+inset && x<1060-inset));
    }
    assert(!frame.front()&&!frame.back());
    m.frame(6000000000ULL,0,false);assert(m.fps==1&&!m.valid);
    for(unsigned i=1;i<=120;i++)m.frame(6000000000ULL+i*1000000000ULL/60,5000,true);
    assert(m.fps==60 && m.valid);m.frame(9000000000ULL,-4001,true);assert(!m.valid);
    puts("PASS meter: actual 60/120 fps, idle reset, battery validity, rounded corners, pitch and bounds");
}
