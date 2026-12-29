/* Acquisition state machine. See acquire.h. */
#include "acquire.h"

#include <math.h>

#include "hy3131.h"
#include "meas_temp.h"

static uint32_t le24(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16;
}

static uint8_t need_flag(meas_fn_t fn)
{
    switch (fn) {
    /* RMSF, not AD2F: AD2F comes at the AD2 rate and the RMS sum is then
     * stale (on the meter, 2026-11-13: the same sum every 7 ms). */
    case MEAS_ACV: case MEAS_ACI:  return HY_F_RMS;
    case MEAS_CAP: case MEAS_FREQ: return HY_F_CT;
    default:                       return HY_F_AD1;
    }
}

void acq_init(acq_t *a)
{
    *a = (acq_t){ .fn = MEAS_DCV, .range = 2, .st = ACQ_IDLE, .fn2 = MEAS_NFUNC,
                  .cj_period = ACQ_CJ_PERIOD_MS };
}

void acq_select(acq_t *a, meas_fn_t fn, int range)
{
    if (fn != MEAS_CAP) a->cap_slack = 0;
    a->fn = fn;
    a->range = range;
    a->st = ACQ_IDLE;
    a->since2 = 0;
    a->cj_period = ACQ_CJ_PERIOD_MS;     /* track closely again after a change */
    a->cap_bends = 0;
    a->cap_shape = 0.0f;
}

/* DC volts and current: their discards are the filter's, which scale with
 * the rate. Ohms too since 2026-11-14: its source settles over a time on
 * the high ranges, which the app's hunt waits out by requiring two fast
 * readings that agree (app.c, range_on_sample). */
bool acq_fast_ok(meas_fn_t fn)
{
    return fn == MEAS_DCV || fn == MEAS_DCI || fn == MEAS_OHM2;
}

void acq_set_fast(acq_t *a, bool on)
{
    if (on == a->fast) return;
    a->fast = on;
    if (acq_fast_ok(a->fn)) a->st = ACQ_IDLE;       /* reconfigure at the new rate */
}

void acq_set_secondary(acq_t *a, meas_fn_t fn2, int range2)
{
    a->fn2 = fn2;
    a->range2 = range2;
    a->since2 = 0;
    a->st = ACQ_IDLE;
}

static void ct_restart(acq_t *a, meas_fn_t fn, bool quick);

static void configure(acq_t *a, const platform_t *p, meas_fn_t fn, int range,
                      afe_aux_t aux, acq_state_t next)
{
    if (aux == AFE_AUX_NONE && a->fast && fn == a->fn && next == ACQ_SETTLE && acq_fast_ok(fn))
        aux = AFE_AUX_FAST;
    if (p->afe_configure) p->afe_configure(fn, range, aux);
    /* A conversion from before this may have left its flag in INTF, which
     * only a read clears. It would count as one of the discards below, and
     * a result of the still-filling filter (about a quarter of the input)
     * would be taken as a reading. */
    (void)hy3131_read8(HY_INTF);
    hy3131_write8(HY_INTE, acq_cap_slope(fn, range) ? HY_F_AD1 : need_flag(fn));   /* the end of a conversion on hy3131_irq() */
    if ((fn == MEAS_CAP && !acq_cap_slope(fn, range)) || fn == MEAS_FREQ) ct_restart(a, fn, true);   /* the first gate gets the preset too */
    a->t0 = p->millis();
    a->ct_gate_at = a->ready_at = a->t0;
    a->ct_last = NAN;
    a->cap_look = a->t0 - 0x10000u;      /* look as soon as it has settled */
    a->flags = 0;
    static const uint8_t drop[MEAS_NFUNC] = {
        ACQ_DISCARD, ACQ_DISCARD_AC, ACQ_DISCARD, ACQ_DISCARD_AC,             /* DCV ACV DCI ACI */
        ACQ_DISCARD_OHM, ACQ_DISCARD_OHM, ACQ_DISCARD_OHM, ACQ_DISCARD_OHM,   /* OHM2 OHM4 CONT DIODE */
        ACQ_DISCARD_CAP, ACQ_DISCARD, ACQ_DISCARD,                            /* CAP FREQ TEMP */
    };
    a->discard = (fn == MEAS_TEMP && range > 0) ? ACQ_DISCARD_OHM   /* PT100/PT1000: an ohms reading */
                                                : drop[fn];
    a->st = next;
}

