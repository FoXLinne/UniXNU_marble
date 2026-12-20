// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleSensorRegistry.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
using namespace MarbleSensorRegistry;
static std::vector<uint8_t> read(const std::string &file) {
    std::ifstream f(file,std::ios::binary);
    assert(f.good());
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f),{});
}
int main(int argc,char **argv) {
    assert(argc==3);
    auto data=read(argv[1]);
    Archive archive;
    File file;
    assert(archive.open(data.data(),data.size()));
    for (unsigned i=0;i<Archive::Count;++i) {
        std::string name((const char *)data.data()+16+i*Archive::Record);
        auto bytes=read(std::string(argv[2])+"/"+name.substr(name.rfind('/')+1));
        auto path="/vendor/etc/sensors/"+name;
        assert(archive.lookup(path.data(),path.size(),file));
        assert(file.size==bytes.size() && !memcmp(file.data,bytes.data(),file.size));
        assert(!archive.lookup(path.c_str(),path.size()+1,file));
    }
    for (auto path:{"/vendor/etc/sensors/config/../sns_reg_config","/mnt/vendor/persist/sensors/sns.reg",
                    "/vendor/etc/sensors/config/missing.json","/etc/sensors/sns_reg_config"})
        assert(!archive.lookup(path,strlen(path),file) && file.data==nullptr && !file.size);
    for (size_t i:{0u,10u,12u,16u,104u,108u,112u,119u}) {
        data[i]^=0xff;
        assert(!archive.open(data.data(),data.size()));
        data[i]^=0xff;
    }
    assert(!archive.open(data.data(),data.size()-1));
    std::cout<<"PASS 32 stock files, exact paths, invalid offsets, names and truncation\n";
}
