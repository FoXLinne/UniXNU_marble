"""Exercise CPU wake/idle vote invariants over every physical-core ordering."""
from pathlib import Path
import subprocess
repo=Path(__file__).resolve().parents[2];out=repo.parents[1]/'outputs/UniXNU_marble/ios27_24B119/host-tests/cpu-idle-policy';out.mkdir(parents=True,exist_ok=True)
s='''#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include "MarbleCpuIdlePolicy.h"
template<size_t N> void check(std::array<unsigned,N> cores,unsigned mask,unsigned expected){
 const std::array<unsigned,3> groups={mask&0xf,0x70,0x80};
 unsigned orders=0;
 do {
  MarbleCpuIdlePolicy policy;std::array<int,3> vote={1,1,1};unsigned awake=mask;policy.configure(mask);
  auto step=[&](unsigned cpu,bool enter){
   auto result=policy.change(cpu,enter);
   if(cpu<8&&(mask&(1u<<cpu))){if(enter)awake&=~(1u<<cpu);else awake|=1u<<cpu;}
   assert(policy.allIdle()==(awake==0));
   if(result.vote>=0)vote[result.domain]=result.vote;
   for(unsigned d=0;d<3;++d){assert(policy.active(d)==(awake&groups[d]));assert(vote[d]==((awake&groups[d])?1:0));}
  };
  step(1,true);step(1,false);step(8,true);step(~0u,false);
  for(auto c:cores)step(c,true);
  for(auto c:cores){step(c,false);step(c,false);}
  uint32_t random=orders+1;
  for(unsigned n=0;n<1000;++n){random=random*1664525u+1013904223u;step(cores[(random>>8)%N],random&1);}
  ++orders;
 }while(std::next_permutation(cores.begin(),cores.end()));
 assert(orders==expected);
}
int main(){
 MarbleCpuIdlePolicy p;
 assert(!p.owns(1)); p.configure(255); assert(p.owns(1));
 p.configure(253); assert(!p.owns(1));
 check<7>({0,2,3,4,5,6,7},253,5040);
 check<8>({0,1,2,3,4,5,6,7},255,40320);
}
''';(out/'test.cpp').write_text(s)
subprocess.run(['xcrun','clang++','-std=c++17','-fsanitize=address,undefined','-Wall','-Wextra','-Werror','-I',str(repo/'package'),str(out/'test.cpp'),'-o',str(out/'test')],check=True);subprocess.run([str(out/'test')],check=True)
print('PASS 5040 resident and 40320 native CPU orders, 45 million randomized transitions')
