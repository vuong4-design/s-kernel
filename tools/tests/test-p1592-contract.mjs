import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const read = p => fs.readFileSync(path.join(root, p), 'utf8').replace(/\r\n/g, '\n');

const h92 = read('drivers/power/exynos/hakios.p1592_thermal.h');
const cpu = read('drivers/power/exynos/hakios.exynos_cpufreq.c');
const ssp = read('drivers/input/ssp/hakios.ssp.c');
const h91 = read('drivers/power/max77705/hakios.p1591_charger.h');
const inp = read('drivers/power/max77705/hakios.p1551_input.h');
const prv = read('drivers/power/hakios.thermal_provider.c');
const map = read('drivers/map');
const doc = read('docs/s9-p1592.md');

for (const k of [
  'P1592_THERM_L1_MC = 70000',
  'P1592_THERM_L4_MC = 85000',
  'P1592_THERM_HYST_MC = 6000',
  'P1592_LIT_IDLE_FLOOR_KHZ = 598000u',
  'p1592_therm_step',
  'p1592_therm_big_cap_khz',
  'p1592_therm_lit_cap_khz',
  'p1592_idle_big_cores',
  'p1592_idle_force_unpark',
  'p1592_little_idle_floor',
  'p1592_mag_idle_eligible',
]) assert(h92.includes(k), `missing ${k} in hakios.p1592_thermal.h`);

assert(map.includes('power/exynos bsd/dev/hakios.p1592_thermal.h'));
assert(cpu.includes('#include "hakios.p1592_thermal.h"'));
assert(cpu.includes('p1592_thermal_stats') && cpu.includes('p1592_therm_step('));
assert(cpu.includes('p1592_idle_big_cores(') && cpu.includes('p1592_idle_force_unpark('));
assert(cpu.includes('p1592_little_idle_floor('));
assert(cpu.indexOf('static void cores_set(uint32_t cores, uint64_t now);') < cpu.indexOf('boost(uint64_t now)'), 'cores_set forward decl must precede boost()');

assert(ssp.includes('#include "hakios.p1592_thermal.h"'));
assert(ssp.includes('p1592_mag_idle_eligible('));
assert(ssp.includes('(mag_quiet || p1592_mag_quiet)'));

assert(h91.includes('P1592_CHG_TRIP_MC = 70000') && h91.includes('P1592_CHG_REARM_SOC_MC = 64000'));
assert(h91.includes('p1592_chg_hyst_should_rearm'));
assert.equal((inp.match(/charger_write\(/g) || []).length, 2, 'must preserve exact 2 charger_write calls');
assert(inp.includes('p1592_chg_hyst_should_rearm(') && inp.includes('hottest>=67000') && inp.includes('rearms=%u'));

assert(prv.includes('p1592_revision') && prv.includes('int v=1592;'));
assert(doc.includes('598 MHz') && doc.includes('70/75/80/85') || doc.includes('70 C'));

console.log('PASS P1592 idle thermal floor, BIG soft-park, early thermal ceiling, SSP_MAG and charger hysteresis contract');