/* Capacitance: the counter's done flag (INTF CTF) is sometimes never seen
 * on our meter (2026-11-13; the panel build logs "flag missed"), and the
 * counters then sit stopped for good. So a reading is also done when CTA
 * has not moved for 100 ms and at least one whole cycle was counted. */
static bool ct_stopped(acq_t *a, uint32_t now)
{
    if (now - a->ct_check_at < 100u) return false;
    a->ct_check_at = now;
    uint8_t c[6];
    hy3131_read_burst(HY_CTB, c, 6);                 /* CTB, then CTA */
    uint32_t ctb = le24(c), cta = le24(c + 3);
    bool stopped = cta == a->ct_prev && ctb > 0;
    a->ct_prev = cta;
    return stopped;
}

/* A new conversion since the last call?
 *
 * Reading INTF clears it, and a flag raised during a read is wiped unseen:
 * read on every pass, about 1 conversion in 30 went missing that way on an
 * XDM1241. So INTF is only read once the interrupt line says that the flag
 * is up. The line is trusted once it has shown a conversion: one is enough,
 * as it stays up until INTF is read, so it can't miss a flag. Before that,
 * and if no flag shows for ACQ_LINE_MS, INTF is read on every pass. Some
 * conversions are then found without the line, as their flag rises after
 * the look at it.
 *
 * Counters (CTF): ct_stopped() finds a count whose flag was not seen. They
 * say nothing about the line, as a count longer than ACQ_LINE_MS is asked
 * for although the line works. cap_still() finds one sooner and sets the flag
 * here, so a flag that is latched already counts without the line. */
static bool ready(acq_t *a, uint8_t flag, uint32_t now)
{
    bool line = hy3131_irq();
    if (!line && !(a->flags & flag) && a->line_ok && now - a->ready_at < ACQ_LINE_MS) return false;
    a->flags |= hy3131_read8(HY_INTF);
    if (!(a->flags & flag)) return false;
    a->flags &= (uint8_t)~flag;
    if (flag != HY_F_CT) a->line_ok = line;
    a->ready_at = now;
    return true;
}

/* Capacitance, counter ranges: the last value was a part's that fits. Not while
 * a quick count is still to say so. */
static bool cap_known(const acq_t *a)
{
    return a->ct_gate > 0x40000u && a->ct_last > 0.005 * meas_to_si(MEAS_CAP, a->range, meas_fullscale(MEAS_CAP, a->range));
}

/* Capacitance, counter ranges: has the comparator stood still for longer than
 * any part this range holds would leave it (acq_cap_still_ms)? CTB counts its
 * cycles as they go, so four looks in that time miss no change. Once it was seen
 * counting, only those of the last quarter can say so: the others would just
 * shorten the cycles. Or has the count stopped, its flag lost (ct_stopped)? */
static bool cap_still(acq_t *a, uint32_t now)
{
    uint32_t lim = acq_cap_still_ms[a->range];
    if (now - a->cap_look < (lim + 3u) / 4u) return false;
    if (a->cap_seen != UINT32_MAX && a->cap_seen > 1u && now - a->cap_since < (lim << a->cap_slack) - (lim + 3u) / 4u) return false;
    a->cap_look = now;
    uint8_t c[10];
    hy3131_read_burst(HY_CTSTA, c, sizeof c);        /* CTSTA, CTC, CTB, CTA */
    uint32_t ctb = le24(c + 4), cta = le24(c + 7), seen = ctb << 1 | !!(c[0] & HY_CTSTA_ACPO);
    if (ctb && cta == a->cap_cta) a->flags |= HY_F_CT;
    a->cap_cta = cta;
    if (seen != a->cap_seen) a->cap_since = now;
    a->cap_seen = seen;
    return (a->flags & HY_F_CT) || now - a->cap_since >= lim << a->cap_slack;
}

