/* SPDX-License-Identifier: BSD-2-Clause
 * MAX77705 fuel gauge / charger readings -> iOS power-source state.
 *
 * Register meanings follow the MAX77705 (ModelGauge m5) register map used by
 * the S10+ (stock device tree: max77705-fuelgauge, fuelgauge,fg_resistor = 2,
 * i.e. a 5 mOhm sense resistor). Nothing here writes.
 *   fuel gauge (I2C 0x36): RepCap 0x05, RepSOC 0x06, Temp 0x08, VCell 0x09,
 *     Current 0x0A, AvgCurrent 0x0B, FullCapRep 0x10, TTE 0x11, RCell 0x14, Cycles 0x17,
 *     DesignCap 0x18, TTF 0x20, FullCapNom 0x23, VEmpty 0x3A; 16-bit little endian.
 *   charger (I2C 0x69): CHG_INT_OK 0xB2 (CHGIN_OK bit 6, WCIN_OK bit 5),
 *     CHG_DETAILS_00 0xB3 (CHGIN_DTLS [6:5], WCIN_DTLS [4:3], 3 = valid),
 *     CHG_DETAILS_01 0xB4 (CHG_DTLS [3:0]: 0 prequal, 1 fast CC, 2 fast CV,
 *     3 top-off, 4 done, other values not charging).
 * Kernel and host tests share this header.
 */
#ifndef B2L_BATTERY_MODEL_H
#define B2L_BATTERY_MODEL_H
#include <stdbool.h>
#include <stdint.h>
#include "b2l_hsi2c.h"

#define B2L_FG_ADDR          0x36
#define B2L_CHG_ADDR         0x69
/* round 136: the chip's top block, for the vibration motor alone (bsd/dev/haptic/hakios.max77705_haptic.h names the bits) */
#define B2L_MAX77705_TOP_ADDR       0x66
#define B2L_MAX77705_TOP_MAINCTRL1  0x02
#define B2L_MAX77705_TOP_MCONFIG    0x10
#define B2L_FG_REPCAP        0x05
#define B2L_FG_REPSOC        0x06
#define B2L_FG_TEMP          0x08
#define B2L_FG_VCELL         0x09
#define B2L_FG_CURRENT       0x0A
#define B2L_FG_AVGCURRENT    0x0B
#define B2L_FG_FULLCAPREP    0x10
#define B2L_FG_TTE           0x11
#define B2L_FG_RCELL         0x14
#define B2L_FG_CYCLES        0x17
#define B2L_FG_DESIGNCAP     0x18
#define B2L_FG_TTF           0x20
#define B2L_FG_FULLCAPNOM    0x23
/* Round 164. What the whole phone draws, wherever it comes from: the gauge hears the charger's input current over the wires between
 * the two and adds it to its own reading. So it tells the phone's drain with a cable in too, when the battery's current tells only
 * what is left over. An average, as 0x0B is; 312.5 uA a step on every board with this resistor (Samsung's driver corrects the
 * others). It has what the power chips' meters do not: everything that hangs on the battery itself. */
#define B2L_FG_AVGSYSTEM     0x4B
#define B2L_FG_VEMPTY        0x3A
#define B2L_CHG_INT_OK       0xB2
#define B2L_CHG_DETAILS_00   0xB3
#define B2L_CHG_DETAILS_01   0xB4
#define B2L_FG_RESISTOR      2      /* stock fuelgauge,fg_resistor */

/* MAX77705 charger watchdog (Samsung beyondlte kernel, max77705_charger.c/.h):
 * the charger stops when nothing writes WDTCLR in time and then reports
 * CHG_DTLS 0x0B in DETAILS_01[3:0]. Android kicks it from its battery monitor. */
#define B2L_CHG_CNFG_00          0xB7
#define B2L_CHG_CNFG_00_MODE     0x0F
#define B2L_CHG_MODE_BUCK_CHG_ON 0x05        /* MAX77705_MODE_5_BUCK_CHG_ON */
#define B2L_CHG_CNFG_02          0xB9    /* bits 0-5: the most the battery is given */
#define B2L_CHG_CNFG_09          0xC0    /* bits 0-6: the most the cable is asked for */
#define B2L_CHG_CNFG_06          0xBD
#define B2L_CHG_WDTCLR_MASK      0x03
#define B2L_CHG_WDTCLR           0x01
#define B2L_CHG_CHGIN_OK         0x40        /* INT_OK bit 6 */
#define B2L_CHG_WCIN_OK          0x20
#define B2L_CHG_DTLS_OFF         0x08
#define B2L_CHG_DTLS_WDT_EXPIRED 0x0B

