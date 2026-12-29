/* HOST ONLY. Behavioural HY3131. See sim_hy3131.h. */
#include "sim_hy3131.h"

#include <math.h>
#include <string.h>

#include "meas_temp.h"

#define NREG 0x38
#define FULL 8388606

/* AD1 output period, as the chip: AD1CLK = SYSCLK/30 = 133.3 kHz, divided
 * by the OSR in R22 and doubled by chopping. R22 0x16 (DC V, ohms: OSR
 * 16384, chop) is 246 ms - measured ~242 ms on our meter (2026-11-11/14);
 * R22 0x10 (continuity, diode, and the fast hunting set-up: OSR 256, chop)
 * measured ~20 ms on the meter, polled from the main loop. */
#define AD1_PERIOD_MS      246u
#define AD1_FAST_PERIOD_MS   4u     /* datasheet: 133.3 kHz / 256, chopped = 3.84 ms; the
                                     * meter's DIAG:ROW at R22 0x10 sees one every <5 ms */

/* Ohms: on the high ranges the source settles after a reconfiguration, the
 * reading decaying from above. Measured on our meter 2026-11-14 (47 kohm
 * on the 500 kohm range at the fast rate): 222k at first, ~18% of the
 * remaining error gone per ~4 ms conversion, so tau ~20 ms. 5 Mohm
 * behaves alike (1 Mohm touched/lifted in ~0.3-0.5 s). 50 Mohm is much
 * slower: 9.2 Mohm took ~1.5 s to settle from ~48 Mohm, so tau ~400 ms
 * (results/ohm-step-20261114.md). */
static double ohm_settle_tau_ms(int range)
{
    return range < 3 ? 0.0 : range < 5 ? 20.0 : 400.0;
}
/* A fresh RMS sum (RMSF) every ~240 ms on our meter (docs/afe-table.md,
 * 2026-11-13). */
#define AD2_PERIOD_MS 240u
/* AC volts and current block DC with a capacitor, which recharges after
 * any reconfiguration with DC on the input (issue #61; on our meter,
 * 2026-12-11, an AA cell, MEAS? polled through the Link): the RMS sums
 * read near the whole DC for ~0.7 s (the dual's third sum read 98% of it,
 * every time), then fall to 0 by ~1.2 s, from 1.36 V on 5 V and from
 * overload on 500 mV alike. Not first order from the switch: fitted as a
 * hold of 800 ms, then a first-order decay, tau 50 ms (under 1% of the
 * 5 V range from ~1.0 s, of 500 mV from ~1.1 s). */
#define AC_HOLD_MS 800.0
#define AC_TAU_MS   50.0
/* Host only: the meter's AC runs on the real front end (xdm1241-ui
 * compiles this model in, src/sim_afe.c), and its flash is short. */
#ifdef HAL_SIM_AFE
#define AC_STEP 0
#define AD1_FILL 0                   /* sim_hy3131_set_ad1_fill: host only too */
#else
#define AC_STEP 1
#define AD1_FILL 1
#endif
#define CT_PERIOD_MS  500u
/* Capacitance, counter ranges: the part charges and discharges between two
 * comparator thresholds, high ms and low ms per uF by row. Measured on an
 * XDM1241 with the 4.9152 MHz clock (1, 10, 100, 470 uF); below 1 uF by proportion.
 * Open leads oscillate at ~20 kHz. */
static const double cap_hi_ms[5] = { 80.8, 80.8, 60.7, 6.44, 3.20 };
static const double cap_lo_ms[5] = { 62.6, 62.6, 60.7, 6.85, 3.43 };
#define CAP_OPEN_UF 3.5e-4
#define CT_REF       2000000.0      /* CTA + 2^20: SYSCLK ticks, a 0.5 s gate at 4 MHz */

/* ---- state ------------------------------------------------------------- */