/* Restart the counters, as stock does after every capacitance reading
 * (0x08007CBC): ENCTR off, the gate preset into CTA, ENCTR on. Without it
 * the counter gives one result and stops.
 *
 * Then read CTA back. On our meter (2026-11-13, docs/afe-table.md) the
 * gate otherwise ends after ~70 ms instead of the preset's ~1.2 s, every
 * time, and the readings are wrong (2-20x high, not linear in C); with the
 * read-back every gate is full length. Why is not known (the read's delay
 * before the first INTF poll is the likeliest); the read is what was
 * tested, so keep it. */
static void ct_restart(acq_t *a, meas_fn_t fn, bool quick)
{
    a->ct_gate = quick ? 0x40000u : 0x410000u;       /* gate_quick, gate_cap */
    a->ct_prev = a->cap_seen = UINT32_MAX;           /* nothing from the count before; CTA has 24 bits */
    uint8_t r20 = hy3131_read8(HY_R20), ca[3];
    /* Gate presets: stock's 0xBF0000 for capacitance (0x08007CA8), and
     * 0xF00000 for frequency, which meas_freq() assumes (2^20 SYSCLK
     * ticks: 262 ms at 4 MHz, 213 ms at 4.9152 MHz). */
    static const uint8_t gate_cap[3] = { 0x00, 0x00, 0xbf }, gate_freq[3] = { 0x00, 0x00, 0xf0 };
    /* The first capacitance count on a range, and one to check a value: a gate of 2^18 ticks (53 ms at
     * 4.9152 MHz). It ends with a whole cycle like any other, and reads the
     * same within 0.2% (1 to 100 uF, on an XDM1241 with that clock). */
    static const uint8_t gate_quick[3] = { 0x00, 0x00, 0xfc };
    hy3131_write8(HY_R20, (uint8_t)(r20 & ~0x02u));
    hy3131_write_burst(HY_CTA, fn != MEAS_CAP ? gate_freq : quick ? gate_quick : gate_cap, 3);
    hy3131_write8(HY_R20, (uint8_t)(r20 | 0x02u));
    hy3131_read_burst(HY_CTA, ca, 3);
}