/* Kick value for CNFG_06: only the WDTCLR field changes. */
static inline uint8_t
b2l_chg_kick_value(uint8_t cnfg06)
{
    return (uint8_t)((cnfg06 & ~B2L_CHG_WDTCLR_MASK) | B2L_CHG_WDTCLR);
}

/* After a kick, a present charger that the watchdog switched off needs its
 * MODE set back to buck + charge, as max77705_get_charging_health() does. */
static inline int
b2l_chg_needs_restart(uint8_t int_ok, uint8_t details01)
{
    uint8_t dtls = details01 & 0x0F;
    return (int_ok & (B2L_CHG_CHGIN_OK | B2L_CHG_WCIN_OK)) && dtls == B2L_CHG_DTLS_WDT_EXPIRED;     /* round 177: or a pad */
}

/* Round 171: the charger's two limits in mA, read back. b2l_charge.h sets them. */
static inline unsigned
b2l_chg_battery_most(uint8_t cnfg02)
{
    const unsigned v = cnfg02 & 0x3Fu;
    return v <= 2 ? 100 : v * 50;
}

static inline unsigned
b2l_chg_cable_most(uint8_t cnfg09)
{
    const unsigned v = cnfg09 & 0x7Fu;
    return v <= 3 ? 100 : v >= 0x7Fu ? 3200 : (v + 1) * 25;
}

static inline uint8_t
b2l_chg_charge_mode_value(uint8_t cnfg00)
{
    return (uint8_t)((cnfg00 & ~B2L_CHG_CNFG_00_MODE) | B2L_CHG_MODE_BUCK_CHG_ON);
}

/*
 * Round 149 (24/12/2026, the user: "when I plug the charger in or take it out iOS takes a while to notice"). The state was
 * read every 20 seconds, all of it, and that was how late iOS could be told. The three bytes that say whether power comes
 * in and whether the battery takes it are now looked at twice a second (once with the display off), and everything is read
 * when one of them is another than at the last reading: the cable, and a moment after it the charging that begins.
 * What of the three counts: CHGIN_OK and WCIN_OK, the two inputs' details, and what the charger is doing.
 */
#define B2L_CHG_LOOK_MS          500u
#define B2L_CHG_LOOK_DARK_MS     1000u

static inline uint32_t
b2l_chg_seen(const uint8_t c[3])
{
    /* Round 150 (boot 159): the first charge, constant current and constant voltage are one thing for iOS. Near full the
     * charger goes between the last two every few seconds, and each time everything was read and told again. */
    const uint32_t doing = (c[2] & 0x0Fu) <= 2u ? 1u : c[2] & 0x0Fu;

    return (c[0] & 0x60u) | (uint32_t)(c[1] & 0x78u) << 8 | doing << 16;
}

/* Round 149, of the same bytes: the socket has a voltage, whether the charger likes it (INT_OK bit 6) or not (DETAILS_00
 * bits 6:5, 0: none at all). A wireless pad does not count: nothing is in the socket then. */
static inline bool
b2l_chg_socket(const uint8_t c[3])
{
    return (c[0] & 0x40u) != 0 || (c[1] & 0x60u) != 0;
}

struct b2l_battery_raw {
    uint16_t repcap, repsoc, vcell, fullcaprep, fullcapnom, designcap, cycles, tte, ttf;
    int16_t current, avgcurrent, temp;
    uint16_t avgsystem, rcell;
    bool charger_ok;                   /* charger registers were read */
    uint8_t int_ok, details00, details01;
};

struct b2l_battery_state {
    bool valid;                        /* plausible fuel-gauge reading */
    unsigned percent;                  /* 0..100 */
    unsigned millivolts;
    int milliamps, avg_milliamps;      /* positive: charging */
    unsigned system_milliamps;         /* what the whole phone draws, on average; 0: not known */
    unsigned remaining_mah, full_mah, design_mah, cycles;
    unsigned nominal_mah;              /* what the cell can hold when full, b2l_fg_nominal()'s word */
    bool nominal_known;                /* the gauge's own nominal capacity, not the stand-in for it */
    unsigned milliohms;                /* the cell's inner resistance; 0: not known */
    bool temp_valid;
    int temp_centi_c;
    bool external, charging, full;
    int minutes_to_empty, minutes_to_full;   /* -1: unknown */
    bool empty;                        /* b2l_battery_is_empty()'s word, put here by the driver */
};

