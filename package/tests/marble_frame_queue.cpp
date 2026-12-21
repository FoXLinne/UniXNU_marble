#include "../MarbleFrameQueue.h"
#include <cassert>
#include <cstdio>
using namespace MarbleFrameQueue;
int main(){
    Queue q;Frame w={},r={},hold[3]={};
    assert(!q.start(4) && !q.acquireWriter(w));
    uint64_t pts=0;
    for(unsigned n=0;n<4;++n){
        assert(q.start(n) && !q.start(n));
        for(auto &item:hold){
            assert(q.acquireWriter(w) && !q.acquireWriter(r) && !q.acquireLatest(r));
            assert(q.finish(w,true,true,++pts,w.bytes));
            assert(q.acquireLatest(item) && item.pts==pts);
        }
        assert(!q.acquireWriter(w));
        assert(q.release(hold[0]) && q.acquireWriter(w));
        assert(w.index==hold[0].index && !q.release(hold[0]));
        assert(!q.finish(w,true,true,pts,w.bytes));
        assert(q.release(hold[1]) && q.release(hold[2]));
        for(unsigned i=0;i<100;++i){
            assert(q.acquireWriter(w));
            assert(q.finish(w,true,true,++pts,w.bytes));
        }
        assert(q.acquireLatest(r) && r.pts==pts);
        assert(!q.acquireLatest(w) && q.acquireWriter(w) && w.index!=r.index);
        q.stop();assert(!q.start(1) && !q.finish(w,true,true,++pts,w.bytes));
        assert(!q.start(1) && q.release(r) && q.drained());
        assert(!q.release(r) && !q.finish(w,true,true,++pts,w.bytes));
    }
    assert(q.start(3) && q.acquireWriter(w));
    assert(!q.finish(w,true,true,++pts,w.bytes-1) && !q.acquireLatest(r));
    assert(q.acquireWriter(w) && !q.finish(w,false,true,++pts,w.bytes));
    assert(!q.drained() && !q.acquireWriter(w) && !q.acquireLatest(r) && !q.start(0));
    puts("PASS 4 lens sessions, 400 preview writes, bounded recycling, late completion, held readers and DMA quarantine");
}
