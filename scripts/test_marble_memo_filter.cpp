#include "audio/MarbleMemoFilter.h"
#include <cassert>
#include <cmath>
#include <cstdio>
using marble_input::MemoFilter;
static double response(int hz) {
    MemoFilter f{};
    double sum=0,ref=0;
    for (int i=0;i<96000;++i) {
        int16_t x=std::lround(8192*std::sin(2*std::acos(-1.0)*i*hz/48000));
        int y=f.next(x);
        if (i>=48000) {sum+=double(y)*y;ref+=double(x)*x;}
    }
    double db=10*std::log10(sum/ref);std::printf("%d Hz %+.3f dB\n",hz,db);
    return db;
}
int main() {
    assert(response(50)<-10 && response(60)<-8);
    assert(response(150)>-1 && std::abs(response(300))<0.1 && std::abs(response(1000))<0.1 && response(8550)<-8.8 && response(4000)>-1);
    MemoFilter f{};
    for (int i=0;i<192000;++i) f.next(i%2?32767:-32768);
    for (int i=0;i<48000;++i) f.next(32767);
    assert(!f.next(32767));f.reset();
    for (int i=0;i<48000;++i) assert(!f.next(-32768));
    f.next(30000);f.reset();
    for (int i=0;i<48000;++i) assert(!f.next(0));
    puts("PASS recording filter, full scale, DC, reset and silence");
}
