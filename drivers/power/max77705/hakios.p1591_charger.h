#ifndef HAKIOS_P1591_CHARGER_H
#define HAKIOS_P1591_CHARGER_H
#include "hakios.p1548_charge.h"
/* P1591 / Rev15.2.71 MAX77705 charger policy correction:
 * 1. VSAFE0V polarity (CC_STATUS1 0x0B bit 3 = 0x08): per Maxim USBC/CCIC
 *    specification (MAX77958/MAX77705), bit 3 = 1 means VBUS > vSafe0V
 *    (normal plugged-in 5V state) and 0 means VBUS < vSafe0V. Genuine CC1
 *    fault bits are VCONNOCP(0x20), VCONNSC(0x10), AttachSrcErr(0x04), and
 *    WATER ConnStat(0x02) -> fault mask 0x36.
 * 2. Sink-mode PD hard reset (PD_STATUS0 0x19 HARDRESET_SENT / 0x16
 *    HARDRESET_RECEIVED): per Samsung max77705_pd.c:507-528, Sink mode takes
 *    no VBUS action and max77705_charger.c:288-298 kicks WDT independently.
 *    Decouple Sink PD16/PD19 from blocking WDT while retaining all battery,
 *    thermal, voltage, CHGIN, BAT_DTLS, AICL, and real CC fault guards.
 * 3. Safe 900mA input / <=450mA charge lease: allow CNFG_09 = 0x23 (900mA)
 *    on verified Sink CC or dry BC1.2 CDP (BC82) while keeping CNFG_02
 *    strictly <= 450mA and rolling CNFG_09 back to <= 475mA on AICL sag,
 *    thermal rise, fault, or detach. */