/* Fuel-gauge time registers: 5.625 s per LSB; 0xFFFF means unknown. */
static inline int
b2l_fg_minutes(uint16_t raw)
{
    if (raw == 0xFFFF || raw == 0) return -1;
    return (int)(((uint32_t)raw * 5625u) / 60000u);
}

/* Current: 1.5625 uV across the sense resistor per LSB (156.25 uA at
 * 10 mOhm), scaled by fg_resistor. Rounded toward zero. */
static inline int
b2l_fg_milliamps(int16_t raw)
{
    return (int)(((int64_t)raw * 15625 * B2L_FG_RESISTOR) / 100000);
}

/* Capacity: 0.5 mAh per LSB at 10 mOhm, scaled by fg_resistor. */
static inline unsigned
b2l_fg_mah(uint16_t raw)
{
    return (unsigned)(((uint32_t)raw * B2L_FG_RESISTOR) / 2u);
}

/*
 * Round 151. What the cell can still hold (the health iOS shows is this over the design capacity). The gauge has two
 * numbers: FullCapRep (0x10) is what it reckons it can give at the load of the moment, and moved between 1700 and 2450 mAh
 * within a day here; FullCapNom (0x23) is the cell's nominal capacity as learned over its life, and is the one Samsung's own
 * battery health is made of (this phone's: 2254 of 3300 mAh, 68%, read from the stock kernel on 25/12/2026). Like Samsung's
 * driver, a nominal capacity of more than eleven tenths of the design's is not believed, nor one under a quarter of it: the
 * reported one stands in then, as it did before.
 */
static inline unsigned
b2l_fg_nominal(uint16_t nominal, uint16_t reported, uint16_t design, bool *known)
{
    *known = nominal != 0 && design != 0 && (uint32_t)nominal * 10u <= (uint32_t)design * 11u && (uint32_t)nominal * 4u >= design;
    return b2l_fg_mah(*known ? nominal : reported);
}

/*
 * Round 167. The cell's inner resistance, as the gauge works it out from how the voltage falls under load (RCell): 1/4096 ohm
 * at 10 mOhm of sense resistor, like all that is made of its current divided by fg_resistor. It is what decides whether an old
 * battery can still give the phone its peak; a number no cell of this size has is not believed.
 */
#define B2L_BATT_MILLIOHMS_LEAST 20u
#define B2L_BATT_MILLIOHMS_MOST  600u

static inline unsigned
b2l_fg_cell_milliohms(uint16_t raw)
{
    const unsigned r = (unsigned)(((uint32_t)raw * 1000u) / (4096u * B2L_FG_RESISTOR));

    return r >= B2L_BATT_MILLIOHMS_LEAST && r <= B2L_BATT_MILLIOHMS_MOST ? r : 0;
}

static inline void
b2l_battery_decode(const struct b2l_battery_raw *r, struct b2l_battery_state *s)
{
    *s = (struct b2l_battery_state){ .minutes_to_empty = -1, .minutes_to_full = -1 };
    unsigned percent = r->repsoc >> 8;                 /* 1/256 % per LSB */
    if ((r->repsoc & 0xFF) >= 0x80 && percent < 100) percent++;
    if (percent > 100) percent = 100;
    s->percent = percent;
    s->millivolts = (unsigned)(((uint32_t)r->vcell * 625u) / 8000u);   /* 78.125 uV */
    s->milliamps = b2l_fg_milliamps(r->current);
    s->avg_milliamps = b2l_fg_milliamps(r->avgcurrent);
    s->system_milliamps = (unsigned)(((uint32_t)r->avgsystem * 3125u) / 10000u);
    s->remaining_mah = b2l_fg_mah(r->repcap);
    s->full_mah = b2l_fg_mah(r->fullcaprep);
    s->design_mah = b2l_fg_mah(r->designcap);
    s->nominal_mah = b2l_fg_nominal(r->fullcapnom, r->fullcaprep, r->designcap, &s->nominal_known);
    s->milliohms = b2l_fg_cell_milliohms(r->rcell);
    s->cycles = r->cycles / 100u;                      /* 1% of a cycle per LSB */
    s->temp_centi_c = (int)(((int32_t)r->temp * 100) / 256);
    s->temp_valid = s->temp_centi_c > -2000 && s->temp_centi_c < 8000;
    s->valid = s->millivolts >= 2500 && s->millivolts <= 4700 && r->repsoc <= (101u << 8);

    if (r->charger_ok) {
        unsigned chgin = (r->details00 >> 5) & 3u, wcin = (r->details00 >> 3) & 3u;
        s->external = (r->int_ok & 0x60u) != 0 || chgin == 3u || wcin == 3u;
        unsigned dtls = r->details01 & 0x0Fu;
        s->full = s->external && (dtls == 4u || s->percent >= 100);
        s->charging = s->external && dtls <= 3u && !s->full;
    } else {
        /* No charger reading: infer from the averaged current. */
        s->external = s->avg_milliamps > 20;
        s->full = false;
        s->charging = s->external;
    }
    if (s->charging) s->minutes_to_full = b2l_fg_minutes(r->ttf);
    else if (!s->external) s->minutes_to_empty = b2l_fg_minutes(r->tte);
}

