#define HAKIOS_SOC_FIXED
/*
 * The Galaxy S9's battery (starlte, Exynos 9810): its fuel gauge and charger, both blocks of a Maxim MAX77705 on the I2C
 * of USI03 of the CMGP block (HSI2C at 0x14360000), read every few seconds and handed to iOS's power source through
 * hakios_battery_report() (drivers/power/hakios.battery.c). Only with boot-arg max77705=1: every address below belongs
 * to this phone.
 *
 * THIS DRIVER ONLY READS THE CHIP, except watchdog keepalive (legacy max77705_wdt=1 or guarded S9 c48=1, below). The MAX77705 is the
 * phone's charger: a wrong write there changes how the battery is charged. Nothing else is written to it, not even the latches its interrupt handler would clear on Android (the interrupt
 * registers are not read at all: reading them clears them). What is written is the bus's own: the clock gates of
 * CMGP's USI03, its mode word, the controller (drivers/soc/exynos/hakios.exynos_hsi2c.c).
 *
 *   the fuel gauge, 0x36: 16-bit registers, little-endian
 *     0x00 status (bit 3: no battery), 0x05 RepCap and 0x35 FullCapRep (1 mAh), 0x06 RepSOC (1/256 %),
 *     0x09 VCELL (78.125 uV), 0x0A current (signed, 1.5625 uV over the 5 mOhm sense resistor: 312.5 uA, more than 0
 *     while charging), 0x17 cycles (1/100)
 *   the charger, 0x69: 0xB2 CHG_INT_OK (bit 6 the USB input, bit 5 wireless), 0xB4 DTLS_01 ([3:0]: 0-2 charging,
 *     3-4 full, 5-7 not charging, 8 and up off)
 *   the chip, 0x66: 0x01 its revision (bits 2:0) and version (7:3)
 * The gauge learns the battery on its own and keeps that while the battery is connected (it is not removable); no model
 * is loaded by the host on Android either. The charge iOS sees is RepSOC; Android's own percentage is the same scaled to
 * a learnt maximum, so near full the two may differ by some percent. The temperature is not the gauge's (Android writes
 * an ADC thermistor's reading into it): it is the thermistor's, channel 4 of the CMGP block's ADC (0x14230000, 12 bits),
 * read as Android does (five conversions, the highest and the lowest dropped) and turned into degrees by the phone's own
 * table (battery,temp_table_adc and _data in its device tree). The ADC: CON1 0x00 (bit 2 reset, bit 1 out of reset,
 * bit 0 start), CON2 0x04 ([6:4] conversion time, [3:0] the channel), DAT 0x08 [11:0], INT_EN 0x10, INT_ST 0x14 (bit 0
 * done, 1 clears it); its clock gates CMU_CMGP +0x2018 and +0x201C, its Q-channels +0x3008 and +0x300C.
 * Sources: the phone's device tree (hsi2c@14360000, max77705 at 0x66, the fuel gauge's settings: fg_resistor 2, capacity
 * 2967 mAh; adc@14230000, the temperature table), Linux's drivers/battery_v2/max77705_fuelgauge.c, _charger.c, sec_adc.c,
 * drivers/mfd/max77705.c and drivers/iio/adc/exynos_adc.c of the S9's kernel (GPL: read for these facts, not copied).
 *
 * The bring-up is made in steps, each said in the log before it is made. Boot-arg max77705_steps=N stops after the
 * first N:
 *   1  map the bus's blocks and read what they are set to   (nothing written)
 *   2  the bus's clocks on and USI03 to I2C, the ADC's on    (the first writes)
 *   3  the bus reset and set to 400 kHz
 *   4  read the chip's revision, the gauge and the charger once
 *   5  report every 5 seconds (the default)
 *
 * Boot-arg max77705_diag=1 (read-only, off by default): for the charging and the power measurements, at step 4 and with
 * every 5-minute line, the charger's own state as it is, raw: CHG_INT_OK and DETAILS_00-03 (0xB2-0xB6) and CNFG_00-14
 * (0xB7-0xC5), with what the Android driver names in them (CNFG_00 [3:0] the mode, bit 4 WDTEN, the charger's watchdog;
 * DETAILS_00 [6:5] CHGIN_DTLS, 3 a valid input; DETAILS_01 [3:0] CHG_DTLS, [6:4] BAT_DTLS; DETAILS_02 [3:0] BYP_DTLS;
 * CNFG_02 [5:0] the fast-charge current, 50 mA a step; CNFG_09 [6:0] the input's limit). 0xB0 (CHG_INT) is not read:
 * reading it clears it. Boot-arg max77705_fg_s=S (5 to 600, read-only): a short gauge line every S seconds (rounded to
 * the 5 s poll) with AvgCurrent (0x0B) and QH (0x4D, the raw coulomb counter, to difference) besides Current,
 * for a drain measured over minutes rather than read off a percentage.
 *
 * Boot-arg max77705_diag_s=S  read-only charger register snapshots every S seconds with max77705_diag=1 (30 to 300, multiples of 5 s).
 * read-only charger register snapshot every S seconds rather than only at the existing 5-minute line. Never
 * reads CHG_INT (0xB0, read-to-clear), never writes charger state, and does not create another polling thread.
 * For charging/thermal experiments prefer S=30 (20 I2C register reads/30s, bounded).
 *
 * Boot-arg max77705_wdt=1 (off by default; the one write to the charger, given its go by the phone's owner on 7 November):
 * the charger's watchdog kicked, as Samsung's driver kicks it at every health poll (max77705_chg_set_wdtmr_kick()). On
 * this kernel the charger was seen to stop charging within five minutes of every boot on USB ("charging" at about 1 A,
 * then "on a charger, not charging" for the rest of the run): S-Boot leaves the watchdog on (CNFG_00 0xB7 bit 4, WDTEN)
 * and Android's driver keeps it fed; nothing here did. Every 30 s, and only while CNFG_00 reads WDTEN set: CNFG_06 (0xBD)
 * read, its bits [1:0] (WDTCLR) set to 01, the rest as read, written back. Nothing else: not WDTEN, not a current, a
 * voltage, CHGPROT or the mode. Kicked rather than switched off, the watchdog still stops the charging if this kernel
 * hangs. The log: the first kick with both registers, then a count with every 5-minute line.
 *
 * Boot-arg max77705_ipclk=MHz: the HSI2C's input clock, if step 1 says it is not the 200 MHz Android sets (the device
 * tree's default-clk); the bus's timing is worked out from it. (CMGP's mux, +0x1018 bit 0, picks the RCO oscillator at
 * 0 and CMGP's bus clock at 1; the divider is +0x1814 [3:0].)
 * The clocks forced on are the four of USI_CMGP03 in CMU_CMGP: GATE_CLK_USI_CMGP03 +0x2014, its IPCLK +0x20A8 and PCLK
 * +0x20AC, its RSTnSYNC +0x2074; its Q-channel +0x3050 (cal-if/exynos9810/cmucal-sfr.c of the S9's kernel).
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#if __has_include(<kern/hakios_p125.h>)
#include <kern/hakios_p125.h>
#else
#define P126_HAPTIC 0u
static inline unsigned hakios_p126_active(unsigned bit){(void)bit;return 0;}
static inline void hakios_p126_hit(unsigned index){(void)index;}
#endif
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/hakios.exynos_hsi2c.h>
#include <sys/hakios.input.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
SYSCTL_DECL(_kern_hakios);
#include "hakios.p127142_charge.h"
#include "hakios.p1548_charge.h"
#include "hakios.p1549_policy.h"
#include "hakios.thermal_provider.h"
#include <sys/hakios.exynos_soc.h>
#include <sys/hakios.log.h>
#include <sys/hakios.xnu.h>

/* (every line to the loader's log as well, as the other drivers do: see hakios.buttons.c) */

#define PMIC            0x66
#define CHARGER         0x69
#define GAUGE           0x36

#define FG_STATUS       0x00
#define FG_REPCAP       0x05
#define FG_REPSOC       0x06
#define FG_VCELL        0x09
#define FG_CURRENT      0x0A
#define FG_AVGCURRENT   0x0B
#define FG_QH           0x4D
#define FG_CYCLES       0x17
#define FG_FULLCAPREP   0x35
#define CHG_INT_OK      0xB2
#define CHG_DTLS_01     0xB4
#define CHG_CNFG_00     0xB7            /* bit 4 WDTEN: the charger's watchdog on */
#define CHG_CNFG_06     0xBD            /* [1:0] WDTCLR: 01 kicks the watchdog (max77705_wdt=1) */
#define CHG_WDTEN       (1u << 4)
#define CHG_WDTCLR_MASK 0x03u
#define CHG_WDTCLR      0x01u
#define WDT_KICK_POLLS  6               /* every 30 s at the 5 s poll */
#define CHG_DIAG_FIRST  0xB2            /* CHG_INT_OK: max77705_diag reads from here (not 0xB0, CHG_INT: read clears) */
#define CHG_DIAG_LAST   0xC5            /* CNFG_14 */


#define ADC_PA          EXYNOS_ADC_PA
#define ADC_CON1        0x00
#define ADC_CON2        0x04
#define ADC_DAT         0x08
#define ADC_INT_EN      0x10
#define ADC_INT_ST      0x14
#define ADC_CHANNEL     4               /* the battery's thermistor (sec-battery's adc-temp) */
static const uint32_t adc_gates[] = { 0x2018, 0x201C }, adc_qch[] = { 0x3008, 0x300C };

/* the device tree's battery,temp_table_adc and _data: the ADC's reading, and tenths of a degree */
static const uint16_t temp_adc[] = { 275, 327, 385, 451, 535, 626, 737, 864, 1013, 1210, 1361, 1554, 1769, 2007, 2239,
	                             2476, 2702, 2924, 3116, 3294, 3446, 3564, 3676 };
static const int16_t temp_data[] = { 900, 850, 800, 750, 700, 650, 600, 550, 500, 450, 400, 350, 300, 250, 200, 150, 100,
	                             50, 0, -50, -100, -150, -200 };

/*
 * The other phones of the Exynos 9810 with this chip at the same address, their batteries' own numbers: the Galaxy S9+
 * (star2lte) and the Note9 (crownlte), told apart by the loader's platform (the device_type of /arm-io, which the loader
 * writes from its loader_platform=). Same bus, same ADC channel; a bigger battery, and another thermistor curve. From
 * Samsung's device trees of the BSP (exynos9810-star2lte_eur_open_26.dts and exynos9810-crownlte_eur_open_26.dts:
 * max77705-fuelgauge capacity, battery temp_table_adc and _data). Written, not seen: nobody has run this on either phone.
 * Anything else, the S9 included, keeps the S9's numbers above, exactly as before.
 */
static const uint16_t star2lte_temp_adc[] = { 275, 336, 415, 483, 551, 667, 764, 903, 1054, 1189, 1384, 1575, 1787, 2042,
	                                      2263, 2492, 2723, 2937, 3127, 3309, 3463, 3578, 3678 };
static const uint16_t crownlte_temp_adc[] = { 313, 357, 429, 488, 571, 677, 789, 890, 920, 945, 1037, 1078, 1114, 1194,
	                                      1234, 1273, 1384, 1429, 1475, 1633, 1861, 2090, 2311, 2495, 2539, 2587, 2717,
	                                      2737, 2808, 2933, 2969, 3006, 3132, 3165, 3201, 3336, 3481, 3693, 3765 };
static const int16_t crownlte_temp_data[] = { 900, 850, 800, 750, 700, 650, 600, 560, 550, 540, 510, 500, 490, 460, 450,
	                                      440, 410, 400, 390, 350, 300, 250, 200, 160, 150, 140, 110, 100, 90, 60, 50,
	                                      40, 10, 0, -10, -50, -100, -200, -250 };
static const struct battery_board {
	const char *platform;           /* the loader's platform name, /arm-io's device_type */
	uint32_t design_mah;            /* the device tree's fuelgauge,capacity */
	const uint16_t *adc;
	const int16_t *data;
	unsigned n;
} battery_boards[] = {
	{ "starlte", 2967, temp_adc, temp_data, sizeof(temp_adc) / sizeof(temp_adc[0]) },
	{ "star2lte", 3303, star2lte_temp_adc, temp_data, sizeof(star2lte_temp_adc) / sizeof(star2lte_temp_adc[0]) },
	{ "crownlte", 3753, crownlte_temp_adc, crownlte_temp_data, sizeof(crownlte_temp_adc) / sizeof(crownlte_temp_adc[0]) },
};
_Static_assert(sizeof(star2lte_temp_adc) / sizeof(star2lte_temp_adc[0]) == sizeof(temp_data) / sizeof(temp_data[0]),
    "the S9+'s table has the S9's temperatures");
_Static_assert(sizeof(crownlte_temp_adc) / sizeof(crownlte_temp_adc[0]) ==
    sizeof(crownlte_temp_data) / sizeof(crownlte_temp_data[0]), "the Note9's table is in pairs");
static const struct battery_board *board = &battery_boards[0];
static vm_offset_t adc;
#define POLL_MS         5000

static struct hakios_hsi2c bus = {
	.name = "max77705",
	.regs_pa = EXYNOS_CMGP_USI03_HSI2C_PA,                  /* hsi2c@14360000: USI03 of CMGP */
	.usi_mode_pa = EXYNOS_CMGP_USI03_MODE_PA,              /* usi@14212030: its mode word */
	.cmu_pa = EXYNOS_CMU_CMGP_PA, .cmu_size = 0x4000,       /* CMU_CMGP */
	/* GATE_CLK_USI_CMGP03 (the divider's source), USI_CMGP03 IPCLK and PCLK, its RSTnSYNC: as the touch's bus */
	.gates = { 0x2014, 0x20A8, 0x20AC, 0x2074 }, .ngates = 4,
	.qch = 0x3050, .div = 0x1814, .mux = 0x1018,
	.pins_pa = 0,                           /* GPM14-0 and GPM15-0: the boot loader talks to the chip, they are set */
	.ipclk_mhz = 400, .bus_hz = 400000,       /* CMU divider 0 on the 400 MHz branch */
};

/* The bus is the battery's and the motor's (max77705_haptic=1): one transfer at a time, whoever asks. */
static lck_mtx_t *bus_lock;

static uint32_t
locked_read(uint8_t addr, uint8_t reg, uint8_t *buf, uint32_t len)
{
	uint32_t error;

	lck_mtx_lock(bus_lock);
	error = hakios_hsi2c_read_reg(&bus, addr, reg, buf, len);
	lck_mtx_unlock(bus_lock);
	return error;
}

static uint32_t
read16(uint8_t addr, uint8_t reg, uint16_t *value)
{
	uint8_t b[2];
	uint32_t error = locked_read(addr, reg, b, 2);

	if (error == 0) {
		*value = (uint16_t)(b[1] << 8 | b[0]);
	}
	return error;
}

static uint32_t
read8(uint8_t addr, uint8_t reg, uint8_t *value)
{
	return locked_read(addr, reg, value, 1);
}

static inline uint32_t
adc_rd(uint32_t off)
{
	return *(volatile uint32_t *)(adc + off);
}

static inline void
adc_wr(uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(adc + off) = v;
}

/* the ADC's clocks on (in CMU_CMGP, which the bus has mapped), reset, its conversion time set */
static void
adc_init(void)
{
	adc = ml_io_map(ADC_PA, 0x1000);
	if (!adc || !bus.cmu) {
		adc = 0;
		return;
	}
	for (unsigned i = 0; i < 2; i++) {
		*(volatile uint32_t *)(bus.cmu + adc_gates[i]) |= (1u << 20) | (1u << 21);
		*(volatile uint32_t *)(bus.cmu + adc_qch[i]) |= 3;
	}
	adc_wr(ADC_CON1, 1u << 2);
	adc_wr(ADC_CON1, 1u << 1);
	adc_wr(ADC_CON2, 6u << 4);
	adc_wr(ADC_INT_EN, 1);
}

/* one conversion of the thermistor's channel; -1 if it does not finish */
static int
adc_convert(void)
{
	adc_wr(ADC_CON2, (adc_rd(ADC_CON2) & ~0xfu) | ADC_CHANNEL);
	adc_wr(ADC_CON1, adc_rd(ADC_CON1) | 1);
	for (int waited = 0; waited < 10000; waited++) {
		if (adc_rd(ADC_INT_ST) & 1) {
			int value = (int)(adc_rd(ADC_DAT) & 0xfff);

			adc_wr(ADC_INT_ST, 1);
			return value;
		}
		delay(1);
	}
	return -1;
}

