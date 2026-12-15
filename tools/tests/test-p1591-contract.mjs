import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const read = p => fs.readFileSync(path.join(root, p), 'utf8').replace(/\r\n/g, '\n');

const h91 = read('drivers/power/max77705/hakios.p1591_charger.h');
const pol = read('drivers/power/max77705/hakios.p1549_policy.h');
const mgr = read('drivers/power/max77705/hakios.p1549_manager.h');
const src = read('drivers/power/max77705/hakios.p1552_source.h');
const inp = read('drivers/power/max77705/hakios.p1551_input.h');
const drv = read('drivers/power/max77705/hakios.max77705.c');
const prv = read('drivers/power/hakios.thermal_provider.c');
const map = read('drivers/map');
const doc = read('docs/s9-p1591.md');

for (const k of [
  'P1591_CC1_FAULT_MASK = 0x36u',
  'P1591_CC1_VBUS_PRESENT = 0x08u',
  'p1591_cc1_ok_vbus',
  'p1591_rp_ma',
  'p1591_wdt_pd_block',
  'p1591_pd_sink_benign',
  'p1591_source_path',
  'p1591_source_guard',
  'p1591_irq_reason',
  'p1591_lifecycle_ok',
  'p1591_irq_block_slot',
  '(i->c02 & 63u) <= 9u',
]) assert(h91.includes(k), `missing ${k} in hakios.p1591_charger.h`);

assert(pol.includes('#include "hakios.p1591_charger.h"'));
assert(pol.includes('p1591_lease_matches'));
assert(pol.includes('bool p1591=s->p1591;') || pol.includes(',p1591=s->p1591;'));
assert(mgr.includes('p1591_wdt_pd_block('));
assert(src.includes('p1591_irq_generation') && src.includes('p1591_lifecycle_ok'));
assert(!/charger_write\(|usbsw_write\(|OPCODE_WRITE|read8\(MUIC,0x0[2-5]/.test(src));
assert.equal((inp.match(/charger_write\(/g) || []).length, 2, 'must preserve exact 2 charger_write calls');
assert(inp.includes('p1591_charger_stats') && inp.includes('p1591_source_guard'));
assert(drv.includes('p1549_st.p1591=') && drv.includes('p1591_input_profile=') && drv.includes('p1591_irq_reason(') && drv.includes('p1591_pd_sink_benign('));
assert(prv.includes('p1591_revision') && prv.includes('int v=1591;'));
assert(map.includes('power/max77705 bsd/dev/hakios.p1591_charger.h'));
assert(doc.includes('VSAFE0V') && doc.includes('PD19') && doc.includes('900 mA'));

// Verify include/declaration order in combined translation unit
const tu = drv
  .replace('#include "hakios.p1549_policy.h"', () => pol.replace('#include "hakios.p1591_charger.h"', () => h91))
  .replace('#include "hakios.p1549_manager.h"', () => mgr)
  .replace('#include "hakios.p1552_source.h"', () => src)
  .replace('#include "hakios.p1551_input.h"', () => inp);
assert(tu.indexOf('p1591_irq_block_slot(void)') < tu.indexOf('p1591_irq_reason(event_ok'));
assert(tu.indexOf('p1591_input_profile;') < tu.indexOf('p1591_input_profile?'));
assert(tu.indexOf('p1591_input_profile;') < tu.indexOf('p1591_input_profile=p1562_input_profile'));

console.log('PASS P1591 VSAFE0V fix, Sink PD19 WDT decoupling, 900/450mA input lease and TU order contract');