/*
 * Round 135. When the battery is empty, as the stock S10 has it (the user's choice, 21/12/2026). Until now this port
 * called 5% the critical level, and iOS turns itself off at the critical level: on the afternoon of boot 135 it did
 * so twice, with 118 mAh still in the cell. What the stock phone does, from Samsung's battery data for this phone
 * and its fuel-gauge driver, read for their facts (GPL: nothing copied):
 *   - Android turns the phone off when the charge it shows is 0% and nothing powers the phone. The charge it shows
 *     is the gauge's reported one (RepSOC), scaled by a full point the driver learns (never under 70% of the
 *     gauge's own) and cut to a whole percent, so 0% is "under 1%". This port has no learned full point, and without
 *     one the gauge's own 1% comes first: no later than the stock phone.
 *   - The gauge takes its reported charge to nothing by itself when the cell is at the empty voltage in its
 *     register 0x3A, which Samsung's driver writes and the gauge keeps while the battery is in (this port only
 *     reads it, for the log): that is in the 0% already.
 *   - In the cold Samsung's driver also watches the cell itself: under 3200 mV while discharging is empty, and
 *     stays so until 3480 mV. The battery's temperature is not known to this port (the gauge's register is only
 *     ever written by Android), so the rule is kept at every temperature, as the lower guard: two readings in a
 *     row (20 s apart, or a change of the charger between them), because a worn cell dips under it for a moment when the screen comes on.
 * Nothing is empty while something powers the phone, and a reading that is not plausible changes nothing.
 */
#define B2L_BATT_EMPTY_REPSOC       0x0100u     /* under 1.0%, in the gauge's 1/256 % */
#define B2L_BATT_EMPTY_MILLIVOLTS   3200u       /* stock fuelgauge,sw_v_empty_voltage */
#define B2L_BATT_EMPTY_RECOVER_MV   3480u       /* stock fuelgauge,sw_v_empty_recover_voltage */
#define B2L_BATT_EMPTY_READINGS     2u

/*
 * Round 175: is the cell weak? 1: under 15 %, without a charger. 2, at any charge and with one: it is about to give way. On 29/12/2026 the
 * phone went dark with 16 to 18 % left: 2995 mV at 2.9 A. A worn cell (2250 mAh of 3300) with 0.2 to 0.3 ohm inside loses that much under
 * a load, more when it is cold, and the gauge's percent says nothing of it. So each reading is taken to that load: the voltage without one is
 * what is read and what the current of now loses inside; less 2.9 A through the same. Of 346 readings of a month without a charger 12 fall under 3100 mV that way
 * (the gauge says 0.19 ohm), all with less than 30 % left. The processors go slower then (B2LMali.cpp), as a phone of Apple's with a worn battery does.
 */
#define B2L_WEAK_PERCENT        15
#define B2L_WEAK_PERCENT_OVER   18
#define B2L_WEAK_MILLIAMPS      2900
#define B2L_WEAK_MILLIVOLTS     3100
#define B2L_WEAK_MILLIVOLTS_OVER 3200
#define B2L_WEAK_READINGS       3               /* good ones in a row before it is over: a minute */
#define B2L_WEAK_MILLIOHMS      200             /* when the gauge's own is not to be believed */

struct b2l_battery_weak_watch {
    int level;
    unsigned good;
};

/* What the cell would have left under that load. */
static inline int
b2l_battery_under_load(const struct b2l_battery_state *s)
{
    const int ohm = s->milliohms >= 80 && s->milliohms <= 600 ? (int)s->milliohms : B2L_WEAK_MILLIOHMS;
    const int out = s->milliamps < 0 ? -s->milliamps : 0;
    return (int)s->millivolts + (out - B2L_WEAK_MILLIAMPS) * ohm / 1000;
}

