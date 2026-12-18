/* Read-only Exynos9810 MIF selected-clock model. Apollo 30656faf0758:
 * cmucal-node.c:495-498,754,1221; cmucal-sfr.c:3259-3261,6209-6211.
 * CG raw is not an observation of whether the clock is running. */
#ifndef HAKIOS_P1596_MIF_SWITCH_V2_H
#define HAKIOS_P1596_MIF_SWITCH_V2_H
#include "hakios.p127545_cmu.h"

enum mifs_parent {
 MIFS_PLL_MIF, MIFS_PLL_SHARED0, MIFS_PLL_SHARED1,
 MIFS_PLL_SHARED0_DIV2, MIFS_PLL_SHARED1_DIV2, MIFS_PLL_SHARED2,
 MIFS_PLL_SHARED0_DIV4, MIFS_PLL_SHARED2_DIV2, MIFS_OSCCLK, MIFS_UNKNOWN
};
enum mifs_quality { MIFS_OK, MIFS_MAP_FAIL, MIFS_BUSY, MIFS_UNSTABLE, MIFS_INVALID_PARENT };
enum { MIFS_DDR_MUX_OFF=0x1000, MIFS_TOP_MUX_OFF=0x10a8, MIFS_TOP_GATE_OFF=0x2000 };
struct mifs_path { uint16_t source, div, div2; };
static const struct mifs_path mifs_paths[] = {
 {0x0120,0,0},     /* MIF-local PLL (selector 0) */
 {0x0120,0,0},     /* TOP shared0, selector 0 */
 {0x01a0,0,0},
 {0x0120,0x18d4,0},
 {0x01a0,0x18e0,0},
 {0x0220,0,0},
 {0x0120,0x18d4,0x18dc},
 {0x0220,0x18ec,0},
 {0,0,0}           /* CMU reference oscillator, nominal 26 MHz */
};
static const char *const mifs_parent_names[] = {
 "pll_mif","pll_shared0","pll_shared1","pll_shared0_div2","pll_shared1_div2",
 "pll_shared2","pll_shared0_div4","pll_shared2_div2","oscclk","unknown"
};
static const char *const mifs_quality_names[] = {
 "ok","map_fail","busy","unstable","invalid_parent"
};
struct mifs_snap {
 uint32_t ddr_mux, top_mux, top_gate, source, div, div2;
};
struct mifs_rate {
 enum mifs_quality quality;
 enum mifs_parent parent;
 uint32_t khz;
};
static inline enum mifs_parent
mifs_parent_for(const struct mifs_snap *s)
{
 return (s->ddr_mux & 1u) ? (enum mifs_parent)(MIFS_PLL_SHARED0 + (s->top_mux & 7u)) : MIFS_PLL_MIF;
}
static inline struct mifs_rate
mifs_decode(const struct mifs_snap *a, const struct mifs_snap *b)
{
 struct mifs_rate out={MIFS_UNSTABLE,MIFS_UNKNOWN,0};
 enum mifs_parent pa=mifs_parent_for(a), pb=mifs_parent_for(b);
 if ((a->ddr_mux | b->ddr_mux) & P545_BUSY) { out.quality=MIFS_BUSY; return out; }
 if (a->ddr_mux != b->ddr_mux || pa != pb) return out;
 if (pa != MIFS_PLL_MIF) {
  if ((a->top_mux | b->top_mux) & P545_BUSY) { out.quality=MIFS_BUSY; return out; }
  if (a->top_mux != b->top_mux || a->top_gate != b->top_gate) return out;
 }
 const struct mifs_path *path=&mifs_paths[pa];
 if (((path->div ? a->div|b->div : 0u) | (path->div2 ? a->div2|b->div2 : 0u)) & P545_BUSY) {
  out.quality=MIFS_BUSY; return out;
 }
 if ((path->source && a->source != b->source) || (path->div && a->div != b->div) ||
     (path->div2 && a->div2 != b->div2)) return out;
 out.parent=pa;
 out.khz=pa==MIFS_OSCCLK ? 26000u : p545_pll(b->source);
 if (path->div) out.khz=p545_div(out.khz,b->div,1u);
 if (path->div2) out.khz=p545_div(out.khz,b->div2,1u);
 out.quality=out.khz ? MIFS_OK : MIFS_INVALID_PARENT;
 return out;
}
#endif
