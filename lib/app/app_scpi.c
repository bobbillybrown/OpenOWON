/* SCPI remote control, bound to the app.
 *
 * Grounded in the stock image where it could be (docs/scpi.md):
 *   - keywords from the recovered dispatch table (data-tables.md)
 *   - MEAS? replies "%E" in SI base units; overload replies "1E+9";
 *     with a secondary reading, "%s,%s" (stock 0x080115C8 region)
 *   - FUNC? replies quoted names from stock's table at 0x0801E310
 *   - RATE replies S / M / F and accepts either case (S at VLO and ULO, issue #70)
 * Where stock's syntax is not recovered, conventional SCPI is used.
 *
 * One deliberate difference: FUNC? reports "CONT" in continuity and "DIOD" in
 * diode. Stock's reply table lists DIOD before CONT while its function codes
 * run continuity (6) then diode (7), consistent with the swap users report.
 */
#include "app.h"

#include <math.h>
#include "mathf.h"
#include <stdio.h>
#include <string.h>

#include "clock.h"
#include "readout.h"
#include "setreg.h"
#include "fmt.h"

/* Not time-critical: size over speed (the meter build is -O2, and the image
 * must fit 18 bootloader packs; linker/app.ld). */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("Os")
#endif

#define APP(s) ((app_t *)(s)->ctx)

static const char *const fn_name[MEAS_NFUNC] = {
    "VOLT", "VOLT AC", "CURR", "CURR AC", "RES", "FRES", "CONT", "DIOD", "CAP", "FREQ", "TEMP",
};

const char *app_scpi_fn_name(meas_fn_t fn) { return fn < MEAS_NFUNC ? fn_name[fn] : "NONE"; }

/* ---- helpers ---------------------------------------------------------------- */

static void need_query(scpi_t *s, const scpi_call_t *c, bool want)
{
    if (c->query != want) scpi_error(s, c->query ? SCPI_E_QUERY : SCPI_E_COMMAND);
}

/* Range argument: a value in SI (pick the smallest range that holds it),
 * MIN, MAX, DEF or AUTO. Returns false on a bad argument. */
static bool set_manual_range(app_t *a, meas_fn_t fn, int r);

static bool apply_range_arg(app_t *a, meas_fn_t fn, const char *arg)
{
    if (!arg) return true;
    int n = meas_nranges(fn);
    if (scpi_match_word(arg, "AUTO") || scpi_match_word(arg, "DEFault")) {
        a->autorange = true;
        return true;
    }
    int r;
    if (scpi_match_word(arg, "MINimum")) r = 0;
    else if (scpi_match_word(arg, "MAXimum")) r = n - 1;
    else {
        double v;
        if (!scpi_parse_number(arg, &v) || v < 0) return false;
        for (r = 0; r < n - 1; r++)
            if (meas_to_si(fn, r, meas_fullscale(fn, r)) >= v * (1.0 - 1e-9)) break;
    }
    return set_manual_range(a, fn, r);
}

/* RANGE <n>: stock V4.3.0 takes a 1-based range number (DCV: 1 = 50 mV ...
 * 6 = 1000 V) and ignores numbers outside the ladder (observed). CONF takes
 * an SI value instead. */
static bool apply_range_number(app_t *a, meas_fn_t fn, const char *arg)
{
    int n = meas_nranges(fn);
    if (scpi_match_word(arg, "AUTO") || scpi_match_word(arg, "DEFault")) { a->autorange = true; return true; }
    if (scpi_match_word(arg, "MINimum")) return set_manual_range(a, fn, 0);
    if (scpi_match_word(arg, "MAXimum")) return set_manual_range(a, fn, n - 1);
    double v;
    if (!scpi_parse_number(arg, &v) || !(v >= 1.0 && v <= (double)n) || (double)(int)v != v) return false;
    return set_manual_range(a, fn, (int)v - 1);
}

static bool set_manual_range(app_t *a, meas_fn_t fn, int r)
{
    a->autorange = false;
    a->range[fn] = r;
    return true;
}

static void configure(scpi_t *s, const scpi_call_t *c, meas_fn_t fn)
{
    app_t *a = APP(s);
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    if (!app_fn_avail(a, fn)) { scpi_error(s, SCPI_E_SETTINGS); return; }   /* not on this board */
    if (!apply_range_arg(a, fn, c->argc ? c->argv[0] : NULL)) { scpi_error(s, SCPI_E_PARAM); return; }
    app_select(a, fn);
    a->dirty = true;
}

static void h_link_qr(scpi_t *s, const scpi_call_t *c)
{
    double slot, size;
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    if (c->argc < 3 || !scpi_parse_number(c->argv[0], &slot) || !scpi_parse_number(c->argv[1], &size)) {
        scpi_error(s, SCPI_E_MISSING_PARAM);
        return;
    }
    if (wifi_qr_set(APP(s), (int)slot, (int)size, c->argv[2])) scpi_error(s, SCPI_E_PARAM);
}

/* ---- handlers ----------------------------------------------------------------- */

static void h_idn(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    if (!c->query) return;
    app_t *a = APP(s);
    /* The model from the factory record, as stock reports it (an XDM1041
     * says XDM1041); XDM1241 if it couldn't be read. Tools recognise our
     * firmware by "OpenOWON" in the version field, not by the model. */
    const char *m = a->p->model && a->p->model[0] ? a->p->model : "XDM1241";
    scpi_replyf(s, "OWON,%s,%s,%s", m, a->p->serial_number ? a->p->serial_number : "0", APP_VERSION);
}

static void h_rst(scpi_t *s, const scpi_call_t *c) { (void)c; app_reset_defaults(APP(s)); }

static void h_cls(scpi_t *s, const scpi_call_t *c) { (void)c; while (scpi_error_pop(s)) { } }

static void h_err(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    if (!c->query) return;
    int e = scpi_error_pop(s);
    scpi_replyf(s, "%d,\"%s\"", e, scpi_error_text(e));
}

static void h_meas(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    if (!c->query) return;
    app_t *a = APP(s);
    char sec[24] = "";
    if (a->dual) {
        if (!a->sec_have) snprintf(sec, sizeof sec, "9.91E+37");
        else if (a->sec_over) snprintf(sec, sizeof sec, "1E+9");
        else fmt_sci(sec, sizeof sec, a->sec_value, 6, -1);
    }
    if (c->suffix == 2) {                     /* secondary display */
        /* Stock: "%E" of the frequency with dual display on, NONe otherwise
         * (in frequency mode too, though it shows duty on screen). */
        scpi_reply(s, a->dual ? sec : "NONe");
        return;
    }
    char prim[24];
    double v;
    if (!a->have) snprintf(prim, sizeof prim, "9.91E+37");    /* SCPI not-a-number */
    else if (!app_measurement(a, &v)) snprintf(prim, sizeof prim, "1E+9");
    else fmt_sci(prim, sizeof prim, v, 6, -1);
    /* Stock, dual on: MEAS? gives both, "0.000000E+00,1.460261E+01" */
    if (a->dual && c->suffix != 1) scpi_replyf(s, "%s,%s", prim, sec);
    else scpi_reply(s, prim);
}

#define CONF(name, fn) static void name(scpi_t *s, const scpi_call_t *c) { configure(s, c, fn); }
CONF(h_conf_vdc, MEAS_DCV)
CONF(h_conf_vac, MEAS_ACV)
CONF(h_conf_idc, MEAS_DCI)
CONF(h_conf_iac, MEAS_ACI)
CONF(h_conf_res, MEAS_OHM2)
CONF(h_conf_fres, MEAS_OHM2)    /* no 4-wire on the XDM1241: stock maps FRES to RES */
CONF(h_conf_cont, MEAS_CONT)
CONF(h_conf_diod, MEAS_DIODE)
CONF(h_conf_cap, MEAS_CAP)

