import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const read = (p) => fs.readFileSync(path.join(root, p), 'utf8');

const h = read('drivers/power/exynos/hakios.p1596_mif676.h');
const cpu = read('drivers/power/exynos/hakios.exynos_cpufreq.c');
const acpm = read('drivers/soc/exynos/hakios.exynos_acpm.c');
const mfc = read('drivers/media/mfc/hakios.exynos_mfc.c');
const tp = read('drivers/power/hakios.thermal_provider.c');
const map = read('drivers/map');
const doc = read('docs/s9-p1596.md');

assert(map.includes('power/exynos bsd/dev/hakios.p1596_mif676.h'));
assert(tp.includes('p1596_revision') && tp.includes('int v=1596;'));
assert(!/CPU_OFF|CPU_SUSPEND|sweetc2/.test(h));

for (const sym of [
  'P1596_MIF_AWAKE_KHZ = 1794000u',
  'P1596_MIF_STEP3_KHZ = 1014000u',
  'P1596_MIF_STEP4_KHZ = 845000u',
  'P1596_MIF_IDLE_KHZ = 676000u',
  'P1596_BUS_QUIET_WINDOWS = 2u',
  'P1596_UFS_WAKE_MIN_BYTES = 262144u',
  'P1596_STORM_VHOT_SOC_MC = 55000',
  'P1596_STORM_LIT_VHOT_CAP_KHZ = 598000u',
  'p1596_mif_opp_allowed',
  'p1596_mif_next_down',
  'p1596_mif_next_up',
  'p1596_ufs_should_wake_bus',
  'p1596_bus_eval',
  'p1596_bg_storm_lit_cap_khz',
]) {
  assert(h.includes(sym), 'missing header symbol: ' + sym);
}

/* Preserve P127544 legacy MIF transport interlock in hakios_acpm_request() */
assert(acpm.includes('cmd[0] == 0 || (cmd[0] == 2 && cmd[1] == 455000)'));
assert(acpm.includes('845000u, 676000u'));
assert(acpm.includes('khz != 845000u && khz != 676000u'));
assert(acpm.includes('rates.mif_pll != 0u || rates.ddrphy2x != 0u'));

/* Verify UFS wake gate uses 256 KiB threshold and counts quiet skips */
const ufsIdx = cpu.indexOf('hakios_p1533_ufs_ref(bool enter,unsigned op,unsigned part,uint64_t bytes,unsigned token,int error){');
assert(ufsIdx > 0);
const ufsBody = cpu.slice(ufsIdx, ufsIdx + 700);
assert(ufsBody.includes('p1596_ufs_should_wake_bus(bytes)'));
assert(ufsBody.includes('hakios_p1594_bus_wake_sync();') || ufsBody.includes('hakios_p1594_bus_wake_reason_sync(P96D_SRC_UFS);'));
assert(ufsBody.includes('p1596_ufs_quiet_skips'));

/* Verify MFC idle gate uses P127545 2-read stability instead of dbg != 4u and exports mfc_dbg */
const mfcSleep = mfc.slice(mfc.indexOf('p1594_mfc_sleep_locked(void)'), mfc.indexOf('hakios_p1595_mfc_try_idle'));
assert(!mfcSleep.includes('dbg != 4u'), 'P1596 must remove rigid 32-bit dbg != 4u check');
assert(mfcSleep.includes('rd(cmu_mfc, P545_MFC_QCH) != q || rd(cmu_mfc, P545_MFC_DBG) != dbg'));
assert(mfc.includes('hakios_p1596_mfc_dbg_get'));

/* Verify P1596 sysctl and storm cap hook */
assert(cpu.includes('#include "hakios.p1596_mif676.h"'));
assert(cpu.includes('p1596_mif676_stats') && cpu.includes('scope=p1596_mif676_residency_and_storm598'));
assert(cpu.includes('p1596_bg_storm_lit_cap_khz('));
assert(cpu.includes('p1596_bus_eval('));
assert(doc.includes('s9/p15-2-76-mif676-residency-storm598') && doc.includes('fix/s9-p1596-installer'));

console.log('P1596 source contract PASS');