static uint8_t     regs[NREG];
static sim_world_t world;
static meas_cal_t  unity;
static meas_fn_t   cfg_fn = MEAS_DCV;
static int         cfg_range = 2;
static afe_aux_t   cfg_aux = AFE_AUX_NONE;
static uint32_t    t_ms;
static double      cj_g = 0.169465;
static uint64_t    rng = 12345u;
static uint32_t    ntrans;
static bool        ct_running;      /* counters counting (ENCTR on, gate not over) */
static bool        ct_gate;         /* capacitance: the first rising edge came: the gate runs */
static double      ct_cycles, ct_high, ct_ticks;   /* since then: whole cycles, high time and time in SYSCLK ticks */
static double      osc;             /* capacitance: the comparator's cycle, 0..1, high first */
static double      osc_hi = 0.5;    /* ... where it goes low */
static double      cap_sum; static unsigned cap_n;   /* ... and what AD1 has seen of it since its last result */
static double      cap_v = 0.097;   /* charge-slope ranges: the capacitor, in meas_cap_volts() units */
static uint32_t    ac_ms;           /* since the AC path last changed (the step, #61) */
static unsigned    rate_shift;      /* SPEED: 0 LOW, 1 MID, 2 HIGH: the period halves each step */

#ifdef HAL_SIM_AFE
#define INTF_RACE 0                  /* sim_hy3131_set_intf_race: host only too */
#else
#define INTF_RACE 1
#endif
static double      intf_race;       /* sim_hy3131_set_intf_race: the share of flags wiped */
static bool        intf_polled;     /* INTF read since the last tick */
static uint32_t    nwiped;
static double      line_race;       /* sim_hy3131_set_line_race */
static bool        line_missed;     /* this ms's flag rose after the line was looked at */

/* bus */
enum { P_OFF, P_ADDR, P_IDLE, P_READ, P_WRITE };
static int     phase = P_OFF;
static bool    mosi_lvl, clk_lvl;
static uint8_t shift, nbits, addr, out_byte;

/* ---- registers ------------------------------------------------------------ */

static uint8_t reg_read(uint8_t r)
{
    if (r >= NREG) return 0;
    uint8_t v = regs[r];
    if (r == HY_INTF) { regs[r] = 0; intf_polled = true; }   /* read-to-clear */
    return v;
}

static void reg_write(uint8_t r, uint8_t v)
{
    if (r < NREG) regs[r] = v;
    if (r == HY_R20) {
        /* Datasheet section 14: ENCTR = 0 clears CTA<7:0>, CTB, CTC; ENCTR = 1
         * starts counting from the CTA preset. */
        if (!(v & 0x02u)) {
            regs[HY_CTA] = 0;
            for (int i = 0; i < 3; i++) regs[HY_CTB + i] = regs[HY_CTC + i] = 0;
            ct_running = false;
        } else {
            ct_running = true;
            ct_gate = false;
        }
    }
}

static void put24(uint8_t r, uint32_t v)
{
    regs[r] = (uint8_t)v; regs[r + 1] = (uint8_t)(v >> 8); regs[r + 2] = (uint8_t)(v >> 16);
}

/* ---- bus callbacks (SPI mode 0, MSB first) -------------------------------- */

static void bus_cs(bool asserted)
{
    if (asserted) {
        phase = P_ADDR; shift = 0; nbits = 0; ntrans++;
        /* A rough model of what was measured on an XDM1241: a transfer in the
         * last bit of the high half (world.cap_cut) ends it. */
        if (cfg_fn == MEAS_CAP && osc < osc_hi && osc >= osc_hi * (1.0 - world.cap_cut)) osc = osc_hi;
    }
    else phase = P_OFF;
}

static void bus_mosi(bool level) { mosi_lvl = level; }