static void h_conf_freq(scpi_t *s, const scpi_call_t *c) { APP(s)->period = false; configure(s, c, MEAS_FREQ); }
static void h_conf_per(scpi_t *s, const scpi_call_t *c)  { APP(s)->period = true;  configure(s, c, MEAS_FREQ); }

static void h_conf_temp(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    if (c->argc) {
        if (scpi_match_word(c->argv[0], "KITS90")) a->range[MEAS_TEMP] = 0;
        else if (scpi_match_word(c->argv[0], "PT100")) a->range[MEAS_TEMP] = 1;
    else if (scpi_match_word(c->argv[0], "PT1000")) a->range[MEAS_TEMP] = 2;
        else if (scpi_match_word(c->argv[0], "PT1000")) a->range[MEAS_TEMP] = 2;   /* ours (B28) */
        else { scpi_error(s, SCPI_E_PARAM); return; }
    }
    app_select(a, MEAS_TEMP);
}

static void h_func(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->suffix == 2) {                     /* FUNC2: the secondary */
        if (c->query) {                       /* stock: unquoted FREQ; ours too: DC, AC (B23) */
            const char *n = !a->dual ? "NONe" : a->power ? "POW" : a->dual_fn == MEAS_FREQ ? "FREQ"
                          : a->dual_fn == MEAS_DCV || a->dual_fn == MEAS_DCI ? "DC" : "AC";
            scpi_reply(s, n);
            return;
        }
        if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
        if (scpi_match_word(c->argv[0], "NONe")) { app_dual_off(a); return; }
        if (scpi_match_word(c->argv[0], "POWer")) {                 /* B21 */
            if (!app_power_on(a)) scpi_error(s, SCPI_E_SETTINGS);
            return;
        }
        meas_fn_t f2;
        if (scpi_match_word(c->argv[0], "FREQuency")) f2 = MEAS_FREQ;
        else if (scpi_match_word(c->argv[0], "DC") || scpi_match_word(c->argv[0], "AC")) {
            f2 = app_dual_partner(a->fn);
            bool want_dc = scpi_match_word(c->argv[0], "DC");
            if (f2 >= MEAS_NFUNC || want_dc != (f2 == MEAS_DCV || f2 == MEAS_DCI)) {
                scpi_error(s, SCPI_E_SETTINGS); return;
            }
        } else { scpi_error(s, SCPI_E_PARAM); return; }
        if (!app_dual_on_fn(a, f2)) scpi_error(s, SCPI_E_SETTINGS);
        return;
    }
    if (c->query) {
        const char *n = (a->fn == MEAS_FREQ && a->period) ? "PER" : fn_name[a->fn];
        scpi_replyf(s, "\"%s\"", n);
        return;
    }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    for (int f = 0; f < MEAS_NFUNC; f++) {
        if (!strcmp(c->argv[0], fn_name[f])) { a->period = false; app_select(a, (meas_fn_t)f); return; }
    }
    if (!strcmp(c->argv[0], "PER")) { a->period = true; app_select(a, MEAS_FREQ); return; }
    scpi_error(s, SCPI_E_PARAM);
}

/* RANGE? text exactly as stock V4.3.0 sends it (docs/scpi.md, observed
 * 2026-11-08): "500 mV", "5 V", "500 Ω" (UTF-8), "5 KΩ" (capital K),
 * "5 MΩ", "500 uA" (ASCII u), "5 A", "10 A", "50 nF", "5uF" (no space),
 * "5 mF", "Hz", "s" (period), "KITS90", "Pt100". Only the mA current ranges
 * other than 500 uA are not yet seen; they follow the pattern. */
size_t app_scpi_range_text(char *out, size_t cap, meas_fn_t fn, int range, bool period)
{
    int n;
    if (fn == MEAS_TEMP)  return (size_t)snprintf(out, cap, "%s", range == 0 ? "KITS90" : range == 1 ? "Pt100" : "Pt1000");
    if (fn == MEAS_FREQ)  return (size_t)snprintf(out, cap, "%s", period ? "s" : "Hz");
    char label[24];
    readout_range_label(label, sizeof label, fn, range);          /* "5 kOhm", "500 uA" */
    char *o = strstr(label, "Ohm");
    char *uf = strstr(label, " uF");
    if (uf) memmove(uf, uf + 1, strlen(uf));        /* stock: "5uF", but "50 nF", "5 mF" */
    if (o) {
        if (o > label && o[-1] == 'k') o[-1] = 'K';
        n = snprintf(out, cap, "%.*s\xce\xa9", (int)(o - label), label);
    } else {
        n = snprintf(out, cap, "%s", label);
    }
    return n < 0 ? 0u : (size_t)n;
}

static void h_range(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->suffix == 2) {                     /* RANGE2?: the AC range in use, dual only */
        if (!c->query || !a->dual) { scpi_error(s, SCPI_E_SETTINGS); return; }
        char text[24];
        if (a->dual_fn == MEAS_FREQ) app_scpi_range_text(text, sizeof text, a->fn, a->range[a->fn], false);
        else app_scpi_range_text(text, sizeof text, a->dual_fn, a->acq.range2, false);   /* B23 */
        scpi_reply(s, text);
        return;
    }
    if (c->query) {
        if (a->fn == MEAS_CONT || a->fn == MEAS_DIODE) { scpi_error(s, SCPI_E_SETTINGS); return; }
        char text[24];
        app_scpi_range_text(text, sizeof text, a->fn, a->range[a->fn], a->period);
        scpi_reply(s, text);
        return;
    }
    if (!readout_autoranges(a->fn)) { scpi_error(s, SCPI_E_SETTINGS); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    if (!apply_range_number(a, a->fn, c->argv[0])) { scpi_error(s, SCPI_E_PARAM); return; }
    app_select(a, a->fn);
}

/* B21: power mode's numbers, SI, "%E"; 9.91E+37 until there is a value.
 * Settings conflict (-221) outside power mode. */
static void power_reply(scpi_t *s, const scpi_call_t *c, int what)
{
    app_t *a = APP(s);
    need_query(s, c, true);
    if (!c->query) return;
    if (!a->power) { scpi_error(s, SCPI_E_SETTINGS); return; }
    double v = what == 0 ? a->pw_w : what == 1 ? a->pw_wh : what == 2 ? a->pw_ah : a->pw_ms / 1000.0;
    if (what == 0 && !a->pw_have) scpi_reply(s, "9.91E+37");
    else {
        char b[32];
        fmt_sci(b, sizeof b, v, 6, -1);
        scpi_reply(s, b);
    }
}
static void h_meas_pow(scpi_t *s, const scpi_call_t *c)  { power_reply(s, c, 0); }
static void h_meas_ener(scpi_t *s, const scpi_call_t *c) { power_reply(s, c, 1); }
static void h_meas_char(scpi_t *s, const scpi_call_t *c) { power_reply(s, c, 2); }
static void h_meas_etime(scpi_t *s, const scpi_call_t *c) { power_reply(s, c, 3); }
static void h_ener_clear(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    (void)c;
    if (!a->power) { scpi_error(s, SCPI_E_SETTINGS); return; }
    app_power_clear(a);
}

/* MEAS2:SHOW?: the secondary as displayed, "14.603HZ" (stock, dual on). */
static void h_meas2_show(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    need_query(s, c, true);
    if (!c->query) return;
    if (!a->dual) { scpi_reply(s, "NONe"); return; }
    if (a->dual_fn == MEAS_FREQ) {
        char hz[32];
        fmt_fixed(hz, sizeof hz, a->sec_have ? a->sec_value : 0.0, 3, -1);
        scpi_replyf(s, "%sHZ", hz);
        return;
    }
    char v[24], u[16], uu[16];
    app_dual_sec_text(a, v, sizeof v, u, sizeof u);
    size_t j = 0;
    for (size_t i = 0; u[i] && j < sizeof uu - 1; i++) if (u[i] != ' ') uu[j++] = u[i];
    uu[j] = 0;
    scpi_replyf(s, "%s%s", a->sec_over ? "overload" : v, a->sec_over ? "" : uu);
}

