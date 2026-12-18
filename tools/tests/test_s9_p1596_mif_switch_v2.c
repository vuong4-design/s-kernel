/* Host regression for the read-only P1596 MIF selected-clock model. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../drivers/soc/exynos/hakios.p1596_mif_switch_v2.h"

static uint32_t pll(unsigned m,unsigned p,unsigned shift)
{
    return P545_PLL_OK | (m<<16) | (p<<8) | shift;
}
static void check(struct mifs_snap a,struct mifs_snap b,
                  enum mifs_quality q,enum mifs_parent p,uint32_t khz)
{
    struct mifs_rate x=mifs_decode(&a,&b);
    assert(x.quality==q && x.parent==p && x.khz==khz);
}
int main(void)
{
    const uint32_t sources[]={pll(328,4,0),pll(287,4,0),pll(328,4,0),pll(287,4,0),
        pll(400,13,0),pll(328,4,0),pll(400,13,0),0u};
    const uint32_t expected[]={2132000u,1865500u,1066000u,932750u,
        800000u,533000u,400000u,26000u};
    struct mifs_snap a={0,0,0,pll(414,3,0),0,0},b=a;
    assert(!strcmp(mifs_quality_names[MIFS_MAP_FAIL],"map_fail"));
    assert(!strcmp(mifs_parent_names[MIFS_OSCCLK],"oscclk"));
    check(a,b,MIFS_OK,MIFS_PLL_MIF,3588000u);
    b.top_mux=7|P545_BUSY;
    check(a,b,MIFS_OK,MIFS_PLL_MIF,3588000u); /* unselected TOP is irrelevant */
    for (unsigned m=0;m<8;m++) {
        a=(struct mifs_snap){1,m,0x10000000u,sources[m],1,1};
        check(a,a,MIFS_OK,(enum mifs_parent)(MIFS_PLL_SHARED0+m),expected[m]);
    }
    a=(struct mifs_snap){1,4,1u<<28,pll(338,13,0),0,0};
    check(a,a,MIFS_OK,MIFS_PLL_SHARED2,676000u);
    a.source=pll(400,13,0);
    check(a,a,MIFS_OK,MIFS_PLL_SHARED2,800000u); /* 676 is not a policy constant */
    b=a;b.ddr_mux|=P545_BUSY;check(a,b,MIFS_BUSY,MIFS_UNKNOWN,0);
    b=a;b.top_mux|=P545_BUSY;check(a,b,MIFS_BUSY,MIFS_UNKNOWN,0);
    b=a;b.ddr_mux=0;check(a,b,MIFS_UNSTABLE,MIFS_UNKNOWN,0);
    b=a;b.top_mux=6;check(a,b,MIFS_UNSTABLE,MIFS_UNKNOWN,0);
    b=a;b.top_gate^=1u<<21;check(a,b,MIFS_UNSTABLE,MIFS_UNKNOWN,0);
    b=a;b.source=pll(338,13,0);check(a,b,MIFS_UNSTABLE,MIFS_UNKNOWN,0);
    a.source&=~P545_PLL_OK;check(a,a,MIFS_INVALID_PARENT,MIFS_PLL_SHARED2,0);
    a=(struct mifs_snap){1,5,0,pll(328,4,0),1,1};
    b=a;b.div|=P545_BUSY;check(a,b,MIFS_BUSY,MIFS_UNKNOWN,0);
    b=a;b.div2|=P545_BUSY;check(a,b,MIFS_BUSY,MIFS_UNKNOWN,0);
    b=a;b.div=0;check(a,b,MIFS_UNSTABLE,MIFS_UNKNOWN,0);
    b=a;b.div2=0;check(a,b,MIFS_UNSTABLE,MIFS_UNKNOWN,0);
    puts("P1596 MIF v2: all eight TOP parents, V1 PLL, stable/busy, gate uncertainty, invalid source PASS");
}