/* the battery's temperature in hundredths of a degree, or 2500 (25 C) when the ADC does not answer */
static int32_t
battery_temperature(int *raw_out)
{
	int sample[5], low = 0, high = 0, sum = 0, raw;
	const uint16_t *temp_adc = board->adc;
	const int16_t *temp_data = board->data;
	unsigned n = board->n;

	*raw_out = -1;
	if (!adc) {
		return 2500;
	}
	for (int i = 0; i < 5; i++) {
		if ((sample[i] = adc_convert()) < 0) {
			return 2500;
		}
		low = (i == 0 || sample[i] < sample[low]) ? i : low;
		high = (i == 0 || sample[i] > sample[high]) ? i : high;
	}
	for (int i = 0; i < 5; i++) {
		sum += (i == low || i == high) ? 0 : sample[i];
	}
	raw = sum / (low == high ? 4 : 3);
	*raw_out = raw;
	if (raw <= temp_adc[0]) {
		return temp_data[0] * 10;
	}
	if (raw >= temp_adc[n - 1]) {
		return temp_data[n - 1] * 10;
	}
	for (unsigned i = 1; i < n; i++) {
		if (raw <= temp_adc[i]) {
			/* between two points of the table, on the line through them (tenths of a degree, to hundredths) */
			return (temp_data[i - 1] * 10) + (temp_data[i] - temp_data[i - 1]) * 10 * (raw - temp_adc[i - 1]) /
			       (temp_adc[i] - temp_adc[i - 1]);
		}
	}
	return 2500;
}

extern void hakios_p12714_battery_sample(int hundredths,unsigned valid);
static int last_adc = -1;              /* the thermistor's last reading, for the log */

/* the gauge and the charger as one state; false if a read failed */
static bool
battery_read(struct hakios_battery_state *b)
{
	uint16_t status, soc, vcell, cap, full, cycles;
	int16_t current;
	uint8_t ok, dtls;

	if (read16(GAUGE, FG_STATUS, &status) || read16(GAUGE, FG_REPSOC, &soc) || read16(GAUGE, FG_VCELL, &vcell) ||
	    read16(GAUGE, FG_CURRENT, (uint16_t *)&current) || read16(GAUGE, FG_REPCAP, &cap) ||
	    read16(GAUGE, FG_FULLCAPREP, &full) || read16(GAUGE, FG_CYCLES, &cycles) ||
	    read8(CHARGER, CHG_INT_OK, &ok) || read8(CHARGER, CHG_DTLS_01, &dtls)) {
		return false;
	}
	memset(b, 0, sizeof(*b));
	b->size = sizeof(*b);
	b->percent_hundredths = (int32_t)((uint32_t)soc * 100 / 256);
	if (b->percent_hundredths > 10000) {
		b->percent_hundredths = 10000;
	}
	b->voltage_uv = (int32_t)((uint64_t)vcell * 78125 / 1000);
	b->current_ua = (int32_t)current * 3125 / 10;
	b->temperature_hundredths = battery_temperature(&last_adc);    /* (the thermistor's: see the top of this file) */
	b->present = !(status & (1u << 3));
	b->external = (ok & (3u << 5)) != 0;           /* the USB input or the wireless one */
	switch (dtls & 0xf) {
	case 0: case 1: case 2:
		b->status = 1;                          /* charging */
		break;
	case 3: case 4:
		b->status = 4;                          /* full */
		break;
	default:
		b->status = b->external ? 3 : 2;        /* not charging, discharging */
		break;
	}
	b->charge_uah = (int32_t)cap * 1000;
	b->full_uah = (int32_t)full * 1000;
	b->design_uah = (int32_t)board->design_mah * 1000;
	b->cycles = cycles / 100;
	b->usb_type = b->external ? 2 : 0;
	return true;
}

static void
say_state(const char *when, const struct hakios_battery_state *b)
{
	say("max77705: %s: %d.%02d%%, %d mV, %d mA, %d.%d C (ADC %d), %s, %s, %d of %d mAh (full %d), %d cycles\n", when,
	    b->percent_hundredths / 100, b->percent_hundredths % 100, b->voltage_uv / 1000, b->current_ua / 1000,
	    b->temperature_hundredths / 100, (b->temperature_hundredths < 0 ? -b->temperature_hundredths : b->temperature_hundredths) % 100 / 10,
	    last_adc,
	    b->present ? "a battery" : "NO BATTERY", b->status == 1 ? "charging" : b->status == 4 ? "full" :
	    b->status == 3 ? "on a charger, not charging" : "discharging", b->charge_uah / 1000, b->design_uah / 1000,
	    b->full_uah / 1000, b->cycles);
}

/* ---- the USB-C port: the switch and VBUS (max77705_usbsw=1) -------------------------------------------------------- */

/*
 * The MUIC's firmware, at 0x25, takes opcodes: written to OPCODE_WRITE (0x21) with their data, ended by a write of
 * OPCODE_WRITE_END (0x41); the answer waits at OPCODE_READ (0x51), the opcode first. CONTROL1 is the switch: 0x05 reads it,
 * 0x06 writes it (COM_USB 0x09: D+/D- to the AP's USB; COM_OPEN 0). BC_STATUS (0x08, read as a plain register, which clears
 * nothing) has VBUS in bit 7 and the charger type in bits 1:0 (0 none, 1 a USB host, 2 a charging host, 3 a wall charger).
 * Samsung's driver opens the switch on every detach and closes it on every attach once the charger type is known, from
 * the chip's interrupts (drivers/muic/max77705-muic.c com_to_usb_ap, com_to_open, max77705_muic_handle_detach;
 * include/linux/ccic/max77705.h:470-485, include/linux/muic/max77705-muic.h:216-223). This driver has no interrupt, so a
 * thread reads VBUS four times a second: on a cable coming in it closes the switch, again as the detection may run on
 * (the firmware may leave it open meanwhile), and tells the gadget driver about VBUS (hakios.dwc3.c, THE CABLE COMING AND
 * GOING).
 */
#define MUIC                    0x25
#define MUIC_USBC_STATUS1       0x06
#define MUIC_USBC_STATUS2       0x07            /* the firmware's last SYSMSG (its errors with opcodes among them) */
#define MUIC_BC_STATUS          0x08
#define  BC_VBUS                (1u << 7)
#define  BC_CHGTYP(v)           ((v) & 3u)
#define OPCODE_WRITE            0x21
#define OPCODE_WRITE_END        0x41
#define OPCODE_READ             0x51
#define OPCODE_CTRL1_R          0x05
#define OPCODE_CTRL1_W          0x06
#define COM_OPEN                0x00
#define COM_USB                 0x09
#define VBUS_POLL_MS            250
#define VBUS_LOWS               2               /* readings in a row before VBUS counts as gone */

extern void hakios_usb_gadget_vbus(bool present);
static bool usbsw_running;
static volatile uint32_t usbsw_test_ms;         /* the console's usb unplug/muic: how long */
static volatile bool usbsw_test_tell;           /* usb unplug, usb vbus: VBUS taken as gone meanwhile */
static volatile bool usbsw_test_open;           /* usb unplug, usb muic: the switch open meanwhile */
static volatile bool usbsw_want_say;            /* the console's usb */
static volatile bool usbsw_want_close;          /* hakios_max77705_usb_close */

static uint32_t
usbsw_write(uint8_t value)
{
	uint8_t w1[3] = { OPCODE_WRITE, OPCODE_CTRL1_W, value }, w2[2] = { OPCODE_WRITE_END, 0 };
	uint32_t e;

	lck_mtx_lock(bus_lock);
	e = hakios_hsi2c_message(&bus, MUIC, false, w1, 3, true);
	if (e == 0) {
		e = hakios_hsi2c_message(&bus, MUIC, false, w2, 2, true);
	}
	lck_mtx_unlock(bus_lock);
	return e;
}

/* CONTROL1 as the firmware says it, or -1 when no answer came in 100 ms */
static int
usbsw_read_opcode(uint8_t opcode)
{
	/* Samsung 6a9461f9: CONTROL1 and CCCTRL1/2/3 read opcodes only. */
	if(opcode!=OPCODE_CTRL1_R && opcode!=0x0b && opcode!=0x0d && opcode!=0x0f)return -1;
	uint8_t w1[2] = { OPCODE_WRITE, opcode }, w2[2] = { OPCODE_WRITE_END, 0 }, answer[2] = { 0, 0 };
	uint32_t e;

	lck_mtx_lock(bus_lock);
	e = hakios_hsi2c_message(&bus, MUIC, false, w1, 2, true);
	if (e == 0) {
		e = hakios_hsi2c_message(&bus, MUIC, false, w2, 2, true);
	}
	lck_mtx_unlock(bus_lock);
	for (int i = 0; e == 0 && i < 10; i++) {
		delay_for_interval(10, NSEC_PER_MSEC);
		if ((e = locked_read(MUIC, OPCODE_READ, answer, 2)) == 0 && answer[0] == opcode) {
			return answer[1];
		}
	}
	return -1;
}

static int usbsw_read(void){return usbsw_read_opcode(OPCODE_CTRL1_R);}

static void
usbsw_say(const char *when)
{
	uint8_t bc = 0, st1 = 0, st2 = 0;
	uint32_t e = read8(MUIC, MUIC_BC_STATUS, &bc);
	int ctrl1 = usbsw_read();

	(void)read8(MUIC, MUIC_USBC_STATUS1, &st1);
	(void)read8(MUIC, MUIC_USBC_STATUS2, &st2);
	say("max77705: usb switch %s: CONTROL1 %#x, BC_STATUS %#x (VBUS %u, charger type %u), USBC_STATUS1 %#x, SYSMSG %#x%s\n", when, ctrl1, bc,
	    (bc & BC_VBUS) ? 1 : 0, BC_CHGTYP(bc), st1, st2, e ? " (not read)" : "");
}

/* the switch closed and read back: tried again when the firmware has not taken it; true when it says so */
static bool
usbsw_close(void)
{
	for (int attempt = 0; attempt < 4; attempt++) {
		int ctrl1;

		(void)usbsw_write(COM_USB);
		delay_for_interval(50, NSEC_PER_MSEC);
		ctrl1 = usbsw_read();
		if (ctrl1 == COM_USB) {
            if(hakios_p1563_requested()){
                static unsigned reports;
                if(__atomic_fetch_add(&reports,1u,__ATOMIC_RELAXED)<16u)
                    say("p1563-attach-close: at=%llu ctrl1=%02x attempts=%u scope=existing_data_switch_not_cc_attach\n",(unsigned long long)mach_absolute_time(),(unsigned)ctrl1,(unsigned)attempt+1u);
            }
			return true;
		}
		say("max77705: usb switch: asked to close, CONTROL1 still %#x (try %d)\n", ctrl1, attempt + 1);
		delay_for_interval(200, NSEC_PER_MSEC);
	}
	usbsw_say("did not close");
	return false;
}

/* Read-only source-change witness for the battery worker. The USB
 * switch's existing logic is unchanged; no charger write on this thread. */
static uint64_t p1549_link_word,p1549_link_at;
/* A separate CC/role generation is necessary: changing CC must not
 * invalidate the legacy BC-only maintenance witness. No register writes. */
static unsigned p1552_watch_cc,p1556_probe_allowed;
static uint64_t p1552_cc_word,p1552_cc_at;
#include "hakios.p1553_lifecycle.h"
/* c53 only, after verified PMIC raw revision and UIC HW/FW. USB worker
 * is the only latch reader; battery worker consumes cached generations. */
static unsigned p1553_irq_enable,p1553_irq_identity,p1553_irq_block;
static uint64_t p1553_irq_word,p1553_irq_at,p1553_irq_events;
/* USB worker owns this immutable-generation witness; a later event or
 * failed drain invalidates it permanently. It never clears IRQ block. */
static uint64_t p1570_hard_gen;
static uint64_t p1570_hard_generation(void){
    uint64_t g=__atomic_load_n(&p1570_hard_gen,__ATOMIC_ACQUIRE);
    if(!g || !__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE) ||
       !__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE))return 0;
    uint64_t w=__atomic_load_n(&p1553_irq_word,__ATOMIC_ACQUIRE);
    uint64_t at=__atomic_load_n(&p1553_irq_at,__ATOMIC_ACQUIRE),now=mach_absolute_time(),ns=0;
    if(!at || now<at || !(w&(1ull<<24)) || (w>>25)!=g ||
       w!=__atomic_load_n(&p1553_irq_word,__ATOMIC_ACQUIRE) ||
       g!=__atomic_load_n(&p1570_hard_gen,__ATOMIC_ACQUIRE))return 0;
    absolutetime_to_nanoseconds(now-at,&ns);
    return ns<=1500000000ull?g:0;
}
/* First twelve observations plus dedicated first block/POR/hardreset/read
 * error slots. Single USB worker publishes immutable rows. No I2C in sysctl. */
