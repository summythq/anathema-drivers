// SPDX-License-Identifier: MIT
#include "AnathemaFB/navi31.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main()
{
    auto x=diagGPU(0x1002,0x744c), r=diagGPU(0x1002,0x13c0), n=diagGPU(0x10de,0x2f04);
    assert(x==DiagGPU::Navi31 && r==DiagGPU::Integrated && n==DiagGPU::RTX5070);
    assert(diagEnabled(x,1,0) && !diagEnabled(r,1,0) && !diagEnabled(n,1,0));
    assert(!diagEnabled(diagGPU(0x1002,0x2f04),1,1));
    assert(!diagEnabled(diagGPU(0x10de,0x13c0),1,1));
    assert(diagBAR(x)==0 && diagBAR(r)==0 && diagBAR(n)==1);
    // Synthetic high addresses for the three aperture roles.
    const uint64_t bars[]={0x120000000ULL,0x140000000ULL,0x160000000ULL};
    const DiagGPU gpu[]={x,r,n};
    const uint64_t len=0x10000000;
    for(unsigned i=0;i<3;i++) {
        assert(!diagEnabled(gpu[i],0,0) && diagEnabled(gpu[i],0,1) && !diagEnabled(gpu[i],2,2));
        for(unsigned j=0;j<3;j++) {
            assert((strcmp(n31Check(bars[i],len,bars[j],1024,768,4096,32),"geometry fits")==0)==(i==j));
        }
    }
    puts("Three aperture roles passed");
}