/* MEAS:SHOW?: the reading as the display shows it, with its unit, as stock
 * V4.3.0 answers: "-0.0001VDC", "000.00mVAC", "-0.0000ADC", "0.000 uF",
 * "0.0000Hz", "-66.43dBm", "184.58" + GB2312 degree-C, "overload".
 * Observed forms are tested; others follow them (docs/scpi.md). */
static void h_meas_show(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    if (!c->query) return;
    app_t *a = APP(s);
    if (a->hold && a->ah_none && !a->power) { scpi_reply(s, "-----"); return; }   /* the watts stay live */
    const app_view_t *vw = &a->view;
    /* HOLD and auto-hold: the held reading, whatever the leads are on now.
     * Not in power mode: the watts stay live. */
    bool held = !a->power && (a->hold || (a->autohold && a->ah_holding));
    if (held ? !strcmp(vw->reading, "-----") : !a->have) { scpi_reply(s, "-----"); return; }
    if (held ? a->hold && a->ah_over : a->overload) { scpi_reply(s, "overload"); return; }
    int r = held ? a->ah_range : a->range[a->fn];
    if (a->math == MATH_DBM && (a->fn == MEAS_DCV || a->fn == MEAS_ACV)) {
        /* the big digits (issue #28); LOW is stock's 0 V, the floor's -90 dBm */
        if (vw->low || !vw->reading[0]) {
            char b[32];
            fmt_fixed(b, sizeof b, app_db_of(a, vw->low ? 0.0 : a->value), 2, -1);
            scpi_replyf(s, "%s%s", b, vw->unit);
        }
        else scpi_replyf(s, "%s%s", vw->reading, vw->unit);
        return;
    }
    const char *num = vw->reading;
    char zero[24];
    if (vw->low) {                       /* issue #71: the display says LOW; stock's 0 here */
        readout_value(zero, sizeof zero, a->fn, r, 0.0, false);
        num = zero;
    }
    char out[64];
    /* Stock pads the integer part to the range's width: "000.00" on 500 mV.
     * With REL, the range the difference is shown on (as the display). */
    int pad = 0;
    if (a->rel && a->rel_code >= 0) r = a->rel_code;
    int neg = num[0] == '-';
    if (readout_autoranges(a->fn)) {
        int fs = meas_fullscale(a->fn, r), want = 1;
        while (fs >= 10) { fs /= 10; want++; }
        const char *dot = strchr(num, '.');
        int have = dot ? (int)(dot - num) - neg : 0;
        if (dot && have < want) pad = want - have;
    }
    const char *u = vw->unit;            /* "mV DC", "kOhm", "uF", "Hz", "C" */
    char unit[24];
    if (a->fn == MEAS_TEMP) {
        snprintf(unit, sizeof unit, "%s", a->temp_unit == MEAS_DEG_C ? "\xa1\xe6" : u);
    } else if (strstr(u, "Ohm")) {
        /* Stock writes this Omega in GB2312 (A6 B8), unlike RANGE?'s UTF-8:
         * "-0.0001M\xa6\xb8" observed. The K prefix is assumed capital, as
         * RANGE? has it. */
        const char *pfx = u[0] == 'k' ? "K" : u[0] == 'M' ? "M" : "";
        snprintf(unit, sizeof unit, "%s\xa6\xb8", pfx);
    } else if (a->fn == MEAS_CAP) {
        snprintf(unit, sizeof unit, " %s", u);                           /* stock: "0.000 uF" */
    } else {
        size_t j = 0;
        for (size_t i = 0; u[i] && j < sizeof unit - 1; i++) if (u[i] != ' ') unit[j++] = u[i];
        unit[j] = 0;                                                     /* "mVDC", "Hz" */
    }
    snprintf(out, sizeof out, "%s%.*s%s%s", neg ? "-" : "", pad, "000000", num + neg, unit);
    if (a->dual && a->dual_fn == MEAS_FREQ) {
        char hz[32];
        fmt_fixed(hz, sizeof hz, a->sec_have ? a->sec_value : 0.0, 3, -1);
        scpi_replyf(s, "%s,%sHZ", out, hz);            /* stock: "...,14.603HZ" */
    }
    else if (a->dual) {                                                     /* B23: "1.2345VDC,0.2300VAC" */
        char v[24], u[16], uu[16];
        app_dual_sec_text(a, v, sizeof v, u, sizeof u);
        size_t j = 0;
        for (size_t i = 0; u[i] && j < sizeof uu - 1; i++) if (u[i] != ' ') uu[j++] = u[i];
        uu[j] = 0;
        scpi_replyf(s, "%s,%s%s", out, a->sec_over ? "overload" : v, a->sec_over ? "" : uu);
    } else scpi_reply(s, out);
}

static void h_auto(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) {                     /* stock: 0 in frequency, period, temperature */
        bool none = a->fn == MEAS_FREQ || a->fn == MEAS_TEMP;
        scpi_reply(s, a->autorange && !none ? "1" : "0");
        return;
    }
    bool on = true;
    if (c->argc && !scpi_parse_bool(c->argv[0], &on)) { scpi_error(s, SCPI_E_PARAM); return; }
    a->autorange = on;
    a->dirty = true;
}

static void h_rate(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    static const char rates[] = "SMF";
    /* VLO and ULO (issue #70) convert at S's rate: stock's nearest answer */
    if (c->query) { char r[2] = { rates[app_ad1_rate(a)], 0 }; scpi_reply(s, r); return; }
    if (!c->argc || strlen(c->argv[0]) != 1) { scpi_error(s, SCPI_E_PARAM); return; }
    if (a->fn >= MEAS_CONT) { scpi_error(s, SCPI_E_SETTINGS); return; }   /* stock: not for 6..10 */
    const char *p = strchr(rates, c->argv[0][0] & ~0x20);
    if (!p) { scpi_error(s, SCPI_E_PARAM); return; }
    a->rate = (uint8_t)(p - rates);
    app_apply_prefs(a);                 /* B11: the board's AD1 speed follows */
}

static void h_calc_func(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) {
        /* stock V4.3.0: NULL, AVERage, DBM, DB; no reply at all when off */
        const char *n = a->rel ? "NULL" : a->math == MATH_STATS ? "AVERage"
                      : a->math == MATH_DBM ? (a->db_mode ? "DB" : "DBM") : NULL;
        if (n) scpi_reply(s, n);
        return;
    }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    const char *f = c->argv[0];
    if (scpi_match_word(f, "NULL")) {
        if (!a->have || a->overload) { scpi_error(s, SCPI_E_SETTINGS); return; }
        a->rel = true; a->rel_value = a->value;
        app_window_restart(a);                /* issue #70 */
    } else if (scpi_match_word(f, "AVERage")) {
        app_math_set(a, MATH_STATS, false);   /* fresh statistics, as the MATH key does */
    } else if (scpi_match_word(f, "DB") || scpi_match_word(f, "DBM")) {
        if (a->fn != MEAS_DCV && a->fn != MEAS_ACV) { scpi_error(s, SCPI_E_SETTINGS); return; }
        app_math_set(a, MATH_DBM, scpi_match_word(f, "DB"));   /* as the MATH key (issue #28) */
    } else { scpi_error(s, SCPI_E_PARAM); return; }
    a->dirty = true;
}

static void h_calc_state(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, (a->rel || a->math != MATH_OFF) ? "1" : "0"); return; }
    bool on;
    if (!c->argc || !scpi_parse_bool(c->argv[0], &on)) { scpi_error(s, SCPI_E_PARAM); return; }
    if (!on) {
        if (a->rel) app_window_restart(a);    /* issue #70 */
        a->rel = false;
        app_math_set(a, MATH_OFF, false);
    }
}