static void bus_clk(bool level)
{
    bool rising = level && !clk_lvl, falling = !level && clk_lvl;
    clk_lvl = level;
    if (phase == P_OFF) return;

    if (rising) {
        if (phase == P_ADDR || phase == P_WRITE) {
            shift = (uint8_t)(shift << 1 | (mosi_lvl ? 1 : 0));
            nbits++;
        }
        return;
    }
    if (!falling) return;

    switch (phase) {
    case P_ADDR:
        if (nbits == 8) {
            addr = shift >> 1;
            phase = (shift & 1) ? P_IDLE : P_WRITE;
            shift = 0; nbits = 0;
        }
        break;
    case P_IDLE:                            /* the ninth bit before read data */
        phase = P_READ; nbits = 0;
        out_byte = reg_read(addr);
        break;
    case P_READ:
        if (++nbits == 8) { addr++; nbits = 0; out_byte = reg_read(addr); }
        break;
    case P_WRITE:
        if (nbits == 8) { reg_write(addr, shift); addr++; shift = 0; nbits = 0; }
        break;
    }
}

static bool bus_miso(void)
{
    if (phase == P_OFF) return world.irq > 0 || (!world.irq && !line_missed && (regs[HY_INTF] & regs[HY_INTE]));   /* CS high: the interrupt line */
    return phase == P_READ ? (out_byte >> (7 - nbits)) & 1u : false;
}

const hy3131_io_t sim_hy3131_io = {
    .cs = bus_cs, .clk = bus_clk, .mosi = bus_mosi, .miso = bus_miso, .delay = 0,
};

/* ---- analog model ------------------------------------------------------------ */

/* splitmix64: uniform in (0, 1). The normal generator needs independent pairs; a
 * 32-bit LCG's consecutive outputs fall on a lattice, which made the noise's
 * histogram come out lumpy and the same shape whatever the level. */