static inline int
b2l_battery_weak_step(struct b2l_battery_weak_watch *w, const struct b2l_battery_state *s)
{
    if (!s->valid) {
        return w->level;
    }
    const int left = b2l_battery_under_load(s);
    const bool few = !s->external && s->percent < (w->level == 1 ? B2L_WEAK_PERCENT_OVER : B2L_WEAK_PERCENT);
    if (left < B2L_WEAK_MILLIVOLTS) {
        w->level = 2;
        w->good = 0;
    } else if (w->level == 2) {
        w->good = left >= B2L_WEAK_MILLIVOLTS_OVER ? w->good + 1 : 0;
        if (w->good >= B2L_WEAK_READINGS) {
            w->level = few ? 1 : 0;
        }
    } else {
        w->level = few ? 1 : 0;
    }
    return w->level;
}

struct b2l_battery_empty_watch {
    unsigned low_readings;             /* readings in a row with the cell under the empty voltage */
    bool held;                         /* the cell was empty by voltage and has not recovered */
};

static inline bool
b2l_battery_is_empty(struct b2l_battery_empty_watch *w, const struct b2l_battery_raw *r,
    const struct b2l_battery_state *s)
{
    if (!s->valid) {
        return false;
    }
    if (s->external) {
        w->low_readings = 0;
        w->held = false;
        return false;
    }
    if (s->millivolts < B2L_BATT_EMPTY_MILLIVOLTS) {
        if (w->low_readings < B2L_BATT_EMPTY_READINGS) {
            w->low_readings++;
        }
        if (w->low_readings >= B2L_BATT_EMPTY_READINGS) {
            w->held = true;
        }
    } else {
        w->low_readings = 0;
        if (s->millivolts >= B2L_BATT_EMPTY_RECOVER_MV) {
            w->held = false;
        }
    }
    return r->repsoc < B2L_BATT_EMPTY_REPSOC || w->held;
}

/* The gauge's empty-voltage register (ModelGauge m5 layout): bits 15..7 the empty voltage in 10 mV, bits 6..0 the
 * voltage at which empty is taken back, in 40 mV. Samsung's value for this phone is 0xA7E2: 3350 and 3920 mV. */
static inline unsigned
b2l_fg_vempty_millivolts(uint16_t raw)
{
    return (unsigned)(raw >> 7) * 10u;
}

static inline unsigned
b2l_fg_vempty_recover_millivolts(uint16_t raw)
{
    return (unsigned)(raw & 0x7Fu) * 40u;
}

/*
 * Round 136: what the phone draws, one line for each stretch of display on or off (and one every 90 readings,
 * half an hour, of a long stretch). The standby drain was worked out by hand from the percentages so far
 * (about 435 mA); this gives it for every stretch, with a charger or without.
 */
#define B2L_POWER_PERIOD_MIN   3u      /* shorter stretches are not said */
#define B2L_POWER_PERIOD_MAX   90u

struct b2l_power_period {
    bool started, off, external;       /* external: a charger was there at some reading */
    unsigned samples;
    int64_t sum;
    int lowest, highest;
    uint64_t began_s;
};

/* One reading. True when a stretch ended that is worth a line: `done` holds it and `seconds` its length. */
static inline bool
b2l_power_period_feed(struct b2l_power_period *p, bool off, uint64_t now_s, int milliamps, bool external,
    struct b2l_power_period *done, unsigned *seconds)
{
    bool said = false;
    if (p->started && (p->off != off || p->samples >= B2L_POWER_PERIOD_MAX)) {
        if (p->samples >= B2L_POWER_PERIOD_MIN) {
            *done = *p;
            *seconds = (unsigned)(now_s - p->began_s);
            said = true;
        }
        p->started = false;
    }
    if (!p->started) {
        p->started = true;
        p->off = off;
        p->external = false;
        p->samples = 0;
        p->sum = 0;
        p->lowest = p->highest = milliamps;
        p->began_s = now_s;
    }
    p->samples++;
    p->sum += milliamps;
    if (milliamps < p->lowest) p->lowest = milliamps;
    if (milliamps > p->highest) p->highest = milliamps;
    if (external) p->external = true;
    return said;
}

static inline int
b2l_power_period_mean(const struct b2l_power_period *p)
{
    return p->samples != 0 ? (int)(p->sum / (int64_t)p->samples) : 0;
}

#endif