static void h_null_offset(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) {                                       /* stock: "   0.00" */
        char b[32];
        fmt_fixed(b, sizeof b, a->rel ? a->rel_value : 0.0, 2, 7);
        scpi_reply(s, b);
        return;
    }
    double v;
    if (!c->argc || !scpi_parse_number(c->argv[0], &v)) { scpi_error(s, SCPI_E_PARAM); return; }
    a->rel = true; a->rel_value = v; a->dirty = true;
    app_window_restart(a);                    /* issue #70 */
}

static void h_db_ref(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    /* stock V4.3.0 answers CALC:DB:REF? with the dBm reference impedance,
     * "%05d" ("00050"); the dB reference itself has no query there. */
    if (c->query) { scpi_replyf(s, "%05u", meas_dbm_rref[a->rref_idx]); return; }
    double v;
    if (!c->argc || !scpi_parse_number(c->argv[0], &v) || fabs(v) * 100.0 > APP_DB_REF_MAX_CENTI) {
        scpi_error(s, SCPI_E_PARAM);
        return;
    }
    a->db_ref_centi = (int32_t)mat_lround(v * 100.0);   /* the Utility menu's dB REFERENCE, kept (issue #28) */
    a->dirty = true;
}

static void h_dbm_ref(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_replyf(s, "%05u", meas_dbm_rref[a->rref_idx]); return; }   /* stock: silent */
    double v;
    if (!c->argc || !scpi_parse_number(c->argv[0], &v)) { scpi_error(s, SCPI_E_PARAM); return; }
    for (int i = 0; i < MEAS_NRREF; i++)
        if (fabs(meas_dbm_rref[i] - v) < 0.5) { a->rref_idx = i; a->dirty = true; return; }
    scpi_error(s, SCPI_E_PARAM);
}

static void stat_q(scpi_t *s, const scpi_call_t *c, int which)
{
    app_t *a = APP(s);
    need_query(s, c, true);
    if (!c->query) return;
    /* stock V4.3.0: "%f" ("-0.000109"), "nan" before any reading; COUN? is
     * ours (stock never answers it) */
    bool on = a->math == MATH_STATS;          /* stock: nan unless statistics are on */
    if ((!on || !a->st_n) && which != 3) { scpi_reply(s, "nan"); return; }
    switch (which) {
    case 0: case 1: case 2: {
        char b[40];
        double v = which == 0 ? a->st_min : which == 1 ? a->st_max : a->st_sum / a->st_n;
        fmt_fixed(b, sizeof b, v, 6, -1);
        scpi_reply(s, b);
        break;
    }
    default: scpi_replyf(s, "%lu", (unsigned long)a->st_n); break;
    }
}
static void h_min(scpi_t *s, const scpi_call_t *c)   { stat_q(s, c, 0); }
static void h_max(scpi_t *s, const scpi_call_t *c)   { stat_q(s, c, 1); }
static void h_avg(scpi_t *s, const scpi_call_t *c)   { stat_q(s, c, 2); }
static void h_count(scpi_t *s, const scpi_call_t *c) { stat_q(s, c, 3); }

static void h_clear(scpi_t *s, const scpi_call_t *c)
{
    (void)c;
    app_t *a = APP(s);
    a->st_min = INFINITY; a->st_max = -INFINITY; a->st_sum = 0; a->st_n = 0;
    trace_init(&a->trace);
    a->dirty = true;
}

static void h_beep(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, a->beeper ? "NO" : "OFF"); return; }   /* sic: stock says NO for on */
    bool on;
    if (!c->argc || !scpi_parse_bool(c->argv[0], &on)) { scpi_error(s, SCPI_E_PARAM); return; }
    a->beeper = on;
}

/* Ours (B57): beeper pitch, volume and style, and playing a sound, for
 * setting it up by ear or measuring it on the bench. */
static void h_beep_freq(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_replyf(s, "%u", sound_pitch(&a->snd)); return; }
    double v;
    if (!c->argc || !scpi_parse_number(c->argv[0], &v)) { scpi_error(s, SCPI_E_PARAM); return; }
    if (v < SND_PITCH_MIN || v > SND_PITCH_MAX) { scpi_error(s, SCPI_E_PARAM); return; }
    a->snd.pitch_hz = (uint16_t)mat_lround(v);
    a->dirty = true;
}

static void h_beep_vol(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_replyf(s, "%u", a->snd.volume); return; }
    double v;
    if (!c->argc || !scpi_parse_number(c->argv[0], &v)) { scpi_error(s, SCPI_E_PARAM); return; }
    if (v < SND_VOL_MIN || v > 100) { scpi_error(s, SCPI_E_PARAM); return; }
    a->snd.volume = (uint8_t)mat_lround(v);
    a->dirty = true;
}

static void h_beep_style(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, snd_style_name[a->snd.style]); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    for (int i = 0; i < SND_NSTYLE; i++)
        if (scpi_match_word(c->argv[0], snd_style_name[i])) { sound_style(&a->snd, (snd_style_t)i); a->dirty = true; return; }
    scpi_error(s, SCPI_E_PARAM);
}

/* Envelope settings, any value in range (the menu steps through a list).
 * Setting one makes the style CUSTOM, as the menu does. */
static void beep_env(scpi_t *s, const scpi_call_t *c, int which, int lo, int hi)
{
    app_t *a = APP(s);
    int cur[] = { a->snd.attack_ms, a->snd.release_ms, a->snd.glide_pct, a->snd.click_ms };
    if (c->query) { scpi_replyf(s, "%d", cur[which]); return; }
    double v;
    if (!c->argc || !scpi_parse_number(c->argv[0], &v) || v < lo || v > hi) { scpi_error(s, SCPI_E_PARAM); return; }
    int n = (int)mat_lround(v);
    switch (which) {
    case 0: a->snd.attack_ms = (uint8_t)n; break;
    case 1: a->snd.release_ms = (uint16_t)n; break;
    case 2: a->snd.glide_pct = (int8_t)n; break;
    default: a->snd.click_ms = (uint8_t)n; break;
    }
    if (which < 3) a->snd.style = SND_CUSTOM;
    a->dirty = true;
}
static void h_beep_att(scpi_t *s, const scpi_call_t *c)  { beep_env(s, c, 0, 0, 50); }
static void h_beep_rel(scpi_t *s, const scpi_call_t *c)  { beep_env(s, c, 1, 0, 300); }
static void h_beep_glid(scpi_t *s, const scpi_call_t *c) { beep_env(s, c, 2, -50, 50); }

static void h_beep_patt(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, snd_pat_name[a->snd.pattern]); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    for (int i = 0; i < SND_NPAT; i++)
        if (scpi_match_word(c->argv[0], snd_pat_name[i])) {
            a->snd.pattern = (snd_pat_t)i;
            a->snd.style = SND_CUSTOM;
            a->dirty = true;
            return;
        }
    scpi_error(s, SCPI_E_PARAM);
}
static void h_beep_clic(scpi_t *s, const scpi_call_t *c) { beep_env(s, c, 3, 10, 80); }

static void h_beep_play(scpi_t *s, const scpi_call_t *c)
{
    static const char *const ev[] = { "CLICK", "CONT", "DIODE", "HOLD", "TEST", "ALARM" };
    app_t *a = APP(s);
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    snd_event_t e = SND_TEST;
    if (c->argc) {
        int i = 0;
        while (i < SND_COUNT && !scpi_match_word(c->argv[0], ev[i])) i++;
        if (i == SND_COUNT || i == SND_CONT) { scpi_error(s, SCPI_E_PARAM); return; }
        e = (snd_event_t)i;
    }
    if (!a->beeper) { scpi_error(s, SCPI_E_SETTINGS); return; }
    app_sound(a, e);
}

