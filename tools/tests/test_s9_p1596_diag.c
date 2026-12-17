#include <assert.h>
#include <stdint.h>
#include "../../drivers/soc/exynos/hakios.p127545_cmu.h"
#include "../../drivers/power/exynos/hakios.p1596_diag.h"
int main(void) {
 uint32_t pll=(1u<<31)|(1u<<29)|(138u<<16)|(1u<<8);
 assert(p545_pll(pll)==3588000u);
 assert(p545_pll(pll & ~(1u<<29))==0u);
 assert(p545_pll(pll & ~(1u<<31))==0u);
 assert(p545_pll(pll & ~(63u<<8))==0u);
 assert(P96D_CLOCK_PLL_INVALID==4u);
 assert(P96D_CLOCK_MUX_BUSY==8u);
 assert(P96D_CLOCK_ALT_PARENT==16u);
 assert(P96D_CLOCK_DECODED==32u);
 assert(P96D_SRC_UFS==256u);
 assert(P96D_B_UFS==128u);
 assert(P96D_E_RESTORE_FAIL==7u);
 assert(P96D_STAGE_MIF_WAKE==9u);
 return 0;
}
