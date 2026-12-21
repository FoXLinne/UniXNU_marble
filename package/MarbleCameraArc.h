// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "QcomRpmh.h"
#include "MarbleCameraBcm.h"

namespace MarbleCameraArc {
// DRV2, TCS0. The caller holds the shared WCN/touch lock.
// One active command, never change IRQ enables. The only allowed writes
// are MXC and the explicitly resolved, camera-only L4H lease.
constexpr unsigned base=0xd00;
constexpr uint32_t issued=1u<<8,complete=1u<<16;
constexpr unsigned mxc=0x300a0,mmcx=0x30080;
constexpr unsigned gate=1u<<16,trigger=1u<<24;
struct Reply {uint32_t value=0,status=0,error=0;};
enum class Op { Read, Raise, Release };
template<class IO> bool transfer(IO &io,const QcomRscLayout &l,unsigned address,Reply &reply,Op op,unsigned vio=0,unsigned value=0) {
    reply={};
    const bool writing=op!=Op::Read;
    const bool camera=vio==0x43000 && (address==vio || address==vio+4 || address==vio+8);
    const unsigned payload=camera?value:(op==Op::Raise?2:0);
    // system58: L4H already has 1808 mV and HPM. Only toggle its enable.
    if(vio && (!camera || (writing && (address!=vio+4 || value>1)))) {
        reply.error=1;return false;
    }
    const unsigned id=writing?0x10108:0x108;
    auto rd=[&](unsigned r){return io.read(base+r);};
    auto wr=[&](unsigned r,unsigned v){io.write(base+r,v);};
    auto fail=[&](unsigned err){reply.error=err;return false;};
    // The two PHY supplies are also owned by USB and WCN. Never write
    // either supply. Only inspect AP voltage and enable requests.
    if(!camera && address!=mxc && (writing || (address!=mmcx && address!=0x41e00 &&
        address!=0x41e04 && address!=0x42200 && address!=0x42204 &&
        !MarbleCameraBcm::allowed(address))))return fail(1);
    const unsigned ctrl=rd(l.control),wait=rd(l.wait_for_cmpl),msg=rd(l.cmd_msgid),addr=rd(l.cmd_addr);
    if((ctrl&~gate) || rd(l.status)!=1 || rd(l.cmd_enable) || (rd(l.irq_status)&1))return fail(2);
    const unsigned data=rd(l.cmd_data);
    wr(l.control,0);
    if(rd(l.control))return fail(3);
    wr(l.wait_for_cmpl,1);wr(l.cmd_msgid,id);wr(l.cmd_addr,address);
    if(writing)wr(l.cmd_data,payload);
    auto restore=[&](){
        // Clear the trigger before clearing AMC mode (rpmh-rsc).
        if(rd(l.control)&trigger) {
            wr(l.control,gate);
            if(rd(l.control)!=gate)return false;
        }
        wr(l.control,0);
        if(rd(l.control))return false;
        wr(l.cmd_enable,0);wr(l.irq_clear,1);
        if(rd(l.cmd_enable) || (rd(l.irq_status)&1))return false;
        if(writing)wr(l.cmd_data,data);
        wr(l.wait_for_cmpl,wait);wr(l.cmd_addr,addr);wr(l.cmd_msgid,msg);wr(l.control,ctrl);
        return rd(l.control)==ctrl && !rd(l.cmd_enable) && rd(l.wait_for_cmpl)==wait &&
               rd(l.cmd_addr)==addr && rd(l.cmd_msgid)==msg && (!writing || rd(l.cmd_data)==data);
    };
    if(rd(l.control) || rd(l.wait_for_cmpl)!=1 || rd(l.cmd_msgid)!=id || (writing && rd(l.cmd_data)!=payload) || rd(l.cmd_addr)!=address)
        return fail(restore()?3:6);
    wr(l.cmd_enable,1);wr(l.control,gate);
    if(rd(l.cmd_enable)!=1 || rd(l.control)!=gate)return fail(restore()?4:6);
    wr(l.control,gate|trigger);
    const bool triggered=rd(l.control)==(gate|trigger);
    io.delayUs(100);
    bool done=false;
    for(unsigned i=0;i<500;++i){
        reply.status=rd(l.cmd_data+4);
        if(triggered && rd(l.status)==1 && reply.status!=UINT32_MAX &&
           (reply.status&(issued|complete))==(issued|complete)){done=true;break;}
        io.delayUs(10);
    }
    // Never tear down an in-flight request.
    if(rd(l.status)!=1)return fail(7);
    if(done && !writing)reply.value=rd(l.cmd_data+8);
    if(!restore())return fail(6);
    return done || fail(5);
}
template<class IO> bool fetch(IO &io,const QcomRscLayout &l,unsigned address,Reply &reply) {
    return transfer(io,l,address,reply,Op::Read);
}
// Under the TCS0 lease, only accept the cold, repeatable system44 state.
// A failed write can still have taken effect. Re-read before any release.
template<class IO> class MxcVote {
    IO &io;
    const QcomRscLayout &l;
    volatile uint32_t *d;
    bool attempted=false;
    bool request(unsigned addr,Op op,unsigned slot) {
        Reply r;
        const bool ok=transfer(io,l,addr,r,op);
        if(!ok){d[47]=(slot<<8)|r.error;return false;}
        d[slot]=op==Op::Read?r.value:r.status;
        return true;
    }
public:
    MxcVote(IO &bus,const QcomRscLayout &layout,volatile uint32_t *diag):io(bus),l(layout),d(diag){}
    MxcVote(const MxcVote&)=delete;
    bool acquire() {
        if(attempted || d[1]!=0x20700 || d[6] || d[8] || d[7]!=1 || d[9]!=1 ||
           d[26]!=192 || d[35]!=64 || d[15] || d[16]!=64)return false;
        if(!request(mxc,Op::Read,41) || d[41]!=0)return false;
        attempted=true;
        d[40]=1;
        if(!request(mxc,Op::Raise,42))return false;
        io.delayUs(100);
        if(!request(mxc,Op::Read,43) || d[43]!=2 ||
           !request(mmcx,Op::Read,44) || d[44]!=1)return false;
        d[40]=2;
        return true;
    }
    bool restore() {
        if(!attempted)return true;
        if(!request(mxc,Op::Read,45))return false;
        if(d[45]==2) {
            if(!request(mxc,Op::Release,48))return false;
        }else if(d[45])return false; // ownership changed
        if(!request(mxc,Op::Read,46) || d[46] ||
           !request(mmcx,Op::Read,49) || d[49]!=1)return false;
        attempted=false;
        d[40]=d[40]==2?3:4;
        return true;
    }
};
inline bool level(const QcomRpmhResource &res,unsigned idx,unsigned &value) {
    if(!res.level_count || res.level_count>QCOM_RPMH_MAX_LEVELS ||
       idx>=res.level_count || res.levels[0])return false;
    for(unsigned i=1;i<res.level_count;++i)
        if(res.levels[i]<=res.levels[i-1])return false;
    value=res.levels[idx];return true;
}
}