/* Ours (B45): terminal mode for typing by hand (echo, CR, editing). */
static void h_terminal(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, a->terminal ? "1" : "0"); return; }
    bool on;
    if (!c->argc || !scpi_parse_bool(c->argv[0], &on)) { scpi_error(s, SCPI_E_PARAM); return; }
    a->terminal = on;
    s->terminal = on;
    a->dirty = true;
}

/* Ours (B31, docs/user-calibration.md): the owner's calibration on the
 * current function and range (select it with CONF:<fn> <range>, manual).
 * ZERO and GAIN start a step that averages 16 readings; STAT? reports it. */
static void ucal_start(scpi_t *s, bool gain, double target)
{
    int r = app_ucal_start(APP(s), gain, target);
    if (r) scpi_error(s, SCPI_E_SETTINGS);
}

static void h_ucal_zero(scpi_t *s, const scpi_call_t *c)
{
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    ucal_start(s, false, 0);
}

static void h_ucal_gain(scpi_t *s, const scpi_call_t *c)
{
    double v;
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    if (!c->argc || !scpi_parse_number(c->argv[0], &v)) { scpi_error(s, SCPI_E_PARAM); return; }
    ucal_start(s, true, v);
}

static void h_ucal_stat(scpi_t *s, const scpi_call_t *c)
{
    static const char *const st[] = { "IDLE", "BUSY", "DONE", "ERR" };
    app_t *a = APP(s);
    need_query(s, c, true);
    if (a->cal_job.st == UCAL_JOB_ERR) scpi_replyf(s, "ERR,%d", a->cal_job.err);
    else scpi_reply(s, st[a->cal_job.st]);
}

static void h_ucal(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    need_query(s, c, true);
    int r = a->range[a->fn];
    if (!ucal_applies(a->fn) || r >= UCAL_NRANGE) { scpi_reply(s, "0,0"); return; }
    scpi_replyf(s, "%ld,%ld", (long)a->ucal.slot[a->fn][r].g_ppm, (long)a->ucal.slot[a->fn][r].o_ppm);
}

/* CAL:FACT:LIST? (B32): every factory slot, "DCV 50 mV,1.021573,-14841,OK;..."
 * (function and range, gain, zero as stored, OK or BAD). */
static void h_fcal_list(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    need_query(s, c, true);
    if (!c->query) return;
    const meas_cal_t *cal = a->p->cal;
    if (!cal || !s->write) { scpi_reply(s, "NONE"); return; }
    for (int i = 0; i < app_cal_rows(); i++) {            /* streamed: one slot at a time */
        char l[24], v[40], b[64];
        meas_fn_t fn; int r;
        app_cal_row(a, i, &fn, &r, l, sizeof l, v, sizeof v);
        char c[40];
        fmt_fixed(c, sizeof c, cal->coef[fn][r] / 1e6, 6, -1);
        int k = snprintf(b, sizeof b, "%s%s,%s,%ld,%s", i ? ";" : "", l, c,
                         (long)cal->zero[fn][r],
                         meas_cal_slot_ok(cal, fn, r) ? "OK" : "BAD");
        if (k > 0) s->write(s->ctx, b, (size_t)(k < (int)sizeof b ? k : (int)sizeof b - 1));
    }
    s->write(s->ctx, "\r\n", 2);
}

/* DIAG:RANGE? (issue #32, read-only): the last APP_RLOG_N autorange steps,
 * oldest first, "t=12345,fn=ACV,from=0,to=4,v=6.012E-01,ovl=1,hunt=0;...":
 * ms since power-on, the function, the ranges (0-based), the reading that
 * moved it (SI), an overload, and whether autoranging was hunting. NONE
 * before the first. */
static void h_diag_range(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    need_query(s, c, true);
    if (!c->query) return;
    if (!a->rlog_n || !s->write) { scpi_reply(s, "NONE"); return; }
    unsigned n = a->rlog_n < APP_RLOG_N ? a->rlog_n : APP_RLOG_N;
    for (unsigned i = 0; i < n; i++) {                    /* streamed: one step at a time */
        unsigned j = (unsigned)(a->rlog_n - n + i) % APP_RLOG_N;
        char b[80];
        char e[32];
        fmt_sci(e, sizeof e, (double)a->rlog[j].v, 3, -1);
        int k = snprintf(b, sizeof b, "%st=%lu,fn=%s,from=%u,to=%u,v=%s,ovl=%u,hunt=%u", i ? ";" : "",
                         (unsigned long)a->rlog[j].t, readout_fn_name((meas_fn_t)a->rlog[j].fn),
                         a->rlog[j].from, a->rlog[j].to, e,
                         a->rlog[j].flags & 1u, (a->rlog[j].flags >> 1) & 1u);
        if (k > 0) s->write(s->ctx, b, (size_t)(k < (int)sizeof b ? k : (int)sizeof b - 1));
    }
    s->write(s->ctx, "\r\n", 2);
}

static void h_ucal_list(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    need_query(s, c, true);
    char line[512];
    size_t n = 0;
    line[0] = 0;
    for (int f = 0; f < MEAS_NFUNC; f++)
        for (int r = 0; r < UCAL_NRANGE; r++) {
            const ucal_slot_t *u = &a->ucal.slot[f][r];
            if (!u->g_ppm && !u->o_ppm) continue;
            int k = snprintf(line + n, sizeof line - n, "%s%s/%d:%ld:%ld", n ? ";" : "", fn_name[f], r + 1,
                             (long)u->g_ppm, (long)u->o_ppm);
            if (k < 0 || (size_t)k >= sizeof line - n) break;
            n += (size_t)k;
        }
    scpi_reply(s, n ? line : "NONE");
}

static void h_ucal_clear(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    if (c->argc && scpi_match_word(c->argv[0], "ALL")) ucal_clear_all(&a->ucal);
    else if (c->argc) { scpi_error(s, SCPI_E_PARAM); return; }
    else ucal_clear(&a->ucal, a->fn, a->range[a->fn]);
    if (ucal_save(&a->ucal)) scpi_error(s, SCPI_E_SETTINGS);
    a->dirty = true;
}

static void h_remote(scpi_t *s, const scpi_call_t *c) { (void)c; APP(s)->remote = true;  APP(s)->dirty = true; }
static void h_local(scpi_t *s, const scpi_call_t *c)  { (void)c; APP(s)->remote = false; APP(s)->dirty = true; }

static void h_temp_type(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, a->range[MEAS_TEMP] == 0 ? "KITS90" : a->range[MEAS_TEMP] == 1 ? "PT100" : "PT1000"); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    if (scpi_match_word(c->argv[0], "KITS90")) a->range[MEAS_TEMP] = 0;
    else if (scpi_match_word(c->argv[0], "PT100")) a->range[MEAS_TEMP] = 1;
    else if (scpi_match_word(c->argv[0], "PT1000")) a->range[MEAS_TEMP] = 2;
    else { scpi_error(s, SCPI_E_PARAM); return; }
    if (a->fn == MEAS_TEMP) app_select(a, MEAS_TEMP);
}