struct p1554_irq_row {uint64_t at;unsigned seq,reason,baseline,valid,latch_ok,water;uint8_t irq[3],a[3],cc[4];};
static struct p1554_irq_row p1554_irq_rows[16];
static unsigned p1554_irq_ready[16],p1554_irq_count;
static void p1554_irq_save(bool latch_ok,bool event_ok,bool baseline,const uint8_t irq[3],const uint8_t a[3],const uint8_t cc[4]){
    struct p1554_irq_row r={0};
    r.seq=__atomic_add_fetch(&p1554_irq_count,1,__ATOMIC_RELAXED);
    r.at=mach_absolute_time();r.baseline=baseline;r.valid=event_ok;r.latch_ok=latch_ok;
    r.reason=hakios_p1555_requested()?p1555_irq_reason(event_ok,baseline,irq[0],irq[1],irq[2],a[1],cc[2],cc[0],cc[1]):p1554_irq_reason(event_ok,baseline,irq[0],irq[1],irq[2],a[1],cc[2]);
    r.water=p1554_water_class(event_ok,irq[1],cc[1]);
    memcpy(r.irq,irq,3);memcpy(r.a,a,3);memcpy(r.cc,cc,4);
    bool por=event_ok && (irq[0]&0x40u) && a[1]==5 && baseline;
    bool hard=event_ok && (irq[2]&0x80u) && cc[2]==0x19;
    unsigned slots[5]={r.seq<=12u?r.seq-1u:16u,latch_ok && r.reason?12u:16u,por?13u:16u,hard?14u:16u,!event_ok?15u:16u};
    for(unsigned i=0;i<5;i++){
        unsigned slot=slots[i];
        if(slot<16u && !__atomic_load_n(&p1554_irq_ready[slot],__ATOMIC_RELAXED)){
            p1554_irq_rows[slot]=r;
            __atomic_store_n(&p1554_irq_ready[slot],1,__ATOMIC_RELEASE);
        }
    }
}
static int p1554_irq_history(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(req->newptr || b<0 || b>3)return EINVAL;
    char out[640];size_t at=(size_t)snprintf(out,sizeof(out),"version=1 page=%d observed=%u scope=latch_not_live_fault rows=",b,__atomic_load_n(&p1554_irq_count,__ATOMIC_ACQUIRE));
    bool any=false;
    for(unsigned i=(unsigned)b*4;i<(unsigned)b*4+4;i++)if(__atomic_load_n(&p1554_irq_ready[i],__ATOMIC_ACQUIRE)){
        const struct p1554_irq_row *r=&p1554_irq_rows[i];
        int n=snprintf(out+at,sizeof(out)-at,"%s%u:%u:%llu:%u:%u:%u:%u:%u:%02x%02x%02x:%02x%02x%02x:%02x%02x%02x%02x",
            any?",":"",i,r->seq,(unsigned long long)r->at,r->baseline,r->latch_ok,r->valid,r->reason,r->water,
            r->irq[0],r->irq[1],r->irq[2],r->a[0],r->a[1],r->a[2],r->cc[0],r->cc[1],r->cc[2],r->cc[3]);
        if(n<0 || (size_t)n>=sizeof(out)-at)return EOVERFLOW;
        at+=(size_t)n;any=true;
    }
    if(!any){out[at++]='-';out[at]=0;}
    return SYSCTL_OUT(req,out,at+1);
}
#define P1554_IRQ(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1554_irq_history##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1554_irq_history,"A","Immutable observed CCIC event records")
P1554_IRQ(0);P1554_IRQ(1);P1554_IRQ(2);P1554_IRQ(3);
static bool p1553_irq_drain(bool force,uint8_t *latch){
    if(!__atomic_load_n(&p1553_irq_enable,__ATOMIC_ACQUIRE))return false;
    static unsigned divider,logs,critical_logs,identity_attempts,por_events,hardreset_events,initial_por;
    static bool baseline;
    bool watch=__atomic_load_n(&p1552_watch_cc,__ATOMIC_ACQUIRE)!=0;
    if(!force && !watch && (++divider%4u)!=1u)return false;
    if(!__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE)){
        uint8_t id[2]={0};
        if(identity_attempts>=3u)return false;
        identity_attempts++;
        if(locked_read(MUIC,0,id,sizeof(id)) || id[0]!=0x13 || id[1]!=0x32)return false;
        __atomic_store_n(&p1553_irq_identity,1,__ATOMIC_RELEASE);
    }
    uint8_t irq[3]={0},a[3]={0},cc[4]={0};
    /* Samsung PASS2/PASS3 reads exactly 02..04; VDM mask ff is not
     * drained. This is intentionally read-to-clear, not a sysctl. */
    bool ok=locked_read(MUIC,0x02,irq,sizeof(irq))==0;
    bool changed=p1553_irq_changes(ok,irq[0],irq[1],irq[2]);
    bool event_ok=ok,hard70=false;
    if(changed)__atomic_store_n(&p1570_hard_gen,0,__ATOMIC_RELEASE);
    if(changed && ok){
        event_ok=locked_read(MUIC,0x06,a,sizeof(a))==0 && locked_read(MUIC,0x0a,cc,sizeof(cc))==0;
        unsigned reason=hakios_p1555_requested()?p1555_irq_reason(event_ok,baseline,irq[0],irq[1],irq[2],a[1],cc[2],cc[0],cc[1]):p1554_irq_reason(event_ok,baseline,irq[0],irq[1],irq[2],a[1],cc[2]);
        hard70=hakios_p1568_requested() && !hardreset_events && !por_events && reason==4u &&
            p1570_hard_tuple(event_ok,baseline,__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE)!=0,
                irq[0],irq[1],irq[2],a[1],cc[0],cc[1],cc[2],cc[3]) && a[0]==0x2fu && a[2]==0x82u;
        if(reason)__atomic_store_n(&p1553_irq_block,1,__ATOMIC_RELEASE);
        if(p1591_irq_reason(event_ok,baseline,irq[0],irq[1],irq[2],a[1],cc[2],cc[0],cc[1],cc[3]))
            __atomic_store_n(p1591_irq_block_slot(),1,__ATOMIC_RELEASE);
        if(hakios_p1568_requested() && !baseline)
            say("p1571-cc-baseline: at=%llu valid=%u irq=%02x/%02x/%02x cc=%02x/%02x pd=%02x/%02x bc=%02x reason=%u water_class=%u vsafe0v_bit=%u scope=initial_latch_not_source_permission\n",
                (unsigned long long)mach_absolute_time(),event_ok,irq[0],irq[1],irq[2],cc[0],cc[1],cc[2],cc[3],a[2],reason,
                p1554_water_class(event_ok,irq[1],cc[1]),(unsigned)((cc[1]>>3)&1u));
        bool por=event_ok && (irq[0]&0x40u) && a[1]==5;
        bool hard=event_ok && (irq[2]&0x80u) && cc[2]==0x19;
        if(por){if(baseline){if(por_events<65535u)por_events++;}else initial_por=1;}
        if(hard && hardreset_events<65535u)hardreset_events++;
        __atomic_store_n(&p1553_irq_events,(uint64_t)por_events|((uint64_t)hardreset_events<<16)|((uint64_t)initial_por<<32),__ATOMIC_RELEASE);
        if(logs<24u || ((por || hard) && critical_logs<8u)){
            if(logs<24u)logs++;else critical_logs++;
            say("p1553-irq: at=%llu uic=%02x cc=%02x pd=%02x sysmsg=%02x pdmsg=%02x cc_status=%02x/%02x valid=%u baseline=%u scope=drained_latch_no_reset\n",(unsigned long long)mach_absolute_time(),irq[0],irq[1],irq[2],a[1],cc[2],cc[0],cc[1],event_ok,baseline);
        }
    }
    if(hakios_p1554_requested() && (changed || !baseline))p1554_irq_save(ok,event_ok,baseline,irq,a,cc);
    if(event_ok)baseline=true;
    uint64_t old=__atomic_load_n(&p1553_irq_word,__ATOMIC_RELAXED);
    uint64_t gen=old>>25;
    if(changed || !gen)gen++;
    uint64_t raw=(old&0xffffffu)|irq[0]|((uint64_t)irq[1]<<8)|((uint64_t)irq[2]<<16);
    __atomic_store_n(&p1553_irq_word,(gen<<25)|((uint64_t)event_ok<<24)|raw,__ATOMIC_RELEASE);
    __atomic_store_n(&p1553_irq_at,event_ok?mach_absolute_time():0,__ATOMIC_RELEASE);
    if(hard70){
        __atomic_store_n(&p1570_hard_gen,gen,__ATOMIC_RELEASE);
        say("p1570-hard-event: at=%llu gen=%llu scope=exact_first_sink_hardreset_not_source_permission\n",
            (unsigned long long)mach_absolute_time(),(unsigned long long)gen);
    }
    if(latch)memcpy(latch,irq,3);
    return event_ok;
}
static void p1553_irq_observe(void){(void)p1553_irq_drain(false,NULL);}
static unsigned p1565_cc_classes[5],p1565_cc_cdp_no_conn,p1565_cc_coherent_sink,p1570_cc_clean_sink;
static uint64_t p1565_cc_first,p1565_cc_last,p1565_boot_switch;
// Independent raw observations only, not an attach generation or lease.
/* Persist the two already-read early handoff snapshots across late serial
 * connection. Packed 8 bytes; validity is published separately (release).
 * No new register read or opcode, no admission use. */
static uint64_t p1579_handoff_word[2],p1579_handoff_at[2];
static unsigned p1579_handoff_valid[2];
static void p1579_handoff_save(unsigned phase,bool sv,bool cv,bool c12v,const uint8_t st[3],const uint8_t cc[4],uint8_t c12){
    if(phase>=2)return;
    uint64_t word=0;
    for(unsigned i=0;i<3;i++)word|=(uint64_t)st[i]<<(i*8);
    for(unsigned i=0;i<4;i++)word|=(uint64_t)cc[i]<<((i+3)*8);
    word|=(uint64_t)c12<<56;
    __atomic_store_n(&p1579_handoff_word[phase],word,__ATOMIC_RELAXED);
    __atomic_store_n(&p1579_handoff_at[phase],mach_absolute_time(),__ATOMIC_RELAXED);
    __atomic_store_n(&p1579_handoff_valid[phase],8u|(sv?1u:0u)|(cv?2u:0u)|(c12v?4u:0u),__ATOMIC_RELEASE);
}
static uint64_t p1578_cc_counts[7],p1578_cc_first,p1578_cc_last;
static unsigned p1578_cc_last_tuple,p1578_cc_seen;
/* P1589 partitions the existing raw observations by IRQ state and
 * CCStat low 3 bits. No register reads/writes or change to attach gates. */
static uint64_t p1589_cc_class[2][8],p1589_cc_transition,p1589_cc_first[2],p1589_cc_last[2];
static unsigned p1589_cc_prior,p1589_cc_prior_valid;
static void p1578_cc_observe(bool raw,uint8_t bc,const uint8_t cc[4],uint64_t now){
    if(!raw){__atomic_fetch_add(&p1578_cc_counts[0],1,__ATOMIC_RELAXED);return;}
    __atomic_fetch_add(&p1578_cc_counts[1],1,__ATOMIC_RELAXED);
    bool block=__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE)!=0;
    unsigned side=block?1u:0u;
    __atomic_fetch_add(&p1589_cc_class[side][cc[0]&7u],1,__ATOMIC_RELAXED);
    uint64_t zero89=0;
    (void)__atomic_compare_exchange_n(&p1589_cc_first[side],&zero89,now,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
    __atomic_store_n(&p1589_cc_last[side],now,__ATOMIC_RELAXED);
    if(p1589_cc_prior_valid && p1589_cc_prior!=side)__atomic_fetch_add(&p1589_cc_transition,1,__ATOMIC_RELAXED);
    p1589_cc_prior=side;p1589_cc_prior_valid=1;
    bool exact=bc==0x82 && cc[0]==0 && cc[1]==8 && cc[2]==0 && cc[3]==7;
    if(exact){
        __atomic_fetch_add(&p1578_cc_counts[2],1,__ATOMIC_RELAXED);
        __atomic_fetch_add(&p1578_cc_counts[block?3:4],1,__ATOMIC_RELAXED);
        if(!block){
            uint64_t zero=0;
            (void)__atomic_compare_exchange_n(&p1578_cc_first,&zero,now,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
            __atomic_store_n(&p1578_cc_last,now,__ATOMIC_RELAXED);
        }
    }
    if((cc[0]&7u)==1u)__atomic_fetch_add(&p1578_cc_counts[5],1,__ATOMIC_RELAXED);
    // Sole observer owns these transition fields; only counters exported.
    unsigned tuple=(unsigned)cc[0]|((unsigned)cc[1]<<8)|((unsigned)cc[2]<<16)|((unsigned)cc[3]<<24);
    if(p1578_cc_seen && tuple!=p1578_cc_last_tuple)__atomic_fetch_add(&p1578_cc_counts[6],1,__ATOMIC_RELAXED);
    p1578_cc_last_tuple=tuple;p1578_cc_seen=1;
}
static void p1552_cc_observe(bool bc_ok,uint8_t bc,bool lifecycle){
    uint8_t cc[4]={0};
    bool watch=__atomic_load_n(&p1552_watch_cc,__ATOMIC_ACQUIRE)!=0;
    static bool profile68_known,profile68;
    static uint64_t last68;
    if(!profile68_known){profile68=hakios_p1568_requested()!=0;profile68_known=true;}
    uint64_t now68=mach_absolute_time(),interval68=0;
    nanoseconds_to_absolutetime(10ull*NSEC_PER_SEC,&interval68);
    bool passive=profile68 && !watch && bc_ok && (bc&128u) &&
        (!last68 || (now68>=last68 && now68-last68>=interval68));
    if(passive)last68=now68;
    bool raw=(watch || passive) && bc_ok && locked_read(MUIC,0x0a,cc,sizeof(cc))==0;
    if(passive)say("p1568-cc-passive: at=%llu valid=%u bc=%02x cc=%02x/%02x pd=%02x/%02x irq_block=%u scope=independent_raw_not_generation\n",
        (unsigned long long)now68,raw,bc,cc[0],cc[1],cc[2],cc[3],__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE));
    if(profile68 && (watch || passive))p1578_cc_observe(raw,bc,cc,now68);
    bool valid=watch && raw;
    /* Nonzero PD message invalidates an elevated c53 candidate even
     * when the original CC and role tuple stays unchanged. */
    if(lifecycle && cc[2]!=0 && !(profile68 && p1591_pd_sink_benign(cc[0],cc[1],cc[2],cc[3])))valid=false;
    uint64_t value=valid?((1ull<<32)|bc|((uint64_t)cc[0]<<8)|((uint64_t)cc[1]<<16)|((uint64_t)(cc[3]&0x90u)<<24)):0;
    uint64_t old=__atomic_load_n(&p1552_cc_word,__ATOMIC_RELAXED),mask=(1ull<<33)-1u;
    uint64_t next=(old&mask)==value?old:(((old>>33)+1u)<<33)|value;
    __atomic_store_n(&p1552_cc_word,next,__ATOMIC_RELEASE);
    __atomic_store_n(&p1552_cc_at,valid?mach_absolute_time():0,__ATOMIC_RELEASE);
    /* Passive raw-state witness, from the existing sole USB observer.
     * No new I2C, mailbox operation, mask or attach state writes. */
    static bool profile_known,profile63,profile65;
    static uint64_t last_tuple,last_report;
    static unsigned rows;
    if(!profile_known){profile63=hakios_p1563_requested()!=0;profile65=hakios_p1565_requested()!=0;profile_known=true;}
    if(profile65 && watch){
        uint64_t now=mach_absolute_time(),zero=0;
        (void)__atomic_compare_exchange_n(&p1565_cc_first,&zero,now,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
        __atomic_store_n(&p1565_cc_last,now,__ATOMIC_RELAXED);
        unsigned cls=p1565_cc_class(valid,cc[0]);
        __atomic_fetch_add(&p1565_cc_classes[cls],1u,__ATOMIC_RELAXED);
        if(cls==0 && bc==0x82)__atomic_fetch_add(&p1565_cc_cdp_no_conn,1u,__ATOMIC_RELAXED);
        unsigned pin=cc[0]>>6,rp=(cc[0]>>4)&3u;
        if(cls==1 && (pin==1 || pin==2) && rp)__atomic_fetch_add(&p1565_cc_coherent_sink,1u,__ATOMIC_RELAXED);
        if(valid && (profile68?p1591_rp_ma(cc[0],cc[1]):p1548_rp_ma(cc[0],cc[1])) && !(cc[0]&8u) && !(cc[3]&0x90u))
            __atomic_fetch_add(&p1570_cc_clean_sink,1u,__ATOMIC_RELAXED);
    }
    if(profile63 && watch && rows<24u){
        uint64_t tuple=(uint64_t)bc|((uint64_t)cc[0]<<8)|((uint64_t)cc[1]<<16)|((uint64_t)cc[2]<<24)|((uint64_t)cc[3]<<32)|((uint64_t)valid<<40);
        uint64_t now=mach_absolute_time(),span=0;
        nanoseconds_to_absolutetime(30ull*NSEC_PER_SEC,&span);
        if(!rows || tuple!=last_tuple || (now>=last_report && now-last_report>=span)){
            rows++;last_tuple=tuple;last_report=now;
            say("p1563-attach: at=%llu valid=%u bc=%02x cc=%02x/%02x pd=%02x/%02x ccstat=%u pin=%u rp_code=%u irq_block=%u scope=raw_state_not_permission\n",
                (unsigned long long)now,(unsigned)valid,bc,cc[0],cc[1],cc[2],cc[3],cc[0]&7u,cc[0]>>6,(cc[0]>>4)&3u,
                __atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE));
        }
    }
}
static void p1549_link_observe(bool valid,uint8_t bc){
    uint64_t old=__atomic_load_n(&p1549_link_word,__ATOMIC_RELAXED);
    unsigned value=valid?(256u|bc):0u;
    uint64_t next=(old&511u)==value?old:(((old>>9)+1u)<<9)|value;
    __atomic_store_n(&p1549_link_word,next,__ATOMIC_RELEASE);
    __atomic_store_n(&p1549_link_at,mach_absolute_time(),__ATOMIC_RELEASE);
}
/* Same opcode owner, once per boot. Read requests only, not CC control
 * writes. A timeout aborts the remaining audit. No admission uses this. */
static bool p1556_probe_tuple(void){
    if(__atomic_load_n(&p1556_probe_allowed,__ATOMIC_ACQUIRE)!=1u ||
       !__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE))return false;
    uint8_t cc[4]={0},bc=0;
    return !read8(MUIC,MUIC_BC_STATUS,&bc) && bc==0x82 &&
        !locked_read(MUIC,0x0a,cc,sizeof(cc)) && cc[0]==0 && cc[1]==8 && cc[2]==0 && !(cc[3]&0x90u);
}
static void p1556_cc_controls(bool bc_ok,uint8_t bc){
    static bool attempted;
    if(attempted || !bc_ok || bc!=0x82 || !p1556_probe_tuple())return;
    attempted=true;
    int a=usbsw_read_opcode(0x0b),b=-1,c=-1;
    if(a>=0 && p1556_probe_tuple())b=usbsw_read_opcode(0x0d);
    if(b>=0 && p1556_probe_tuple())c=usbsw_read_opcode(0x0f);
    say("p1556-cc-controls: ccctrl1=%d ccctrl2=%d ccctrl3=%d scope=read_opcode_not_permission\n",a,b,c);
}
/* P1557: vendor AP command completion (UIC bit7) must be fresh.
 * All latch consumption is routed through the existing lifecycle owner;
 * never discard CC/PD/SYSMSG alongside an opcode acknowledgement.
 * No config writes, resets, masks or role changes. */