/* Read the registers for function fn and convert. */
static bool convert(acq_t *a, const platform_t *p, meas_fn_t fn, int range, acq_sample_t *out)
{
    const meas_cal_t *cal = p->cal;
    uint8_t b[5];
    out->aux = 0.0;
    out->emf_mv = NAN;
    out->rtd_ohm = NAN;
    out->overrange = false;
    out->secondary = false;

    switch (fn) {
    case MEAS_ACV: case MEAS_ACI: {
        hy3131_read_burst(HY_RMS_DATA, b, 5);
        uint64_t rms = 0;
        for (int i = 4; i >= 0; i--) rms = rms << 8 | b[i];
        out->value = meas_ac(cal, fn, range, rms, a->cal_mode);
        /* #61: AC blocks DC with a capacitor, which recharges after any
         * reconfiguration with DC on the input (dual DC <-> AC, or another
         * range's taps). On our meter (2026-12-11, an AA cell) the RMS sums
         * then read near the whole DC for ~0.7 s (the third still 98% of
         * it, hence three discards: those three agree), and 0 from ~1.2 s;
         * the low ranges overload. So past the discards a reading must also
         * agree with the one before within 1% of full scale, and not be
         * over it, or it is dropped too, for up to ACQ_AC_SETTLE_MS. The
         * app never sees the step, so never ranges on it. */
        float f = (float)(out->value / meas_to_si(fn, range, meas_fullscale(fn, range)));
        bool agree = fabsf(f) < 1.0f && fabsf(f - a->ac_prev) <= 0.01f;
        uint32_t now = p->millis();
        a->ac_prev = f;
        if (!a->discard && now - a->t0 < ACQ_AC_SETTLE_MS) {
            if (agree) a->t0 = now - ACQ_AC_SETTLE_MS;    /* settled: no checks till the next configure */
            else a->discard = 1;
        }
        return true;
    }
    case MEAS_CAP: {
        if (range > 4) return false;     /* charge-slope ranges: docs/app.md */
        uint8_t cc[9];
        hy3131_read_burst(HY_CTC, cc, 9);      /* CTC, CTB, CTA */
        uint32_t ctb = le24(cc + 3), past = le24(cc + 6);
        out->value = meas_cap_counter(cal, range, ctb, le24(cc));
        /* A part connected or taken off during the gate mixes two (1 uF
         * touched on 50 nF first showed 0.7 nF), and so may the
         * switch onto this range, or a short in a count. So a value unlike the
         * one before is only taken when a second, quick count agrees. The first
         * of a part goes without if a cycle is long, as another would take
         * seconds: open leads or a small part before it make it short. A part
         * lifted within its first cycle still shows a mixed value once. */
        bool other = cap_known(a);
        bool brief = p->millis() - a->ct_gate_at < 2000u;     /* longer is a long cycle for sure, and CTA may have run over */
        double was = a->ct_last, tol = 0.05 * fabs(out->value) + 0.002 * meas_to_si(fn, range, meas_fullscale(fn, range));
        a->ct_last = out->value;
        if (!(fabs(out->value - was) <= tol) && (other || (brief && (a->ct_gate + past) / 0x80000u < ctb))) {
            (void)hy3131_read8(HY_INTF);
            a->flags &= (uint8_t)~HY_F_CT;
            ct_restart(a, MEAS_CAP, true);
            a->ct_gate_at = p->millis();
            return false;
        }
        (void)hy3131_read8(HY_INTF);           /* drop a late done flag: it would end the next gate */
        a->flags &= (uint8_t)~HY_F_CT;
        ct_restart(a, MEAS_CAP, false);
        return !isnan(out->value);
    }
    case MEAS_FREQ: {
        uint8_t ca[3], cb[3], cc[3];
        hy3131_read_burst(HY_CTA, ca, 3);
        hy3131_read_burst(HY_CTB, cb, 3);
        hy3131_read_burst(HY_CTC, cc, 3);
        out->value = meas_freq(cal, le24(ca), le24(cb), le24(cc), &out->aux);
        (void)hy3131_read8(HY_INTF);           /* as capacitance: drop a late flag, restart */
        a->flags &= (uint8_t)~HY_F_CT;
        ct_restart(a, MEAS_FREQ, false);
        return true;
    }
    default:
        break;
    }

    hy3131_read_burst(HY_AD1_DATA, b, 3);
    int32_t ad1 = hy3131_sext24(le24(b));
    switch (fn) {
    case MEAS_DCV:   out->value = meas_dcv(cal, range, ad1); break;
    case MEAS_DCI:   out->value = meas_dci(cal, range, ad1); break;
    case MEAS_OHM2:
    case MEAS_OHM4:  out->value = meas_ohm(cal, fn, range, ad1, a->cal_mode); break;
    case MEAS_CONT:  out->value = meas_continuity(cal, ad1); break;
    case MEAS_DIODE: out->value = meas_diode(cal, ad1); break;
    case MEAS_TEMP:
        if (range == 0) {
            double emf_mv = meas_dcv(cal, 1, ad1) * 1e3;
            out->value = meas_tc_k_compensated(emf_mv, a->t_cj, &out->overrange);
            out->aux = a->t_cj;
            out->emf_mv = emf_mv;
        } else {
            /* PT100 on the 500 ohm range; PT1000 (B28) on 5 kohm, as a
             * PT100 at a tenth of the resistance. */
            bool k1 = range == 2;
            double r = meas_ohm(cal, MEAS_OHM2, k1 ? 1 : 0, ad1, a->cal_mode);
            out->rtd_ohm = r;
            out->value = meas_pt100_temp((r - a->rtd_lead_ohm) / (k1 ? 10.0 : 1.0), &out->overrange);
        }
        break;
    default:
        return false;
    }
    return true;
}

static double read_dcv_mv(const platform_t *p)
{
    uint8_t b[3];
    hy3131_read_burst(HY_AD1_DATA, b, 3);
    return meas_dcv(p->cal, 1, hy3131_sext24(le24(b))) * 1e3;
}