enum {
    P1591_CC1_FAULT_MASK = 0x36u,
    P1591_CC1_VBUS_PRESENT = 0x08u
};
static inline bool p1591_cc1_ok_vbus(uint8_t cc1){
    return (cc1 & P1591_CC1_FAULT_MASK) == 0u && (cc1 & P1591_CC1_VBUS_PRESENT) != 0u;
}
static inline unsigned p1591_rp_ma(uint8_t cc0, uint8_t cc1){
    unsigned pin = cc0 >> 6, rp = (cc0 >> 4) & 3u;
    if ((cc0 & 7u) != 1u || (pin != 1u && pin != 2u) || !p1591_cc1_ok_vbus(cc1))
        return 0u;
    return rp == 1u ? 500u : rp == 2u ? 1500u : rp == 3u ? 3000u : 0u;
}
static inline bool p1591_charge_cap_ok(const struct p142_charge_in *i){
    return (i->c02 & 63u) <= 9u;
}
static inline bool p1591_limits_ok(const struct p142_charge_in *i, bool allow_900){
    unsigned in_ma = p142_input_ma(i->c09);
    return p1591_charge_cap_ok(i) && in_ma <= (allow_900 ? 900u : 500u);
}
static inline unsigned p1591_cc_path(const struct p142_charge_in *i, bool cc_valid, uint8_t cc0, uint8_t cc1, bool owned_900){
    if (!cc_valid) return P1548_CC_BLOCKED;
    if (p1591_rp_ma(cc0, cc1)) return P1548_CC_VERIFIED;
    if (cc0 == 0x00u && p1591_cc1_ok_vbus(cc1) && p1548_physical_input(i) && p1591_limits_ok(i, owned_900))
        return P1548_CC_LEGACY_WITNESS;
    return P1548_CC_BLOCKED;
}
static inline bool p1591_cc_safe(const struct p142_charge_in *i, bool cc_valid, uint8_t cc0, uint8_t cc1, bool owned_900){
    if (!cc_valid) return false;
    if (p1591_rp_ma(cc0, cc1)) return true;
    return cc0 == 0x00u && p1591_cc1_ok_vbus(cc1) && i->valid && (i->bc & 128u) &&
        (i->st1 >> 4) == 2u && ((i->dtls00 >> 5) & 3u) == 3u && (i->ok & 0x4cu) == 0x4cu &&
        p1591_limits_ok(i, owned_900);
}
static inline unsigned p1591_wdt_guard(const struct p142_charge_in *i, bool cc_valid, uint8_t cc0, uint8_t cc1, bool latched, bool owned_900){
    unsigned why = latched ? P1548_LATCH : 0u;
    if (!i->valid || !cc_valid || !i->temp_valid) return why | P1548_READ;
    unsigned source = p142_source_of(i->bc), chg = i->dtls01 & 15u;
    unsigned path = p1591_cc_path(i, cc_valid, cc0, cc1, owned_900);
    bool legacy_bc = i->bc == 0x85u && i->host && p1548_inherited_limit(i);
    if (!p1548_physical_input(i) || source == P142_NONE ||
        (source == P142_UNKNOWN && !legacy_bc)) why |= P1548_SOURCE;
    if (!path) why |= P1548_CC;
    if (path == P1548_CC_LEGACY_WITNESS && !p1591_limits_ok(i, owned_900)) why |= P1548_INHERITED_LIMIT;
    if (i->bc == 0x85u && !p1548_inherited_limit(i)) why |= P1548_INHERITED_LIMIT;
    if (i->temp < 1000 || i->temp > 3900) why |= P1548_TEMP;
    if (i->uv < 3000000 || i->uv > 4350000 || p142_float_mv(i->c04) > 4350u) why |= P1548_VOLT;
    if (((i->dtls01 >> 4) & 7u) != 3u || chg > 4u || (i->dtls02 & 15u) ||
        ((i->c00 & 15u) != 4u && (i->c00 & 15u) != 5u)) why |= P1548_STATE;
    if (!(i->c00 & 16u)) why |= P1548_WDT_OFF;
    if (chg == 11u) why |= P1548_WDT_EXPIRED;
    if ((i->c06 & 12u) != 12u) why |= P1548_PROTECT;
    return why;
}
static inline bool p1591_pd_sink_benign(uint8_t cc0, uint8_t cc1, uint8_t pd0, uint8_t pd1){
    return (pd0 == 0x16u || pd0 == 0x19u) && (cc0 & 7u) <= 1u &&
        !(cc0 & 8u) && !(pd1 & 0x80u) && p1591_cc1_ok_vbus(cc1);
}
static inline bool p1591_wdt_pd_block(bool valid, uint8_t cc0, uint8_t cc1, uint8_t pd0, uint8_t pd1){
    if (!valid) return true;
    if ((cc0 & 7u) == 2u || (pd1 & 0x80u)) return true; /* Never kick charger WDT in SRC/DFP role */
    if (!p1591_cc1_ok_vbus(cc1)) return true;
    if (!pd0 || p1591_pd_sink_benign(cc0, cc1, pd0, pd1)) return false;
    return !p1591_rp_ma(cc0, cc1);
}
/* Clean source classes for 900mA input-only lease (CNFG_02 strictly <= 450mA):
 * Path 1: BC1.2 CDP (0x82) + verified Sink CC (Rp >= 500mA, VBUS > vSafe0V, no fault)
 * Path 2: BC1.2 SDP (0x81) + verified Sink CC with Rp >= 1500mA (no fault)
 * Path 3: BC1.2 CDP (0x82) + dry/VBUS-present CC00/08 (no fault, pre-attach POR/USB-A hub) */
static inline unsigned p1591_source_path(const struct p142_charge_in *i, bool cv, uint8_t c0, uint8_t c1){
    if (!cv || !i->valid || (c0 & 8u)) return 0u;
    unsigned rp = p1591_rp_ma(c0, c1);
    if (rp) {
        if (i->bc == 0x82u) return 1u;
        if (i->bc == 0x81u && rp >= 1500u) return 2u;
        return 0u;
    }
    if (i->bc == 0x82u && c0 == 0x00u && p1591_cc1_ok_vbus(c1)) return 3u;
    return 0u;
}
static inline unsigned p1591_source_guard(const struct p142_charge_in *i, bool cv, uint8_t c0, uint8_t c1, uint64_t epoch){
    unsigned why = 0u;
    unsigned path = p1591_source_path(i, cv, c0, c1);
    if (!i->valid || !i->temp_valid) why |= 1u;
    if (!epoch || !i->host || (i->bc != 0x82u && !(i->bc == 0x81u && path == 2u))) why |= 2u;
    if (!cv || !path) why |= 4u;
    if (p1591_wdt_guard(i, cv, c0, c1, false, true)) why |= 8u;
    if (!p1591_limits_ok(i, true)) why |= 16u;
    return why;
}
/* P1591 IRQ quarantine: block on read failure, post-baseline SYSMSG/POR/errors,
 * real CC faults (WATER, VCONNOCP, VCONNSC, AttachSrcErr, SOURCE role), or
 * non-benign PD messages. Do not permanently quarantine on initial DRY VCONNSC
 * or Sink-mode HARDRESET_SENT/RECEIVED when VBUS > vSafe0V and dry. */
