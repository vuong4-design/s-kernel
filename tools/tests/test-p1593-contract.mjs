import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const read = p => fs.readFileSync(path.join(root, p), 'utf8').replace(/\r\n/g, '\n');

const h93 = read('drivers/power/exynos/hakios.p1593_power.h');
const map = read('drivers/map');
const cpu = read('drivers/power/exynos/hakios.exynos_cpufreq.c');
const ssp = read('drivers/input/ssp/hakios.ssp.c');
const abox = read('drivers/audio/abox/hakios.exynos_abox.c');
const aud = read('drivers/audio/hakios.audio.c');
const bt = read('drivers/bluetooth/bcm4361/hakios.bcm4361_bt.c');
const pcie = read('drivers/wifi/brcmfmac/hakios.exynos_pcie.c');
const lx = read('drivers/wifi/lx/hakios.lx.c');
const cfg = read('wifi/lx/brcmfmac/lx_cfg.c');
const pci = read('wifi/lx/brcmfmac/lx_pci.c');
const prv = read('drivers/power/hakios.thermal_provider.c');
const doc = read('docs/s9-p1593.md');

for (const k of [
  'P1593_MOVING_GAP_MAX_MS = 50u',
  'P1593_FG_IDLE_MAX_LOAD = 25u',
  'P1593_FG_UNPARK_LOAD = 40u',
  'P1593_BG_BIG_CAP_KHZ = 858000u',
  'P1593_BG_LIT_CAP_KHZ = 1248000u',
  'p1593_frame_is_moving',
  'p1593_idle_big_cores',
  'p1593_bg_storm_big_cap_khz',
  'p1593_bg_storm_lit_cap_khz',
  'p1593_wifi_backoff_ms',
  'p1593_bt_idle_wait_ms',
  'p1593_abox_idle_eligible',
  'p1593_mag_gnss_busy',
  'p1593_mag_dwell_ready',
]) assert(h93.includes(k), `missing ${k} in hakios.p1593_power.h`);

assert(!h93.includes('NSEC_PER_MSEC') && !h93.includes('<kern/'), 'hakios.p1593_power.h must stay pure C11');
assert(map.includes('power/exynos bsd/dev/hakios.p1593_power.h'));

assert(cpu.includes('#include "hakios.p1593_power.h"'));
assert(cpu.includes('p1593_frame_is_moving(') && cpu.includes('p1593_idle_big_cores('));
assert(cpu.includes('p1593_bg_storm_big_cap_khz(') && cpu.includes('p1593_bg_storm_lit_cap_khz('));
assert(cpu.includes('p1593_power_stats') && cpu.includes('scope=p1593_idle_power_gate'));

assert(ssp.includes('#include "hakios.p1593_power.h"'));
assert(ssp.includes('p1593_mag_gnss_busy(deny)') && ssp.includes('p1593_mag_dwell_ready(') && ssp.includes('hakios_p1593_mag_rate_get'));

assert(abox.includes('#include "hakios.p1593_power.h"'));
assert(abox.includes('p1593_abox_idle_eligible(') && abox.includes('p1593_abox_release_clocks('));
assert(abox.includes('p1593_abox_resume(') && abox.includes('hakios_p1593_abox_stats_get'));
assert(aud.includes('hakios_p1593_abox_wake'));

assert(bt.includes('#include "hakios.p1593_power.h"'));
assert(bt.includes('p1593_bt_hw_suspend(') && bt.includes('p1593_bt_hw_resume('));
assert(bt.includes('p1593_bt_idle_wait_ms(') && bt.includes('hakios_p1593_bt_stats_get'));

assert(pcie.includes('hakios_exynos_pcie_idle_gate') && pcie.includes('ELBI_QCH_SEL, 0xfffu'));
assert(lx.includes('"p1593_wifi_power_off"') && lx.includes('"p1593_wifi_power_on"') && lx.includes('"p1593_wifi_auto_pm"'));
assert(cfg.includes('lx_os_option("p1593_wifi_power_on")') && cfg.includes('lx_os_option("p1593_wifi_power_off")'));
assert(pci.includes('lx_os_option("p1593_wifi_ui_off")') && pci.includes('lx_os_option("p1593_wifi_idle_backoff")'));

assert(prv.includes('p1593_revision') && prv.includes('int v=1593;'));
assert(doc.includes('P1593') && doc.includes('50 ms') && doc.includes('p1593_power_stats'));

console.log('PASS P1593 idle hardware power gate, static-frame filter, daemon storm clamp and peripheral sleep contract');