/* B31: the owner's correction on top of the factory one; raw keeps the
 * uncorrected value, which the calibration steps average. */
static void user_cal(const acq_t *a, meas_fn_t fn, int range, acq_sample_t *out)
{
    out->raw = out->value;
    if (a->ucal) out->value = ucal_apply(a->ucal, fn, range, out->value);
}

static const uint16_t acq_cap_rest_ms[2]   = { 1000u, 2500u };   /* range 5, 6 */
static const uint16_t acq_cap_charge_ms[2] = { 2000u, 3000u };

bool acq_timing_critical(const acq_t *a) { return acq_cap_slope(a->fn, a->range) && a->cap_charging; }

static void cap_start_charge(acq_t *a, const platform_t *p)
{
    configure(a, p, a->fn, a->range, AFE_AUX_CAP_CHARGE, ACQ_WAIT);
    a->discard = 1;                         /* the conversion straddling the switch */
    a->cap_smin = INFINITY; a->cap_smax = -INFINITY;
    a->cap_charging = true;
    a->cap_full = false;
    a->cap_n = 0;
    a->cap_sk = a->cap_sv = a->cap_skk = a->cap_skv = 0.0;
}

/* ms from one conversion of the charge to the next, on this meter's clock. */
static uint32_t cap_conv_ms(const platform_t *p)
{
    uint32_t clk = p->cal && p->cal->sysclk_hz ? p->cal->sysclk_hz : MEAS_SYSCLK_4M;
    return (ACQ_CAP_CONV_TICKS * 1000u + clk / 2u) / clk;
}

/* The charge's rise per second by least squares over (conversion index,
 * volts). The index comes from the time since the first point, rounded to
 * whole conversions, so a late poll or a missed conversion doesn't bend it. */
static double cap_fit(const acq_t *a, uint32_t conv_ms)
{
    double n = a->cap_n, den = n * a->cap_skk - a->cap_sk * a->cap_sk;
    if (a->cap_n < 2 || den <= 0.0) return NAN;
    double per_conv = (n * a->cap_skv - a->cap_sk * a->cap_sv) / den;
    return per_conv * 1000.0 / conv_ms;
}

