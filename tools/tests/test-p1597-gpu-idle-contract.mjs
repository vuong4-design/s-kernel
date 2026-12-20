import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';

const root = path.resolve(import.meta.dirname, '../..');
const read = (p) => fs.readFileSync(path.join(root, p), 'utf8').replace(/\r\n/g, '\n');

const hdr = read('drivers/gpu/mali/hakios.p1597_gpu_idle.h');
const mali = read('drivers/gpu/mali/hakios.mali.c');
const lab = read('drivers/gpu/mali/hakios.mali_lab.h');
const map = read('drivers/map');

assert(map.includes('gpu/mali bsd/dev/hakios.p1597_gpu_idle.h'), 'missing drivers/map entry');
assert(mali.includes('#include "hakios.p1597_gpu_idle.h"'), 'missing header include in hakios.mali.c');
assert(!/CPU_OFF|CPU_SUSPEND|PE_parse_boot_argn/.test(hdr), 'header must not add boot-args or PSCI changes');

/* Paired grace/cooldown under c68=1 uses pure Mali wake latency while guarding total wake latency */
assert(mali.includes('uint64_t gpu_wake_ns=g3d_lab_last_wake_us?g3d_lab_last_wake_us*1000ULL:wake_ns;'));
assert(mali.includes('p1597_gpu_grace_next(&p1542_gpu_long_streak,off_ns,gpu_wake_ns,wake_ns)'));
/* Legacy p1542 path preserved for non-c68 profiles */
assert(mali.includes('p1542_grace_next(&p1542_gpu_long_streak,off_ns,wake_ns)'));

/* Sustained lease rollover under c68=1 preserves all fault latches and thermal/display guards */
assert(lab.includes('p1597_gpu_clean(p1537_gpu_result,p1539_gpu_stop,fault_any,p1537_gpu_wake_failed,'));
assert(lab.includes('p1597_gpu_plan(p1547_gpu_spent_ms,p1547_gpu_gates,p1547_gpu_sessions,p1539_gpu_stop,p1547_gpu_last_clean,since)'));
assert(lab.includes('if(p1596_gpu_shadow_profile)p1539_gpu_limit=p1597_gpu_gate_limit(p1547_gpu_gates);'));

/* Thermal, MIF, bus, charger, and CPU frequency policies must remain untouched vs base 112a2d2 */
const base = '112a2d2bd0f7dedd759113c4610f9530580ed973';
for (const untouched of [
  'drivers/power/exynos/hakios.exynos_cpufreq.c',
  'drivers/power/exynos/hakios.p1596_mif676.h',
  'drivers/power/hakios.p1547_policy.h',
  'drivers/power/hakios.thermal_provider.c',
  'drivers/soc/exynos/hakios.exynos_acpm.c',
  'drivers/media/mfc/hakios.exynos_mfc.c',
]) {
  const diff = execFileSync('git', ['diff', base, '--', untouched], { cwd: root, encoding: 'utf8' });
  assert.equal(diff, '', 'unexpected change to untouched policy file: ' + untouched);
}

console.log('PASS P1597 GPU idle contract and policy isolation');
