import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import {execFileSync} from 'node:child_process';
const root=path.resolve(import.meta.dirname,'../..');
const get=p=>fs.readFileSync(path.join(root,p),'utf8');
const cpu=get('drivers/power/exynos/hakios.exynos_cpufreq.c');
const acpm=get('drivers/soc/exynos/hakios.exynos_acpm.c');
const hdr=get('drivers/power/exynos/hakios.p1596_diag.h');
const impl=get('drivers/power/exynos/hakios.p1596_diag_impl.h');
const map=get('drivers/map');
const base='fd3b4a8a52eb4cfd1f778a28ef1d8054d308f1d6';
for(const file of ['drivers/power/exynos/hakios.p1596_mif676.h','drivers/power/exynos/hakios.p1595_mif.h','drivers/power/exynos/hakios.p1594_bus.h']){
 const old=execFileSync('git',['show',base+':'+file],{cwd:root,encoding:'utf8'});
 assert.equal(get(file).replace(/\r\n/g,'\n'),old.replace(/\r\n/g,'\n'),'policy header changed: '+file);
}
const oldCPU=execFileSync('git',['show',base+':drivers/power/exynos/hakios.exynos_cpufreq.c'],{cwd:root,encoding:'utf8'});
const calls=s=>[...s.matchAll(/(?:hakios_acpm_dvfs_set|hakios_p1595_mif_set)\(\s*([^);]+)\)/g)].map(m=>m[0]);
assert.deepEqual(calls(cpu),calls(oldCPU),'ACPM/MIF write-call sequence changed');
assert(cpu.includes('if (e_fsys != 0 || e_int != 0 || e_disp != 0)\n\t\tp1594_bus_st.fault = true;'),
 'DIAG must not extend P1596 Bus fault policy to MIF evidence');
for(const n of ['p1596_trace_info','p1596_trace_page0','p1596_trace_page170','p1596_clock_page15','p1596_trace_block0','p1596_trace_block1'])
 assert(impl.includes(n.split(/\d+$/)[0]) || impl.includes(n),'missing sysctl family '+n);
assert.equal((impl.match(/P96D_TRACE_PAGE\(\d+\);/g)||[]).length,171);
assert.equal((impl.match(/P96D_CLOCK_PAGE\(\d+\);/g)||[]).length,16);
for(const n of ['P96D_E_ENTER_BEGIN','P96D_E_RESTORE_BEGIN','P96D_E_RESTORE_FAIL','P96D_E_BLOCK','P96D_E_NO_SETTLED','P96D_CLOCK_PLL_INVALID','P96D_CLOCK_ALT_PARENT'])
 assert(hdr.includes(n),'missing event '+n);
for(const n of ['p96d_clock_capture(P96D_CLOCK_PRE)','p96d_clock_tick();','p96d_block_update','p96d_note_wake(P96D_SRC_TOUCH)','p96d_note_wake(P96D_SRC_FINGERS)','p96d_note_wake(P96D_SRC_FRAME)','P96D_STAGE_MIF_WAKE','P96D_STAGE_INT_WAKE','P96D_STAGE_DISP_WAKE'])
 assert(cpu.includes(n),'missing instrumentation '+n);
assert(acpm.includes('bool hakios_p1596_diag_clock_read(struct p96d_clock *dst)'));
assert(acpm.includes('dst->pll_a=first[P545_MIF_PLL]'));
assert(acpm.includes('P96D_CLOCK_TOP_UNSTABLE'));
assert(acpm.includes('P96D_CLOCK_ALT_PARENT'));
assert(!impl.includes('ml_io_map('),'no MMIO in sysctl ring read');
assert(impl.includes('CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN'));
assert(impl.includes('char out[396]'));
assert(map.includes('power/exynos bsd/dev/hakios.p1596_diag_impl.h'));
assert(map.includes('power/exynos bsd/dev/hakios.p1596_diag.h'));
console.log('PASS P1596-DIAG source contract: P1596 policy frozen, ACPM writes unchanged, trace schema');
