import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const read = (p) => fs.readFileSync(path.join(root, p), 'utf8');

const h = read('drivers/power/exynos/hakios.p1595_mif.h');
const cpu = read('drivers/power/exynos/hakios.exynos_cpufreq.c');
const acpm = read('drivers/soc/exynos/hakios.exynos_acpm.c');
const mfc = read('drivers/media/mfc/hakios.exynos_mfc.c');
const tp = read('drivers/power/hakios.thermal_provider.c');
const map = read('drivers/map');
const doc = read('docs/s9-p1595.md');

assert(map.includes('power/exynos bsd/dev/hakios.p1595_mif.h'));
assert(tp.includes('p1595_revision') && tp.includes('int v=1595;'));
assert(!/CPU_OFF|CPU_SUSPEND|sweetc2/.test(h));

for (const sym of [
  'P1595_MIF_AWAKE_KHZ = 1794000u',
  'P1595_MIF_STEP1_KHZ = 1539000u',
  'P1595_MIF_STEP2_KHZ = 1352000u',
  'P1595_MIF_IDLE_KHZ = 1014000u',
  'P1595_FVP_DATA_INIT = 5u',
  'P1595_FVP_SET_CONST = 1u',
  'p1595_mif_opp_allowed',
  'p1595_mif_next_down',
  'p1595_mif_next_up',
  'p1595_idle_big_cores',
  'p1595_bg_storm_big_cap_khz',
  'p1595_bg_storm_lit_cap_khz',
]) {
  assert(h.includes(sym), 'missing header symbol: ' + sym);
}

/* Preserve P127544 legacy MIF transport interlock in hakios_acpm_request() */
assert(acpm.includes('cmd[0] == 0 || (cmd[0] == 2 && cmd[1] == 455000)'));
assert(acpm.includes('hakios_p1595_mif_init_fvp') && acpm.includes('hakios_p1595_mif_set') && acpm.includes('hakios_p1595_cmu_mif_live'));
assert(acpm.includes('/* DATA_INIT */') && acpm.includes('/* SET_CONST */') && acpm.includes('fv.mif[i] > 2093000u'));

/* Verify ECT MINLOCK ordering in restore: INT -> 534 MHz BEFORE MIF rises -> 1794 MHz */
const restIdx = cpu.indexOf('p1594_bus_restore_locked(void)');
assert(restIdx > 0);
const restBody = cpu.slice(restIdx, restIdx + 2200);
const intRestorePos = restBody.indexOf('hakios_acpm_dvfs_set(1u, P1594_INT_AWAKE_KHZ)');
const mifRestorePos = restBody.indexOf('p1595_mif_restore_locked();');
assert(intRestorePos > 0 && mifRestorePos > 0 && intRestorePos < mifRestorePos, 'INT must restore before MIF rises');
assert(cpu.includes('em = hakios_p1595_mif_set(next);'), 'p1595_mif_restore_locked must step MIF via hakios_p1595_mif_set');

/* Verify ECT MINLOCK ordering in enter: MIF steps down BEFORE INT drops to 178 MHz */
const entIdx = cpu.indexOf('p1594_bus_enter_locked(void)');
assert(entIdx > 0);
const entBody = cpu.slice(entIdx, entIdx + 8500);
const mifEnterPos = entBody.indexOf('hakios_p1595_mif_set(');
const intEnterPos = entBody.indexOf('hakios_acpm_dvfs_set(1u, P1594_INT_MID_KHZ)');
assert(mifEnterPos > 0 && intEnterPos > 0 && mifEnterPos < intEnterPos, 'MIF must step down before INT drops');

/* Verify UFS DMA synchronously wakes bus before issuing commands */
const ufsIdx = cpu.indexOf('hakios_p1533_ufs_ref(bool enter,unsigned op,unsigned part,uint64_t bytes,unsigned token,int error){');
assert(ufsIdx > 0);
const ufsBody = cpu.slice(ufsIdx, ufsIdx + 700);
assert(ufsBody.includes('hakios_p1594_bus_wake_sync();') || ufsBody.includes('hakios_p1594_bus_wake_reason_sync(P96D_SRC_UFS);'), 'UFS enter must wake bus');

/* Verify MFC idle gate keeps P127545 single-leaf P545_MFC_QCH only and exports skip reason */
assert(mfc.includes('hakios_p1595_mfc_try_idle') && mfc.includes('hakios_p1595_mfc_skip_get'));
assert(mfc.includes('(P545_MFC_AUTO | QCH_REQ), P545_MFC_AUTO'));
assert(!/wr\(cmu_top,\s*TOP_GATE/.test(mfc.slice(mfc.indexOf('p1594_mfc_sleep_locked'))));

assert(cpu.includes('#include "hakios.p1595_mif.h"'));
assert(cpu.includes('p1595_mif_stats') && cpu.includes('scope=p1595_storm_lock_and_mif_dvfs'));
assert(doc.includes('s9/p15-2-75-storm-lock-mif-dvfs') && doc.includes('fix/s9-p1595-installer'));

console.log('P1595 source contract PASS');