static void h_temp_unit(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    static const char *u[] = { "C", "F", "K" };
    if (c->query) { scpi_reply(s, u[a->temp_unit]); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    for (int i = 0; i < 3; i++)
        if (scpi_match_word(c->argv[0], u[i])) { a->temp_unit = (meas_tunit_t)i; a->dirty = true; return; }
    scpi_error(s, SCPI_E_PARAM);
}

/* Ours (B26): the type-K EMF as measured, mV, and the cold junction, C.
 * NaN as 9.91E+37 when there is none (not type K, or no reading yet). */
static void h_tc_emf(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (!c->query) { scpi_error(s, SCPI_E_COMMAND); return; }
    bool ok = a->fn == MEAS_TEMP && a->range[MEAS_TEMP] == 0 && isfinite(a->tc_emf_mv);
    {
        char b[32];
        fmt_sci(b, sizeof b, ok ? a->tc_emf_mv : 9.91E+37, 6, -1);
        scpi_reply(s, b);
    }
}

static void h_tc_cj(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (!c->query) { scpi_error(s, SCPI_E_COMMAND); return; }
    {
        char b[32];
        fmt_sci(b, sizeof b, a->acq.have_cj ? a->acq.t_cj : 9.91E+37, 6, -1);
        scpi_reply(s, b);
    }
}

/* Ours (B27): PT100 lead resistance, ohms, or NULL to take it from the
 * reading now (PT100 selected, the probe leads shorted at the sensor end,
 * so the meter sees only the leads: under 10 ohm). */
static void h_rtd_lead(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) {
        char b[32];
        fmt_fixed(b, sizeof b, a->rtd_lead_mohm / 1000.0, 3, -1);
        scpi_reply(s, b);
        return;
    }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    double v;
    if (scpi_match_word(c->argv[0], "NULL")) {
        if (a->fn != MEAS_TEMP || a->range[MEAS_TEMP] < 1 || !isfinite(a->rtd_ohm) || a->rtd_ohm >= 10.0) {
            scpi_error(s, SCPI_E_SETTINGS);
            return;
        }
        v = a->rtd_ohm < 0 ? 0 : a->rtd_ohm;
    } else if (!scpi_parse_number(c->argv[0], &v) || v < 0 || v > APP_RTD_LEAD_MAX_MOHM / 1000.0) {
        scpi_error(s, SCPI_E_PARAM);
        return;
    }
    a->rtd_lead_mohm = (uint16_t)mat_lround(v * 1000.0);
    a->acq.rtd_lead_ohm = a->rtd_lead_mohm / 1000.0;
    a->dirty = true;
}

static void h_cont_thr(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_replyf(s, "%u", a->cont_threshold); return; }
    double v;
    if (!c->argc || !scpi_parse_number(c->argv[0], &v) || v < 1 || v > 1000) { scpi_error(s, SCPI_E_PARAM); return; }
    a->cont_threshold = (uint16_t)mat_lround(v);
}

/* ---- recording: our LOG subsystem (stock's record commands are not recovered) -- */

static void h_log_start(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, false);
    if (app_rec_start(APP(s))) scpi_error(s, SCPI_E_SETTINGS);
}

static void h_log_stop(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, false);
    app_rec_stop(APP(s));
}

static void h_log_state(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    scpi_reply(s, APP(s)->log.active ? "1" : "0");
}

/* Ours (B35): what a recording does when the log is full. */
static void h_log_full(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, a->rec_roll ? "ROLL" : "STOP"); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    if (a->log.active) { scpi_error(s, SCPI_E_SETTINGS); return; }
    if (scpi_match_word(c->argv[0], "ROLL")) a->rec_roll = true;
    else if (scpi_match_word(c->argv[0], "STOP")) a->rec_roll = false;
    else { scpi_error(s, SCPI_E_PARAM); return; }
    a->dirty = true;
}

static void h_log_points(scpi_t *s, const scpi_call_t *c)
{
    const dlog_t *d = &APP(s)->log;
    need_query(s, c, true);
    scpi_replyf(s, "%lu", (unsigned long)(d->have ? d->count : 0));
}

static void h_log_capacity(scpi_t *s, const scpi_call_t *c)
{
    const dlog_t *d = &APP(s)->log;
    need_query(s, c, true);
    scpi_replyf(s, "%lu", (unsigned long)(d->io ? dlog_capacity(d) : 0));
}

/* LOG:INTerval <seconds | MANual>: the nearest interval the meter offers.
 * The query replies the seconds, or 0 in manual mode. */
static void h_log_interval(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) {
        char b[32];
        fmt_g(b, sizeof b, a->rec_manual ? 0.0 : app_rec_interval_ms[a->rec_int_idx] / 1000.0, 6, 0, -1);
        scpi_reply(s, b);
        return;
    }
    if (a->log.active) { scpi_error(s, SCPI_E_SETTINGS); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    if (scpi_match_word(c->argv[0], "MANual")) { a->rec_manual = true; a->dirty = true; return; }
    double v;
    if (!scpi_parse_number(c->argv[0], &v) || v <= 0) { scpi_error(s, SCPI_E_PARAM); return; }
    int best = 0;
    for (int i = 1; i < APP_NREC_INT; i++)
        if (fabs(app_rec_interval_ms[i] / 1000.0 - v) < fabs(app_rec_interval_ms[best] / 1000.0 - v)) best = i;
    a->rec_int_idx = (uint8_t)best;
    a->rec_manual = false;
    a->dirty = true;
}

static void h_log_func(scpi_t *s, const scpi_call_t *c)
{
    const dlog_t *d = &APP(s)->log;
    need_query(s, c, true);
    if (!d->have || d->fn >= MEAS_NFUNC) { scpi_reply(s, "\"NONE\""); return; }
    if (d->tag & 0x20) { scpi_reply(s, "\"POW\""); return; }   /* B21: a power session */
    scpi_replyf(s, "\"%s\"", fn_name[d->fn]);
}

/* ---- B33: the real-time clock --------------------------------------------- */

static bool three_ints(const scpi_call_t *c, int v[3])
{
    if (c->argc != 3) return false;
    for (int i = 0; i < 3; i++) {
        double d;
        if (!scpi_parse_number(c->argv[i], &d) || d != (int)d) return false;
        v[i] = (int)d;
    }
    return true;
}

/* SYST:DATE y,m,d and SYST:TIME h,m,s (SCPI 1999 forms): each keeps the
 * other half. Queries answer 0,0,0 while the clock is not set. */
static void clock_field(scpi_t *s, const scpi_call_t *c, bool date)
{
    const platform_t *p = APP(s)->p;
    if (!p->clock_now || !p->clock_set) { scpi_error(s, SCPI_E_SETTINGS); return; }
    uint32_t t = p->clock_now();
    clock_civil_t cv = { 2000, 1, 1, 0, 0, 0 };
    if (t) clock_to_civil(t, &cv);
    if (c->query) {
        if (!t) { scpi_reply(s, "0,0,0"); return; }
        if (date) scpi_replyf(s, "%d,%d,%d", cv.year, cv.month, cv.day);
        else scpi_replyf(s, "%d,%d,%d", cv.hour, cv.min, cv.sec);
        return;
    }
    int v[3];
    if (!three_ints(c, v)) { scpi_error(s, SCPI_E_PARAM); return; }
    if (date) { cv.year = v[0]; cv.month = v[1]; cv.day = v[2]; }
    else { cv.hour = v[0]; cv.min = v[1]; cv.sec = v[2]; }
    uint32_t n = clock_from_civil(&cv);
    if (!n) { scpi_error(s, SCPI_E_PARAM); return; }
    p->clock_set(n);
    APP(s)->dirty = true;
}
static void h_sys_date(scpi_t *s, const scpi_call_t *c) { clock_field(s, c, true); }
static void h_sys_time(scpi_t *s, const scpi_call_t *c) { clock_field(s, c, false); }

/* LOG:TIME?: when the session started, ISO 8601, or NONE without a clock. */
static void h_log_time(scpi_t *s, const scpi_call_t *c)
{
    const dlog_t *d = &APP(s)->log;
    need_query(s, c, true);
    if (!d->have || !d->start_time) { scpi_reply(s, "NONE"); return; }
    char b[24];
    clock_fmt(b, sizeof b, d->start_time, 'T');
    scpi_reply(s, b);
}

static void h_log_point(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, false);
    if (!APP(s)->rec_manual || app_rec_point(APP(s))) scpi_error(s, SCPI_E_SETTINGS);
}

/* LOG:DATA? [start[,count]]: one line of comma-separated %E values, streamed
 * so it needs no buffer. Overload reads 1E+9, as in MEAS?. */