static bool p1557_clean_latch(uint8_t *irq){
    return !(irq[0]&0x7fu) && !irq[1] && !irq[2] &&
        !__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE);
}
static int p1557_cc_read(uint8_t opcode){
    if(opcode!=0x0b && opcode!=0x0d && opcode!=0x0f)return -1;
    uint8_t irq[3]={0},answer[2]={0};
    if(!p1556_probe_tuple() || !p1553_irq_drain(true,irq) || !p1557_clean_latch(irq))return -2;
    if(!p1556_probe_tuple())return -2;
    uint8_t w1[2]={OPCODE_WRITE,opcode},w2[2]={OPCODE_WRITE_END,0};
    lck_mtx_lock(bus_lock);
    uint32_t e=hakios_hsi2c_message(&bus,MUIC,false,w1,2,true);
    if(!e)e=hakios_hsi2c_message(&bus,MUIC,false,w2,2,true);
    lck_mtx_unlock(bus_lock);
    if(e)return -3;
    for(unsigned i=0;i<10;i++){
        delay_for_interval(10,NSEC_PER_MSEC);
        if(!p1553_irq_drain(true,irq) || !p1557_clean_latch(irq))return -4;
        if(!p1556_probe_tuple())return -5;
        if(!(irq[0]&0x80u))continue;
        if(locked_read(MUIC,OPCODE_READ,answer,2) || answer[0]!=opcode)return -6;
        return answer[1];
    }
    return -7;
}
static uint64_t p1557_cc_result;
static void p1557_cc_controls(bool bc_ok,uint8_t bc){
    static bool attempted;
    if(attempted || !bc_ok || bc!=0x82 || !p1556_probe_tuple())return;
    attempted=true;
    int a=p1557_cc_read(0x0b),b=-8,c=-8;
    if(a>=0)b=p1557_cc_read(0x0d);
    if(b>=0)c=p1557_cc_read(0x0f);
    __atomic_store_n(&p1557_cc_result,(1ull<<48)|(uint16_t)a|((uint64_t)(uint16_t)b<<16)|((uint64_t)(uint16_t)c<<32),__ATOMIC_RELEASE);
    say("p1557-cc-controls: ccctrl1=%d ccctrl2=%d ccctrl3=%d scope=fresh_apcmdres_not_permission\n",a,b,c);
}
/* Retained result, including a bounded failed attempt, not permission. */
static int p1557_cc_audit(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t w=__atomic_load_n(&p1557_cc_result,__ATOMIC_ACQUIRE);
    char out[192];snprintf(out,sizeof(out),"version=1 attempted=%u ccctrl1=%d ccctrl2=%d ccctrl3=%d scope=fresh_apcmdres_not_permission",
        (unsigned)(w>>48),(int)(int16_t)w,(int)(int16_t)(w>>16),(int)(int16_t)(w>>32));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1557_cc_audit,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1557_cc_audit,"A","Retained read opcode completion");
 /* One immutable first USB-worker snapshot. Not a bootloader snapshot:
 * earlier platform initialization may already have touched this IC. */
static uint64_t p1557_boot_raw,p1557_boot_id;
static unsigned p1557_boot_ready;
static void p1557_capture_handoff(void){
    uint8_t a[3]={0},c[4]={0},id[2]={0},m[4]={0};
    bool av=!locked_read(MUIC,0x06,a,sizeof(a)),cv=!locked_read(MUIC,0x0a,c,sizeof(c));
    bool iv=!locked_read(MUIC,0,id,sizeof(id)),mv=!locked_read(MUIC,0x0e,m,sizeof(m));
    p1557_boot_raw=(uint64_t)a[0]|((uint64_t)a[1]<<8)|((uint64_t)a[2]<<16)|((uint64_t)c[0]<<24)|((uint64_t)c[1]<<32)|((uint64_t)c[2]<<40)|((uint64_t)c[3]<<48);
    p1557_boot_id=(uint64_t)id[0]|((uint64_t)id[1]<<8)|((uint64_t)m[0]<<16)|((uint64_t)m[1]<<24)|((uint64_t)m[2]<<32)|((uint64_t)m[3]<<40);
    __atomic_store_n(&p1557_boot_ready,16u|av|((unsigned)cv<<1)|((unsigned)iv<<2)|((unsigned)mv<<3),__ATOMIC_RELEASE);
}
static int p1557_cc_handoff(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned ready=__atomic_load_n(&p1557_boot_ready,__ATOMIC_ACQUIRE);
    uint64_t v=ready?p1557_boot_raw:0,w=ready?p1557_boot_id:0;
    char out[320];snprintf(out,sizeof(out),"version=1 ready=%u valid=%u st1=%02x sysmsg=%02x bc=%02x cc0=%02x cc1=%02x pd0=%02x pd1=%02x hw=%02x fw=%02x masks=%02x/%02x/%02x/%02x scope=first_usb_worker_not_bootloader",
        !!(ready&16u),ready&15u,(unsigned)(v&255),(unsigned)((v>>8)&255),(unsigned)((v>>16)&255),(unsigned)((v>>24)&255),(unsigned)((v>>32)&255),(unsigned)((v>>40)&255),(unsigned)((v>>48)&255),
        (unsigned)(w&255),(unsigned)((w>>8)&255),(unsigned)((w>>16)&255),(unsigned)((w>>24)&255),(unsigned)((w>>32)&255),(unsigned)((w>>40)&255));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1557_cc_handoff,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1557_cc_handoff,"A","First USB worker status before opcode work");
/* P1558: the only exception is for diagnostic READ requests on the
 * exact initial historical event. Never clear the current quarantine.
 * Any new CC/PD/UIC event or failed drain permanently ends this audit. */
static unsigned p1558_audit_reason;
static unsigned p1564_ctrl1_result; /* bit16 attempted, low16 signed readback */
static bool p1564_ctrl1_admit(unsigned cursor,unsigned request){
    uint64_t w=__atomic_load_n(&p1557_cc_result,__ATOMIC_ACQUIRE);
    return hakios_p1564_requested() && request==3u && cursor==4u && (w>>48)==1u &&
        (uint16_t)w<=255u && (uint16_t)(w>>16)<=255u && (uint16_t)(w>>32)<=255u &&
        !__atomic_load_n(&p1564_ctrl1_result,__ATOMIC_ACQUIRE);
}
static bool p1558_history_ok(void){
    if(!__atomic_load_n(&p1554_irq_ready[0],__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&p1554_irq_count,__ATOMIC_ACQUIRE)!=1u)return false;
    const struct p1554_irq_row *r=&p1554_irq_rows[0];
    return r->seq==1 && !r->baseline && r->valid && r->latch_ok && r->reason==8 &&
        r->water==1 && r->irq[0]==0x84 && r->irq[1]==0x51 && !r->irq[2] &&
        r->a[1]==5 && r->a[2]==0x82 && r->cc[0]==0 && r->cc[1]==8 &&
        r->cc[2]==0 && r->cc[3]==7;
}
static bool p1559_history_ok(void){
    if(!__atomic_load_n(&p1554_irq_ready[0],__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&p1554_irq_count,__ATOMIC_ACQUIRE)!=1u ||
       !__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE))return false;
    const struct p1554_irq_row *r=&p1554_irq_rows[0];
    return r->seq==1 && !r->baseline && r->valid && r->latch_ok && !r->reason &&
        !r->water && r->irq[0]==0x84 && (r->irq[1]&~0x40u)==0 && !r->irq[2] &&
        r->a[1]==5 && r->a[2]==0x82 && r->cc[0]==0 && r->cc[1]==8 &&
        r->cc[2]==0 && r->cc[3]==7;
}
static bool p1558_probe_tuple(void){
    unsigned request=__atomic_load_n(&p1556_probe_allowed,__ATOMIC_ACQUIRE);
    if(request==1u)return p1556_probe_tuple();
    if(request==3u){
        int hottest=hakios_thermal_max_mc();
        if(!p1559_history_ok() || !hakios_p152_ready() || hakios_p152_state()!=0 || hottest<1000 || hottest>=70000)return false;
    }else if(request!=2u || !__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE) ||
       !__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE) || !p1558_history_ok())return false;
    uint8_t a[3]={0},cc[4]={0};
    return !locked_read(MUIC,0x06,a,sizeof(a)) && a[0]==0x2f && a[1]==5 && a[2]==0x82 &&
        !locked_read(MUIC,0x0a,cc,sizeof(cc)) && cc[0]==0 && cc[1]==8 && cc[2]==0 && cc[3]==7;
}
static bool p1558_clean_latch(const uint8_t *irq){
    return !(irq[0]&0x7fu) && !irq[1] && !irq[2];
}
static int p1558_cc_read(uint8_t opcode){
    if(opcode!=0x0b && opcode!=0x0d && opcode!=0x0f)return -1;
    uint8_t irq[3]={0},answer[2]={0};
    if(!p1558_probe_tuple() || !p1553_irq_drain(true,irq) ||
       !p1558_clean_latch(irq) || !p1558_probe_tuple())return -2;
    uint8_t w1[2]={OPCODE_WRITE,opcode},w2[2]={OPCODE_WRITE_END,0};
    lck_mtx_lock(bus_lock);
    uint32_t e=hakios_hsi2c_message(&bus,MUIC,false,w1,2,true);
    if(!e)e=hakios_hsi2c_message(&bus,MUIC,false,w2,2,true);
    lck_mtx_unlock(bus_lock);
    if(e)return -3;
    for(unsigned i=0;i<10;i++){
        delay_for_interval(10,NSEC_PER_MSEC);
        if(!p1553_irq_drain(true,irq) || !p1558_clean_latch(irq))return -4;
        if(!p1558_probe_tuple())return -5;
        if(!(irq[0]&0x80u))continue;
        if(locked_read(MUIC,OPCODE_READ,answer,2) || answer[0]!=opcode)return -6;
        return answer[1];
    }
    return -7;
}
/* c61 diagnostic transaction only. The vendor masks UIC bit2 (04);
 * its meaning is NOT known. Accept 84 only with a fresh APCmdRes,
 * unchanged exact raw tuple and a matching immutable nonfault row.
 * Never change latch masks or the source/lifecycle guards. */