static double uniform(void)
{
    uint64_t z = (rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return ((z >> 11) + 0.5) / 9007199254740992.0;
}

/* Normal, mean 0, sd 1: Marsaglia's polar method. Box-Muller's cos() would
 * pull about 5 KB of libm into the meter image (it runs the simulated front
 * end); this needs only log() and sqrt(), which the image has anyway. */
static double gauss(void)
{
    double u, v, s;
    do {
        u = 2.0 * uniform() - 1.0;
        v = 2.0 * uniform() - 1.0;
        s = u * u + v * v;
    } while (s >= 1.0 || s == 0.0);
    return u * sqrt(-2.0 * log(s) / s);
}

/* A conversion is done: raise its flag, unless a read of INTF wipes it. */
static void raise_flag(uint8_t flag)
{
    if (INTF_RACE && intf_race > 0.0 && intf_polled && uniform() < intf_race) { nwiped++; return; }
    if (INTF_RACE && line_race > 0.0 && intf_polled) line_missed = uniform() < line_race;
    regs[HY_INTF] |= flag;
}

static int32_t clamp24(double c)
{
    if (c > 0x7FFFFF) return 0x7FFFFF;
    if (c < -0x800000) return -0x800000;
    return (int32_t)lround(c);
}

/* The front end saturates a little past each range's full scale, so an
 * overloaded reading says only "too big", not by how much. 1.38 x FS is the
 * XDM2041's 5 V range (ADC limit +-0.69 V after the 1:10 divider; Petteri
 * Aimonen's measurement_modes.md). Without this the simulator would report a
 * 1000 V input exactly on the 50 mV range, and ranging could cheat. */
#define SIM_SATURATION 1.38

static double saturate(meas_fn_t fn, int range, double v)
{
    double lim = SIM_SATURATION * meas_to_si(fn, range, meas_fullscale(fn, range));
    return v > lim ? lim : v < -lim ? -lim : v;
}

/* Current flows through one jack only: the mA ranges (0-3) see it when the
 * lead is in the mA jack, the A ranges (4-5) when it is in the A jack. */
static double through_jack(int range, double amps)
{
    bool a_range = range >= 4;
    return a_range == (world.jack_a != 0.0) ? amps : 0.0;
}

static unsigned fill_n, fill_left;   /* sim_hy3131_set_ad1_fill: results per configure, left */
static double   fill_frac;

/* AD1 counts that make lib/measure (unity calibration) return `value`. */
static int32_t ad1_for(double value, double full_scale_value)
{
    double c = value / full_scale_value * FULL;
    if (AD1_FILL && fill_left) { fill_left--; c *= fill_frac; }   /* the filter still filling */
    if (world.noise_counts > 0) c += gauss() * world.noise_counts;
    return clamp24(c);
}

static void produce_ad1(void)
{
    int32_t c;
    int r = cfg_range;
    if (cfg_aux == AFE_AUX_CJ1 || cfg_aux == AFE_AUX_CJ2) {
        double v_mv = 100.0;
        if (cfg_aux == AFE_AUX_CJ2) v_mv += 2.0 * cj_g * (world.cj_c + 273.15 + 16.0);
        c = ad1_for(v_mv * 1e-3, meas_dcv(&unity, 1, FULL));
    } else switch (cfg_fn) {
    case MEAS_DCV:  c = ad1_for(saturate(cfg_fn, r, world.dcv), meas_dcv(&unity, r, FULL)); break;
    case MEAS_DCI:  c = ad1_for(saturate(cfg_fn, r, through_jack(r, world.dci)), meas_dci(&unity, r, FULL)); break;
    case MEAS_OHM2:
    case MEAS_OHM4: {
        double ohm = world.ohm, tau = ohm_settle_tau_ms(r);
        if (tau > 0.0 && ohm < 1e11)                     /* open leads read open anyway */
            ohm += 0.4 * meas_to_si(cfg_fn, r, meas_fullscale(cfg_fn, r)) * exp(-(double)t_ms / tau);
        c = ad1_for(saturate(cfg_fn, r, ohm), meas_ohm(&unity, cfg_fn, r, FULL, true));
        break;
    }
    case MEAS_CONT: c = ad1_for(world.ohm, meas_continuity(&unity, FULL)); break;
    case MEAS_DIODE: c = ad1_for(world.diode, meas_diode(&unity, FULL)); break;
    case MEAS_CAP: {                                     /* 5 / 50 mF: the voltage, clipped at full scale */
        double v = cap_n ? cap_sum / cap_n : cap_v > MEAS_CAP_V_FULL ? 0.6667 : cap_v;   /* a conversion is the mean over its time */
        cap_sum = 0.0; cap_n = 0;
        c = clamp24(v / meas_cap_volts(1) + (world.noise_counts > 0 ? gauss() * world.noise_counts : 0.0));
        if (c > FULL) c = FULL;
        break;
    }
    case MEAS_TEMP:
        if (r == 0) {
            double emf_v = (meas_tc_k_mv(world.temp_c) - meas_tc_k_mv(world.cj_c)) * 1e-3;
            c = ad1_for(emf_v, meas_dcv(&unity, 1, FULL));
        } else {
            double k = r == 2 ? 10.0 : 1.0;                  /* PT1000: 5 kohm range */
            c = ad1_for((world.rtd_shorted ? 0.0 : k * meas_pt100_ohm(world.temp_c)) + world.lead_ohm,
                        meas_ohm(&unity, MEAS_OHM2, r == 2 ? 1 : 0, FULL, true));
        }
        break;
    default:
        return;
    }
    put24(HY_AD1_DATA, (uint32_t)c & 0xFFFFFFu);
    raise_flag(HY_F_AD1);
}

static void produce_rms(void)
{
    bool v_in = cfg_fn == MEAS_ACV;
    double v = v_in ? world.acv : through_jack(cfg_range, world.aci);
    if (AC_STEP && world.ac_floor > 0.0) {              /* issue #32: reads low near the bottom */
        double f = world.ac_floor * meas_to_si(cfg_fn, cfg_range, meas_fullscale(cfg_fn, cfg_range));
        v = v * v > f * f ? sqrt(v * v - f * f) : 0.0;
    }
    if (AC_STEP && world.ac_rise_ms > 0.0)              /* issue #32: still rising after a change */
        v *= 1.0 - exp(-(double)ac_ms / world.ac_rise_ms);
    if (AC_STEP) {                                      /* the coupling step, adding in rms */
        double dc = v_in ? world.dcv : through_jack(cfg_range, world.dci);
        double t = (double)ac_ms - AC_HOLD_MS;
        dc *= t > 0.0 ? exp(-t / AC_TAU_MS) : 1.0;
        v = sqrt(v * v + dc * dc);
    }
    v = saturate(cfg_fn, cfg_range, v);
    double full = 262143.0 * 262143.0;
    double s = meas_ac(&unity, cfg_fn, cfg_range, (uint64_t)full, true);
    double root = fabs(v) / s * 262143.0;
    double sq = root * root;
    if (sq > 0x3FFFFFFFFFull) sq = (double)0x3FFFFFFFFFull;
    uint64_t q = (uint64_t)llround(sq);
    for (int i = 0; i < 5; i++) regs[HY_RMS_DATA + i] = (uint8_t)(q >> (8 * i));
    raise_flag(HY_F_RMS);
}

/* SYSCLK, which the counter counts (world.sysclk_hz; 0 is 4 MHz). */
static double sysclk_hz(void)
{
    return world.sysclk_hz > 0.0 ? world.sysclk_hz : 4e6;
}

static void produce_counters(void)
{
    uint32_t cta = (uint32_t)(CT_REF - 1048576.0);
    uint32_t ctb = 0, ctc = 0;
    if (cfg_fn == MEAS_FREQ) {
        /* Reciprocal counting: CTB is whole input cycles, and CTA + 2^20 the
         * SYSCLK ticks counted over exactly those cycles. Inferred from
         * stock's f = CTB / gate together with its 50.032 Hz display, which
         * a fixed gate could not resolve (docs/measurement.md). */
        if (world.freq > 0.0) {
            double cycles = floor(world.freq * (CT_REF / sysclk_hz()));
            if (cycles < 1.0) cycles = 1.0;
            double ref = cycles / world.freq * sysclk_hz();
            cta = (uint32_t)lround(ref - 1048576.0);
            ctb = (uint32_t)cycles;
            ctc = (uint32_t)lround(world.duty / 100.0 * ref);
        } else {
            ctc = (uint32_t)lround(world.duty / 100.0 * CT_REF);
        }
    } else {                                     /* capacitance: cap_tick() counted */
        cta = (uint32_t)lround(ct_ticks);        /* past the end of the gate */
        ctb = (uint32_t)ct_cycles;
        ctc = ct_high > 0xFFFFFF ? 0xFFFFFFu : (uint32_t)lround(ct_high);
    }
    put24(HY_CTA, cta & 0xFFFFFFu);
    put24(HY_CTB, ctb & 0xFFFFFFu);
    put24(HY_CTC, ctc & 0xFFFFFFu);
    if (cfg_fn != MEAS_CAP || !world.ct_flag_lost) raise_flag(HY_F_CT);
    ct_running = false;                          /* the gate is over: CTA stops */
}

/* A millisecond of the capacitance oscillator. As the datasheet has it
 * (section 14) and as measured: a count begins at a rising edge, so one
 * restarted just after an edge waits a whole cycle; once the gate is over it
 * runs on to the end of a cycle, and CTA holds how far past the gate it got. */
static void cap_tick(void)
{
    int r = cfg_range < 5 ? cfg_range : 4;
    double uf = world.cap * 1e6 > CAP_OPEN_UF ? world.cap * 1e6 : CAP_OPEN_UF;
    double cyc = uf * (cap_hi_ms[r] + cap_lo_ms[r]), hi = cap_hi_ms[r] / (cap_hi_ms[r] + cap_lo_ms[r]);
    double tick = sysclk_hz() / 1000.0;
    double high = world.cap / meas_cap_counter(&unity, r, 1, 1);     /* ticks high in one cycle, as the driver's arithmetic wants it */
    if (world.cap_osc_slow > 0.0) { cyc *= world.cap_osc_slow; high *= world.cap_osc_slow; }
    double left = 1.0;                                               /* of this millisecond */
    while (left > 0.0) {
        double to = (1.0 - osc) * cyc;                               /* to the next rising edge */
        double fast = floor((left - to) / cyc);                      /* whole cycles after it: open leads */
        double dt = to < left ? to : left;
        if (ct_running && ct_gate) {
            double a = osc < hi ? osc : hi, b = osc + dt / cyc < hi ? osc + dt / cyc : hi;
            ct_high += (b - a) / hi * high;
            ct_ticks += dt * tick;
        }
        left -= dt;
        if (to > dt) { osc += dt / cyc; break; }
        osc = 0.0;                                                   /* the rising edge */
        if (!ct_running) { if (fast > 0.0) left -= fast * cyc; continue; }
        if (!ct_gate) {
            uint32_t pre = (uint32_t)regs[HY_CTA] | (uint32_t)regs[HY_CTA + 1] << 8 | (uint32_t)regs[HY_CTA + 2] << 16;
            ct_gate = true;
            ct_cycles = ct_high = 0.0;
            ct_ticks = -(double)(0x1000000u - pre);                  /* CTA overflows at 0 */
            continue;
        }
        ct_cycles += 1.0;
        if (ct_ticks >= 0.0) { produce_counters(); continue; }
        if (fast > 1.0) {                                            /* many in one go, but not past the gate's end */
            double n = fmin(fast - 1.0, floor(-ct_ticks / (cyc * tick)));
            if (n > 0.0) { ct_cycles += n; ct_high += n * high; ct_ticks += n * cyc * tick; left -= n * cyc; }
        }
    }
    osc_hi = hi;
    regs[HY_CTSTA] = osc < hi ? HY_CTSTA_ACPO : 0u;
    if (ct_running && ct_gate) {                                     /* CTB shows the cycle that is running (seen on an XDM1241: 2 in the second of
                                                                      * two); CTC and CTA are assumed to follow as well */
        put24(HY_CTA, (uint32_t)(int32_t)lround(ct_ticks) & 0xFFFFFFu);
        put24(HY_CTB, (uint32_t)ct_cycles + 1u);
        put24(HY_CTC, (uint32_t)lround(ct_high));
    }
}

/* The 5 / 50 mF path as on our meter (docs/measurement.md): phase B
 * charges at a constant current, which meas_cap_rate() at unity gain reads
 * as world.cap; phase A relaxes to the rest level through ~250 ohm. */
static void cap_step_ms(void)
{
    double c = world.cap > 1e-9 ? world.cap : 1e-9;
    if (cfg_aux == AFE_AUX_CAP_CHARGE) {
        double k = cfg_range == 5 ? 277.0 / 200.0 : 1.0;
        cap_v += 0.36e-3 * k / c / 1000.0;
        if (world.cap_leak_ohm > 0.0) cap_v -= cap_v / (world.cap_leak_ohm * c) / 1000.0;
        if (cap_v > 3.0) cap_v = 3.0;                    /* the source's compliance */
    } else {
        double tau_ms = 250.0 * c * 1000.0;
        cap_v += (MEAS_CAP_V_REST - cap_v) * (tau_ms < 1.0 ? 1.0 : 1.0 / tau_ms);
    }
    cap_sum += cap_v > MEAS_CAP_V_FULL ? 0.6667 : cap_v; cap_n++;
}

static void tick_chip(void)
{
    t_ms++;
    bool slope = cfg_fn == MEAS_CAP && cfg_range >= 5;
    bool ac = (cfg_fn == MEAS_ACV || cfg_fn == MEAS_ACI) && cfg_aux == AFE_AUX_NONE;
    bool ct = ((cfg_fn == MEAS_CAP && !slope) || cfg_fn == MEAS_FREQ) && cfg_aux == AFE_AUX_NONE;
    if (slope) {
        cap_step_ms();
        /* R22 0x07, OSR 32768 unchopped: 30 x 32768 SYSCLK ticks, 246 ms at
         * 4 MHz, 200 ms at 4.9152 MHz (both measured). */
        if (t_ms % (uint32_t)lround(30.0 * 32768.0 * 1000.0 / sysclk_hz()) == 0) produce_ad1();
        return;
    }
    /* As the chip: AD2F at the AD2 rate (tens of kHz; every ms here), RMSF
     * only when a new RMS sum is ready (docs/afe-table.md, 2026-11-13). */
    if (ac)      { ac_ms += AC_STEP; regs[HY_INTF] |= HY_F_AD2; if (t_ms % AD2_PERIOD_MS == 0) produce_rms(); }
    else if (ct) {
        if (cfg_fn == MEAS_CAP) {
            cap_tick();
            cap_step_ms();                /* what a charge left on the part doesn't stay */
        } else if (t_ms % CT_PERIOD_MS == 0) produce_counters();
    }
    else {
        bool fast = cfg_aux == AFE_AUX_FAST || cfg_fn == MEAS_CONT || cfg_fn == MEAS_DIODE;
        bool cj = cfg_aux == AFE_AUX_CJ1 || cfg_aux == AFE_AUX_CJ2;   /* the CJ row keeps 0x16 */
        uint32_t period = fast ? AD1_FAST_PERIOD_MS : cj ? AD1_PERIOD_MS : AD1_PERIOD_MS >> rate_shift;
        if (t_ms % period == 0) produce_ad1();
    }
}

#if AD1_FILL
void sim_hy3131_set_ad1_fill(unsigned n, double frac)
{
    fill_n = n;
    fill_frac = frac;
}
#endif

void sim_hy3131_set_rate(int rate)     /* 3: fast recording, 246 >> 4 = 15 ms (B24) */
{
    rate_shift = rate < 0 ? 0u : rate > 2 ? (rate == 3 ? 4u : 2u) : (unsigned)rate;
}

void sim_hy3131_configure(meas_fn_t fn, int range, afe_aux_t aux)
{
    if (AC_STEP && (fn != cfg_fn || range != cfg_range || aux != cfg_aux)) ac_ms = 0;   /* relays or taps moved */
    cfg_fn = fn; cfg_range = range; cfg_aux = aux;
    t_ms = 0;
    if (AD1_FILL) fill_left = fill_n;
    /* INTF stays as it was, as on the chip: only a read clears it. */
}

void sim_hy3131_reset(void)
{
    memset(regs, 0, sizeof regs);
    ct_running = ct_gate = false;
    ct_cycles = ct_high = ct_ticks = osc = 0.0;
    osc_hi = 0.5;
    rate_shift = 0;
    if (AC_STEP) ac_ms = 0;
    cap_v = MEAS_CAP_V_REST;
    if (AD1_FILL) fill_n = fill_left = 0;
    memset(&world, 0, sizeof world);
    world.ohm = 1e12;                 /* open leads */
    world.diode = 10.0;
    world.cj_c = 25.0;
    world.temp_c = 25.0;
    meas_cal_defaults(&unity);
    cfg_fn = MEAS_DCV; cfg_range = 2; cfg_aux = AFE_AUX_NONE;
    t_ms = 0; phase = P_OFF; clk_lvl = false; ntrans = 0; rng = 12345u;
    if (INTF_RACE) { intf_race = line_race = 0.0; line_missed = false; intf_polled = false; nwiped = 0; }
    cj_g = 0.169465;
}

void sim_hy3131_tick_ms(void)
{
    line_missed = false;
    tick_chip();
    intf_polled = false;
}

#if INTF_RACE
void sim_hy3131_set_intf_race(double share) { intf_race = share; nwiped = 0; }
void sim_hy3131_set_line_race(double share) { line_race = share; }
uint32_t sim_hy3131_wiped(void) { return nwiped; }
#endif

sim_world_t *sim_hy3131_world(void) { return &world; }
void sim_hy3131_cap_part(double farad, double volts) { world.cap = farad; cap_v = volts; }
void sim_hy3131_set_cj_gain(double g) { cj_g = g; }
uint8_t sim_hy3131_reg(uint8_t r) { return r < NREG ? regs[r] : 0; }
uint32_t sim_hy3131_transactions(void) { return ntrans; }