static void h_log_data(scpi_t *s, const scpi_call_t *c)
{
    const dlog_t *d = &APP(s)->log;
    need_query(s, c, true);
    uint32_t n = d->have ? d->count : 0;
    double start = 0, count = n;
    if ((c->argc > 0 && (!scpi_parse_number(c->argv[0], &start) || start < 0)) ||
        (c->argc > 1 && (!scpi_parse_number(c->argv[1], &count) || count < 0))) {
        scpi_error(s, SCPI_E_PARAM);
        return;
    }
    uint32_t i0 = start < n ? (uint32_t)start : n;
    uint32_t i1 = count < n - i0 ? i0 + (uint32_t)count : n;
    char buf[20];
    for (uint32_t i = i0; i < i1; i++) {
        float f = 0;
        dlog_get(d, i, &f);
        char e[32];
        fmt_sci(e, sizeof e, isfinite(f) ? (double)f : 1E+9, 6, -1);
        int len = snprintf(buf, sizeof buf, "%s%s", i > i0 ? "," : "", e);
        s->write(s->ctx, buf, (size_t)len);
    }
    s->write(s->ctx, "\r\n", 2);
}

/* INT:RECord?: the log in stock's download format, so OWON's DMMEasyControl
 * and owners' scripts read ours unchanged. Observed on V4.3.0 (11 points):
 *   start:11,DCV,0.0039,VDC,DCV,1.7859,VDC,...,end\r\n
 * one line; per point function, value as displayed, unit. Only DCV/VDC is
 * confirmed; the other names follow the pattern (docs/scpi.md). Our log keeps
 * SI values, so each is formatted on the range that would hold it. */
static void rec_point(char *out, size_t cap, uint8_t fn, uint8_t tag, float f)
{
    char num[24], unit[16], u[16];
    const char *name = app_point_text(fn, tag, f, num, sizeof num, unit, sizeof unit);
    if (!isfinite(f)) { snprintf(out, cap, "%s,overload,", name); return; }
    size_t j = 0;
    for (size_t i = 0; unit[i] && j < sizeof u - 1; i++) if (unit[i] != ' ') u[j++] = unit[i];
    u[j] = 0;
    snprintf(out, cap, "%s,%s,%s,", name, num, u);
}

static void h_int_record(scpi_t *s, const scpi_call_t *c)
{
    const dlog_t *d = &APP(s)->log;
    need_query(s, c, true);
    if (!c->query) return;
    uint32_t n = d->have ? d->count : 0;
    char buf[64];
    int len = snprintf(buf, sizeof buf, "start:%lu,", (unsigned long)n);
    s->write(s->ctx, buf, (size_t)len);
    for (uint32_t i = 0; i < n; i++) {
        float f = 0;
        dlog_get(d, i, &f);
        rec_point(buf, sizeof buf, d->fn < MEAS_NFUNC ? d->fn : 0, d->tag, f);
        s->write(s->ctx, buf, strlen(buf));
    }
    s->write(s->ctx, "end\r\n", 5);
}

/* ---- saved readings (forum #331) ------------------------------------------ */

/* SAVE:DATA?: the saved readings in INT:RECord?'s format, each with its own
 * function and unit. */
static void h_save_data(scpi_t *s, const scpi_call_t *c)
{
    const savelist_t *l = &APP(s)->slist;
    need_query(s, c, true);
    if (!c->query) return;
    uint32_t n = save_count(l);
    char buf[64];
    int len = snprintf(buf, sizeof buf, "start:%lu,", (unsigned long)n);
    s->write(s->ctx, buf, (size_t)len);
    for (uint32_t i = 0; i < n; i++) {
        save_entry_t e;
        if (!save_get(l, i, &e)) break;
        rec_point(buf, sizeof buf, e.fn < MEAS_NFUNC ? e.fn : 0, e.tag, e.value);
        s->write(s->ctx, buf, strlen(buf));
    }
    s->write(s->ctx, "end\r\n", 5);
}

static void h_save_count(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    scpi_replyf(s, "%lu", (unsigned long)save_count(&APP(s)->slist));
}

static void h_save_capacity(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    scpi_replyf(s, "%lu", (unsigned long)(APP(s)->slist.io ? SAVE_CAP : 0));
}

static void h_save_take(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, false);
    if (app_save_point(APP(s)) < 0) scpi_error(s, SCPI_E_SETTINGS);
}

static void h_save_clear(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, false);
    if (save_clear(&APP(s)->slist)) scpi_error(s, SCPI_E_SETTINGS);
    APP(s)->save_sel = 0;
    APP(s)->dirty = true;
}

/* SAVE:TIME? n: when reading n (from 1) was saved, ISO 8601, or NONE. */
static void h_save_time(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    double n;
    save_entry_t e;
    if (!c->argc || !scpi_parse_number(c->argv[0], &n) || n < 1 ||
        !save_get(&APP(s)->slist, (uint32_t)n - 1, &e)) {
        scpi_error(s, SCPI_E_PARAM);
        return;
    }
    if (!e.time) { scpi_reply(s, "NONE"); return; }
    char b[24];
    clock_fmt(b, sizeof b, e.time, 'T');
    scpi_reply(s, b);
}

/* ---- settings by name (B42) ---------------------------------------------- */

/* Separators of the list can't appear inside a field. */
static void sr_clean(char *t)
{
    for (; *t; t++) if (*t == ';' || *t == '|' || *t == '\r' || *t == '\n') *t = ' ';
}

static void h_sett_list(scpi_t *s, const scpi_call_t *c)
{
    static const char type[] = { 'B', 'E', 'I', 'T', 'A' };
    app_t *a = APP(s);
    need_query(s, c, true);
    if (!c->query) return;
    for (int i = 0; i < setreg_count(); i++) {
        const sr_def_t *d = setreg_def(i);
        char text[24], opt[200], b[260];
        setreg_text(a, d, text, sizeof text);
        setreg_options(a, d, opt, sizeof opt);
        sr_clean(text);
        sr_clean(opt);
        int n = snprintf(b, sizeof b, "%s%s|%c|%d|%s|%s", i ? ";" : "", d->name, type[d->type],
                         setreg_get(a, d), text, opt);
        if (n > 0) s->write(s->ctx, b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1);
    }
    s->write(s->ctx, "\r\n", 2);
}

static void h_sett(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    const sr_def_t *d = setreg_find(c->argv[0]);
    if (!d) { scpi_error(s, SCPI_E_PARAM); return; }
    if (c->query) {
        char text[24];
        setreg_text(a, d, text, sizeof text);
        sr_clean(text);
        scpi_replyf(s, "%d,%s", setreg_get(a, d), text);
        return;
    }
    double v = 0;
    if (d->type != SR_ACTION && (c->argc < 2 || !scpi_parse_number(c->argv[1], &v) || v != (int)v)) {
        scpi_error(s, SCPI_E_PARAM);
        return;
    }
    int e = setreg_set(a, d, (int)v);
    if (e) scpi_error(s, e);
}

/* ---- link mode (B42) ------------------------------------------------------- */

static void h_link(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    if (c->query) { scpi_reply(s, a->link ? "1" : "0"); return; }
    bool on;
    if (!c->argc || !scpi_parse_bool(c->argv[0], &on)) { scpi_error(s, SCPI_E_PARAM); return; }
    link_claim(a, on);
}

/* The ESP32 ends each of its queries with this, so the end of its reply is
 * known even when a query in front gets no answer (an error): "MARK <n>". */
static void h_link_mark(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    if (!c->query) return;
    scpi_replyf(s, "MARK %.20s", c->argc ? c->argv[0] : "0");
}

static void h_state(scpi_t *s, const scpi_call_t *c)
{
    need_query(s, c, true);
    if (!c->query) return;
    char t[200];
    link_state_text(APP(s), t, sizeof t);
    scpi_reply(s, t);
}