static inline unsigned p1591_irq_reason(bool valid, bool baseline, uint8_t uic, uint8_t cc, uint8_t pd,
        uint8_t sysmsg, uint8_t pdmsg, uint8_t cc0, uint8_t cc1, uint8_t pd1){
    if (!valid) return 1u;
    unsigned reason = 0u;
    if ((uic & 0x40u) && sysmsg != 0u && (baseline || sysmsg != 5u)) reason |= 2u;
    if ((pd & 0x80u) && pdmsg != 0u && !p1591_pd_sink_benign(cc0, cc1, pdmsg, pd1)) reason |= 4u;
    if ((cc1 & P1591_CC1_FAULT_MASK) || (cc0 & 7u) == 2u || (pd1 & 0x80u)) reason |= 8u;
    if ((cc & 0xb0u) != 0u) {
        bool dry_vconnsc_only = (cc & 0xb0u) == 0x10u && !(cc1 & 2u);
        if (!dry_vconnsc_only || !p1591_cc1_ok_vbus(cc1)) reason |= 8u;
    }
    return reason;
}
static inline bool p1591_lifecycle_ok(bool valid, uint8_t sysmsg, uint8_t pdmsg, uint8_t cc0, uint8_t cc1,
        uint8_t pd1, unsigned por_edges, unsigned invalid_reads){
    if (!valid || por_edges != 0u || invalid_reads != 0u) return false;
    if (sysmsg != 0u && sysmsg != 5u) return false;
    if (!p1591_cc1_ok_vbus(cc1) || (cc0 & 7u) == 2u || (pd1 & 0x80u)) return false;
    if (pdmsg != 0u && !p1591_pd_sink_benign(cc0, cc1, pdmsg, pd1)) return false;
    return true;
}
static inline unsigned *p1591_irq_block_slot(void){
    static unsigned blocked;
    return &blocked;
}
/* P1592 thermal hysteresis re-arm for 900mA input lease:
 * Only after a verified thermal-only rollback (guard==64), require sustained
 * SoC <= 64 C, battery <= 37 C and healthy AICL for 15 s (capped at 16/boot). */
enum {
    P1592_CHG_TRIP_MC = 70000,
    P1592_CHG_REARM_SOC_MC = 64000,
    P1592_CHG_REARM_BATT_DC = 3700,
    P1592_CHG_REARM_HOLD_MS = 15000u,
    P1592_CHG_REARM_MAX = 16u
};
struct p1592_chg_hyst {
    uint64_t cool_since_ms;
    unsigned rearms;
};
static inline bool p1592_chg_hyst_should_rearm(struct p1592_chg_hyst *s,
        uint64_t now_ms, bool thermal_only_rollback,
        int hottest_mc, int batt_dc, bool aicl_ok, bool temp_valid) {
    if (!thermal_only_rollback || s->rearms >= (unsigned)P1592_CHG_REARM_MAX) {
        s->cool_since_ms = 0;
        return false;
    }
    bool cool = temp_valid && aicl_ok &&
        hottest_mc >= 1000 && hottest_mc <= P1592_CHG_REARM_SOC_MC &&
        batt_dc >= 1000 && batt_dc <= P1592_CHG_REARM_BATT_DC;
    if (!cool) {
        s->cool_since_ms = 0;
        return false;
    }
    if (!s->cool_since_ms || now_ms < s->cool_since_ms) {
        s->cool_since_ms = now_ms ? now_ms : 1u;
        return false;
    }
    if (now_ms - s->cool_since_ms < (uint64_t)P1592_CHG_REARM_HOLD_MS)
        return false;
    s->cool_since_ms = 0;
    s->rearms++;
    return true;
}
#endif
