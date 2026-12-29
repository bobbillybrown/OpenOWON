/* HOST ONLY. A behavioural HY3131 for the simulator.
 *
 * The bus side is bit-level: it implements the hy3131_io_t callbacks as an
 * SPI slave speaking the protocol in lib/afe/hy3131.c (address byte with rw,
 * an idle ninth bit on reads, auto-increment), so the real driver runs
 * against it unchanged.
 *
 * The analog side is a model: you set the physical input (sim_world_t) and the
 * chip produces the register values the app expects for its current
 * configuration. Counts are found by inverting lib/measure at unity
 * calibration, so this tests plumbing (protocol, acquisition, ranging,
 * display), not the formulas - those have their own tests against
 * independent data.
 *
 * Assumptions, until the bench says otherwise:
 *   - reading INTF clears it (stock never writes INTF)
 *   - sample periods: AD1 246 ms, RMS 240 ms (both measured), counters 500 ms
 *   - AC: a DC input's step through the coupling capacitor (issue #61)
 *   - AC, only when a scenario asks (ac_floor, ac_rise_ms; issue #32): a
 *     floor near the bottom of each range and a rise after each change
 */
#ifndef SIM_HY3131_H
#define SIM_HY3131_H

#include <stdbool.h>
#include <stdint.h>

#include "hy3131.h"
#include "meas.h"
#include "platform.h"

typedef struct {
    double dcv, acv;        /* V */
    double dci, aci;        /* A */
    double ohm;             /* ohm (also continuity) */
    double diode;           /* V forward drop */
    double cap;             /* F */
    double cap_leak_ohm;    /* ... with this across it, on 5 / 50 mF; 0: none */
    double cap_osc_slow;    /* its oscillator's cycle, times this; 0: as measured */
    double freq, duty;      /* Hz, % */
    double sysclk_hz;       /* the chip's clock (SYSCLK, what the counter counts and
                             * the 5 / 50 mF charge converts on): 0 is 4 MHz. Meters differ:
                             * 4.0 MHz on one, the datasheet's 4.9152 MHz on another (docs/measurement.md) */
    double cap_cut;         /* capacitance: a transfer in this last share of the high half ends it (0.024 on an XDM1241); 0: it does not */
    bool ct_flag_lost;      /* a capacitance count ends without its done flag */
    int irq;                /* DO with CS high: 0 the interrupt line, 1 always high, -1 always low */
    double temp_c;          /* probe temperature */
    double cj_c;            /* cold-junction temperature */
    double noise_counts;    /* RMS noise added to AD1, in counts */
    double jack_a;          /* current lead in the A jack (1) or the mA jack (0) */
    double lead_ohm;        /* test-lead resistance, in series with PT100 (2-wire) */
    double rtd_shorted;     /* 1: the PT100's leads shorted at the sensor (only lead_ohm seen) */
    /* AC imperfections (issue #32), host only, 0 = ideal (every scenario's default): */
    double ac_floor;        /* an RMS floor, a fraction of the range's full scale, taken off in
                             * quadrature: a reading near the bottom of a range reads low */
    double ac_rise_ms;      /* the RMS reading's rise after a reconfiguration, first order, tau in ms */
} sim_world_t;

void sim_hy3131_reset(void);
sim_world_t *sim_hy3131_world(void);

/* The board's afe_configure() for the simulator. */
void sim_hy3131_configure(meas_fn_t fn, int range, afe_aux_t aux);
/* SPEED (platform_t.afe_rate): 0 LOW 246 ms, 1 MID 123 ms, 2 HIGH 61 ms a conversion. */
void sim_hy3131_set_rate(int rate);

/* The first n AD1 results after a configure read frac of the input: the
 * chip's digital filter filling (on 0.2.5-rc3 a 4 V input read 0.99 V on
 * the first reading after a hunt). Reset: n = 0. Host only: not in the
 * copy of the model xdm1241-ui runs. */
void sim_hy3131_set_ad1_fill(unsigned n, double frac);

/* Advance the model by one millisecond. */
void sim_hy3131_tick_ms(void);

/* The chip's INTF race: reading INTF clears it, and a flag raised during the
 * read is lost. A conversion that ends while the firmware is polling INTF
 * (it read it within the last ms) loses its flag with this chance; the data
 * registers have the result all the same. On an XDM1241 ~0.03 with INTF read on
 * every pass: a read wipes for ~10 us, 3000 to 4000 reads a second.
 * sim_hy3131_wiped(): flags lost so far.
 * Reset: 0, no race. Host only: not in the copy of the model xdm1241-ui runs. */
void sim_hy3131_set_intf_race(double share);
uint32_t sim_hy3131_wiped(void);
/* While INTF is polled, a flag that rises between the firmware's look at the
 * interrupt line and its read of INTF is read without the line having shown
 * it: this share of them, if INTF was read within the last ms. */
void sim_hy3131_set_line_race(double share);
/* Cold-junction G the model should use (must match the calibration the app
 * is given; meas_cj_gain(cal.cj_g)). */
void sim_hy3131_set_cj_gain(double g);

/* The bus. */
extern const hy3131_io_t sim_hy3131_io;

/* Inspection for tests. */
uint8_t sim_hy3131_reg(uint8_t reg);
uint32_t sim_hy3131_transactions(void);
/* Another part on the leads, with its own charge (meas_cap_volts() units): world.cap alone
 * hands the new part the old one's voltage, which no exchange does. */
void sim_hy3131_cap_part(double farad, double volts);

#endif