static void h_key(scpi_t *s, const scpi_call_t *c)
{
    static const struct { const char *n; app_key_t k; } keys[] = {
        { "F1", KEY_F1 }, { "F2", KEY_F2 }, { "F3", KEY_F3 }, { "F4", KEY_F4 }, { "F5", KEY_F5 },
        { "F6", KEY_F6 }, { "V", KEY_V }, { "I", KEY_I }, { "OHM", KEY_OHM }, { "CAP", KEY_CAP },
        { "FREQ", KEY_FREQ }, { "TEMP", KEY_TEMP }, { "UP", KEY_UP }, { "DOWN", KEY_DOWN },
        { "LEFT", KEY_LEFT }, { "RIGHT", KEY_RIGHT }, { "RUNSTOP", KEY_RUNSTOP },
        { "RECORD", KEY_RECORD }, { "UTILITY", KEY_UTILITY }, { "MATH", KEY_MATH }, { "DUAL", KEY_DUAL },
    };
    app_t *a = APP(s);
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    if (!c->argc) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        if (!scpi_match_word(c->argv[0], keys[i].n)) continue;
        a->last_key_at = a->p->millis();
        if (a->dimmed) { a->dimmed = false; app_apply_prefs(a); }
        app_key(a, keys[i].k);
        a->dirty = true;
        return;
    }
    scpi_error(s, SCPI_E_PARAM);
}

static void copy_arg(char *dst, size_t cap, const scpi_call_t *c, int i)
{
    snprintf(dst, cap, "%s", i < c->argc ? c->argv[i] : "");
}

static void h_link_wifi(scpi_t *s, const scpi_call_t *c)
{
    app_t *a = APP(s);
    link_wifi_t *w = &a->wifi;
    if (c->query) { scpi_error(s, SCPI_E_QUERY); return; }
    if (c->argc < 1) { scpi_error(s, SCPI_E_MISSING_PARAM); return; }
    a->link_seen = true;                                  /* a Link is fitted: show the WI-FI rows */
    copy_arg(w->state, sizeof w->state, c, 0);
    copy_arg(w->ssid, sizeof w->ssid, c, 1);
    copy_arg(w->node, sizeof w->node, c, 2);
    copy_arg(w->ip, sizeof w->ip, c, 3);
    double r = 0;
    w->rssi = (int8_t)(c->argc > 4 && scpi_parse_number(c->argv[4], &r) ? r : 0);
    copy_arg(w->ap_ssid, sizeof w->ap_ssid, c, 5);
    copy_arg(w->ap_pass, sizeof w->ap_pass, c, 6);
    a->dirty = true;
}

static const scpi_cmd_t cmds[] = {
    { "*IDN", h_idn }, { "*RST", h_rst }, { "*CLS", h_cls },
    { "SYSTem:ERRor[:NEXT]", h_err },
    { "SYSTem:BEEPer[:STATe]", h_beep }, { "SYSTem:TERMinal", h_terminal },
    { "CALibration:USER:ZERO", h_ucal_zero }, { "CALibration:USER:GAIN", h_ucal_gain },
    { "CALibration:USER:STATe", h_ucal_stat }, { "CALibration:USER", h_ucal },
    { "CALibration:USER:LIST", h_ucal_list }, { "CALibration:USER:CLEar", h_ucal_clear },
    { "CALibration:FACTory:LIST", h_fcal_list },
    { "DIAGnostic:RANGE", h_diag_range },
    { "SYSTem:BEEPer:FREQuency", h_beep_freq }, { "SYSTem:BEEPer:VOLume", h_beep_vol },
    { "SYSTem:BEEPer:STYLe", h_beep_style }, { "SYSTem:BEEPer:PLAY", h_beep_play },
    { "SYSTem:BEEPer:ATTack", h_beep_att }, { "SYSTem:BEEPer:RELease", h_beep_rel },
    { "SYSTem:BEEPer:GLIDe", h_beep_glid }, { "SYSTem:BEEPer:CLICk", h_beep_clic },
    { "SYSTem:BEEPer:PATTern", h_beep_patt },
    { "SYSTem:REMote", h_remote }, { "SYSTem:LOCal", h_local },
    { "SYSTem:LINK", h_link }, { "SYSTem:LINK:WIFI", h_link_wifi }, { "SYSTem:LINK:QR", h_link_qr },
    { "SYSTem:LINK:MARK", h_link_mark },
    { "SYSTem:STATe", h_state }, { "SYSTem:KEY", h_key },
    { "SYSTem:SETTing:LIST", h_sett_list }, { "SYSTem:SETTing", h_sett },
    { "SYSTem:DATE", h_sys_date }, { "SYSTem:TIME", h_sys_time },
    { "MEASure", h_meas }, { "MEASure:SHOW", h_meas_show }, { "MEASure2:SHOW", h_meas2_show },
    { "MEASure:POWer", h_meas_pow }, { "MEASure:ENERgy", h_meas_ener },
    { "MEASure:CHARge", h_meas_char }, { "MEASure:ENERgy:TIME", h_meas_etime },
    { "CALCulate:ENERgy:CLEar", h_ener_clear },
    { "CONFigure:VOLTage[:DC]", h_conf_vdc }, { "CONFigure:VOLTage:AC", h_conf_vac },
    { "CONFigure:CURRent[:DC]", h_conf_idc }, { "CONFigure:CURRent:AC", h_conf_iac },
    { "CONFigure:RESistance", h_conf_res }, { "CONFigure:FRESistance", h_conf_fres },
    { "CONFigure:CONTinuity", h_conf_cont }, { "CONFigure:DIODe", h_conf_diod },
    { "CONFigure:CAPacitance", h_conf_cap },
    { "CONFigure:FREQuency", h_conf_freq }, { "CONFigure:PERiod", h_conf_per },
    { "CONFigure:TEMPerature", h_conf_temp },
    { "FUNCtion", h_func },
    { "RANGE", h_range }, { "AUTO", h_auto }, { "RATE", h_rate },
    { "CALCulate:FUNCtion", h_calc_func }, { "CALCulate:STATe", h_calc_state },
    { "CALCulate:NULL:OFFSet", h_null_offset },
    { "CALCulate:DB:REFerence", h_db_ref }, { "CALCulate:DBM:REFerence", h_dbm_ref },
    { "CALCulate:AVERage:MINimum", h_min }, { "CALCulate:AVERage:MAXimum", h_max },
    { "CALCulate:AVERage:AVERage", h_avg }, { "CALCulate:AVERage:COUNt", h_count },
    { "CALCulate:CLEar", h_clear },
    { "TEMPerature:RTD:TYPe", h_temp_type }, { "TEMPerature:RTD:UNIT", h_temp_unit },
    { "TEMPerature:RTD:LEAD", h_rtd_lead },
    { "CONTinuity:THREshold", h_cont_thr },
    { "TEMPerature:TCouple:EMF", h_tc_emf }, { "TEMPerature:TCouple:CJUNction", h_tc_cj },
    { "LOG:STARt", h_log_start }, { "LOG:STOP", h_log_stop }, { "LOG:STATe", h_log_state },
    { "LOG:FULL", h_log_full },
    { "LOG:POINts", h_log_points }, { "LOG:CAPacity", h_log_capacity },
    { "LOG:INTerval", h_log_interval }, { "LOG:FUNCtion", h_log_func },
    { "LOG:TRIGger", h_log_point }, { "LOG:DATA", h_log_data },
    { "LOG:TIME", h_log_time },
    { "SAVE:DATA", h_save_data }, { "SAVE:COUNt", h_save_count },
    { "SAVE:CAPacity", h_save_capacity }, { "SAVE:TAKE", h_save_take },
    { "SAVE:CLEar", h_save_clear }, { "SAVE:TIME", h_save_time },
    { "INTernal:RECord", h_int_record },
};

static void serial_out(void *ctx, const char *s, size_t n)
{
    app_t *a = ctx;
    if (a->p->serial_write) a->p->serial_write(s, n);
}

void app_scpi_init(app_t *a)
{
    scpi_init(&a->scpi, cmds, (int)(sizeof cmds / sizeof cmds[0]), a, serial_out);
}