static bool p1561_live(unsigned cursor,unsigned request){
    if(request!=3u && !(request==2u && hakios_p1562_requested()))return false;
    int hottest=hakios_thermal_max_mc();
    if(__atomic_load_n(&p1556_probe_allowed,__ATOMIC_ACQUIRE)!=request ||
       !__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE) ||
       (__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE)!=0)!=(request==2u) ||
       __atomic_load_n(&p1554_irq_count,__ATOMIC_ACQUIRE)!=cursor ||
       !hakios_p152_ready() || hakios_p152_state()!=0 || hottest<1000 || hottest>=70000)return false;
    uint8_t a[3]={0},cc[4]={0},id[2]={0};
    return !locked_read(MUIC,0,id,2) && id[0]==0x13 && id[1]==0x32 &&
        !locked_read(MUIC,0x06,a,3) && a[0]==0x2f && a[1]==5 && a[2]==0x82 &&
        !locked_read(MUIC,0x0a,cc,4) && cc[0]==0 && cc[1]==8 && cc[2]==0 && cc[3]==7;
}
static bool p1561_drain(unsigned *cursor,bool sent,uint8_t *irq,unsigned request){
    if(!p1553_irq_drain(true,irq))return false;
    unsigned n=__atomic_load_n(&p1554_irq_count,__ATOMIC_ACQUIRE);
    if(irq[1] || irq[2])return false;
    /* The normal drain does not publish APCmdRes alone as a changed row. */
    if(!irq[0] || irq[0]==0x80)return n==*cursor && p1561_live(n,request);
    /* Predrain old APCmdRes only. Unknown bit2 is accepted exclusively
     * alongside the fresh post-send completion, not on a standalone event. */
    if(!(sent && irq[0]==0x84))return false;
    if(n!=*cursor+1u || n>7u || !__atomic_load_n(&p1554_irq_ready[n-1u],__ATOMIC_ACQUIRE))return false;
    const struct p1554_irq_row *r=&p1554_irq_rows[n-1u];
    if(r->seq!=n || !r->baseline || !r->valid || !r->latch_ok || r->reason || r->water ||
       memcmp(r->irq,irq,3) || r->a[0]!=0x2f || r->a[1]!=5 || r->a[2]!=0x82 ||
       r->cc[0] || r->cc[1]!=8 || r->cc[2] || r->cc[3]!=7 || !p1561_live(n,request))return false;
    *cursor=n;
    return true;
}
static int p1561_cc_read(uint8_t opcode,unsigned *cursor,unsigned request){
    if(opcode!=0x0b && opcode!=0x0d && opcode!=0x0f &&
       !(opcode==OPCODE_CTRL1_R && p1564_ctrl1_admit(*cursor,request)))return -1;
    uint8_t irq[3]={0},answer[2]={0};
    if(!p1561_live(*cursor,request) || !p1561_drain(cursor,false,irq,request))return -2;
    uint8_t w1[2]={OPCODE_WRITE,opcode},w2[2]={OPCODE_WRITE_END,0};
    lck_mtx_lock(bus_lock);
    uint32_t e=hakios_hsi2c_message(&bus,MUIC,false,w1,2,true);
    if(!e)e=hakios_hsi2c_message(&bus,MUIC,false,w2,2,true);
    lck_mtx_unlock(bus_lock);
    if(e)return -3;
    for(unsigned i=0;i<10;i++){
        delay_for_interval(10,NSEC_PER_MSEC);
        if(!p1561_drain(cursor,true,irq,request)){
            say("p1561-cc-txn: opcode=%02x phase=drain irq=%02x/%02x/%02x cursor=%u result=-4 scope=read_only\n",opcode,irq[0],irq[1],irq[2],*cursor);
            return -4;
        }
        if(!(irq[0]&0x80u))continue;
        if(locked_read(MUIC,OPCODE_READ,answer,2) || answer[0]!=opcode)return -6;
        if(!p1561_live(*cursor,request))return -5;
        say("p1561-cc-txn: opcode=%02x phase=reply irq=%02x/%02x/%02x cursor=%u result=%u scope=read_only\n",opcode,irq[0],irq[1],irq[2],*cursor,answer[1]);
        return answer[1];
    }
    return -7;
}
static void p1558_cc_controls(bool bc_ok,uint8_t bc){
    static bool attempted;
    if(attempted)return;
    unsigned request=__atomic_load_n(&p1556_probe_allowed,__ATOMIC_ACQUIRE);
    unsigned why=(!bc_ok || bc!=0x82?1u:0u)|(!request?2u:0u)|
        ((request==2u && !p1558_history_ok()) || (request==3u && !p1559_history_ok())?4u:0u);
    if(!why && !p1558_probe_tuple())why|=8u;
    __atomic_store_n(&p1558_audit_reason,why,__ATOMIC_RELEASE);
    if(why)return;
    bool txn=hakios_p1561_requested() && (request==3u || (request==2u && hakios_p1562_requested()));
    if(txn && !p1561_live(1,request)){__atomic_store_n(&p1558_audit_reason,8u,__ATOMIC_RELEASE);return;}
    attempted=true;
    unsigned cursor=1;
    int a=txn?p1561_cc_read(0x0b,&cursor,request):p1558_cc_read(0x0b),b=-8,c=-8;
    if(a>=0)b=txn?p1561_cc_read(0x0d,&cursor,request):p1558_cc_read(0x0d);
    if(b>=0)c=txn?p1561_cc_read(0x0f,&cursor,request):p1558_cc_read(0x0f);
    __atomic_store_n(&p1557_cc_result,(1ull<<48)|(uint16_t)a|((uint64_t)(uint16_t)b<<16)|((uint64_t)(uint16_t)c<<32),__ATOMIC_RELEASE);
    say("p1558-cc-controls: request=%u ccctrl1=%d ccctrl2=%d ccctrl3=%d scope=diagnostic_not_permission\n",request,a,b,c);
    /* One post-audit CONTROL1 read, only after all three fresh retained
     * completions, on non-quarantined request3. It confirms the data
     * switch after startup, not CC attach or permission to raise current. */
    if(txn && p1564_ctrl1_admit(cursor,request)){
        int v=p1561_cc_read(OPCODE_CTRL1_R,&cursor,request);
        __atomic_store_n(&p1564_ctrl1_result,0x10000u|(uint16_t)v,__ATOMIC_RELEASE);
        say("p1564-switch-read: result=%d cursor=%u scope=post_audit_control1_not_attach\n",v,cursor);
    }
}
static int p1558_cc_reason(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[192];snprintf(out,sizeof(out),"version=1 reason=%u request=%u irq_block=%u observations=%u scope=diagnostic_not_permission",
        __atomic_load_n(&p1558_audit_reason,__ATOMIC_ACQUIRE),__atomic_load_n(&p1556_probe_allowed,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE),__atomic_load_n(&p1554_irq_count,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1558_cc_reason,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1558_cc_reason,"A","Read audit gate not input authority");
static int p1579_handoff(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned v0=__atomic_load_n(&p1579_handoff_valid[0],__ATOMIC_ACQUIRE),v1=__atomic_load_n(&p1579_handoff_valid[1],__ATOMIC_ACQUIRE);
    uint64_t w0=v0?__atomic_load_n(&p1579_handoff_word[0],__ATOMIC_RELAXED):0,w1=v1?__atomic_load_n(&p1579_handoff_word[1],__ATOMIC_RELAXED):0;
    uint64_t t0=v0?__atomic_load_n(&p1579_handoff_at[0],__ATOMIC_RELAXED):0,t1=v1?__atomic_load_n(&p1579_handoff_at[1],__ATOMIC_RELAXED):0;
    char out[256];snprintf(out,sizeof(out),"version=1 before_valid=%u before_at=%llu before_word=%016llx after_valid=%u after_at=%llu after_word=%016llx scope=existing_raw_not_bootloader_or_attach",v0,(unsigned long long)t0,(unsigned long long)w0,v1,(unsigned long long)t1,(unsigned long long)w1);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1579_handoff,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1579_handoff,"A","Persistent early existing switch raw snapshots");
static int p1578_cc_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t c[7];for(unsigned i=0;i<7;i++)c[i]=__atomic_load_n(&p1578_cc_counts[i],__ATOMIC_RELAXED);
    char out[384];snprintf(out,sizeof(out),"version=1 invalid=%llu raw=%llu exact_cdp_no_conn=%llu blocked=%llu unblocked=%llu raw_sink=%llu tuple_changes=%llu unblocked_first=%llu unblocked_last=%llu scope=raw_samples_not_attach_permission",
       (unsigned long long)c[0],(unsigned long long)c[1],(unsigned long long)c[2],(unsigned long long)c[3],(unsigned long long)c[4],(unsigned long long)c[5],(unsigned long long)c[6],
       (unsigned long long)__atomic_load_n(&p1578_cc_first,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1578_cc_last,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1578_cc_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1578_cc_stats,"A","Independent raw CDP no-connection sample counts");
static int p1589_cc_partition(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned long long c[2][8];
    for(unsigned i=0;i<2;i++)for(unsigned j=0;j<8;j++)c[i][j]=__atomic_load_n(&p1589_cc_class[i][j],__ATOMIC_RELAXED);
    char out[512];snprintf(out,sizeof(out),"version=1 unblocked=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu blocked=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu first_u=%llu last_u=%llu first_b=%llu last_b=%llu transitions=%llu scope=existing_raw_cc_class_not_attach_permission",
        c[0][0],c[0][1],c[0][2],c[0][3],c[0][4],c[0][5],c[0][6],c[0][7],c[1][0],c[1][1],c[1][2],c[1][3],c[1][4],c[1][5],c[1][6],c[1][7],
        (unsigned long long)__atomic_load_n(&p1589_cc_first[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1589_cc_last[0],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1589_cc_first[1],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1589_cc_last[1],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1589_cc_transition,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1589_cc_partition,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1589_cc_partition,"A","Existing CC observations by IRQ state");
static int p1565_attach_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned c[5];for(unsigned i=0;i<5;i++)c[i]=__atomic_load_n(&p1565_cc_classes[i],__ATOMIC_RELAXED);
    uint64_t boot=__atomic_load_n(&p1565_boot_switch,__ATOMIC_ACQUIRE);
    char out[384];snprintf(out,sizeof(out),"version=1 no_conn=%u sink=%u source=%u other=%u invalid=%u cdp_no_conn=%u coherent_sink=%u clean_sink=%u first=%llu last=%llu boot_attempted=%u boot_result=%u scope=sample_counts_not_charge_permission",
        c[0],c[1],c[2],c[3],c[4],__atomic_load_n(&p1565_cc_cdp_no_conn,__ATOMIC_RELAXED),__atomic_load_n(&p1565_cc_coherent_sink,__ATOMIC_RELAXED),__atomic_load_n(&p1570_cc_clean_sink,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1565_cc_first,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1565_cc_last,__ATOMIC_RELAXED),(unsigned)(boot>>32),(unsigned)boot);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1565_attach_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1565_attach_stats,"A","Vendor CCStat observation counts");
static int p1564_switch(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned v=__atomic_load_n(&p1564_ctrl1_result,__ATOMIC_ACQUIRE);
    char out[128];snprintf(out,sizeof(out),"version=1 attempted=%u control1=%d scope=post_audit_data_switch_not_attach",v>>16,(int)(int16_t)v);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1564_switch,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1564_switch,"A","Read-only CONTROL1 diagnostic");
 /* p1559_cc_battery is defined with its owning state in hakios.p1551_input.h. */
static void
usbsw_thread(__unused void *arg, __unused wait_result_t result)
{
	/* after a cable comes in: the switch said and closed at these readings (at 250 ms each: 0, 0.5, 1.5, 3, 6 s) */
	static const uint32_t again[] = { 0, 2, 6, 12, 24 };
	uint32_t lows = 0, since_in = 0xffffffffu;
	bool vbus = false, known = false;
    const bool track_p1549=hakios_p1549_requested()!=0;
    const bool track_p1552=hakios_p1552_requested()!=0;
    const bool track_p1553=hakios_p1553_requested()!=0;
    const bool track_p1557=hakios_p1557_requested()!=0;
    const bool track_p1558=hakios_p1558_requested()!=0;
    if(track_p1557)p1557_capture_handoff();

	for (;;) {
		uint8_t bc = 0;
		uint32_t test = usbsw_test_ms;

		if (usbsw_want_say) {
			usbsw_want_say = false;
			usbsw_say("now");
		}
		if (usbsw_want_close) {
			usbsw_want_close = false;
			usbsw_say("asked to close it");
			(void)usbsw_close();
		}
		if (test != 0) {
			bool tell = usbsw_test_tell, open = usbsw_test_open;
			uint32_t e = 0;

			usbsw_test_ms = 0;
			usbsw_say("before the test");
			if (open) {
				e = usbsw_write(COM_OPEN);
			}
			say("max77705: the test, %u ms: the switch %s (%x)%s\n", test, open ? "open" : "left alone", e, tell ? ", VBUS taken as gone" : "");
			for (uint32_t t = 0; t < test; t += VBUS_POLL_MS) {
				if (tell) {
					hakios_usb_gadget_vbus(false);
				}
				delay_for_interval(VBUS_POLL_MS, NSEC_PER_MSEC);
			}
			if (open) {
				say("max77705: usb switch %s\n", usbsw_close() ? "closed again" : "NOT closed again");
			}
			usbsw_say("after the test");
		}
        bool bc_ok=read8(MUIC,MUIC_BC_STATUS,&bc)==0;
        if(track_p1549)p1549_link_observe(bc_ok,bc);
        if(track_p1552 && !track_p1553)p1552_cc_observe(bc_ok,bc,track_p1553);
		if (bc_ok) {
			bool now = (bc & BC_VBUS) != 0;

			if (now) {
				lows = 0;
				if (known && !vbus) {
					say("max77705: VBUS in: BC_STATUS %#x\n", bc);
					since_in = 0;
				}
				vbus = true;
			} else if (!known || ++lows >= VBUS_LOWS) {
				if (known && vbus) {
					usbsw_say("the cable out");
				}
				vbus = false;
				since_in = 0xffffffffu;
			}
			known = true;
			hakios_usb_gadget_vbus(vbus);
		}
		if (since_in != 0xffffffffu) {
			for (unsigned i = 0; i < sizeof(again) / sizeof(again[0]); i++) {
				if (since_in == again[i]) {
					usbsw_say("the cable in");
					(void)usbsw_close();
				}
			}
			since_in = since_in > again[sizeof(again) / sizeof(again[0]) - 1] ? 0xffffffffu : since_in + 1;
		}
        /* All CONTROL1 reads/writes for this iteration have completed.
         * Never drain opcode response while another owner is waiting. */
        if(track_p1553){
            if(track_p1558)p1558_cc_controls(bc_ok,bc);else if(track_p1557)p1557_cc_controls(bc_ok,bc);else p1556_cc_controls(bc_ok,bc);
            p1553_irq_observe();
            p1552_cc_observe(bc_ok,bc,true);
        }
		delay_for_interval(VBUS_POLL_MS, NSEC_PER_MSEC);
	}
}

/* the gadget driver has VBUS and no host: the switch closed again, as after a cable coming in; never waits */
void hakios_max77705_usb_close(void);

void
hakios_max77705_usb_close(void)
{
	usbsw_want_close = true;
}

/* the USB console's usb (the switch and VBUS said), usb unplug MS, usb muic MS, usb vbus MS: done on the thread above */
void hakios_max77705_usb_console(const char *arg);

void
hakios_max77705_usb_console(const char *arg)
{
	const char *p = arg;
	uint32_t ms = 0;

	if (!usbsw_running) {
		loader_log_line("usb: the USB-C switch is not watched (max77705_usbsw=1 not given)\n");
		return;
	}
	if (*arg == 0) {
		usbsw_want_say = true;
		return;
	}
	while (*p != 0 && *p != ' ') {
		p++;
	}
	while (*p == ' ') {
		p++;
	}
	while (*p >= '0' && *p <= '9' && ms < 600000) {
		ms = ms * 10 + (uint32_t)(*p++ - '0');
	}
	if (ms != 0) {
		usbsw_test_tell = arg[0] != 'm';
		usbsw_test_open = arg[0] != 'v';
		usbsw_test_ms = ms;
	}
}

/* ---- the motor: the MAX77705's haptic block, driven by a PWM of the SoC (max77705_haptic=1) ------------------------ */

/*
 * The S9's vibration motor is an LRA driven by the MAX77705's haptic block (0x66, the chip's "top"), its strength the
 * duty of a PWM from the SoC: channel 1 of pwm@10510000 at 20.48 kHz (period 48828 ns), which the block divides by 128
 * to drive the motor at 160 Hz; 50 % duty does not drive it, the further from 50 % the stronger, 70 % (34179 ns) as far
 * as Samsung goes. Set up once: the PWM's clock gate on (CMU_PERIC0 +0x2044, its Q-channel +0x3010), the PWM pin
 * (gpp3-1) to its function, the motor's boost (gpg1-7) on, channel 1 inverted and stopped, then in the chip
 * MAINCTRL1 (0x02) bit 7 (the bias) and MCONFIG (0x10) LRA (bit 7) with the divide-by-128 (bit 1), external PWM
 * (bit 5 clear), not enabled (bit 6). A buzz: the duty set, the channel started (auto-reload), MCONFIG bits 7 and 6
 * set; still: MCONFIG bits 7 and 6 clear, the duty back to 50 %, the channel stopped.
 *
 * THE CHIP IS THE PHONE'S CHARGER as well. Two registers are written and those only in the bits above (MAINCTRL1 0x80,
 * MCONFIG 0xC2), each change read back; one that does not read back ends the motor for the run.
 *
 * What iOS plays on the motor arrives as a waveform (the audio plug-in's actuator, /dev/hakios-haptic: samples of one
 * channel), as on the POCO (drivers/haptic/hakios.haptic.c, whose rules this follows): a write that is not silence keeps
 * the motor going for 30 ms; its loudness is the strength. A run of it is cut at a second. Facts from the phone's
 * device tree (/haptic, the PWM and its pins) and the S9 kernel's max77705_haptic.c, sec_haptic.c and pwm-samsung.c
 * (GPL: read, not copied).
 */
#define TOP                     0x66
#define MAINCTRL1               0x02
#define MCONFIG                 0x10
#define PWM_PA                  EXYNOS_PWM_PA
#define PWM_TCFG0               0x00
#define PWM_TCFG1               0x04
#define PWM_TCON                0x08
#define PWM_TCNTB1              0x18
#define PWM_TCMPB1              0x1C
#define TCON1_START             (1u << 8)
#define TCON1_UPDATE            (1u << 9)
#define TCON1_INVERT            (1u << 10)
#define TCON1_RELOAD            (1u << 11)
#define PWM_PERIOD_NS           48828u
#define PWM_MAX_DUTY_NS         34179u
#define OSC_HZ                  26000000u
#define CMU_PERIC0_PA           EXYNOS_CMU_PERIC0_PA
#define GPIO_PERIC0_PA          EXYNOS_GPIO_PERIC0_PA
#define GPP3                    0x060           /* pin 1: the PWM's output (function 2) */
#define GPG1                    0x0A0           /* pin 7: the motor's boost, an output held high */
#define HAPTIC_ACTIVE_US        30000
#define HAPTIC_SILENT_BELOW     256
#define HAPTIC_MAX_MS           1000

static vm_offset_t pwm, peric0_gpio, peric0_cmu;
static uint32_t pwm_count;                      /* the period in the PWM's ticks */
static bool motor_broken, motor_on;
static volatile uint64_t heard_us;
static volatile uint32_t heard_peak;
static unsigned p126_haptic_waiting;
static uint64_t motor_since_us;
static unsigned buzzes, capped;

static uint64_t
now_us(void)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_USEC;
}

/* a change of the haptic block's own bits, read back */
static bool
motor_bits(uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t now = 0, back = 0, buf[2];
	bool ok;

	if (motor_broken || !((reg == MAINCTRL1 && (mask & ~0x80) == 0) || (reg == MCONFIG && (mask & ~0xC2) == 0))) {
		return false;
	}
	lck_mtx_lock(bus_lock);
	ok = hakios_hsi2c_read_reg(&bus, TOP, reg, &now, 1) == 0;
	if (ok) {
		buf[0] = reg;
		buf[1] = (uint8_t)((now & ~mask) | (value & mask));
		ok = hakios_hsi2c_message(&bus, TOP, false, buf, 2, true) == 0 &&
		    hakios_hsi2c_read_reg(&bus, TOP, reg, &back, 1) == 0 && back == buf[1];
	}
	lck_mtx_unlock(bus_lock);
	if (!ok) {
		say("max77705: haptic: register %#x did not take %#x (read %#x, then %#x): the motor stays still for this run\n",
		    reg, value & mask, now, back);
		motor_broken = true;
	}
	return ok;
}

static void
pwm_duty(uint32_t strength)                     /* 0 (50 %, still) to 10000 (70 %) */
{
	uint32_t duty_ns = PWM_PERIOD_NS / 2 + (PWM_MAX_DUTY_NS - PWM_PERIOD_NS / 2) * strength / 10000;
	uint32_t duty = (uint32_t)(((uint64_t)duty_ns * pwm_count + PWM_PERIOD_NS / 2) / PWM_PERIOD_NS);

	*(volatile uint32_t *)(pwm + PWM_TCNTB1) = pwm_count - 1;
	*(volatile uint32_t *)(pwm + PWM_TCMPB1) = pwm_count - duty - 1;
}

static void
motor_go(uint32_t strength)
{
	volatile uint32_t *tcon = (volatile uint32_t *)(pwm + PWM_TCON);

	pwm_duty(strength);
	if (!motor_on) {
		*tcon = (*tcon & ~TCON1_START) | TCON1_UPDATE | TCON1_INVERT;
		*tcon = (*tcon & ~TCON1_UPDATE) | TCON1_START | TCON1_RELOAD;
		if (!motor_bits(MCONFIG, 0xC0, 0xC0)) {
			*tcon &= ~(TCON1_START | TCON1_RELOAD);
			return;
		}
		motor_on = true;
		motor_since_us = now_us();
		buzzes++;
	}
}

static void
motor_still(void)
{
	volatile uint32_t *tcon = (volatile uint32_t *)(pwm + PWM_TCON);

	if (!motor_on) {
		return;
	}
	(void)motor_bits(MCONFIG, 0xC0, 0x00);
	pwm_duty(0);
	*tcon &= ~(TCON1_START | TCON1_RELOAD);
	motor_on = false;
}

/* From the audio server's I/O thread: never waits. */
static int
haptic_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t samples[256];
	int error = 0;

	while (uio_resid(uio) >= 2) {
		user_ssize_t bytes = uio_resid(uio);
		uint32_t peak = 0;

		bytes = bytes > (user_ssize_t)sizeof(samples) ? (user_ssize_t)sizeof(samples) : bytes & ~(user_ssize_t)1;
		if ((error = uiomove((caddr_t)samples, (int)bytes, uio)) != 0) {
			break;
		}
		for (unsigned i = 0; i < bytes / 2; i++) {
			uint32_t v = samples[i] < 0 ? (uint32_t)-(int32_t)samples[i] : (uint32_t)samples[i];

			peak = v > peak ? v : peak;
		}
		if (peak > HAPTIC_SILENT_BELOW) {
			__atomic_store_n(&heard_peak,peak,__ATOMIC_RELAXED);
			__atomic_store_n(&heard_us,now_us(),__ATOMIC_SEQ_CST);
			if(__atomic_load_n(&p126_haptic_waiting,__ATOMIC_SEQ_CST))thread_wakeup((event_t)&heard_us);
		}
	}
	return error;
}

static bool haptic_node_made;

static int
haptic_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static const struct cdevsw haptic_cdevsw = {
	.d_open = haptic_open, .d_close = haptic_open, .d_read = eno_rdwrt, .d_write = haptic_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
haptic_thread(__unused void *arg, __unused wait_result_t result)
{
	uint64_t said_us=now_us();
	for (;;) {
		uint64_t stamp=__atomic_load_n(&heard_us,__ATOMIC_ACQUIRE);
		uint64_t now = now_us();
		bool wanted = stamp != 0 && now - stamp < HAPTIC_ACTIVE_US;

		if (wanted && motor_on && now - motor_since_us >= HAPTIC_MAX_MS * 1000ull) {
			capped++;
			motor_still();
			/* Do not erase a newer waveform that raced the safety cutoff. */
			(void)__atomic_compare_exchange_n(&heard_us,&stamp,0,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
		} else if (wanted && !motor_broken) {
			/* the strength from iOS's loudness, with a floor a tap can be felt at */
			uint32_t strength = __atomic_load_n(&heard_peak,__ATOMIC_RELAXED) * 10000u / 32768u;

			motor_go(strength < 3000 ? 3000 : strength);
		} else {
			motor_still();
		}
		if (now - said_us >= 60000000ull) {
			said_us=now;
			say("max77705: haptic: a minute: %u buzzes, %u cut at %u ms\n", buzzes, capped, HAPTIC_MAX_MS);
		}
		if(!motor_on && !wanted && hakios_p126_active(P126_HAPTIC)){
			/* Register wait before rechecking the producer timestamp.
			 * No mutex or I2C in the writer; timeout is only a rollback
			 * watchdog, not the active waveform cadence. */
			uint64_t span=0;
			nanoseconds_to_absolutetime(100ULL*NSEC_PER_MSEC,&span);
			__atomic_store_n(&p126_haptic_waiting,1,__ATOMIC_SEQ_CST);
			if(assert_wait_deadline((event_t)&heard_us,THREAD_UNINT,mach_absolute_time()+span)==THREAD_WAITING){
				uint64_t latest=__atomic_load_n(&heard_us,__ATOMIC_SEQ_CST);
				uint64_t check=now_us();
				if(!hakios_p126_active(P126_HAPTIC) || (latest && check-latest<HAPTIC_ACTIVE_US))
					(void)clear_wait(current_thread(),THREAD_AWAKENED);
				else hakios_p126_hit(0);
				(void)thread_block(THREAD_CONTINUE_NULL);
			}
			__atomic_store_n(&p126_haptic_waiting,0,__ATOMIC_RELEASE);
		}else delay_for_interval(2, NSEC_PER_MSEC);
	}
}

/* the PWM, its pins and the haptic block set up; /dev/hakios-haptic made. In the battery's thread, after the bus. */
static void
haptic_start(void)
{
	uint32_t tcfg0, tcfg1, prescale, divider, tick_hz;
	thread_t thread;
	int major;

	pwm = ml_io_map(PWM_PA, 0x1000);
	peric0_gpio = ml_io_map(GPIO_PERIC0_PA, 0x1000);
	peric0_cmu = ml_io_map(CMU_PERIC0_PA, 0x4000);
	if (!pwm || !peric0_gpio || !peric0_cmu) {
		say("max77705: haptic: the PWM or its pins could not be mapped\n");
		return;
	}
	*(volatile uint32_t *)(peric0_cmu + 0x2044) |= (1u << 20) | (1u << 21);
	*(volatile uint32_t *)(peric0_cmu + 0x3010) |= 3u;
	{
		volatile uint32_t *con = (volatile uint32_t *)(peric0_gpio + GPP3);

		*con = (*con & ~(0xfu << 4)) | (2u << 4);                       /* gpp3-1: TOUT1 */
		con = (volatile uint32_t *)(peric0_gpio + GPG1);
		*(volatile uint32_t *)(peric0_gpio + GPG1 + 4) |= 1u << 7;      /* gpg1-7 high ... */
		*con = (*con & ~(0xfu << 28)) | (1u << 28);                     /* ... an output */
	}
	/* channel 1's clock as it is set (timers 0 and 1 share the prescaler: left alone), its own divider 1 */
	tcfg0 = *(volatile uint32_t *)(pwm + PWM_TCFG0);
	*(volatile uint32_t *)(pwm + PWM_TCFG1) &= ~(0xfu << 4);
	tcfg1 = *(volatile uint32_t *)(pwm + PWM_TCFG1);
	prescale = (tcfg0 & 0xff) + 1;
	divider = 1u << ((tcfg1 >> 4) & 0x7);
	tick_hz = OSC_HZ / prescale / divider;
	pwm_count = (uint32_t)(((uint64_t)PWM_PERIOD_NS * tick_hz + 500000000ull) / 1000000000ull);
	if (pwm_count < 16) {
		say("max77705: haptic: the PWM's tick (%u Hz) is too slow for its period: no motor\n", tick_hz);
		return;
	}
	pwm_duty(0);
	*(volatile uint32_t *)(pwm + PWM_TCON) = (*(volatile uint32_t *)(pwm + PWM_TCON) &
	    ~(TCON1_START | TCON1_RELOAD)) | TCON1_UPDATE | TCON1_INVERT;
	*(volatile uint32_t *)(pwm + PWM_TCON) &= ~TCON1_UPDATE;
	if (!motor_bits(MAINCTRL1, 0x80, 0x80) || !motor_bits(MCONFIG, 0xC2, 0x82)) {
		return;
	}
	if (!haptic_node_made) {
		say("max77705: haptic: /dev/hakios-haptic was not made at start\n");
		return;
	}
	(void)major;
	say("max77705: haptic: the motor for iOS (/dev/hakios-haptic): PWM %u ticks of %u Hz a period, up to %u ms a run\n",
	    pwm_count, tick_hz, HAPTIC_MAX_MS);
	if (kernel_thread_start(haptic_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/*
 * max77705_diag=1: the charger's registers 0xB2-0xC5, raw, in one line, and what they say (only reads; see the top of
 * this file). A register that does not answer reads "--".
 */
/* Rev14.2 shadow samples on the existing worker only. No new I2C
 * thread, MUIC opcodes, watchdog kick or current writes. */
extern bool hakios_p127142_usb_host(void);
extern uint64_t hakios_p1551_usb_identity(void);
extern int hakios_display_requested_on(void);
static uint32_t p142_chg_shadow;
static struct p142_charge_state p142_chg_state;
static uint64_t p142_chg_seq,p142_chg_at,p142_chg_raw,p142_chg_raw2,p142_chg_out,p142_chg_bat,p143_chg_plan;
static void p142_charger_shadow(const struct hakios_battery_state *b,bool battery_ok){
    if(!__atomic_load_n(&p142_chg_shadow,__ATOMIC_ACQUIRE))return;
    struct p142_charge_in in={0};
    uint64_t ns=0,at=mach_absolute_time();absolutetime_to_nanoseconds(at,&ns);
    in.seconds=ns/NSEC_PER_SEC;
    in.valid=read8(MUIC,MUIC_BC_STATUS,&in.bc)==0 &&
        read8(MUIC,MUIC_USBC_STATUS1,&in.st1)==0 &&
        read8(CHARGER,CHG_INT_OK,&in.ok)==0 &&
        read8(CHARGER,0xB3,&in.dtls00)==0 && read8(CHARGER,0xB4,&in.dtls01)==0 &&
        read8(CHARGER,0xB5,&in.dtls02)==0 && read8(CHARGER,0xB7,&in.c00)==0 &&
        read8(CHARGER,0xB9,&in.c02)==0 && read8(CHARGER,0xBB,&in.c04)==0 &&
        read8(CHARGER,0xBD,&in.c06)==0 && read8(CHARGER,0xC0,&in.c09)==0;
    in.temp_valid=battery_ok && b->present && last_adc>=0;
    in.temp=battery_ok?b->temperature_hundredths:-27300;
    in.soc=battery_ok?b->percent_hundredths:0;in.uv=battery_ok?b->voltage_uv:0;
    in.host=hakios_p127142_usb_host();in.siop=hakios_display_requested_on()!=0;
    struct p142_charge_out o=p142_charge_step(&p142_chg_state,&in);
    struct p143_charge_plan plan=p143_charge_preview(&in,&o);
    uint64_t preview=(uint64_t)plan.c00|((uint64_t)plan.c02<<8)|((uint64_t)plan.c09<<16)|((uint64_t)plan.change<<24)|((uint64_t)plan.blockers<<32);
    uint64_t raw=(uint64_t)in.bc|((uint64_t)in.st1<<8)|((uint64_t)in.ok<<16)|((uint64_t)in.dtls00<<24)|
        ((uint64_t)in.dtls01<<32)|((uint64_t)in.dtls02<<40)|((uint64_t)in.c00<<48)|((uint64_t)in.c02<<56);
    uint64_t raw2=(uint64_t)in.c04|((uint64_t)in.c06<<8)|((uint64_t)in.c09<<16)|
        ((uint64_t)in.valid<<24)|((uint64_t)in.temp_valid<<25)|((uint64_t)in.host<<26)|((uint64_t)in.siop<<27);
    uint64_t out=(uint64_t)o.input_ma|((uint64_t)o.charge_ma<<16)|((uint64_t)o.reason<<32)|
        ((uint64_t)o.source<<48)|((uint64_t)o.allow_charge<<56);
    uint64_t bat=(uint32_t)in.temp|((uint64_t)(uint32_t)in.soc<<32);
    __atomic_fetch_add(&p142_chg_seq,1,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p142_chg_at,at,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p142_chg_raw,raw,__ATOMIC_SEQ_CST);__atomic_store_n(&p142_chg_raw2,raw2,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p142_chg_out,out,__ATOMIC_SEQ_CST);__atomic_store_n(&p142_chg_bat,bat,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p143_chg_plan,preview,__ATOMIC_SEQ_CST);
    __atomic_fetch_add(&p142_chg_seq,1,__ATOMIC_SEQ_CST);
    say("p127142-charger: ticks=%llu valid=%u temp_valid=%u bc=%02x st1=%02x int_ok=%02x dtls00=%02x dtls01=%02x dtls02=%02x c00=%02x c02=%02x c04=%02x c06=%02x c09=%02x input_ma=%u charge_ma=%u source=%u host=%u siop=%u policy_input_ma=%u policy_charge_ma=%u allow=%u reason=%x wdt_expired=%u battery=%d soc=%d uv=%d writes=0\n",
        (unsigned long long)at,in.valid,in.temp_valid,in.bc,in.st1,in.ok,in.dtls00,in.dtls01,in.dtls02,in.c00,in.c02,in.c04,in.c06,in.c09,
        o.actual_input_ma,o.actual_charge_ma,o.source,in.host,in.siop,o.input_ma,o.charge_ma,o.allow_charge,o.reason,o.wdt_expired,in.temp,in.soc,in.uv);
}
/* _kern_hakios declared with sysctl header for early IRQ history. */
static int p127142_charger_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint64_t seq=__atomic_load_n(&p142_chg_seq,__ATOMIC_SEQ_CST);
    if(seq&1)return EBUSY;
    uint64_t at=__atomic_load_n(&p142_chg_at,__ATOMIC_SEQ_CST),raw=__atomic_load_n(&p142_chg_raw,__ATOMIC_SEQ_CST),
        raw2=__atomic_load_n(&p142_chg_raw2,__ATOMIC_SEQ_CST),out=__atomic_load_n(&p142_chg_out,__ATOMIC_SEQ_CST),bat=__atomic_load_n(&p142_chg_bat,__ATOMIC_SEQ_CST);
    if(seq!=__atomic_load_n(&p142_chg_seq,__ATOMIC_SEQ_CST))return EBUSY;
    char buf[448];
    snprintf(buf,sizeof(buf),"version=1 seq=%llu at=%llu valid=%u temp_valid=%u host=%u siop=%u bc=%02x st1=%02x int_ok=%02x dtls00=%02x dtls01=%02x dtls02=%02x c00=%02x c02=%02x c04=%02x c06=%02x c09=%02x policy_input=%u policy_charge=%u reason=%x source=%u allow=%u battery=%d soc=%u shadow=%u writes=0",
        (unsigned long long)seq,(unsigned long long)at,(unsigned)((raw2>>24)&1),(unsigned)((raw2>>25)&1),(unsigned)((raw2>>26)&1),(unsigned)((raw2>>27)&1),(unsigned)(raw&255),(unsigned)((raw>>8)&255),(unsigned)((raw>>16)&255),(unsigned)((raw>>24)&255),(unsigned)((raw>>32)&255),(unsigned)((raw>>40)&255),(unsigned)((raw>>48)&255),(unsigned)(raw>>56),(unsigned)(raw2&255),(unsigned)((raw2>>8)&255),(unsigned)((raw2>>16)&255),(unsigned)(out&65535),(unsigned)((out>>16)&65535),(unsigned)((out>>32)&65535),(unsigned)((out>>48)&255),(unsigned)(out>>56),(int32_t)bat,(unsigned)(bat>>32),__atomic_load_n(&p142_chg_shadow,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127142_charger_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127142_charger_stats,"A","Rev14.2 cached read-only charger shadow");
static int p127143_charger_plan(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint64_t seq=__atomic_load_n(&p142_chg_seq,__ATOMIC_SEQ_CST);
    if(!seq || (seq&1))return EBUSY;
    uint64_t at=__atomic_load_n(&p142_chg_at,__ATOMIC_SEQ_CST),p=__atomic_load_n(&p143_chg_plan,__ATOMIC_SEQ_CST);
    if(seq!=__atomic_load_n(&p142_chg_seq,__ATOMIC_SEQ_CST))return EBUSY;
    char buf[240];
    snprintf(buf,sizeof(buf),"version=1 at=%llu preview_c00=%02x preview_c02=%02x preview_c09=%02x change=%u blockers=%x armed=0 writes=0",
        (unsigned long long)at,(unsigned)(p&255),(unsigned)((p>>8)&255),(unsigned)((p>>16)&255),(unsigned)((p>>24)&1),(unsigned)(p>>32));
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127143_charger_plan,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127143_charger_plan,"A","Read-only lower-only charger register preview");
static int p127142_charger_ctl SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    int v=__atomic_load_n(&p142_chg_shadow,__ATOMIC_ACQUIRE)?1:0;
    int e=sysctl_handle_int(oidp,&v,0,req);if(e || !req->newptr)return e;
    if(v==2)return ENOTSUP;
    if(v!=0 && v!=1)return EINVAL;
    if(v && board!=&battery_boards[0])return ENOTSUP;
    __atomic_store_n(&p142_chg_shadow,(unsigned)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127142_charger,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127142_charger_ctl,"I","0 off, 1 read-only shadow, 2 blocked pending qualification");
static uint32_t chg_diag, chg_diag_ticks; /* optional 30-300s register cadence on existing 5s battery worker */
static uint32_t fg_ticks;               /* max77705_fg_s, in 5 s polls (0: off) */

static void
chg_diag_say(const char *when)
{
	uint8_t r[CHG_DIAG_LAST - CHG_DIAG_FIRST + 1];
	uint64_t up_ns=0;
	bool got[sizeof(r)];
	char line[3 * sizeof(r) + 1];
	size_t at = 0;

	for (unsigned i = 0; i < sizeof(r); i++) {
		got[i] = read8(CHARGER, (uint8_t)(CHG_DIAG_FIRST + i), &r[i]) == 0;
		at += (size_t)snprintf(line + at, sizeof(line) - at, got[i] ? " %02x" : " --", r[i]);
	}
	absolutetime_to_nanoseconds(mach_absolute_time(),&up_ns);
	say("max77705: charger %s: 0xb2-0xc5:%s up=%llus\n", when, line,up_ns/NSEC_PER_SEC);
#define CHG_R(reg)      (got[(reg) - CHG_DIAG_FIRST] ? (int)r[(reg) - CHG_DIAG_FIRST] : -1)
	say("max77705: charger %s: CNFG_00 mode %#x WDTEN %d; CHGIN_DTLS %d; CHG_DTLS %#x BAT_DTLS %d; BYP_DTLS %#x; "
	    "fast charge %d mA; input limit code %#x (CNFG_09); up=%llus\n", when,
	    CHG_R(0xB7) < 0 ? -1 : CHG_R(0xB7) & 0xf, CHG_R(0xB7) < 0 ? -1 : CHG_R(0xB7) >> 4 & 1,
	    CHG_R(0xB3) < 0 ? -1 : CHG_R(0xB3) >> 5 & 3,
	    CHG_R(0xB4) < 0 ? -1 : CHG_R(0xB4) & 0xf, CHG_R(0xB4) < 0 ? -1 : CHG_R(0xB4) >> 4 & 7,
	    CHG_R(0xB5) < 0 ? -1 : CHG_R(0xB5) & 0xf,
	    CHG_R(0xB9) < 0 ? -1 : (CHG_R(0xB9) & 0x3f) * 50, CHG_R(0xC0) < 0 ? -1 : CHG_R(0xC0) & 0x7f,up_ns/NSEC_PER_SEC);
#undef CHG_R
}

/*
 * max77705_wdt=1: the charger's watchdog kicked, only while it is on (see the top of this file). The one write this driver
 * makes to the charger: CNFG_06's two WDTCLR bits, the rest of it as read.
 */
static uint32_t chg_wdt, wdt_kicks, wdt_skipped, wdt_failed;

static uint32_t
charger_write(uint8_t reg, uint8_t value)
{
	uint8_t b[2] = { reg, value };
	uint32_t error;

	lck_mtx_lock(bus_lock);
	error = hakios_hsi2c_message(&bus, CHARGER, false, b, 2, true);
	lck_mtx_unlock(bus_lock);
	return error;
}

static void
chg_wdt_kick(void)
{
	uint8_t cnfg00, cnfg06, kick;
	uint32_t error;

	if (read8(CHARGER, CHG_CNFG_00, &cnfg00) != 0 || read8(CHARGER, CHG_CNFG_06, &cnfg06) != 0) {
		wdt_failed++;
		return;
	}
	if (!(cnfg00 & CHG_WDTEN)) {
		if (wdt_skipped++ == 0) {
			say("max77705: wdt: CNFG_00 %#x: the watchdog is off, nothing to kick (asked again every 30 s)\n", cnfg00);
		}
		return;
	}
	kick = (uint8_t)((cnfg06 & ~CHG_WDTCLR_MASK) | CHG_WDTCLR);
	error = charger_write(CHG_CNFG_06, kick);
	if (error != 0) {
		wdt_failed++;
	} else {
		wdt_kicks++;
	}
	if (wdt_kicks + wdt_failed == 1) {
		say("max77705: wdt: CNFG_00 %#x (WDTEN on); CNFG_06 %#x written %#x: %s (%x)\n", cnfg00, cnfg06, kick,
		    error ? "FAILED" : "kicked", error);
	}
}

/* P1548: sole active operation is the same Samsung WDTCLR masked write.
 * Use the existing 5s battery worker, fresh battery/CC/charger snapshot,
 * 20s cadence, no writes to mode, voltage, input or charge limits.
 * No recovery of an expired watchdog or retry after an ambiguous write. */
static unsigned p1548_charger_enabled;
static uint64_t p1548_seq,p1548_at,p1548_raw,p1548_limits,p1548_battery,p1548_counts,p1548_result;
static unsigned p1548_stable,p1548_last_key,p1548_acks,p1548_verified,p1548_errors;
static bool p1548_latched;
static void p1548_charger_step(const struct hakios_battery_state *b,bool battery_ok){
    struct p142_charge_in i={0};
    uint8_t cc0=0,cc1=0;
    uint64_t at=mach_absolute_time();
    i.valid=read8(MUIC,MUIC_BC_STATUS,&i.bc)==0 &&
        read8(MUIC,MUIC_USBC_STATUS1,&i.st1)==0 &&
        read8(CHARGER,CHG_INT_OK,&i.ok)==0 &&
        read8(CHARGER,0xB3,&i.dtls00)==0 && read8(CHARGER,CHG_DTLS_01,&i.dtls01)==0 &&
        read8(CHARGER,0xB5,&i.dtls02)==0 && read8(CHARGER,CHG_CNFG_00,&i.c00)==0 &&
        read8(CHARGER,0xB9,&i.c02)==0 && read8(CHARGER,0xBB,&i.c04)==0 &&
        read8(CHARGER,CHG_CNFG_06,&i.c06)==0 && read8(CHARGER,0xC0,&i.c09)==0;
    bool cc_valid=read8(MUIC,0x0A,&cc0)==0 && read8(MUIC,0x0B,&cc1)==0;
    i.temp_valid=battery_ok && b->present && last_adc>=0;
    i.temp=battery_ok?b->temperature_hundredths:-27300;
    i.soc=battery_ok?b->percent_hundredths:0;i.uv=battery_ok?b->voltage_uv:0;
    i.host=hakios_p127142_usb_host();i.siop=hakios_display_requested_on()!=0;
    /* Latch only genuine unsafe/terminal observations, not ordinary detach.
     * The existing hardware watchdog stays enabled and expires on hang. */
    if(i.valid && ((i.dtls01&15)==11 || (i.dtls02&15) ||
       (i.temp_valid && (i.temp>=4500 || i.uv>4350000)) ||
       ((i.bc&128) && ((i.dtls01&15)>4 || (i.c06&12)!=12))))
        p1548_latched=true;
    unsigned why=p1548_wdt_guard(&i,cc_valid,cc0,cc1,p1548_latched);
    unsigned rp=cc_valid?p1548_rp_ma(cc0,cc1):0;
    unsigned cc_path=p1548_cc_path(&i,cc_valid,cc0,cc1);
    unsigned key=(unsigned)i.bc|((unsigned)cc0<<8)|((unsigned)cc1<<16)|((unsigned)i.host<<24);
    bool eligible=p1548_preview_guard(&i,why,rp,3)==0;
    if(!eligible)p1548_stable=0;
    else if(p1548_last_key!=key)p1548_stable=1;
    else if(p1548_stable<3)p1548_stable++;
    p1548_last_key=key;
    unsigned target=p1548_hub_target(&i,why,rp,p1548_stable);
    unsigned result=0;
    if(!why){
        uint8_t c00=0,c06=0,dtls=0,bc=0,cc_now0=0,cc_now1=0;
        uint8_t st1=0,ok=0,dtls00=0,dtls02=0,c02=0,c04=0,c09=0;
        /* Recheck both independent physical witnesses, inherited limits,
         * protection and source immediately before the pulse. Never
         * extend an ambiguous/changed transaction. */
        if(read8(MUIC,MUIC_BC_STATUS,&bc) || read8(MUIC,MUIC_USBC_STATUS1,&st1) ||
           read8(MUIC,0x0A,&cc_now0) || read8(MUIC,0x0B,&cc_now1) ||
           read8(CHARGER,CHG_INT_OK,&ok) || read8(CHARGER,0xB3,&dtls00) ||
           read8(CHARGER,CHG_DTLS_01,&dtls) || read8(CHARGER,0xB5,&dtls02) ||
           read8(CHARGER,CHG_CNFG_00,&c00) || read8(CHARGER,0xB9,&c02) ||
           read8(CHARGER,0xBB,&c04) || read8(CHARGER,CHG_CNFG_06,&c06) ||
           read8(CHARGER,0xC0,&c09) ||
           bc!=i.bc || st1!=i.st1 || cc_now0!=cc0 || cc_now1!=cc1 ||
           ok!=i.ok || dtls00!=i.dtls00 || dtls!=i.dtls01 || dtls02!=i.dtls02 ||
           c00!=i.c00 || c02!=i.c02 || c04!=i.c04 || c09!=i.c09 ||
           hakios_p127142_usb_host()!=i.host ||
           (c06&~CHG_WDTCLR_MASK)!=(i.c06&~CHG_WDTCLR_MASK)){
            result=1; /* changed/failed preflight: no write */
            p1548_stable=0;target=0;
        }else{
            uint8_t kick=(uint8_t)((c06&~CHG_WDTCLR_MASK)|CHG_WDTCLR);
            if(charger_write(CHG_CNFG_06,kick)){
                p1548_errors++;p1548_latched=true;result=2;target=0;
            }else{
                p1548_acks++;
                uint8_t after00=0,after06=0,afterdtls=0,after02=0,after04=0,after09=0;
                /* WDTCLR self-clears: verify preserved bits and live state,
                 * not a readback of the pulse bit as proof of timer reset. */
                if(read8(CHARGER,CHG_CNFG_00,&after00) || read8(CHARGER,CHG_CNFG_06,&after06) ||
                   read8(CHARGER,CHG_DTLS_01,&afterdtls) || read8(CHARGER,0xB9,&after02) ||
                   read8(CHARGER,0xBB,&after04) || read8(CHARGER,0xC0,&after09) ||
                   after00!=c00 || after02!=c02 || after04!=c04 || after09!=c09 ||
                   (after06&~CHG_WDTCLR_MASK)!=(c06&~CHG_WDTCLR_MASK) || (afterdtls&15)>4 ||
                   ((afterdtls>>4)&7)!=3){
                    p1548_errors++;p1548_latched=true;result=3;target=0;
                }else{p1548_verified++;result=4;}
            }
        }
    }
    if(p1548_latched){why|=P1548_LATCH;p1548_stable=0;target=0;}
    unsigned preview_guard=p1548_preview_guard(&i,why,rp,p1548_stable);
    if(result!=4){preview_guard|=P1548_PRE_WDT;target=0;}
    uint64_t raw=(uint64_t)i.bc|((uint64_t)cc0<<8)|((uint64_t)cc1<<16)|
        ((uint64_t)i.valid<<24)|((uint64_t)cc_valid<<25)|((uint64_t)i.temp_valid<<26)|
        ((uint64_t)i.host<<27)|((uint64_t)(i.dtls01&15)<<28)|((uint64_t)i.c00<<32)|
        ((uint64_t)cc_path<<40)|((uint64_t)preview_guard<<48);
    uint64_t limits=(uint64_t)(i.valid?p142_input_ma(i.c09):0)|
        ((uint64_t)(i.valid?(i.c02&63)*50u:0)<<16)|((uint64_t)rp<<32)|((uint64_t)target<<48);
    uint64_t battery=(uint32_t)i.temp|((uint64_t)(uint32_t)(battery_ok?b->current_ua/1000:0)<<32);
    uint64_t counts=(uint64_t)p1548_acks|((uint64_t)p1548_verified<<32);
    uint64_t outcome=(uint64_t)why|((uint64_t)result<<16)|((uint64_t)p1548_stable<<24)|((uint64_t)p1548_errors<<32);
    __atomic_fetch_add(&p1548_seq,1,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1548_at,at,__ATOMIC_SEQ_CST);__atomic_store_n(&p1548_raw,raw,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1548_limits,limits,__ATOMIC_SEQ_CST);__atomic_store_n(&p1548_battery,battery,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1548_counts,counts,__ATOMIC_SEQ_CST);__atomic_store_n(&p1548_result,outcome,__ATOMIC_SEQ_CST);
    __atomic_fetch_add(&p1548_seq,1,__ATOMIC_SEQ_CST);
    say("p1548-charger: policy_rev=2 at=%llu valid=%u cc_valid=%u bc=%02x cc0=%02x cc1=%02x rp_ma=%u cc_path=%u preview_guard=%u host=%u stable=%u target_input_ma=%u input_ma=%u charge_ma=%u state=%u guard=%u result=%u kick_ack=%u verified=%u errors=%u battery=%d current_ma=%d uv=%d soc=%d limit_writes=0\n",
        (unsigned long long)at,i.valid,cc_valid,i.bc,cc0,cc1,rp,cc_path,preview_guard,i.host,p1548_stable,target,
        i.valid?p142_input_ma(i.c09):0,i.valid?(i.c02&63)*50u:0,i.dtls01&15,why,result,
        p1548_acks,p1548_verified,p1548_errors,i.temp,battery_ok?b->current_ua/1000:0,i.uv,i.soc);
}
static int p1548_charger_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t seq=__atomic_load_n(&p1548_seq,__ATOMIC_SEQ_CST);
    if(seq&1)return EBUSY;
    uint64_t at=__atomic_load_n(&p1548_at,__ATOMIC_SEQ_CST),raw=__atomic_load_n(&p1548_raw,__ATOMIC_SEQ_CST),
        lim=__atomic_load_n(&p1548_limits,__ATOMIC_SEQ_CST),bat=__atomic_load_n(&p1548_battery,__ATOMIC_SEQ_CST),
        counts=__atomic_load_n(&p1548_counts,__ATOMIC_SEQ_CST),res=__atomic_load_n(&p1548_result,__ATOMIC_SEQ_CST);
    if(seq!=__atomic_load_n(&p1548_seq,__ATOMIC_SEQ_CST))return EBUSY;
    uint64_t now=mach_absolute_time(),ns=0;
    if(at && now>=at)absolutetime_to_nanoseconds(now-at,&ns);
    unsigned age=at && now>=at && ns/1000000u<0xffffffffu?(unsigned)(ns/1000000u):0xffffffffu;
    char buf[640];
    snprintf(buf,sizeof(buf),"version=1 policy_rev=2 enabled=%u seq=%llu at=%llu age_ms=%u valid=%u cc_valid=%u temp_valid=%u bc=%02x cc0=%02x cc1=%02x cc_path=%u preview_guard=%u host=%u state=%u c00=%02x input_ma=%u charge_ma=%u rp_ma=%u target_input_ma=%u stable=%u guard=%u result=%u kick_ack=%u verified=%u errors=%u battery=%d current_ma=%d limit_writes=0 scope=wdt_only_target_preview",
        __atomic_load_n(&p1548_charger_enabled,__ATOMIC_ACQUIRE),(unsigned long long)seq,(unsigned long long)at,age,
        (unsigned)((raw>>24)&1),(unsigned)((raw>>25)&1),(unsigned)((raw>>26)&1),(unsigned)(raw&255),
        (unsigned)((raw>>8)&255),(unsigned)((raw>>16)&255),(unsigned)((raw>>40)&255),(unsigned)((raw>>48)&255),
        (unsigned)((raw>>27)&1),(unsigned)((raw>>28)&15),
        (unsigned)((raw>>32)&255),(unsigned)(lim&65535),(unsigned)((lim>>16)&65535),(unsigned)((lim>>32)&65535),(unsigned)(lim>>48),
        (unsigned)((res>>24)&255),(unsigned)(res&65535),(unsigned)((res>>16)&255),(unsigned)counts,(unsigned)(counts>>32),
        (unsigned)(res>>32),(int32_t)bat,(int32_t)(bat>>32));
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1548_charger_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1548_charger_stats,"A","Guarded watchdog and independent source eligibility; no limit writes");

#include "hakios.p1549_manager.h"
#include "hakios.p1552_source.h"
#include "hakios.p1551_input.h"

/* max77705_fg_s=S: the gauge's short line (only reads) */
static void
fg_short_say(void)
{
	uint16_t soc, cap, qh,vcell;
	uint8_t ok,dtls;
	int16_t current, avg;
	uint64_t ns;

	if (read16(GAUGE, FG_REPSOC, &soc) || read16(GAUGE, FG_REPCAP, &cap) || read16(GAUGE, FG_CURRENT, (uint16_t *)&current) ||
	    read16(GAUGE, FG_AVGCURRENT, (uint16_t *)&avg) || read16(GAUGE, FG_QH, &qh) ||
	    read16(GAUGE, FG_VCELL,&vcell) || read8(CHARGER,CHG_INT_OK,&ok) || read8(CHARGER,CHG_DTLS_01,&dtls)) {
		say("max77705: fg: a read failed (%x)\n", bus.last_error);
		return;
	}
 #if __has_include(<kern/hakios_p125.h>)
	hakios_p127_fg_record((int32_t)current*3125/10,(int32_t)avg*3125/10,(uint32_t)((uint64_t)vcell*78125/1000),!!(ok&(3u<<5)),dtls&0xf,qh);
 #endif
	/* 312.5 uA a count for the currents; QH raw (the gauge's own coulomb count, its scale not taken as known here) */
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	say("max77705: fg: t %llu s, %u.%02u%%, %u mAh, current %d mA, avg %d mA, QH %u, voltage_uv %u, external %u, charger_state %u\n", ns / NSEC_PER_SEC,
	    (unsigned)soc * 100 / 256 / 100, (unsigned)soc * 100 / 256 % 100, cap, (int)current * 3125 / 10000,
	    (int)avg * 3125 / 10000, qh,(unsigned)((uint64_t)vcell*78125/1000),!!(ok&(3u<<5)),dtls&0xf);
}

static void
battery_thread(void *arg, __unused wait_result_t result)
{
	uint32_t steps = (uint32_t)(uintptr_t)arg, step = 0, failed = 0;
	struct hakios_battery_state b;
	thread_t thread;
	uint8_t rev;

	say("max77705: step 1: map the HSI2C, the CMGP clocks and USI03's mode word\n");
	if (!hakios_hsi2c_map(&bus, say) || ++step >= steps) {
		goto out;
	}
	say("max77705: step 2: the clocks of CMGP's USI03 on, USI03 to I2C; the ADC's clocks on, the ADC reset\n");
	hakios_hsi2c_power(&bus);
	{
		/* the bus's pins: GPM14-0 (SCL) and GPM15-0 (SDA) of CMGP's pin controller (0x14220000; banks at +0x180/+0x1A0,
		 * CON +0, DAT +4, PUD +8): function 2, no pull (the device tree's hsi2c40-bus) */
		vm_offset_t g = ml_io_map(0x14220000, 0x1000);

		if (g != 0) {
			for (uint32_t b = 0x180; b <= 0x1A0; b += 0x20) {
				volatile uint32_t *con = (volatile uint32_t *)(g + b), *pud = (volatile uint32_t *)(g + b + 8);
				uint32_t c0 = *con, p0 = *pud;

				*con = (c0 & ~0xfu) | 2;
				*pud = p0 & ~0xfu;
				say("max77705: pins: bank +%#x CON %x -> %x, PUD %x -> %x, DAT %x\n", b, c0, *con, p0, *pud,
				    *(volatile uint32_t *)(g + b + 4));
			}
		}
	}
	adc_init();
	if (++step >= steps) {
		goto out;
	}
	say("max77705: step 3: the bus reset, at %u kHz from %u MHz\n", bus.bus_hz / 1000, bus.ipclk_mhz);
	hakios_hsi2c_reset(&bus);
	if (++step >= steps) {
		goto out;
	}
	say("max77705: step 4: the chip, the gauge, the charger\n");
	/* (a first answer missed is not the end: step 5 goes on asking, and reports once one comes) */
    bool pmic_rev_ok=read8(PMIC,0x01,&rev)==0;
	if (!pmic_rev_ok) {
		say("max77705: no answer at 0x%x (%x)\n", PMIC, bus.last_error);
	} else {
		say("max77705: version %u, revision %u\n", rev >> 3, rev & 7);
	}
	uint32_t paired=0;
	(void)PE_parse_boot_argn("p1279",&paired,sizeof(paired));
	if(paired==1 && board==&battery_boards[0])__atomic_store_n(&p142_chg_shadow,1,__ATOMIC_RELEASE);
	bool initial_ok=battery_read(&b);
	if (!initial_ok) {
		say("max77705: the gauge or the charger did not answer (%x)\n", bus.last_error);
	} else {
		say_state("now", &b);
	}
	p142_charger_shadow(&b,initial_ok);
    if(hakios_p1568_requested() && board==&battery_boards[0] && pmic_rev_ok && rev==3){
        /* Before the existing CONTROL1 write and USB worker: read only,
         * do not consume UIC/CC/PD interrupt latches. */
        uint8_t cc[4]={0},c00=0,c02=0,c09=0;
        bool cv=locked_read(MUIC,0x0a,cc,sizeof(cc))==0;
        bool pv=read8(CHARGER,CHG_CNFG_00,&c00)==0 && read8(CHARGER,0xb9,&c02)==0 && read8(CHARGER,0xc0,&c09)==0;
        say("p1568-handoff: at=%llu cv=%u pv=%u cc=%02x/%02x pd=%02x/%02x cnfg=%02x/%02x/%02x scope=before_existing_switch_not_bootloader\n",
            (unsigned long long)mach_absolute_time(),cv,pv,cc[0],cc[1],cc[2],cc[3],c00,c02,c09);
        uint8_t st[3]={0},c12=0;
        bool sv=locked_read(MUIC,0x06,st,sizeof(st))==0,c12v=read8(CHARGER,0xc3,&c12)==0;
        p1579_handoff_save(0,sv,cv,c12v,st,cc,c12);
        say("p1569-switch-status: phase=before at=%llu status_valid=%u cc_valid=%u c12_valid=%u st1=%02x sysmsg=%02x bc=%02x cc=%02x/%02x pd=%02x/%02x c12=%02x scope=raw_not_permission\n",
            (unsigned long long)mach_absolute_time(),sv,cv,c12v,st[0],st[1],st[2],cc[0],cc[1],cc[2],cc[3],c12);
    }
	(void)PE_parse_boot_argn("max77705_diag", &chg_diag, sizeof(chg_diag));
	if (chg_diag) {
		chg_diag_say("now");
	}
	{
		/*
		 * max77705_usbsw=1: the USB-C switch's D+/D- to the AP's USB (Samsung's com_to_usb_ap: the MUIC at 0x25, opcode
		 * COMMAND_CONTROL1_WRITE 0x06 with COM_USB 0x09, written to OPCODE_WRITE 0x21, then OPCODE_WRITE_END 0x41 = 0).
		 */
		uint32_t usbsw = 0;

		if (PE_parse_boot_argn("max77705_usbsw", &usbsw, sizeof(usbsw)) && usbsw != 0) {
			uint8_t w1[3] = { 0x21, 0x06, 0x09 }, w2[2] = { 0x41, 0x00 };
			uint32_t e1 = hakios_hsi2c_message(&bus, 0x25, false, w1, 3, true);
			uint32_t e2 = e1 ? e1 : hakios_hsi2c_message(&bus, 0x25, false, w2, 2, true);

			say("max77705: usb switch: CONTROL1 = 0x09 (D+/D- to the AP's USB): %s (%x)\n", e2 ? "FAILED" : "written", e2);
            if(hakios_p1565_requested())__atomic_store_n(&p1565_boot_switch,(1ull<<32)|e2,__ATOMIC_RELEASE);
            if(hakios_p1564_requested())say("p1564-switch-boot: at=%llu write_result=%x scope=existing_startup_write_not_readback\n",(unsigned long long)mach_absolute_time(),e2);
            if(hakios_p1568_requested() && board==&battery_boards[0] && pmic_rev_ok && rev==3 && !e2){
                // Exactly one immediate status sample, before the USB owner starts.
                // No IRQ latch read, no opcode, no claim that CONTROL1 completed.
                uint8_t st[3]={0},cc[4]={0},c12=0;
                bool sv=locked_read(MUIC,0x06,st,sizeof(st))==0,cv=locked_read(MUIC,0x0a,cc,sizeof(cc))==0;
                bool c12v=read8(CHARGER,0xc3,&c12)==0;
                p1579_handoff_save(1,sv,cv,c12v,st,cc,c12);
                say("p1569-switch-status: phase=after_submit at=%llu status_valid=%u cc_valid=%u c12_valid=%u st1=%02x sysmsg=%02x bc=%02x cc=%02x/%02x pd=%02x/%02x c12=%02x scope=raw_not_permission\n",
                    (unsigned long long)mach_absolute_time(),sv,cv,c12v,st[0],st[1],st[2],cc[0],cc[1],cc[2],cc[3],c12);
            }
			if (kernel_thread_start(usbsw_thread, NULL, &thread) == KERN_SUCCESS) {
				thread_deallocate(thread);
				usbsw_running = true;
			}
		}
	}
	if (++step >= steps) {
		goto out;
	}
	{
		uint32_t haptic = 0;

		if (PE_parse_boot_argn("max77705_haptic", &haptic, sizeof(haptic)) && haptic != 0) {
			haptic_start();
		}
	}
	say("max77705: step 5: reporting every %u s\n", POLL_MS / 1000);
	{
		uint32_t fg_s = 0;

		uint32_t diag_s=0;
		(void)PE_parse_boot_argn("max77705_diag_s",&diag_s,sizeof(diag_s));
		if(chg_diag && diag_s>=30 && diag_s<=300 && diag_s%5==0) {
			chg_diag_ticks=diag_s/(POLL_MS/1000);
			say("max77705: charger snapshots every %u s (read-only; no extra thread, no WDT writes)\n",diag_s);
		}
		(void)PE_parse_boot_argn("max77705_fg_s", &fg_s, sizeof(fg_s));
		fg_ticks = fg_s >= 5 && fg_s <= 600 ? (fg_s + POLL_MS / 2000) / (POLL_MS / 1000) : 0;
		(void)PE_parse_boot_argn("max77705_wdt", &chg_wdt, sizeof(chg_wdt));
        if(hakios_p1548_requested() && board==&battery_boards[0]){
            if(pmic_rev_ok && rev==3){
                if(hakios_p1549_requested()){
                    p1549_st.integrated=hakios_p1550_requested()!=0;
                    p1549_st.protect68=hakios_p1568_requested()!=0;
                    p1549_st.p1591=hakios_p1568_requested()!=0;
                    __atomic_store_n(&p1549_enabled,1,__ATOMIC_RELEASE);
                    say("p1549-charger: enabled pmic_rev=3 no_raise=1 no_enable=1 no_rearm=1 scope=legacy_manager_only\n");
                    if(p1549_st.p1591)say("p1591-charger: enabled vsafe0v_fix=1 sink_pd19_wdt=1 input_cap_ma=900 charge_cap_ma=450 aicl_rollback_ma=475\n");
                    if(hakios_p1551_requested())say("p1551-input: enabled qualified CDP lease, separate accounting\n");
                }else{
                __atomic_store_n(&p1548_charger_enabled,1,__ATOMIC_RELEASE);
                say("p1548-charger: policy_rev=2 guarded watchdog interval=20s pmic_rev=3 input_limit=unchanged charge_limit=unchanged\n");
                }
            }else say("p1548-charger: policy_rev=2 refused unknown or unsupported PMIC revision\n");
        }
		if (chg_wdt) {
			say("max77705: wdt: the charger's watchdog kicked every %u s while it is on (max77705_wdt=1)\n",
			    WDT_KICK_POLLS * (POLL_MS / 1000));
		}
		if (fg_ticks != 0) {
			say("max77705: fg: a short gauge line every %u s (max77705_fg_s)\n", fg_ticks * (POLL_MS / 1000));
		}
	}
    const bool p1551_profile=hakios_p1551_requested() && __atomic_load_n(&p1549_enabled,__ATOMIC_ACQUIRE);
    p1552_input_profile=p1551_profile && hakios_p1552_requested();
    p1553_input_profile=p1552_input_profile && hakios_p1553_requested();
    p1556_input_profile=p1553_input_profile && hakios_p1556_requested();
    p1558_input_profile=p1556_input_profile && hakios_p1558_requested();
    p1559_input_profile=p1558_input_profile && hakios_p1559_requested();
    p1562_input_profile=p1559_input_profile && hakios_p1562_requested();
    p1591_input_profile=p1562_input_profile && hakios_p1568_requested();
    if(p1553_input_profile)__atomic_store_n(&p1553_irq_enable,1,__ATOMIC_RELEASE);
	for (unsigned tick = 0;; tick++) {
		if (chg_wdt && tick % WDT_KICK_POLLS == 0) {
			chg_wdt_kick();
		}
		bool read_ok=battery_read(&b);
        if(p1551_profile){p1551_battery_at=read_ok?mach_absolute_time():0;p1551_monitor(&b,read_ok);}
        if(__atomic_load_n(&p1549_enabled,__ATOMIC_ACQUIRE))p1549_manage(&b,read_ok);
        else if(__atomic_load_n(&p1548_charger_enabled,__ATOMIC_ACQUIRE) && tick%4==0)p1548_charger_step(&b,read_ok);
        if(p1551_profile){p1551_monitor(&b,read_ok);p1551_try(&b,read_ok);}
        if(tick<24 || tick%6==0)p142_charger_shadow(&b,read_ok);
		if (read_ok) {
			failed = 0;
			if (chg_diag_ticks && tick%chg_diag_ticks==0 && tick%60!=0)
				chg_diag_say("periodic");
			hakios_p12714_battery_sample(b.temperature_hundredths,last_adc>=0 && b.present);
			hakios_battery_report(&b);
			if (tick % 60 == 0) {
				say_state("every 5 minutes", &b);
				if (chg_diag) {
					chg_diag_say("every 5 minutes");
				}
				if (chg_wdt) {
					say("max77705: wdt: %u kicks, %u with the watchdog off, %u failed\n", wdt_kicks, wdt_skipped, wdt_failed);
				}
			}
			if (fg_ticks != 0 && tick % fg_ticks == 0) {
				fg_short_say();
			}
		} else if (++failed == 10) {
			say("max77705: 10 reads in a row have failed (%x); still trying\n", bus.last_error);
		}
        /* Only while the elevated lease is active. No extra observer
         * thread and no added fast I2C polling at inherited limits. */
        if(p1551_profile && p1551_active){
            for(unsigned ms=0;ms<POLL_MS;ms+=250u){
                delay_for_interval(250,NSEC_PER_MSEC);
                p1551_monitor(&b,read_ok);
            }
        }else delay_for_interval(POLL_MS,NSEC_PER_MSEC);
	}
out:
	if (steps < 5) {
		say("max77705: stopping here (max77705_steps=%u)\n", steps);
	}
	thread_terminate(current_thread());
}

void
hakios_max77705_init(void)
{
	uint32_t enabled = 0, steps = 5;
	thread_t thread;

	if (!PE_parse_boot_argn("max77705", &enabled, sizeof(enabled)) || enabled == 0) {
		return;
	}
	PE_parse_boot_argn("max77705_steps", &steps, sizeof(steps));
	PE_parse_boot_argn("max77705_ipclk", &bus.ipclk_mhz, sizeof(bus.ipclk_mhz));
	if (steps == 0 || bus.ipclk_mhz < 26 || bus.ipclk_mhz > 400) {
		return;
	}
	{
		/* which phone's battery (battery_boards): /arm-io's device_type, the loader's platform; the S9's if no other's */
		DTEntry node;
		void const *prop;
		unsigned int size;

		if (SecureDTLookupEntry(NULL, "/arm-io", &node) == kSuccess &&
		    SecureDTGetProperty(node, "device_type", &prop, &size) == kSuccess && size > 0) {
			for (unsigned i = 1; i < sizeof(battery_boards) / sizeof(battery_boards[0]); i++) {
				if (strncmp(prop, battery_boards[i].platform, size) == 0) {
					board = &battery_boards[i];
					say("max77705: the %s's battery: %u mAh, its own thermistor table (written, not yet seen on "
					    "this phone)\n", board->platform, board->design_mah);
				}
			}
		}
	}
	bus_lock = lck_mtx_alloc_init(lck_grp_alloc_init("max77705", LCK_GRP_ATTR_NULL), LCK_ATTR_NULL);
	{
		/* /dev/hakios-haptic made now, before user space starts: the audio server opens it once, at its first sound,
		 * and keeps "not there" for good if it was not there yet (seen on the phone: the motor came up later, in the
		 * battery's thread). Writes before the motor is ready are only listened to. */
		uint32_t haptic = 0;

		if (PE_parse_boot_argn("max77705_haptic", &haptic, sizeof(haptic)) && haptic != 0) {
			int major = cdevsw_add(-1, &haptic_cdevsw);

			haptic_node_made = major >= 0 &&
			    devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-haptic") != NULL;
		}
	}
	if (kernel_thread_start(battery_thread, (void *)(uintptr_t)steps, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
