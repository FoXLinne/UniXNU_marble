// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleSensorService.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>
using namespace MarbleSensorRpc;
using namespace MarbleSensorListener;
int main(int argc,char **argv) {
    assert(argc==2);
    std::ifstream f(argv[1],std::ios::binary);
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(f),{});
    Service s={};
    assert(s.archive.open(bytes.data(),bytes.size()));
    uint8_t header[16]={},buf[512]={},stage[ListenerSize]={},msg[40]={},prim[16]={};
    Layout l={}; unsigned seq=0;
    auto request=[&](unsigned h,unsigned method,std::initializer_list<Argument> in,std::initializer_list<unsigned> out) {
        unsigned n=0;
        for(const auto &a:in) {
            put32(buf+n,a.bytes);n+=4;
            if(a.bytes) {n=(n+7)&~7u;assert(n+a.bytes<=sizeof buf);memcpy(buf+n,a.input,a.bytes);n+=a.bytes;}
        }
        for(auto v:out) {put32(buf+n,v);n+=4;}
        put32(header,++seq);put32(header+4,h);put32(header+8,scalars(method,in.size(),out.size()));put32(header+12,n);
        assert(s.dispatch(header,buf,sizeof buf) && s.response.token==seq && s.calls==seq);
        assert(prepare(Next,1,seq,false,0,stage,l,msg,0,&s.response) && metadata_intact(stage,sizeof stage,l));
        assert(l.length[3]==ReverseInput && l.mapped_bytes<=ListenerSize && l.length[1]==s.response.size);
        assert(get32(stage+l.offset[0])==seq && get32(stage+l.offset[0]+4)==s.response.status);
        assert(!memcmp(stage+l.offset[1],s.response.data,s.response.size));
        return s.response.status;
    };
    const auto str=[](const char *p){return Argument{reinterpret_cast<const uint8_t *>(p),uint32_t(strlen(p)+1)};};
    const auto a=str("apps_std"),bad=str("foo");
    put32(prim,bad.bytes);put32(prim+4,128);
    assert(!request(0,0,{{prim,8},bad},{8,128}) && !s.opened && get32(s.response.data+12)==62);
    put32(prim,a.bytes);
    assert(!request(0,0,{{prim,8},a},{8,128}) && s.opened && get32(s.response.data+8)==16);
    auto open=[&](const char *p,const char *m){
        auto name=str(p),mode=str(m);
        put32(prim,name.bytes);put32(prim+4,mode.bytes);
        return request(16,0,{{prim,8},name,mode},{4});
    };
    assert(open("/mnt/vendor/persist/sensors/registry/registry","r")==2);
    assert(open("/vendor/etc/sensors/sns_reg_config","w")==13);
    assert(!open("/vendor/etc/sensors/sns_reg_config","rb"));
    unsigned fd=get32(s.response.data+8);
    put32(prim,fd);put32(prim+4,16384);
    assert(!request(16,4,{{prim,8}},{8,16384}) && s.bytesRead==sizeof(Files::runtime)-1);
    assert(get32(s.response.data+8)==sizeof(Files::runtime)-1 && !memcmp(s.response.data+24,Files::runtime,sizeof(Files::runtime)-1));
    assert(!request(16,3,{{prim,4}},{}));
    assert(!open("/sys/devices/soc0/soc_id","r"));
    put32(prim,get32(s.response.data+8));put32(prim+4,80);
    assert(!request(16,20,{{prim,8}},{4,80}) && !memcmp(s.response.data+16,"591\n",5));
    auto dir=str("/vendor/etc/sensors/config");put32(prim,dir.bytes);
    assert(!request(16,26,{{prim,4},dir},{8}));
    put64(prim,get64(s.response.data+8));
    for(unsigned i=1;i<32;++i) {
        assert(!request(16,28,{{prim,8}},{264}));
        assert(!strcmp(reinterpret_cast<char *>(s.response.data+12),s.archive.name(i)+7));
    }
    assert(!request(16,28,{{prim,8}},{264}) && get32(s.response.data+268));
    assert(!request(16,27,{{prim,8}},{}));
    assert(request(16,28,{{prim,8}},{264})==9);
    assert(request(16,4,{{prim,8}},{8,UINT32_MAX})==14 && !s.response.size);
    assert(!strstr(Files::runtime,"persist") && strstr(Files::runtime,"file=output=/ram/sensors/registry/registry\n"));
    assert(open("/ram/sensors/registry/registry/../../../bad","wb")==13);
    assert(open("/ram/sensors/registry/registry/../../../../bad","rb")==13);
    assert(open("/ram/sensors-other/f","w")==13);
    assert(open("/mnt/vendor/persist/sensors/registry/registry/test","w")==13);
    auto root=str("/ram/sensors/registry/registry");
    put32(prim,root.bytes);put32(prim+4,0755);
    assert(!request(16,29,{{prim,8},root},{}));
    put32(prim,31);put32(prim+4,root.bytes);
    assert(!request(16,31,{{prim,8},root},{96}) && get32(s.response.data+32)==0040755);
    auto tmp=str("/ram/sensors/registry/registry/sns.test.tmp"),dst=str("/ram/sensors/registry/registry/sns.test");
    assert(!open((const char *)tmp.input,"w+b"));
    put32(prim,get32(s.response.data+8));put32(prim+4,5);
    assert(request(16,5,{{prim,8},str("abc")},{8})==14);
    put32(prim+4,4);
    assert(!request(16,5,{{prim,8},str("abc")},{8}) && get32(s.response.data+8)==4);
    assert(!request(16,2,{{prim,4}},{}));
    assert(!request(16,23,{{prim,4}},{}));
    assert(!request(16,11,{{prim,4}},{}));
    assert(!request(16,4,{{prim,8}},{8,4}) && !memcmp(s.response.data+24,"abc",4));
    assert(!request(16,3,{{prim,4}},{}));
    assert(request(16,5,{{prim,8},str("abc")},{8})==9);
    put32(prim,33);put32(prim+4,tmp.bytes);put32(prim+8,dst.bytes);
    assert(!request(16,31,{{prim,12},tmp,dst},{}));
    put32(prim,root.bytes);
    assert(!request(16,26,{{prim,4},root},{8}));
    put64(prim,get64(s.response.data+8));
    assert(!request(16,28,{{prim,8}},{264}) && !strcmp((char *)s.response.data+12,"sns.test"));
    assert(!request(16,28,{{prim,8}},{264}) && get32(s.response.data+268));
    assert(!request(16,27,{{prim,8}},{}));
    put32(prim,dst.bytes);
    assert(!request(16,24,{{prim,4},dst},{}));
    assert(open((const char *)dst.input,"rb")==2);
    assert(!open("/ram/sensors/registry/registry/../../version","wb"));
    assert(s.ram.written==4 && s.ram.created==2 && s.dirEntries==31);
    assert(s.ram.store(s.ram.nodes[0],0,prim,Ram::Capacity+1)==28);
    s.response.status=0;s.response.size=ReverseOutput;
    assert(prepare(Next,1,seq,false,0,stage,l,msg,0,&s.response) && l.mapped_bytes<=ListenerSize);
    s.response.size++;
    assert(!prepare(Next,1,seq,false,0,stage,l,msg,0,&s.response));
    puts("PASS reverse RPC -> read-only archive -> next2, directory, SoC ID, scratch RAM, prohibited paths and bounds");
}
