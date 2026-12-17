import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const read = (p) => fs.readFileSync(path.join(root, p), 'utf8');

const h = read('drivers/power/exynos/hakios.p1594_bus.h');
const cpu = read('drivers/power/exynos/hakios.exynos_cpufreq.c');
const acpm = read('drivers/soc/exynos/hakios.exynos_acpm.c');
const dpu = read('drivers/display/dpu/hakios.exynos_dpu.c');
const mali = read('drivers/gpu/mali/hakios.mali.c');
const mfc = read('drivers/media/mfc/hakios.exynos_mfc.c');
const inp = read('drivers/power/max77705/hakios.p1551_input.h');
const tp = read('drivers/power/hakios.thermal_provider.c');
const map = read('drivers/map');
const doc = read('docs/s9-p1594.md');

assert(map.includes('power/exynos bsd/dev/hakios.p1594_bus.h'));
assert(tp.includes('p1594_revision') && tp.includes('int v=1594;'));
assert(!/CPU_OFF|CPU_SUSPEND|sweetc2/.test(h));
assert(!/hakios_acpm_dvfs_set\s*\(\s*0u?\s*,/.test(cpu), 'MIF DVFS must remain untouched');

for (const sym of [
  'P1594_BIG_IDLE_FLOOR_KHZ = 598000u',
  'P1594_STORM_LIT_CAP_KHZ = 832000u',
  'P1594_INT_IDLE_KHZ = 178000u',
  'P1594_DISP_IDLE_KHZ = 200000u',
  'P1594_FSYS0_IDLE_KHZ = 134000u',
  'p1594_fg_update',
  'p1594_idle_big_cores',
  'p1594_bus_raw_eligible',
  'p1594_chg_nearfull_warm',
]) {
  assert(h.includes(sym), 'missing header symbol: ' + sym);
}

assert(cpu.includes('#include "hakios.p1594_bus.h"'));
assert(cpu.includes('p1594_bus_stats') && cpu.includes('scope=p1594_static_bus_dvfs_and_mfc_gate'));
assert(cpu.includes('hakios_p1594_bus_wake_sync') && cpu.includes('p1594_bus_active'));
assert(acpm.includes('hakios_p1594_acpm_clean') && acpm.includes('hakios_p1594_cmu_live_khz'));

/* Ensure psr_wake restores bus BEFORE acquiring spinlock psr_lock */
const wakeIdx = dpu.indexOf('psr_wake(void)');
assert(wakeIdx > 0);
const wakeBody = dpu.slice(wakeIdx, wakeIdx + 220);
const wakePos = wakeBody.indexOf('hakios_p1594_bus_wake_sync();') >= 0
  ? wakeBody.indexOf('hakios_p1594_bus_wake_sync();')
  : wakeBody.indexOf('hakios_p1594_bus_wake_reason_sync(16u);');
assert(wakePos > 0 && wakePos < wakeBody.indexOf('lck_spin_lock(&psr_lock);'));
assert(dpu.includes('hakios_p1594_dpu_psr_idle_ms'));

assert((mali.includes('hakios_p1594_bus_wake_sync();') || mali.includes('hakios_p1594_bus_wake_reason_sync(32u);')) && mali.includes('hakios_p1594_gpu_is_off'));
assert(mfc.includes('p1594_mfc_sleep_locked') && mfc.includes('p1594_mfc_wake_locked') && mfc.includes('hakios_p1594_mfc_stats_get'));
assert(!mfc.includes('if (!p545_mfc_ready)'), 'P1594 MFC idle gate must not be blocked by p545_mfc_ready on c68=1 boots');
const mfcSleep = mfc.slice(mfc.indexOf('p1594_mfc_sleep_locked(void)'), mfc.indexOf('hakios_p1594_mfc_is_idle'));
assert(mfcSleep.includes('P545_MFC_QCH') && !mfcSleep.includes('MFC_BUS_USER') && !mfcSleep.includes('TOP_GATE') && !mfcSleep.includes('MFC_QCH_FIRST'),
  'P1594 MFC idle gate must only mutate qualified P545_MFC_QCH (0x302C) leaf');
assert(inp.includes('p1594_chg_nearfull_warm') && inp.includes('p1594_chg_rearm_eligible'));
assert(doc.includes('P1594') && doc.includes('178000') && doc.includes('p1594_bus_stats'));

console.log('PASS P1594 static-screen ACPM bus DVFS, MFC PD gate, sticky-FG park and storm containment contract');
