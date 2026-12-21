// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleSensorFiles.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
using namespace MarbleSensorListener;
using namespace MarbleSensorRegistry;
int main(int argc,char **argv) {
    assert(argc==2);
    std::ifstream f(argv[1],std::ios::binary);
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(f),{});
    Archive a;
    assert(a.open(bytes.data(),bytes.size()));
    Files files;
    uint8_t pin[12]={},pout[8]={},data[509]={};
    auto open=[&](const std::string &path,const char *mode) {
        Request r={};r.inputs=3;r.outputs=1;
        put32(pin,unsigned(path.size()+1));put32(pin+4,unsigned(strlen(mode)+1));
        r.in[0]={pin,8};r.in[1]={reinterpret_cast<const uint8_t *>(path.c_str()),get32(pin)};
        r.in[2]={reinterpret_cast<const uint8_t *>(mode),get32(pin+4)};
        r.out[0]={pout,4};return files.invoke(r,a);
    };
    uint32_t last=0;
    for(unsigned i=0;i<Archive::Count;i++) {
        auto name=reinterpret_cast<const char *>(bytes.data()+16+i*Archive::Record);
        std::string path=std::string("/vendor/etc/sensors/")+name;
        File file={};assert(a.lookup(path.data(),path.size(),file));
        assert(open(path,"r+")==13 && open(path,"wb")==13);
        assert(open(path,"rb")==0);
        const uint32_t fd=get32(pout);assert(fd>last);last=fd;
        Request r={};r.inputs=1;r.outputs=2;r.method=4;
        r.in[0]={pin,8};r.out[0]={pout,8};r.out[1]={data,sizeof(data)};
        put32(pin,fd);put32(pin+4,sizeof(data)+1);
        assert(files.invoke(r,a)==14);
        put32(pin+4,sizeof(data));
        unsigned total=0;
        do {
            assert(!files.invoke(r,a));
            unsigned n=get32(pout);
            assert(n<=sizeof(data) && n<=file.size-total && !memcmp(data,file.data+total,n));
            total+=n;
        } while(!get32(pout+4));
        assert(total==file.size);
        r.outputs=0;r.method=9;r.in[0].size=12;
        put32(pin+4,1);put32(pin+8,2);assert(files.invoke(r,a)==22);
        put32(pin+4,UINT32_MAX);assert(files.invoke(r,a)==0);
        r.method=8;r.outputs=1;assert(!files.invoke(r,a) && get32(pout)==file.size-1);
        r.method=10;assert(!files.invoke(r,a) && XiguaFastrpcWire::get64(pout)==file.size);
        r.outputs=0;r.method=3;assert(!files.invoke(r,a) && files.invoke(r,a)==9);
    }
    assert(open("/mnt/vendor/persist/sensors/registry/registry","r")==2);
    assert(open("/vendor/etc/sensors/../etc/passwd","r")==2);
    for(unsigned i=0;i<8;++i) assert(!open("/vendor/etc/sensors/sns_reg_config","r"));
    assert(open("/vendor/etc/sensors/sns_reg_config","r")==24);
    puts("PASS 32 read-only apps_std files, partial reads, EOF, seek, invalid handles, write refusal and capacity");
}