/* Capacitance 5 / 50 mF: rest (phase A), charge (phase B), fit. */
static bool cap_slope_poll(acq_t *a, const platform_t *p, acq_sample_t *out, uint32_t now)
{
    int ri = a->range - 5;
    switch (a->st) {
    case ACQ_IDLE:                          /* phase A: rest */
        configure(a, p, a->fn, a->range, AFE_AUX_NONE, ACQ_SETTLE);
        a->cap_charging = false;
        a->cap_rest_v = INFINITY;           /* not seen yet */
        return false;
    case ACQ_SETTLE:
        /* Rest at least the phase's time, and until the capacitor is low
         * enough for a charge to give points (one left high from a charge
         * or from the circuit would clip at once). */
        if (ready(a, HY_F_AD1, now)) {
            uint8_t b[3];
            hy3131_read_burst(HY_AD1_DATA, b, 3);
            a->cap_rest_v = meas_cap_volts(hy3131_sext24(le24(b)));
        }
        if (now - a->t0 >= acq_cap_rest_ms[ri] &&
            (a->cap_rest_v < ACQ_CAP_START_V || now - a->t0 >= ACQ_CAP_REST_MAX_MS))
            cap_start_charge(a, p);
        return false;
    case ACQ_WAIT:
        break;
    default:
        a->st = ACQ_IDLE;
        return false;
    }
    if (ready(a, HY_F_AD1, now)) {
        uint8_t b[3];
        hy3131_read_burst(HY_AD1_DATA, b, 3);
        double v = meas_cap_volts(hy3131_sext24(le24(b)));
        if (a->discard) a->discard--;
        else if (v >= ACQ_CAP_FIT_MAX_V) a->cap_full = true;
        else if (!a->cap_full) {
            if (a->cap_n == 0) a->cap_t0 = now;
            uint32_t conv = cap_conv_ms(p);
            double k = (double)((now - a->cap_t0 + conv / 2u) / conv);
            if (a->cap_n && (float)k > a->cap_pk) {
                float step = ((float)v - a->cap_pv) / ((float)k - a->cap_pk);
                if (step < a->cap_smin) a->cap_smin = step;
                if (step > a->cap_smax) a->cap_smax = step;
            }
            a->cap_pk = (float)k; a->cap_pv = (float)v;
            a->cap_n++;
            a->cap_sk += k; a->cap_sv += v; a->cap_skk += k * k; a->cap_skv += k * v;
        }
    }
    if (!a->cap_full && now - a->t0 < acq_cap_charge_ms[ri]) return false;

    /* The charge is over: back to rest, and report. Too few points before
     * AD1 clipped means the capacitor is small for this range: report 0, so
     * autoranging steps down. Clipped with none at all after a rest that
     * never got low (the 20 s limit): too high to say, rest and try again. */
    a->st = ACQ_IDLE;
    a->cap_charging = false;
    if (a->cap_full && a->cap_n == 0 && !(a->cap_rest_v < ACQ_CAP_START_V)) return false;
    out->aux = 0.0; out->emf_mv = NAN; out->rtd_ohm = NAN;
    out->overrange = false; out->secondary = false;
    double rate = cap_fit(a, cap_conv_ms(p));
    if (a->cap_n < ACQ_CAP_MIN_PTS) out->value = a->cap_full ? 0.0 : NAN;
    else out->value = meas_cap_rate(p->cal, a->range, rate);
    /* A bent charge mixes two parts, or a part and open leads. Take another,
     * until two in a row bend alike: a leaky part's all do. A share of 0 or
     * less (steps that fall, or none) is like no other: no part gives it. */
    float bend = a->cap_smax - a->cap_smin, mean = (a->cap_smax + a->cap_smin) / 2.0f, shape = bend / mean;
    bool bent = a->cap_n >= ACQ_CAP_MIN_PTS && bend > (float)ACQ_CAP_BEND_V && bend > (float)ACQ_CAP_BEND * mean;
    bool again = bent && !(fabsf(shape - a->cap_shape) < (float)ACQ_CAP_BEND_ALIKE * a->cap_shape) && a->cap_bends < ACQ_CAP_BENDS;
    a->cap_shape = shape;
    a->cap_bends = again ? a->cap_bends + 1 : 0;
    if (again) return false;
    user_cal(a, a->fn, a->range, out);
    return true;
}

/* B21: current with volts only where the board says the pair can alternate
 * (on our meter, where PA8 doesn't move: moving it opens the current path).
 * Checked here, under the app, so ranging can never slip a forbidden volts
 * read between current readings. */
static bool pair_ok(const acq_t *a, const platform_t *p)
{
    if (a->fn != MEAS_DCI || a->fn2 != MEAS_DCV || !p->vi_avail) return true;
    return p->vi_avail(a->range, a->range2);
}

