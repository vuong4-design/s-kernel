#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "../../drivers/input/ssp/hakios.p1601_shub.h"
#include "../../drivers/input/touch/hakios.p1602_touch_quiet.h"

int
main(void)
{
    /* Fix 1B: steady-state 'shub: hub log:' suppression */
    assert(p1601_hub_text_suppress(true, true, false, "log",
        "ff25 Q5507368D $632340I GlOnChipReqMgr::GetIndoorStatus: No sats@435"));
    assert(p1601_hub_text_suppress(true, true, false, "log",
        "ff14 Q5507543D #632516D GlMe_PeIfImpl::SendAsicDacData"));
    /* Pre-boot or shub_log=1 or disabled -> never suppress */
    assert(!p1601_hub_text_suppress(false, true, false, "log", "GlMeImpl"));
    assert(!p1601_hub_text_suppress(true, false, false, "log", "GlMeImpl"));
    assert(!p1601_hub_text_suppress(true, true, true, "log", "GlMeImpl"));
    /* Exceptions and fault/assert/reset lines -> never suppress */
    assert(!p1601_hub_text_suppress(true, true, false, "EXCEPTION", "GlMeImpl"));
    assert(!p1601_hub_text_suppress(true, true, false, "log", "ERR: baseband timeout"));
    assert(!p1601_hub_text_suppress(true, true, false, "log", "ASSERT failed at line 42"));
    assert(!p1601_hub_text_suppress(true, true, false, "log", "WDT reset triggered"));
    assert(!p1601_hub_text_suppress(true, true, false, "log", "Chip Panic"));
    /* Existing 'says' rules intact */
    assert(p1601_hub_text_suppress(true, true, false, "says", "[SSP_MCU] Sensor_Accel"));
    assert(!p1601_hub_text_suppress(true, true, false, "says", "boot ok"));

    /* Fix 2: s6sy761 boot-quiet seed predicate */
    assert(p1602_touch_boot_seed_eligible(true, true, false, 0, 0, false, false, 12, 2));
    /* Must NOT seed if disabled, pre-boot, already seeded, touched, finger down, IRQ low, or bad bus */
    assert(!p1602_touch_boot_seed_eligible(false, true, false, 0, 0, false, false, 12, 2));
    assert(!p1602_touch_boot_seed_eligible(true, false, false, 0, 0, false, false, 12, 2));
    assert(!p1602_touch_boot_seed_eligible(true, true, true, 0, 0, false, false, 12, 2));
    assert(!p1602_touch_boot_seed_eligible(true, true, false, 1, 0, false, false, 12, 2));
    assert(!p1602_touch_boot_seed_eligible(true, true, false, 0, 1, false, false, 12, 2));
    assert(!p1602_touch_boot_seed_eligible(true, true, false, 0, 0, true, false, 12, 2));
    assert(!p1602_touch_boot_seed_eligible(true, true, false, 0, 0, false, true, 12, 2));
    assert(!p1602_touch_boot_seed_eligible(true, true, false, 0, 0, false, false, 1500, 1000));

    printf("PASS P1602 GNSS hub-log suppression + s6sy761 boot-quiet seed unit tests\n");
    return 0;
}