bool acq_poll(acq_t *a, const platform_t *p, acq_sample_t *out)
{
    if (!p->afe_bus) return false;          /* failed pin check: no readings, not even a timeout's overload */
    uint32_t now = p->millis();
    bool tc = (a->fn == MEAS_TEMP && a->range == 0);
    if (acq_cap_slope(a->fn, a->range)) return cap_slope_poll(a, p, out, now);

    switch (a->st) {
    case ACQ_IDLE:
        if (tc && (!a->have_cj || now - a->cj_at >= a->cj_period))
            configure(a, p, MEAS_DCV, 1, AFE_AUX_CJ1, ACQ_CJ1);
        else
            configure(a, p, a->fn, a->range, AFE_AUX_NONE, ACQ_SETTLE);
        return false;

    case ACQ_CJ1:
    case ACQ_CJ2:
        if (now - a->t0 < ACQ_CJ_SETTLE_MS || !ready(a, HY_F_AD1, now)) return false;
        if (a->st == ACQ_CJ1) {
            a->cj_v1 = read_dcv_mv(p);
            configure(a, p, MEAS_DCV, 1, AFE_AUX_CJ2, ACQ_CJ2);
        } else {
            double t = meas_cold_junction(a->cj_v1, read_dcv_mv(p), p->cal->cj_g) + a->cj_offset_c;
            bool steady = a->have_cj && fabs(t - a->t_cj) < ACQ_CJ_STABLE_C;
            if (a->cj_period < ACQ_CJ_PERIOD_MS) a->cj_period = ACQ_CJ_PERIOD_MS;
            a->cj_period = steady ? (a->cj_period * 2 > ACQ_CJ_PERIOD_MAX_MS ? ACQ_CJ_PERIOD_MAX_MS
                                                                               : a->cj_period * 2)
                                  : ACQ_CJ_PERIOD_MS;
            a->t_cj = t;
            a->have_cj = true;
            a->cj_count++;
            a->cj_at = now;
            configure(a, p, a->fn, a->range, AFE_AUX_NONE, ACQ_SETTLE);
        }
        return false;

    case ACQ_SETTLE:
        if (now - a->t0 < ACQ_SETTLE_MS) return false;
        a->st = ACQ_WAIT;
        /* fall through */
    case ACQ_WAIT:
        if (tc && (!a->have_cj || now - a->cj_at >= a->cj_period)) {
            a->st = ACQ_IDLE;
            return false;
        }
        /* Capacitance: reading any register shortens the charge cycles being
         * counted (on an XDM1241 by up to 2.4%, looking at every step of the
         * main loop). So the chip is left alone until its interrupt line says
         * that it is done. Shortly before over range it is asked three times,
         * for ct_stopped(), in case the flag was lost. Only without a part, or
         * not knowing yet that it fits, the comparator is looked at. */
        uint32_t lim = a->fn != MEAS_CAP ? 0u : (a->range >= 4 ? ACQ_CT_TIMEOUT_TOP_MS : ACQ_CT_TIMEOUT_MS) << a->cap_slack;
        uint32_t run = now - a->ct_gate_at;
        bool still = a->fn == MEAS_CAP && !cap_known(a) && cap_still(a, now);
        if (!still && run < lim && !hy3131_irq() && (run + 250u < lim || now - a->ct_check_at < 100u)) return false;
        if (!ready(a, need_flag(a->fn), now) && !((a->fn == MEAS_CAP || a->fn == MEAS_FREQ) && ct_stopped(a, now))) {
            if (a->fn != MEAS_CAP || (!still && run < lim)) return false;
            *out = (acq_sample_t){ .value = NAN, .emf_mv = NAN, .rtd_ohm = NAN, .raw = NAN, .overrange = true };
            a->cap_called = still;
            ct_restart(a, MEAS_CAP, false);
            a->ct_gate_at = now;
            a->discard = 0;
            return true;
        }
        if (a->fn == MEAS_CAP) a->cap_look = now;      /* no look right after a restart */
        if (!convert(a, p, a->fn, a->range, out)) return false;
        if (a->fn == MEAS_CAP) a->ct_gate_at = now;
        user_cal(a, a->fn, a->range, out);
        if (a->discard) {
            a->discard--;
            return false;
        }
        if (a->fn2 < MEAS_NFUNC && pair_ok(a, p)
            && ++a->since2 >= (a->sec_every ? a->sec_every : ACQ_DUAL_PRIMARY)) {
            a->since2 = 0;                          /* the secondary's turn next */
            configure(a, p, a->fn2, a->range2, AFE_AUX_NONE, ACQ_SEC_SETTLE);
        }
        return true;

    case ACQ_SEC_SETTLE:
        if (now - a->t0 < ACQ_SETTLE_MS) return false;
        a->st = ACQ_SEC_WAIT;
        /* fall through */
    case ACQ_SEC_WAIT:
        if (!ready(a, need_flag(a->fn2), now) && !(a->fn2 == MEAS_FREQ && ct_stopped(a, now))) return false;
        if (!convert(a, p, a->fn2, a->range2, out)) return false;
        user_cal(a, a->fn2, a->range2, out);
        if (a->discard) { a->discard--; return false; }
        out->secondary = true;
        configure(a, p, a->fn, a->range, AFE_AUX_NONE, ACQ_SETTLE);   /* back to the primary */
        return true;
    }
    return false;
}
