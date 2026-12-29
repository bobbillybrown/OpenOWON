/* The meter application. See app.h and docs/app.md. */
#include "app.h"
#include "clock.h"

#include <math.h>
#include "mathf.h"
#include <stdio.h>
#include <string.h>

#include "readout.h"
#include "fmt.h"

/* Code off the measuring path (keys, setup, saved readings, text for the
 * calibration page) is built for size, as the -Os files are: the image must
 * fit 18 bootloader packs (linker/app.ld). The images are all -Os now, so
 * this matters only to a build at -O2. APP_HOT is the reverse, for the
 * per-band loop in the UI image (scripts/hot-o2.py defines APP_HOT_O2):
 * hashing each band's 19,200 bytes takes 8 cycles a byte at -O2 and 9 at
 * -Os, 34 against 38 ms for a whole frame. */
#if defined(__GNUC__) && !defined(__clang__)
#define APP_COLD __attribute__((optimize("Os")))
#else
#define APP_COLD
#endif
#if defined(__GNUC__) && !defined(__clang__) && defined(APP_HOT_O2)
#define APP_HOT  __attribute__((optimize("O2")))
#else
#define APP_HOT
#endif

const theme_t *const app_themes[APP_NTHEMES] = { &theme_stock, &theme_dark, &theme_amber, &theme_paper,
                                                   &theme_synthwave, &theme_bench, &theme_studio,
                                                   &theme_phosphor };   /* append only: stored by index */
const char *const app_serial_show[APP_NSERIAL] = { "FULL", "LAST 4", "HIDDEN" };   /* issue #19 */
const char *const app_bar_name[APP_NBAR] = { "OFF", "ON", "CENTRE" };               /* issue #38 */
const uint8_t app_span_decim[APP_NSPAN] = { 1, 5, 30 };
const uint32_t app_rec_interval_ms[APP_NREC_INT] = { 15, 200, 1000, 2000, 5000, 10000, 30000, 60000, 300000 };
#define REC_FAST_FRAME_MS 500u          /* B24: a frame every 0.5 s, not per 15 ms sample */
#define REC_FAST_MS 15u                  /* B24: every conversion, the AD1 at R22 0x12 (15.4 ms) */

void app_window_restart(app_t *a)
{
    if (!app_window_ms(a)) return;       /* no window: the 200 ms tick, as before */
    meas_filter_reset(&a->filt);
    a->sample_over = false;
    a->last_update = a->p->millis();
}

uint32_t app_span_seconds(const app_t *a, int i)
{
    uint32_t tick = app_window_ms(a);
    return (uint32_t)TRACE_MAX * (tick ? tick : APP_DISPLAY_MS) * app_span_decim[i] / 1000u;
}

/* Power-on ranges: auto, starting mid-ladder. Our choice. */
static const int8_t start_range[MEAS_NFUNC] = {
    [MEAS_DCV] = 2, [MEAS_ACV] = 1, [MEAS_DCI] = 2, [MEAS_ACI] = 2,
    [MEAS_OHM2] = 1, [MEAS_OHM4] = 1, [MEAS_CAP] = 2, [MEAS_FREQ] = 0,
    [MEAS_TEMP] = 0,
};

static void stats_reset(app_t *a)
{
    a->st_min = INFINITY;
    a->st_max = -INFINITY;
    a->st_sum = 0.0;
    a->st_n = 0;
}

static void graph_reset(app_t *a)
{
    trace_init(&a->trace);
    a->acc_sum = 0.0;
    a->acc_n = 0;
}

/* The nearest range the board offers (platform_t.range_avail), r itself if
 * it is available or the board says nothing. */
static int avail(const app_t *a, meas_fn_t fn, int r)
{
    const platform_t *p = a->p;
    if (!p->range_avail || p->range_avail(fn, r)) return r;
    int n = meas_nranges(fn);
    for (int d = 1; d < n; d++) {
        if (r + d < n && p->range_avail(fn, r + d)) return r + d;
        if (r - d >= 0 && p->range_avail(fn, r - d)) return r - d;
    }
    return r;
}

static int dual_range(const app_t *a);
/* B24: fast recording is for the functions on the high-resolution AD1. */
static bool rec_fast_ok(meas_fn_t fn) { return fn == MEAS_DCV || fn == MEAS_DCI || fn == MEAS_OHM2; }
static bool cal_page_key(app_t *a, app_key_t k);

/* Issue #32: forget the range autoranging last left upwards. */
static void rg_clear(app_t *a)
{
    a->rg_k = a->rg_down_k = -1;
    a->rg_low = a->rg_vlow = a->rg_trips = 0;
}

/* Autoranging is looking for a range: convert fast meanwhile (B10d). */
static void set_hunting(app_t *a, bool on)
{
    a->hunting = on;
    a->hunt_have = false;
    if (!on) a->hunt_from = -1;
    acq_set_fast(&a->acq, on);
}

void app_restart(app_t *a)
{
    a->range[a->fn] = avail(a, a->fn, a->range[a->fn]);
    acq_select(&a->acq, a->fn, a->range[a->fn]);
    if (a->dual && a->power) acq_set_secondary(&a->acq, MEAS_DCV, a->pw_vrange);           /* B21 */
    else if (a->dual && a->dual_fn != MEAS_FREQ) acq_set_secondary(&a->acq, a->dual_fn, dual_range(a));   /* B23 */
    meas_filter_reset(&a->filt);
    a->have = false;
    a->bar_range = -1;                   /* issue #38: the bar's sample was on another range */
    a->tc_emf_mv = NAN;                  /* B26: none until a type-K sample */
    a->rtd_ohm = NAN;
    a->acq.rtd_lead_ohm = a->rtd_lead_mohm / 1000.0;
    set_hunting(a, false);               /* a ranging restart sets it again */
    a->low_run = 0;
    app_window_restart(a);               /* issue #70: VLO/ULO's window starts again */
    a->dirty = true;
}

bool app_fn_avail(const app_t *a, meas_fn_t fn)
{
    return !a->p->fn_avail || a->p->fn_avail(fn);
}

void app_select(app_t *a, meas_fn_t fn)
{
    if (!app_fn_avail(a, fn)) return;           /* not on this board: stay put */
    if (fn != a->fn) {
        if (a->log.active) app_rec_stop(a);     /* a session holds one function */
        app_dual_off(a);                        /* a pair belongs to one function */
        rg_clear(a);                            /* issue #32: the guard belongs to one function */
        a->fn = fn;
        a->rel = false;
        a->ah_holding = false;                  /* a held reading belongs to one function */
        if (a->math == MATH_DBM && fn != MEAS_DCV && fn != MEAS_ACV) a->math = MATH_OFF;
        stats_reset(a);
        graph_reset(a);
    }
    app_restart(a);
}

/* Preferences: what the Utility menu edits. */
static void prefs_defaults(app_t *a)
{
    a->cont_threshold = 50;
    a->diode_th_dv = APP_DIODE_TH_DEF;
    a->beeper = true;
    sound_init(&a->snd);                /* pitch 3 kHz, full volume, classic */
    a->rref_idx = 11;                   /* 600 ohm */
    a->db_ref_centi = 0;                /* dB REFERENCE 0.00 dBm (issue #28) */
    a->backlight_pct = 100;
    a->dim_idx = 0;
    a->theme_idx = 0;
    a->rate = 0;
    a->fixed_digits = true;             /* forum #327 */
    a->hires = false;                   /* issue #24 */
    a->temp_unit = MEAS_DEG_C;
    a->baud_idx = MENU_BAUD_DEFAULT;
    a->span_idx = 0;
    a->rec_int_idx = 2;                 /* 1 s */
    a->rec_manual = false;
    a->batt_gauge = APP_GAUGE_AUTO;     /* issue #1 */
    a->auto_off_idx = 0;                /* B48: never, as before */
    a->low_batt_off = true;             /* B48: an empty cell switches off */
    a->wifi_on = 1;                     /* B42 */
    a->rec_cursor = -1;
    a->rec_step = 1;
}

void app_apply_prefs(app_t *a)
{
    const platform_t *p = a->p;
    a->acq.rtd_lead_ohm = a->rtd_lead_mohm / 1000.0;   /* B27 */
    a->scpi.terminal = a->terminal && !a->link;         /* B45; never echo to the link (B42) */
    if (a->acq.cj_offset_c != a->cj_offset_dc / 10.0) {
        a->acq.cj_offset_c = a->cj_offset_dc / 10.0;    /* B29 */
        a->acq.have_cj = false;                          /* re-measure with it */
    }
    if (a->theme != app_themes[a->theme_idx]) {
        a->theme = app_themes[a->theme_idx];
        a->hash_valid = false;
    }
    if (p->backlight) p->backlight(a->dimmed && a->backlight_pct > APP_DIM_PCT ? APP_DIM_PCT
                                                                             : a->backlight_pct);
    if (p->afe_rate && a->rate_set != a->rate + 1) {   /* B11: only on change */
        a->rate_set = (uint8_t)(a->rate + 1);
        p->afe_rate(app_ad1_rate(a));                     /* VLO, ULO: LOW's rate (issue #70) */
        app_restart(a);                               /* reconfigure at the new speed */
    }
    uint32_t baud = a->link ? LINK_BAUD : menu_baud[a->baud_idx];   /* B42: 115200 while claimed */
    if (p->serial_baud && a->baud_set != baud) {      /* only on change */
        a->baud_set = baud;
        p->serial_baud(a->baud_set);
    }
    a->dirty = true;
}

void app_init(app_t *a, const platform_t *p)
{
    memset(a, 0, sizeof *a);
    a->rel_code = -1;
    a->p = p;
    for (int f = 0; f < MEAS_NFUNC; f++) a->range[f] = start_range[f];
    a->autorange = true;
    a->rg_k = a->rg_down_k = -1;         /* issue #32: no range left upwards yet */
    prefs_defaults(a);
    a->fn = MEAS_DCV;

    /* Power-on settings, if this board persists them.
     *
     * The record grew to 232 bytes and lives in a 256 byte store slot.  A
     * record written by an older firmware is a 128 byte slot, so it is read
     * with the old layout and carried over: the old slots are read first
     * (the newest of them), and the new ones after.  Reading the old layout
     * first matters - the new store's scan can still see an old record that
     * sits on a 256 byte boundary, and that one is not the newest.
     *
     * The new record is applied whatever its length: settings_apply reads
     * each field only if the record is long enough, so a record from a
     * firmware that had fewer settings keeps the ones it has and leaves
     * the rest at their defaults.  That is what lets the record grow
     * again later without a migration: a record one byte shorter is
     * still the newest one, and still wins. */
    if (p->store) {
        uint8_t buf[SETTINGS_MAX_LEN];
        uint16_t ver = 0;
        store_t old;
        if (store_open(&old, p->store, STORE_PAGE0, STORE_PAGE1)) {
            int m = store_load(&old, buf, sizeof buf, &ver);
            if (m > 0) settings_apply(a, buf, (size_t)m, ver);
        }
        store_open_sized(&a->store, p->store, STORE_PAGE0, STORE_PAGE1, SETTINGS_RECORD_SIZE);
        int k = store_load(&a->store, buf, sizeof buf, &ver);
        if (k > 0) settings_apply(a, buf, (size_t)k, ver);
    }
    if (!app_fn_avail(a, a->fn)) a->fn = MEAS_DCV;   /* saved on a board that had it */
    a->saved_len = settings_pack(a, a->saved, sizeof a->saved);
    stats_reset(a);
    graph_reset(a);
    if (p->log_flash) dlog_open(&a->log, p->log_flash, DLOG_BASE, DLOG_NPAGES);
    save_open(&a->slist, p->save_flash);          /* forum #331; NULL: none */
    app_scpi_init(a);
    acq_init(&a->acq);
    ucal_open(&a->ucal, p->ucal_flash);          /* B31 */
    a->acq.ucal = &a->ucal;
    meas_filter_reset(&a->filt);
    hy3131_init(p->afe_bus);
    lcd_init(p->lcd);
    a->last_key_at = a->last_active_at = p->millis();
    pwr_init(&a->pwr);
    a->pwr_left_shown = -1;
    app_apply_prefs(a);
    app_restart(a);
}

/* ---- keys ------------------------------------------------------------------ */

static void set_range(app_t *a, int r)
{
    int lo, hi;                                  /* current: stay on the selected jack */
    readout_range_span(a->fn, a->range[a->fn], &lo, &hi);
    if (r < lo || r > hi) return;
    r = avail(a, a->fn, r);
    rg_clear(a);                                 /* issue #32: a manual range forgets the guard */
    if (r == a->range[a->fn]) return;
    a->range[a->fn] = r;
    app_restart(a);
}

/* Does the board offer the A jack for this current function? (On our
 * meter AC current has only the mA jack's lower ranges, 2026-11-16.) */
bool app_jack_avail(const app_t *a)
{
    return !a->p->range_avail || a->p->range_avail(a->fn, READOUT_CURRENT_A_FIRST);
}

/* Softkeys on the graph screen: F1 span, F2 scale, F5 pause. F3 (view),
 * F4 (clear) and F6 (theme) mean the same on both screens. */
static bool graph_key(app_t *a, app_key_t k)
{
    switch (k) {
    case KEY_F1: a->span_idx = (uint8_t)((a->span_idx + 1) % APP_NSPAN); graph_reset(a); return true;
    case KEY_F2: a->graph_fixed = !a->graph_fixed; return true;
    case KEY_F5: a->graph_paused = !a->graph_paused; return true;
    default:     return false;
    }
}

/* Softkeys on the record screen: F1 start/stop, F2 mode, F3 interval,
 * F4 take a point (manual), F6 back. Settings are fixed while recording. */
static bool record_key(app_t *a, app_key_t k)
{
    switch (k) {
    case KEY_F1:
        if (a->log.active) app_rec_stop(a);
        else app_rec_start(a);
        a->rec_cursor = -1;
        return true;
    case KEY_F2: if (!a->log.active) a->rec_manual = !a->rec_manual; return true;
    case KEY_F3:
        if (!a->log.active) {
            a->rec_int_idx = (uint8_t)((a->rec_int_idx + 1) % APP_NREC_INT);
            if (app_rec_interval_ms[a->rec_int_idx] == REC_FAST_MS && (!rec_fast_ok(a->fn) || a->power))
                a->rec_int_idx = (uint8_t)((a->rec_int_idx + 1) % APP_NREC_INT);   /* not for this function */
        }
        return true;
    case KEY_F4:
        if (a->rec_manual) app_rec_point(a);
        else if (!a->log.active) a->rec_roll = !a->rec_roll;   /* WHEN FULL: STOP / ROLL */
        return true;
    case KEY_F5: a->screen = SCREEN_MEASURE; a->rec_cursor = -1; return true;   /* EXIT */
    case KEY_RECORD:                                     /* on to the saved readings */
        a->screen = SCREEN_SAVED;
        a->rec_cursor = -1;
        a->save_sel = (int16_t)(save_count(&a->slist) ? save_count(&a->slist) - 1 : 0);
        a->save_clear_armed = false;
        return true;
    /* B36: browse the recording. UP/DOWN move a cursor along the plot (they
     * would otherwise change range and end the recording); RANGE switches
     * between fine and coarse steps. */
    case KEY_UP: case KEY_DOWN: {
        int n = a->rec_trace.n;
        if (n < 1) return true;
        int step = a->rec_step ? a->rec_step : 1;
        int c = a->rec_cursor < 0 ? n - 1 : a->rec_cursor + (k == KEY_UP ? step : -step);
        a->rec_cursor = (int16_t)(c < 0 ? 0 : c > n - 1 ? n - 1 : c);
        return true;
    }
    case KEY_LEFT: a->rec_step = a->rec_step == 16 ? 1 : 16; return true;
    default:     return false;
    }
}

/* The SAVED screen (forum #331): F1 SAVE KEY on/off, F2 delete the newest,
 * F3 clear (twice), F5 or RECORD back. UP/DOWN move a row, RANGE a page. */
static bool saved_key(app_t *a, app_key_t k)
{
    int n = (int)save_count(&a->slist), rows = screen_menu_rows();
    bool armed = a->save_clear_armed;
    a->save_clear_armed = false;
    switch (k) {
    case KEY_F1: app_save_point(a); return true;              /* save this reading */
    case KEY_F2: save_delete_last(&a->slist); break;
    case KEY_F3:
        if (!armed) { a->save_clear_armed = n > 0; return true; }
        save_clear(&a->slist);
        break;
    case KEY_F4: return true;
    case KEY_F5: case KEY_RECORD: a->screen = SCREEN_MEASURE; return true;
    case KEY_UP: a->save_sel--; break;
    case KEY_DOWN: a->save_sel++; break;
    case KEY_LEFT: a->save_sel = (int16_t)(a->save_sel + rows >= n ? 0 : a->save_sel + rows); break;
    default: return false;
    }
    n = (int)save_count(&a->slist);
    if (k == KEY_F2) a->save_sel = (int16_t)(n - 1);
    if (a->save_sel > n - 1) a->save_sel = (int16_t)(n - 1);
    if (a->save_sel < 0) a->save_sel = 0;
    return true;
}

/* ---- dual display --------------------------------------------------------------- */

meas_fn_t app_dual_partner(meas_fn_t fn)
{
    switch (fn) {
    case MEAS_ACV: return MEAS_DCV;
    case MEAS_DCV: return MEAS_ACV;
    case MEAS_ACI: return MEAS_DCI;
    case MEAS_DCI: return MEAS_ACI;
    default:       return MEAS_NFUNC;
    }
}

bool app_dual_possible(meas_fn_t fn)
{
    return app_dual_partner(fn) < MEAS_NFUNC;
}

/* The secondary's range: the same full scale on the other side. AC volts'
 * ranges (500 mV .. 750 V) sit one index above DC volts' (50 mV .. 1000 V);
 * current's indices match. */
static int dual_range(const app_t *a)
{
    int r = a->range[a->fn], n2 = meas_nranges(a->dual_fn);
    switch (a->dual_fn) {
    case MEAS_DCV: r = r + 1; break;
    case MEAS_ACV: r = r - 1; break;
    case MEAS_FREQ: return 0;
    default: break;
    }
    return r < 0 ? 0 : r >= n2 ? n2 - 1 : r;
}

bool app_dual_on_fn(app_t *a, meas_fn_t fn2)
{
    bool ac = a->fn == MEAS_ACV || a->fn == MEAS_ACI;
    if (!(fn2 == MEAS_FREQ ? ac : fn2 == app_dual_partner(a->fn) && fn2 < MEAS_NFUNC)) return false;
    if (a->p->fn_avail && !a->p->fn_avail(fn2)) return false;   /* e.g. AC current, not offered */
    a->rel = false;                       /* manual: dual display turns math off */
    a->math = MATH_OFF;
    stats_reset(a);
    a->dual = true;
    a->dual_fn = fn2;
    a->dual_menu = false;
    a->dual_swapped = false;
    a->sec_have = a->sec_over = false;
    acq_set_secondary(&a->acq, fn2, dual_range(a));
    a->dirty = true;
    return true;
}

void app_dual_on(app_t *a) { (void)app_dual_on_fn(a, MEAS_FREQ); }

void app_dual_sec_text(const app_t *a, char *val, size_t vcap, char *unit, size_t ucap)
{
    if (a->dual_fn == MEAS_FREQ) {
        int fc = meas_freq_code(a->sec_value, false);
        if (a->sec_have) readout_value(val, vcap, MEAS_FREQ, fc, a->sec_value, false);
        else snprintf(val, vcap, "-----");
        snprintf(unit, ucap, "%s", readout_unit(MEAS_FREQ, fc, false));
        return;
    }
    int r2 = a->acq.range2;
    if (!a->sec_have) snprintf(val, vcap, "-----");
    else readout_value(val, vcap, a->dual_fn, r2, a->sec_value, a->sec_over);
    snprintf(unit, ucap, "%s", readout_unit(a->dual_fn, r2, false));
}

void app_dual_off(app_t *a)
{
    if (a->dual) acq_set_secondary(&a->acq, MEAS_NFUNC, 0);
    acq_set_secondary_every(&a->acq, 0);
    a->dual = a->dual_menu = a->dual_swapped = a->sec_have = false;
    a->power = false;
    a->dirty = true;
}

/* ---- power and energy (B21) ------------------------------------------------- */

#define PW_V_START 3                      /* 50 V: autoranging comes down from here */

static void power_fit_vrange(app_t *a);

static bool power_possible(const app_t *a)
{
    return a->fn == MEAS_DCI && a->p->vi_avail && a->p->vi_avail(a->range[MEAS_DCI], -1);
}

void app_power_clear(app_t *a)
{
    a->pw_wh = a->pw_ah = 0.0;
    a->pw_ms = 0;
    a->pw_prev_ok = false;
    a->dirty = true;
}

bool app_power_on(app_t *a)
{
    if (!power_possible(a)) return false;
    if (!app_dual_on_fn(a, MEAS_DCV)) {   /* the plumbing of DC/AC dual, with volts */
        a->rel = false;
        a->math = MATH_OFF;
        stats_reset(a);
        a->dual = true;
        a->dual_fn = MEAS_DCV;
        a->dual_menu = a->dual_swapped = false;
        a->sec_have = a->sec_over = false;
    }
    a->power = true;
    a->pw_have = false;
    a->pw_vrange = PW_V_START;
    acq_set_secondary_every(&a->acq, 1);
    acq_set_secondary(&a->acq, MEAS_DCV, a->pw_vrange);
    power_fit_vrange(a);
    app_power_clear(a);
    return true;
}

/* Keep the volts on a range the board can alternate with the current range
 * (on our meter the 50 / 500 mA ranges pair with 50 / 500 mV only: any
 * other volts read moves PA8, which opens the current path). Nearest first. */
static void power_fit_vrange(app_t *a)
{
    const platform_t *p = a->p;
    int ir = a->range[MEAS_DCI], vr = a->pw_vrange;
    if (!p->vi_avail || p->vi_avail(ir, vr)) return;
    for (int d = 1; d < 6; d++) {
        int c[2] = { vr + d, vr - d };
        for (int k = 0; k < 2; k++) {
            if (c[k] < 0 || c[k] > 5 || !p->vi_avail(ir, c[k])) continue;
            a->pw_vrange = c[k];
            a->sec_have = false;
            a->pw_have = false;
            acq_set_secondary(&a->acq, MEAS_DCV, c[k]);
            return;
        }
    }
}

/* A volts sample: range it on its own (a range change discards it), and
 * keep it for the next current sample. */
static void power_volts(app_t *a, const acq_sample_t *s)
{
    int r = a->pw_vrange;
    bool over = s->overrange || readout_overload(MEAS_DCV, r, s->value);
    int nr = readout_autorange(MEAS_DCV, r, s->value, over);
    if (a->p->vi_avail && !a->p->vi_avail(a->range[MEAS_DCI], nr)) nr = r;   /* a pair the board can't alternate */
    if (nr != r) {
        a->pw_vrange = nr;
        acq_set_secondary(&a->acq, MEAS_DCV, nr);
        return;
    }
    a->sec_value = s->value;
    a->sec_over = over || (a->p->vi_avail && !a->p->vi_avail(a->range[MEAS_DCI], r));
    a->sec_have = true;
    a->dirty = true;
}

/* A current sample with a volts reading in hand: power, and the integrals.
 * The trapezoid runs from the previous pair; a gap (ranging) is bridged. */
static void power_current(app_t *a, double amps, bool over)
{
    if (over || !a->sec_have || a->sec_over) { a->pw_have = false; return; }
    uint32_t now = a->p->millis();
    double w = a->sec_value * amps;
    a->pw_w = w;
    a->pw_have = true;
    if (a->pw_prev_ok) {
        uint32_t dt = now - a->pw_prev_at;
        double h = (double)dt / 3600000.0;
        a->pw_wh += 0.5 * (w + a->pw_prev_w) * h;
        a->pw_ah += 0.5 * (amps + a->pw_prev_a) * h;
        a->pw_ms += dt;
    }
    a->pw_prev_ok = true;
    a->pw_prev_w = w;
    a->pw_prev_a = amps;
    a->pw_prev_at = now;
    a->dirty = true;
}

/* DUAL opens the choice of secondary (frequency is the only valid one, as
 * stock); once on, DUAL swaps main and secondary and EXIT (F5, the last of
 * our panel's five softkeys) ends it. */
static bool dual_key(app_t *a, app_key_t k)
{
    if (a->dual_menu) {
        a->dual_menu = false;
        bool ac = a->fn == MEAS_ACV || a->fn == MEAS_ACI;
        if (k == KEY_F1 && ac) { app_dual_on_fn(a, MEAS_FREQ); return true; }
        if (k == KEY_F2) { app_dual_on_fn(a, app_dual_partner(a->fn)); return true; }   /* B23 */
        if (k == KEY_F3 && power_possible(a)) { app_power_on(a); return true; }        /* B21 */
        if (k == KEY_F5 || k == KEY_DUAL) return true;   /* CANCEL */
        return false;                    /* any other key: close the list and act */
    }
    if (k == KEY_DUAL) {
        if (a->dual && !a->power) a->dual_swapped = !a->dual_swapped;
        else if (!a->dual && app_dual_possible(a->fn)) a->dual_menu = true;
        return true;                     /* elsewhere DUAL does nothing, as stock */
    }
    if (!a->dual) return false;
    switch (k) {
    case KEY_F5:   app_dual_off(a); return true;
    case KEY_F1:   case KEY_MATH:        /* REL or math on: dual off, then act */
        app_dual_off(a);
        return false;
    default:       return false;
    }
}

APP_COLD void app_key(app_t *a, app_key_t k)
{
    a->dirty = true;
    if (a->panel_level && panel_key(a, k)) return;   /* the panel owns the keys */
    if (a->menu_open && a->wifi_page && wifi_page_key(a, k)) return;   /* B42 */
    if (a->menu_open && a->cal_page && cal_page_key(a, k)) return;   /* B32 */
    if (a->menu_open && menu_key(a, k)) return;
    if (a->screen == SCREEN_MEASURE && dual_key(a, k)) return;
    if (a->screen == SCREEN_GRAPH && graph_key(a, k)) return;
    if (a->screen == SCREEN_RECORD && record_key(a, k)) return;
    if (a->screen == SCREEN_SAVED && saved_key(a, k)) return;
    switch (k) {
    case KEY_V:    app_select(a, a->fn == MEAS_DCV ? MEAS_ACV : MEAS_DCV); break;
    case KEY_I:    app_select(a, a->fn == MEAS_DCI ? MEAS_ACI : MEAS_DCI); break;
    case KEY_OHM:  /* manual: resistance, continuity, diode share one key */
        app_select(a, (a->fn == MEAS_OHM2 || a->fn == MEAS_OHM4) ? MEAS_CONT
                    : a->fn == MEAS_CONT ? MEAS_DIODE : MEAS_OHM2);
        break;
    case KEY_CAP:  app_select(a, MEAS_CAP); break;
    case KEY_FREQ:
        if (a->fn == MEAS_FREQ) a->period = !a->period;
        app_select(a, MEAS_FREQ);
        break;
    case KEY_TEMP:
        if (a->fn == MEAS_TEMP) a->range[MEAS_TEMP] = (a->range[MEAS_TEMP] + 1) % 3;   /* K, PT100, PT1000 */
        app_select(a, MEAS_TEMP);
        break;

    case KEY_UP:   a->autorange = false; set_range(a, a->range[a->fn] + 1); break;
    case KEY_DOWN: a->autorange = false; set_range(a, a->range[a->fn] - 1); break;
    case KEY_LEFT: /* provisional: the manual's auto/manual key */
    case KEY_F2:   a->autorange = !a->autorange; break;

    case KEY_RUNSTOP:                    /* Run -> Hold -> Auto-hold (B15) -> Run */
        if (!a->hold && !a->autohold) a->hold = true;
        else if (a->hold) { a->hold = false; a->autohold = true; a->ah_holding = false; }
        else { a->autohold = false; a->ah_holding = false; }
        break;
    case KEY_F1:
        if (a->rel) a->rel = false;
        else if (a->have && !a->overload) { a->rel = true; a->rel_value = a->value; }
        app_window_restart(a);
        stats_reset(a);
        break;
    case KEY_F3:     /* VIEW: NUM -> NUM+G -> NUM+H (B58) -> GRAPH -> HISTO (B38) -> NUM */
        if (a->screen == SCREEN_MEASURE && a->mini < 2) a->mini++;
        else if (a->screen == SCREEN_MEASURE) { a->mini = 0; a->screen = SCREEN_GRAPH; a->graph_hist = false; }
        else if (!a->graph_hist) a->graph_hist = true;
        else { a->screen = SCREEN_MEASURE; a->graph_hist = false; a->mini = 0; }
        break;
    case KEY_F4: stats_reset(a); graph_reset(a); if (a->power) app_power_clear(a); break;
    case KEY_F5:
        /* F5 is always "More": the panel framework (docs/ui-panel-framework.md).
         * The function's own page if it has one (the current functions: the
         * mA/A input), else the common page. */
        if (panel_page_for(a) != PANEL_NONE) panel_open(a, panel_page_for(a));
        break;
    case KEY_MATH:   /* off -> STATS -> dBm -> dB -> off; dBm and dB in volts only (issue #28) */
        app_math_set(a, a->math == MATH_OFF ? MATH_STATS : a->math == MATH_STATS || !a->db_mode ? MATH_DBM
                                                         : MATH_OFF, a->math == MATH_DBM);
        break;
    case KEY_RECORD: a->screen = SCREEN_RECORD; break;
    case KEY_UTILITY:
        a->menu_open = true;
        a->menu_armed = false;
        a->hash_valid = false;
        break;
    default:
        break;
    }
}

/* ---- the reading pipeline ---------------------------------------------- */

/* MATH dBm or dB applies: DC or AC volts (issue #28). */
static bool db_on(const app_t *a)
{
    return a->math == MATH_DBM && (a->fn == MEAS_DCV || a->fn == MEAS_ACV);
}

/* REL subtracts from the reading itself. Not in dBm or dB (issue #29): there
 * REL works on the dB figure (db_of), and the volts stay as measured. */
static bool rel_volts(const app_t *a)
{
    return a->rel && !db_on(a);
}

static double displayed(const app_t *a)
{
    return rel_volts(a) ? a->value - a->rel_value : a->value;
}

/* Volts to what MATH shows: dBm into the reference impedance, or dB against
 * the dB reference; with REL on, dB against the level REL was pressed at
 * (rel_value, volts: 0.00 dB there, +6.02 dB at twice the voltage; issue
 * #29). meas_dbm floors the power, so never -inf. */
static double db_of(const app_t *a, double volts)
{
    double rr = meas_dbm_rref[a->rref_idx];
    if (a->rel) return meas_dbm(volts, rr) - meas_dbm(a->rel_value, rr);
    return a->db_mode ? meas_db(volts, rr, a->db_ref_centi) : meas_dbm(volts, rr);
}

static double no_minus_zero(double x)   /* a figure to 0.01: never "-0.00" */
{
    return fabs(x) < 0.005 ? 0.0 : x;
}

void app_math_set(app_t *a, app_math_t m, bool db)
{
    if (m == MATH_DBM && a->fn != MEAS_DCV && a->fn != MEAS_ACV) m = MATH_OFF;
    db = m == MATH_DBM && db;
    if ((m == MATH_DBM) != (a->math == MATH_DBM) || (m == MATH_DBM && db != a->db_mode)) {
        graph_reset(a);                   /* the trace holds volts, dBm or dB */
        if (a->rel) {                     /* issue #29: a REL belongs to the figure it was taken on */
            a->rel = false;
            app_window_restart(a);
        }
    }
    a->math = m;
    a->db_mode = db;
    stats_reset(a);
    a->dirty = true;
}

bool app_measurement(const app_t *a, double *out)
{
    if (!a->have || a->overload) return false;
    int r = a->range[a->fn];
    double v = displayed(a);
    if (a->fn == MEAS_ACV || a->fn == MEAS_ACI || a->fn == MEAS_CAP)
        v = meas_suppress_small(a->fn, r, v, false, rel_volts(a));
    else if (a->fn == MEAS_TEMP)
        v = meas_temp_unit(v, a->temp_unit);
    else if (a->fn == MEAS_FREQ && a->period)
        v = v != 0.0 ? 1.0 / v : 0.0;
    if (db_on(a)) v = db_of(a, v);
    *out = v;
    return true;
}

void app_reset_defaults(app_t *a)
{
    for (int f = 0; f < MEAS_NFUNC; f++) a->range[f] = start_range[f];
    a->autorange = true;
    a->period = false;
    a->rel = false;
    a->hold = false;
    a->math = MATH_OFF;
    a->db_mode = false;
    app_dual_off(a);
    a->screen = SCREEN_MEASURE;
    a->graph_fixed = false;
    a->graph_paused = false;
    a->fn = MEAS_DCV;
    stats_reset(a);
    graph_reset(a);
    app_restart(a);
}

void app_factory_defaults(app_t *a)
{
    prefs_defaults(a);
    app_reset_defaults(a);
    app_apply_prefs(a);
}

/* ---- recording ---------------------------------------------------------------- */

uint8_t app_rec_tag(const app_t *a)
{
    bool dbm = db_on(a);
    return (uint8_t)((a->fn == MEAS_TEMP ? a->temp_unit : 0) |
                     (a->fn == MEAS_FREQ && a->period) << 2 |
                     dbm << 3 | (dbm && (a->db_mode || a->rel)) << 4 |   /* issue #29: REL is dB */
                     (a->fn == MEAS_DCI && a->power) << 5);     /* B21: watts */
}

int app_rec_start(app_t *a)
{
    if (!a->log.io) return -1;
    uint32_t iv = a->rec_manual ? 0 : app_rec_interval_ms[a->rec_int_idx];
    if (iv == REC_FAST_MS && (!rec_fast_ok(a->fn) || a->power))   /* power alternates: not every conversion */
        iv = app_rec_interval_ms[1];                                  /* 200 ms: every reading */
    uint32_t win = app_window_ms(a);
    if (iv && iv != REC_FAST_MS && iv < win) iv = win;   /* issue #70: a point a window, timed as such */
    uint32_t now = a->p->clock_now ? a->p->clock_now() : 0;      /* B33: stamp the session */
    int r = dlog_start_at(&a->log, (uint8_t)a->fn, app_rec_tag(a), iv, a->rec_roll && !a->rec_manual, now);
    if (r) return -1;
    a->rec_next_at = a->p->millis();
    if (iv == REC_FAST_MS && a->p->afe_rate) {   /* B24: the AD1 at 15 ms, every conversion logged */
        a->rec_fast = true;
        a->p->afe_rate(APP_RATE_REC);
        a->rate_set = 0;                         /* SPEED is put back when it stops */
        app_restart(a);
    }
    a->dirty = true;
    return 0;
}

void app_rec_stop(app_t *a)
{
    dlog_stop(&a->log);
    if (a->rec_fast) {
        a->rec_fast = false;
        app_apply_prefs(a);                      /* the SPEED setting's rate again */
    }
    a->dirty = true;
}

int app_rec_point(app_t *a)
{
    if (!a->log.active) return -1;
    /* What the session holds must stay one quantity in one unit. */
    if (a->log.fn != (uint8_t)a->fn || a->log.tag != app_rec_tag(a)) { app_rec_stop(a); return -1; }
    double v;
    float f = app_measurement(a, &v) ? (float)v : DLOG_OVERLOAD;
    if (a->power) f = a->pw_have ? (float)a->pw_w : DLOG_OVERLOAD;   /* B21: the watts (a range change: a gap) */
    a->dirty = true;
    return dlog_append(&a->log, f);
}

/* Autoranging on single samples (backlog B10). In steady state only a clear
 * case acts at once - an overload, or two readings in a row below 80% of the
 * next range down - and everything marginal waits for the averaged display update, so
 * noise near a boundary cannot make the range flap (down needs < 90% of the
 * lower range, up needs > 100% of it). After a range change,
 * every sample decides ("hunting") until one says stay, and that reading is
 * shown immediately instead of at the next 200 ms tick. Returns true if the
 * range changed (the sample belongs to the old range: drop it). */
/* Autoranging moves to range nr and hunts from there, remembering where it
 * came from (an overload after a step down goes back up one). v and over
 * are the reading that moved it, for DIAG:RANGE?. */
static void range_step(app_t *a, int nr, double v, bool over)
{
    int from = a->range[a->fn];
    uint32_t now = a->p->millis();
    unsigned i = a->rlog_n % APP_RLOG_N;  /* DIAG:RANGE? (issue #32) */
    a->rlog[i].t = now;
    a->rlog[i].v = (float)v;
    a->rlog[i].fn = (uint8_t)a->fn;
    a->rlog[i].from = (uint8_t)from;
    a->rlog[i].to = (uint8_t)nr;
    a->rlog[i].flags = (uint8_t)((over ? 1 : 0) | (a->hunting ? 2 : 0));
    a->rlog_n++;
    /* Capacitance: over range is called by time, for an oscillator as slow as
     * the one it was measured on. If the range above then reads a part that
     * the one below holds, in its upper part, this meter's is slower: wait
     * longer, or the two would go on sending it to each other. A 0 on 5 mF
     * may be that as well. Any other way down is another part, or none. */
    if (a->fn == MEAS_CAP) {
        if (nr > from && over && isnan(v) && a->acq.cap_called) { a->cap_over_at = now ? now : 1u; a->cap_over_r = (int8_t)from; }
        else if (nr < from) {
            bool back = a->cap_over_at && now - a->cap_over_at < APP_CAP_BACK_MS;
            if (acq_cap_slope(a->fn, from) && v == 0.0) { if (back && !a->acq.cap_slack) a->acq.cap_slack = 1; }
            else if (!back || !(v >= 0.25 * readout_fullscale(a->fn, a->cap_over_r))) a->acq.cap_slack = 0;
            else if (a->acq.cap_slack < 2) a->acq.cap_slack++;
            a->cap_over_at = 0;
        }
    }
    /* Issue #32: leaving a range upwards, remember it; leaving it again
     * soon after the guard let a step back down onto it is a hunt, and the
     * wait doubles. Arriving on any range restarts the wait: its first
     * readings may still be settling. Not capacitance (its own rules, B60)
     * and not ohms (EEVblog #394): there an overload is nearly always lifted
     * leads, so every lift armed the guard, the next touch waited for a
     * second sample (4 M -> 100 R: 303 ms became 703 ms) and probing parts
     * one after another counted as hunting (a touch up to 1.6 s). Ohms has
     * its own settle check while hunting (two samples 40 ms apart agree)
     * and its own overshoot rule (range_on_sample). */
    bool guarded = a->fn != MEAS_CAP && a->fn != MEAS_OHM2 && a->fn != MEAS_OHM4;
    if (nr > from && guarded) {
        bool again = from == a->rg_down_k && now - a->rg_down_at < APP_RG_TRIP_MS;
        if (again && a->rg_trips < APP_RG_TRIPS_MAX) a->rg_trips++;
        else if (!again && from != a->rg_k) a->rg_trips = 0;
        a->rg_k = (int8_t)from;
        a->rg_at = now;
        a->rg_low = a->rg_vlow = 0;
    } else if (a->rg_k >= 0) a->rg_at = now;
    a->range[a->fn] = nr;
    app_restart(a);
    set_hunting(a, true);
    a->hunt_from = (int8_t)from;
}

/* ---- B32: calibration page ------------------------------------------------ */

int app_cal_rows(void)
{
    int n = 0;
    for (int i = 0; i < MEAS_CAL_NOWNERS; i++) n += meas_cal_nslots(meas_cal_owners[i]);
    return n;
}

bool app_cal_row(const app_t *a, int i, meas_fn_t *fn, int *range,
                 char *label, size_t lcap, char *val, size_t vcap)
{
    for (int k = 0; k < MEAS_CAL_NOWNERS; k++) {
        meas_fn_t f = meas_cal_owners[k];
        int n = meas_cal_nslots(f);
        if (i >= n) { i -= n; continue; }
        const meas_cal_t *c = a->p->cal;
        char rl[16];
        readout_range_label(rl, sizeof rl, f, i);
        snprintf(label, lcap, "%s %s", readout_fn_name(f), rl);
        double g = c ? (c->coef[f][i] / 1e6 - 1.0) * 100.0 : 0.0;
        int n0 = snprintf(val, vcap, "G %+.2f%%  Z %ld", g, c ? (long)c->zero[f][i] : 0L);
        int32_t ug = i < UCAL_NRANGE ? a->ucal.slot[f][i].g_ppm : 0;
        int32_t uo = i < UCAL_NRANGE ? a->ucal.slot[f][i].o_ppm : 0;
        if ((ug || uo) && n0 > 0 && (size_t)n0 < vcap)
            n0 += snprintf(val + n0, vcap - (size_t)n0, "  U %+.3f%%", ug / 1e4);
        if (c && !meas_cal_slot_ok(c, f, i) && n0 > 0 && (size_t)n0 < vcap)
            snprintf(val + n0, vcap - (size_t)n0, "  BAD");
        if (fn) *fn = f;
        if (range) *range = i;
        return true;
    }
    return false;
}

static bool cal_page_key(app_t *a, app_key_t k)
{
    int n = app_cal_rows();
    a->dirty = true;
    switch (k) {
    case KEY_UP: case KEY_F1:   a->cal_sel = (uint8_t)((a->cal_sel + n - 1) % n); return true;
    case KEY_DOWN: case KEY_F2: a->cal_sel = (uint8_t)((a->cal_sel + 1) % n); return true;
    case KEY_LEFT: case KEY_F5: case KEY_UTILITY:                 /* back to the menu */
        a->cal_page = false; a->hash_valid = false; return true;
    default: return true;                                          /* nothing else here */
    }
}

/* Issue #32 (EEVblog #388): autoranging hunted between 500 mV and higher
 * ranges at 0.6 V, the relays clicking for as long as the input stayed.
 * After autoranging leaves range k upwards, going back down onto k or below
 * needs APP_RG_HOLD_MS since that overload and two samples in a row under
 * 90% of k's full scale, even while hunting; until the time is up it may
 * go down as far as k + 1. The time restarts on arriving on each range
 * (the first readings there may still be settling: the RMS sums rise) and
 * doubles for each hunt caught (APP_RG_TRIP_MS). After twice the wait on
 * one range the guard lapses, so ordinary down-steps keep their speed. Two
 * readings under 50% of k forget it (a real drop) until a hunt is caught;
 * a function change, HOLD and manual ranging forget everything.
 * Not capacitance or ohms (range_step, EEVblog #394).
 *
 * rg_down: the guard lets go of k; watch for a hunt (leaving k upwards
 * again soon). */
static void rg_down(app_t *a)
{
    a->rg_down_k = a->rg_k;
    a->rg_down_at = a->p->millis();
    a->rg_k = -1;
    a->rg_low = a->rg_vlow = 0;
}

static void rg_sample(app_t *a, double v, bool over)
{
    if (a->rg_k < 0) return;
    /* Twice the wait on one range: its readings are settled, and the
     * ordinary rules take over (a step back onto k soon is still a hunt). */
    if (a->p->millis() - a->rg_at >= 2u * (APP_RG_HOLD_MS << a->rg_trips)) { rg_down(a); return; }
    double fs = readout_fullscale(a->fn, a->rg_k);
    /* AC under 1% of the range in use means little (issue #71's LOW): it
     * may hold k back, never forget it. */
    bool ac = a->fn == MEAS_ACV || a->fn == MEAS_ACI;
    bool real = !ac || fabs(v) >= 0.01 * readout_fullscale(a->fn, a->range[a->fn]);
    bool low = !over && fabs(v) < 0.9 * fs, vlow = low && real && fabs(v) < 0.5 * fs;
    a->rg_low = low ? (uint8_t)(a->rg_low < 255 ? a->rg_low + 1 : 255) : 0;
    a->rg_vlow = vlow ? (uint8_t)(a->rg_vlow < 255 ? a->rg_vlow + 1 : 255) : 0;
    /* A real drop forgets k at once, unless a hunt has been caught: a slow
     * rise reads low twice too. */
    if (a->rg_vlow >= 2 && !a->rg_trips) rg_down(a);
}

/* Where a step from r towards nr may go under the guard. *wait: the time is
 * up and this is the first sample under 90% of k; stay for the next one. */
static int rg_target(app_t *a, int r, int nr, bool *wait)
{
    *wait = false;
    int k = a->rg_k;
    if (k < 0 || nr >= r || nr > k) return nr;
    if (a->p->millis() - a->rg_at >= (APP_RG_HOLD_MS << a->rg_trips)) {
        if (a->rg_low >= 2) { rg_down(a); return nr; }
        if (a->rg_low == 1) { *wait = true; return r; }
    }
    int c = avail(a, a->fn, k + 1);      /* not onto k yet: as far as the range above it */
    return c > k && c < r ? c : r;
}

static bool range_on_sample(app_t *a, const acq_sample_t *s)
{
    if (!a->autorange || !readout_autoranges(a->fn)) {
        if (a->hunting) set_hunting(a, false);
        rg_clear(a);                      /* issue #32: manual ranging forgets the guard */
        return false;
    }
    /* HOLD freezes the range here too, not only at the display update: on
     * the meter, capacitance with HOLD on climbed 50 nF -> 50 uF on its
     * over-range timeouts behind the frozen display. The acquisition runs
     * on, on this range; ranging resumes from here on release. Not in
     * power mode (B21): the energy integration runs on under HOLD and
     * needs the current on a range that holds it. */
    if (a->hold && !a->power) { rg_clear(a); return false; }
    int r = a->range[a->fn];
    bool over = s->overrange || readout_overload(a->fn, r, s->value);
    /* Ohms settles over a time on its high ranges (on the meter, 2026-11-14:
     * the reading decays from above, tau ~20 ms on 500 kohm). While
     * hunting, act only on a fast sample that agrees with one taken at
     * least 40 ms earlier, within 0.5% plus 0.2% of full scale. A time,
     * not a count of conversions: consecutive 4 ms samples agree while a
     * slow decay is still under way. */
    if (a->hunting && a->fn == MEAS_OHM2) {
        uint32_t now = a->p->millis();
        double fs = readout_fullscale(a->fn, r);
        if (!a->hunt_have) {
            a->hunt_prev = s->value; a->hunt_prev_over = over; a->hunt_prev_at = now; a->hunt_have = true;
            return true;                  /* the first: wait */
        }
        if (now - a->hunt_prev_at < 40u) return true;
        bool agree = over ? a->hunt_prev_over
                   : !a->hunt_prev_over && fabs(s->value - a->hunt_prev) <= 5e-3 * fabs(s->value) + 2e-3 * fs;
        a->hunt_prev = s->value; a->hunt_prev_over = over; a->hunt_prev_at = now;
        if (!agree) return true;          /* still settling: drop it, wait for the next */
    }
    rg_sample(a, s->value, over);
    int nr = avail(a, a->fn, readout_autorange(a->fn, r, s->value, over));
    /* An overload just after a step down means the step overshot (on the
     * meter, touching the probes to 10 kohm: a brief low reading on 50 Mohm
     * sent the hunt to 5 kohm). Go back up one range, not to the top: the
     * top range is the slowest to settle. A real overload still climbs. */
    if (over && a->hunting && a->hunt_from > r) nr = avail(a, a->fn, r + 1);
    /* 0 on 5 / 50 mF is "clipped", not a value: one range down, no jump. */
    if (acq_cap_slope(a->fn, r) && s->value == 0.0 && !over) nr = avail(a, a->fn, r - 1);
    bool wait;
    nr = rg_target(a, r, nr, &wait);      /* issue #32 */
    bool low = nr < r && fabs(s->value) < 0.8 * readout_fullscale(a->fn, r - 1);
    a->low_run = low ? (uint8_t)(a->low_run < 255 ? a->low_run + 1 : 255) : 0;
    /* 5 / 50 mF: a reading takes 3-5.5 s, and 0 means the capacitor clipped
     * AD1 before the fit had its points: too small for this range, now. */
    bool clear = over || a->low_run >= 2 || (acq_cap_slope(a->fn, r) && s->value == 0.0);
    if (nr != r && (a->hunting || clear)) {
        range_step(a, nr, s->value, over);
        return true;
    }
    if (wait && a->hunting) return true;  /* issue #32: one more low sample, then down */
    if (a->fn == MEAS_CAP && nr == r && !over) a->cap_over_at = 0;   /* the part is this range's: it was over range below */
    if (a->hunting) {                    /* this range holds: measure at full resolution */
        set_hunting(a, false);
        a->show_now = true;
    }
    return false;
}


int app_ucal_start(app_t *a, bool gain, double target)
{
    if (a->cal_job.st == UCAL_JOB_BUSY) return -8;
    if (!ucal_applies(a->fn)) return -1;
    if (a->autorange && readout_autoranges(a->fn)) return -7;
    a->cal_job.st = UCAL_JOB_BUSY;
    a->cal_job.gain = gain;
    a->cal_job.fn = a->fn;
    a->cal_job.range = a->range[a->fn];
    a->cal_job.target = target;
    a->cal_job.sum = 0;
    a->cal_job.n = 0;
    a->cal_job.err = 0;
    meas_filter_reset(&a->filt);
    return 0;
}

/* B31: one user-calibration step, fed uncorrected readings. Moving off the
 * function or range abandons it (-5); a store failure is -6. */
static void cal_job_sample(app_t *a, const acq_sample_t *s)
{
    if (a->cal_job.st != UCAL_JOB_BUSY || s->secondary) return;
    if (a->fn != a->cal_job.fn || a->range[a->fn] != a->cal_job.range) {
        a->cal_job.st = UCAL_JOB_ERR;
        a->cal_job.err = -5;
        return;
    }
    a->cal_job.sum += s->raw;
    if (++a->cal_job.n < APP_UCAL_N) return;
    double raw = a->cal_job.sum / a->cal_job.n;
    int r = a->cal_job.gain ? ucal_gain(&a->ucal, a->cal_job.fn, a->cal_job.range, raw, a->cal_job.target)
                            : ucal_zero(&a->ucal, a->cal_job.fn, a->cal_job.range, raw);
    if (r == 0 && ucal_save(&a->ucal)) r = -6;
    a->cal_job.st = r ? UCAL_JOB_ERR : UCAL_JOB_DONE;
    a->cal_job.err = r;
    a->dirty = true;
    app_sound(a, r ? SND_ALARM : SND_HOLD);
}

/* The continuity beeper follows each sample, not the display rate; also
 * called on samples read between bands of a frame, so a touch or a lift is
 * heard within a conversion or two even while the screen is drawn
 * (issue #2). */
static void sound_out(app_t *a, uint32_t now);
static void cont_beeper(app_t *a, const acq_sample_t *s)
{
    bool want = a->beeper && a->fn == MEAS_CONT && s->value < a->cont_threshold;
    if (want != a->beeping) sound_gate(&a->snd, want, a->p->millis());
    a->beeping = want;
}

static void sample(app_t *a, const acq_sample_t *s)
{
    a->samples++;
    cal_job_sample(a, s);
    link_sample(a, s);                    /* B42: the stream, every conversion */
    if (s->secondary && a->power) { power_volts(a, s); return; }   /* B21 */
    if (s->secondary) {                   /* dual display: the second reading */
        a->sec_value = s->value;
        a->sec_over = a->dual_fn != MEAS_FREQ &&
                      (s->overrange || readout_overload(a->dual_fn, a->acq.range2, s->value));
        a->sec_have = true;
        a->dirty = true;
        return;
    }
    acq_sample_t fixed;
    if (a->power && a->p->vi_leak && a->sec_have && !a->sec_over) {   /* B21: the V jack's share */
        fixed = *s;
        fixed.value -= a->p->vi_leak(a->range[MEAS_DCI], a->sec_value);
        s = &fixed;
    }
    if (range_on_sample(a, s)) {
        if (a->power) { a->pw_have = false; power_fit_vrange(a); }
        return;
    }
    if (a->power) power_fit_vrange(a);        /* a manual range change */
    if (a->power) power_current(a, s->value, s->overrange || readout_overload(MEAS_DCI, a->range[MEAS_DCI], s->value));
    if (a->rec_fast && a->log.active && !a->hunting) {   /* B24: every conversion */
        if (a->log.fn != (uint8_t)a->fn || a->log.tag != app_rec_tag(a)) app_rec_stop(a);
        else {
            bool over = s->overrange || readout_overload(a->fn, a->range[a->fn], s->value);
            if (dlog_append(&a->log, over ? DLOG_OVERLOAD : (float)s->value)) app_rec_stop(a);
            a->dirty = true;
        }
    }
    double step = meas_step_threshold(a->fn, a->range[a->fn]);
    if (a->fn == MEAS_TEMP || a->fn == MEAS_FREQ) step = INFINITY;
    /* Issue #70: at VLO and ULO an overloaded conversion starts a new window
     * and is shown at once; the reading after it averages none of it. */
    if (app_window_ms(a) && (s->overrange || readout_overload(a->fn, a->range[a->fn], s->value))) {
        meas_filter_reset(&a->filt);
        a->show_now = true;
    }
    /* Issue #77: AC's first reading after a restart is shown at once (its
     * coupling discards have already cost ~1 s); the windows follow it. */
    if (!a->have && (a->fn == MEAS_ACV || a->fn == MEAS_ACI) && app_window_ms(a)) a->show_now = true;
    /* Issue #38: the bar takes every conversion, whatever SPEED averages
     * for the digits. Continuity's bar keeps the display tick: its samples
     * drive the beeper, and stay as quick as they were. */
    a->bar_val = s->value;
    a->bar_over = s->overrange || readout_overload(a->fn, a->range[a->fn], s->value);
    a->bar_range = (int8_t)a->range[a->fn];
    if (a->bargraph && a->have && a->fn != MEAS_CONT && !a->menu_open && a->screen == SCREEN_MEASURE)
        a->dirty = true;              /* app_render: the bar alone */
    bool was_pinned = a->filt.pinned;
    meas_filter_push(&a->filt, s->value, step);
    /* A step bigger than 10% of full scale restarts the average (stock); show
     * it now rather than at the next tick, so big changes appear within one
     * conversion. */
    if (a->filt.pinned && !was_pinned) a->show_now = true;
    a->aux = s->aux;
    a->tc_emf_mv = s->emf_mv;
    a->rtd_ohm = s->rtd_ohm;

    cont_beeper(a, s);
    /* Diode: one short beep when a good junction appears, not a tone for as
     * long as it stays connected. It re-arms once the leads open again. */
    bool junction = a->fn == MEAS_DIODE && !s->overrange &&
                    s->value <= a->diode_th_dv / 10.0 && s->value >= 0.0;
    if (junction && !a->junction) app_sound(a, SND_DIODE);
    a->junction = junction;
    if (s->overrange) a->sample_over = true;
}

void app_sound(app_t *a, snd_event_t e)
{
    if (a->beeper) sound_play(&a->snd, e, a->p->millis());
}

/* Drive the beeper from the sound module: tone when the board has it,
 * plain on/off otherwise. */
static void sound_out(app_t *a, uint32_t now)
{
    uint16_t hz;
    uint8_t level;
    if (!sound_tick(&a->snd, now, &hz, &level)) return;
    if (a->p->tone) a->p->tone(hz, level);
    else if (a->p->beep) a->p->beep(level > 0);
}

/* Auto-hold (B15), on each fresh reading: once it has held within tolerance
 * for APP_AH_STABLE_N readings and is a real measurement (not open, not
 * idle leads), freeze the display on it and beep. The hold stays when the
 * probes come off; a new stable reading that differs replaces it. Only the
 * display holds: graph, statistics, recording and SCPI stay live. */
static void autohold(app_t *a, double mean, bool over, int r)
{
    a->ah_trig = false;                   /* PR #79: set only by the reading that takes a hold */
    if (!a->autohold || a->fn == MEAS_CONT) { a->ah_holding = false; return; }
    double fs = readout_fullscale(a->fn, r);
    double counts = fs > 0 ? fs / 50000.0 : 0.0;
    bool cap = a->fn == MEAS_CAP;
    double tol = mat_fmax(fabs(mean) * (cap ? APP_AH_CAP_TOL_FRAC : APP_AH_TOL_FRAC), APP_AH_TOL_COUNTS * counts);
    bool steady = !over && fabs(mean - a->ah_prev) <= tol;
    a->ah_prev = mean;
    a->ah_stable = steady ? (uint8_t)(a->ah_stable < 255 ? a->ah_stable + 1 : 255) : 0;
    bool real = !over && (fs <= 0 || fabs(mean) >= APP_AH_MIN_FRAC * fs);
    /* VLO / ULO (issue #70): each reading is already a second or two of
     * conversions; two in a row in tolerance hold within ~3 s / ~6 s */
    uint8_t need = app_window_ms(a) ? APP_AH_STABLE_SLOW_N : APP_AH_STABLE_N;
    if (!real) a->ah_away = true;         /* probes off (or overload) since the hold */
    if (a->ah_stable < need || !real) return;
    /* Once the reading has gone away, the next steady one is a new point
     * even if it is close to the held one (PR #79); a held reading that
     * only wavered and settled back is still the same one. */
    if (a->ah_holding && !a->ah_away) {
        double held = a->ah_value;
        double nf = cap ? APP_AH_CAP_NEW_FRAC : APP_AH_NEW_FRAC;
        if (a->ah_range == r && fabs(mean - held) <= mat_fmax(fabs(held) * nf, 50 * counts)) return;
    }
    a->ah_holding = true;
    a->ah_away = false;
    a->ah_trig = true;                    /* the status blinks green for this reading */
    a->ah_value = mean;
    a->ah_range = r;
    app_sound(a, SND_HOLD);
}

/* B19: the 10 A input's duty. Above APP_HIGH_A on the A jack for
 * APP_HIGH_A_ON_MS: warn under the reading and beep the warning every second
 * until the current drops; then ask for APP_HIGH_A_REST_MS of rest. */
static void high_current(app_t *a, double amps, bool over, uint32_t now)
{
    bool a_jack = (a->fn == MEAS_DCI || a->fn == MEAS_ACI) &&
                  a->range[a->fn] >= READOUT_CURRENT_A_FIRST;
    bool high = a_jack && (over || fabs(amps) >= APP_HIGH_A);
    if (high && !a->high_a) a->high_a_since = now;
    if (!high && a->high_a) {
        a->high_a_off_at = now;
        if (now - a->high_a_since >= APP_HIGH_A_ON_MS) a->high_a_rest = true;
    }
    a->high_a = high;
    if (a->high_a_rest && !high && now - a->high_a_off_at >= APP_HIGH_A_REST_MS) a->high_a_rest = false;
    if (high && now - a->high_a_since >= APP_HIGH_A_ON_MS && now - a->high_a_beep_at >= APP_HIGH_A_BEEP_MS) {
        a->high_a_beep_at = now;
        app_sound(a, SND_ALARM);
    }
}

static void update(app_t *a)
{
    double mean;
    if (!meas_filter_take(&a->filt, &mean)) return;
    int r = a->range[a->fn];
    bool over = a->sample_over || readout_overload(a->fn, r, mean);
    a->sample_over = false;

    if (a->hold) return;                 /* HOLD freezes ranging too: nothing restarts */
    if (a->autorange && readout_autoranges(a->fn)) {
        bool wait;
        int nr = rg_target(a, r, avail(a, a->fn, readout_autorange(a->fn, r, mean, over)), &wait);
        if (nr != r) { range_step(a, nr, mean, over); return; }
    }

    a->value = mean;
    a->overload = over;
    a->have = true;
    a->dirty = true;
    autohold(a, mean, over, r);
    high_current(a, mean, over, a->p->millis());

    if (!over) {
        double v = displayed(a);
        bool low = false;                /* issue #71: AC below 1% shows LOW; STATS skip it */
        if ((a->fn == MEAS_ACV || a->fn == MEAS_ACI || a->fn == MEAS_CAP) &&
            meas_below_floor(a->fn, r, v, false, rel_volts(a))) {
            v = 0.0;                     /* stock's suppression: the graph draws 0 */
            low = a->fn != MEAS_CAP;
        }
        if (!low) {
            if (v < a->st_min) a->st_min = v;
            if (v > a->st_max) a->st_max = v;
            a->st_sum += v;
            a->st_n++;
        }
        if (db_on(a)) v = db_of(a, v);   /* issue #28: the graph in dBm or dB, as shown */
        if (a->power) {                  /* B21: the graph follows the power */
            if (!a->pw_have) goto traced;
            v = a->pw_w;
        }
        if (!a->graph_paused) {
            a->acc_sum += v;
            if (++a->acc_n >= app_span_decim[a->span_idx]) {
                trace_push(&a->trace, (float)(a->acc_sum / a->acc_n));
                a->acc_sum = 0.0;
                a->acc_n = 0;
            }
        }
    }
traced:;

    /* Timed recording: one point per interval, from fresh readings only
     * (none while HOLD is on). Overloads are logged as such. */
    uint32_t now = a->p->millis();
    if (a->log.active && !a->rec_manual && !a->rec_fast && (int32_t)(now - a->rec_next_at) >= 0) {
        uint32_t iv = a->log.interval_ms;         /* the session's: VLO/ULO may lengthen it */
        a->rec_next_at += iv;
        if ((int32_t)(now - a->rec_next_at) >= 0) a->rec_next_at = now + iv;   /* fell behind */
        app_rec_point(a);
    }
}

/* Save power-on settings once they have been stable for a while; `now_too`
 * saves a change at once (B48: before switching off). */
static void persist_ex(app_t *a, uint32_t now, bool now_too)
{
    if (!a->p->store) return;
    uint8_t cur[SETTINGS_MAX_LEN];
    size_t n = settings_pack(a, cur, sizeof cur);
    bool differs = n != a->saved_len || memcmp(cur, a->saved, n) != 0;
    if (!differs) { a->save_pending = false; return; }
    if (!now_too) {
        if (!a->save_pending) { a->save_pending = true; a->changed_at = now; return; }
        if (now - a->changed_at < SETTINGS_SAVE_DELAY_MS) return;
    }
    if (store_save(&a->store, cur, n, SETTINGS_VERSION) == 0) {
        memcpy(a->saved, cur, n);
        a->saved_len = n;
        a->saves++;
    }
    a->save_pending = false;
}

static void persist(app_t *a, uint32_t now) { persist_ex(a, now, false); }

/* B48: idle and empty-cell power-off, and POWER OFF (power.h). */
static void power_step(app_t *a, uint32_t now)
{
    const platform_t *p = a->p;
    int mv = p->power_off && p->battery_mv && app_cell_known(a) ? p->battery_mv() : -1;
    if (mv >= 0 && app_battery_none(a, mv)) mv = -1;              /* no cell: nothing to run flat */
    pwr_in_t in = {
        .now = now, .idle_ms = now - a->last_active_at, .busy = a->log.active,
        .auto_min = pwr_auto_min[a->auto_off_idx % PWR_NAUTO], .low_batt_on = a->low_batt_off,
        .batt_mv = mv, .can = p->power_off != NULL,
    };
    pwr_state_t was = a->pwr.st;
    pwr_act_t act = pwr_step(&a->pwr, &in);
    if (a->pwr.st != was) {
        a->dirty = true;
        if (a->pwr.st == PWR_WARN_IDLE || a->pwr.st == PWR_WARN_BATT) {
            if (a->dimmed) { a->dimmed = false; app_apply_prefs(a); }   /* show it */
            app_sound(a, SND_ALARM);
        }
    }
    int left = pwr_warn_left_s(&a->pwr, now);
    if (left != a->pwr_left_shown) { a->pwr_left_shown = (int8_t)left; a->dirty = true; }
    if (act == PWR_ACT_OFF) {
        if (a->log.active) app_rec_stop(a);           /* the session ends cleanly */
        persist_ex(a, now, true);                     /* settings as they are now */
        a->pwr_off_due = true;                        /* once "POWERING OFF" is on screen */
        a->dirty = true;
    } else if (act == PWR_ACT_RELEASE) {
        p->power_off(false);                          /* still running: let go, carry on */
        a->pwr_note_until = now + 5000u;
        a->dirty = true;
    }
    if (a->pwr.st == PWR_FAILED && a->pwr_note_until && (int32_t)(now - a->pwr_note_until) >= 0) {
        a->pwr_note_until = 0;
        a->dirty = true;
    }
}

void app_step(app_t *a)
{
    const platform_t *p = a->p;
    app_key_t k;
    uint32_t now = p->millis();
    bool keyed = a->nkeyq > 0;
    for (;;) {
        if (a->nkeyq) {                   /* scanned while a frame was drawn */
            k = a->keyq[0];
            for (uint8_t i = 1; i < a->nkeyq; i++) a->keyq[i - 1] = a->keyq[i];
            a->nkeyq--;
        } else if (!p->key_poll || (k = p->key_poll()) == KEY_NONE) break;
        keyed = true;
        a->last_key_at = a->last_active_at = now;
        app_sound(a, SND_CLICK);          /* the click, on every press, as stock */
        if (a->pwr.st == PWR_WARN_IDLE || a->pwr.st == PWR_WARN_BATT || a->pwr.st == PWR_GOING) {
            pwr_activity(&a->pwr, now, true);   /* B48: the key only keeps it on */
            a->dirty = true;
            continue;
        }
        if (a->dimmed) {                  /* the first key only wakes the panel */
            a->dimmed = false;
            app_apply_prefs(a);
            continue;
        }
        if (a->remote) {                  /* panel locked; RUN/STOP returns to local */
            if (k == KEY_RUNSTOP) { a->remote = false; a->dirty = true; }
            continue;
        }
        app_key(a, k);
    }
    sound_out(a, p->millis());
    if (p->serial_read) {
        char rx[64];
        size_t n;
        while ((n = p->serial_read(rx, sizeof rx)) > 0) {
            a->last_active_at = p->millis();            /* B48: a program is using it */
            pwr_activity(&a->pwr, a->last_active_at, false);
            scpi_input(&a->scpi, rx, n);
        }
    }

    acq_sample_t s;
    if (a->npend) {                       /* read while the last frame was drawn */
        uint8_t n = a->npend;
        a->npend = 0;
        for (uint8_t i = 0; i < n; i++) {
            sample(a, &a->pend[i]);
            if (a->acq.st == ACQ_IDLE) break;   /* reconfigured: the rest are stale */
        }
    } else if (acq_poll(&a->acq, p, &s)) sample(a, &s);

    now = p->millis();
    power_step(a, now);
    uint32_t dim_ms = menu_dim_s[a->dim_idx] * 1000u;
    bool warned = a->pwr.st == PWR_WARN_IDLE || a->pwr.st == PWR_WARN_BATT || a->pwr.st == PWR_GOING;
    if (dim_ms && !a->dimmed && !warned && now - a->last_key_at >= dim_ms) {   /* B48: not over a warning */
        a->dimmed = true;
        app_apply_prefs(a);
    }
    uint32_t tick = app_window_ms(a);    /* issue #70: VLO / ULO average a whole window */
    if (a->show_now || now - a->last_update >= (tick ? tick : APP_DISPLAY_MS)) {
        a->show_now = false;
        a->last_update = now;
        update(a);
    }
    sound_out(a, p->millis());
    persist(a, now);
    /* Recording every 15 ms makes every sample a change; a frame costs
     * ~150 ms on the meter, so pace them, except straight after a key. */
    if (a->dirty && a->rec_fast && !keyed && now - a->last_frame_at < REC_FAST_FRAME_MS) return;
    link_step(a);
    if (a->dirty) {
        app_build_view(a);
        link_display(a);
        app_render(a);
        a->dirty = false;
        a->last_frame_at = p->millis();
    }
    if (a->pwr_off_due) {                 /* B48: "POWERING OFF" is on the panel */
        a->pwr_off_due = false;
        p->power_off(true);
    }
}

/* ---- view -------------------------------------------------------------------- */

/* Six significant digits, trailing zeros kept ("%#.6g": 9.99860, not 9.9986),
 * so a line of these keeps its width, and its font size, from one reading to
 * the next (issue #69, forum #361). */
static void fmt_si(char *out, size_t cap, double v)
{
    static const char *pfx[] = { "n", "u", "m", "", "k", "M" };
    if (cap == 0) return;
    double av = fabs(v);
    int i = av == 0 ? 3 : av < 1e-6 ? 0 : av < 1e-3 ? 1 : av < 1 ? 2 : av < 1e3 ? 3 : av < 1e6 ? 4 : 5;
    static const double mul[] = { 1e9, 1e6, 1e3, 1, 1e-3, 1e-6 };
    char num[20];
    if (cap < 2) { if (cap) out[0] = 0; return; }
    fmt_g(num, sizeof num, v * mul[i], 6, 1, -1);      /* 5.5 digits, the zeros kept */
    size_t k = strlen(num);
    if (k + 2 > cap) k = cap - 2;
    memcpy(out, num, k);
    out[k] = pfx[i][0];              /* the prefix is one letter or none */
    out[k + 1] = 0;
}

/* B21: five significant digits with an m / k prefix on `base`: "451.20" "mW". */
static void si5(double x, const char *base, char *val, size_t vc, char *unit, size_t uc)
{
    double ax = fabs(x);
    const char *p = "";
    if (ax >= 1000.0) { x /= 1000.0; p = "k"; }
    else if (ax < 1.0 && ax > 0.0) { x *= 1000.0; p = "m"; }
    double m = fabs(x);
    int dec = m >= 1000.0 ? 1 : m >= 100.0 ? 2 : m >= 10.0 ? 3 : 4;
    snprintf(val, vc, "%.*f", dec, x);
    snprintf(unit, uc, "%s%s", p, base);
}

static void key(app_view_t *v, int i, const char *label, const char *value)
{
    snprintf(v->key_label[i], sizeof v->key_label[i], "%s", label ? label : "");
    snprintf(v->key_value[i], sizeof v->key_value[i], "%s", value ? value : "");
}

static void fmt_interval(char *out, size_t cap, uint32_t ms)
{
    if (ms < 1000) snprintf(out, cap, "%lu ms", (unsigned long)ms);
    else if (ms < 60000) snprintf(out, cap, "%lu s", (unsigned long)(ms / 1000));
    else snprintf(out, cap, "%lu min", (unsigned long)(ms / 60000));
}

static void render_gap(app_t *a, bool in_reading);

/* The recorded session, resampled to the trace: each point is the mean of
 * its share of the log, skipping overloads. Rebuilt only when it grows.
 * Reading a long log takes longer than a fast recording's conversion, so
 * the front end is polled on the way. */
static void rec_trace_build(app_t *a)
{
    const dlog_t *d = &a->log;
    if (a->rec_trace_count == d->count && a->rec_trace_session == d->session) return;
    a->rec_trace_count = d->count;
    a->rec_trace_session = d->session;
    trace_init(&a->rec_trace);
    uint32_t n = d->have ? d->count : 0, buckets = n < TRACE_MAX ? n : TRACE_MAX;
    for (uint32_t b = 0; b < buckets; b++) {
        uint32_t i0 = (uint32_t)((uint64_t)b * n / buckets), i1 = (uint32_t)((uint64_t)(b + 1) * n / buckets);
        double sum = 0;
        uint32_t k = 0;
        if (b % 16u == 0) render_gap(a, false);
        for (uint32_t i = i0; i < i1; i++) {
            float f;
            if (dlog_get(d, i, &f) && isfinite(f)) { sum += f; k++; }
        }
        if (k) trace_push(&a->rec_trace, (float)(sum / k));
    }
}

/* Base unit of what a session logged (values are SI). */
static const char *rec_unit(uint8_t fn, uint8_t tag)
{
    static const char *const base[MEAS_NFUNC] = {
        "V DC", "V AC", "A DC", "A AC", "\xCE\xA9", "\xCE\xA9", "\xCE\xA9", "V", "F", "Hz", "C",
    };
    static const char *const tunits[] = { "\xC2\xB0" "C", "\xC2\xB0" "F", "K" };   /* shown, not SCPI */
    if (fn >= MEAS_NFUNC) return "";
    if (tag & 0x20) return "W";
    if (tag & 0x10) return "dB";
    if (tag & 0x08) return "dBm";
    if (fn == MEAS_FREQ && (tag & 0x04)) return "s";
    if (fn == MEAS_TEMP) return tunits[(tag & 3) % 3];
    return base[fn];
}

/* ---- saved readings (forum #331) and logged points as text ------------------ */

/* Stock's function names in INT:RECord? (observed on V4.3.0: DCV/VDC; the
 * others follow the pattern, docs/scpi.md). Our logs keep SI values, so each
 * is formatted on the range that would hold it. */
static const char *const rec_fn[MEAS_NFUNC] = {
    "DCV", "ACV", "DCI", "ACI", "RES", "RES", "CONT", "DIOD", "CAP", "FREQ", "TEMP",
};

const char *app_point_text(uint8_t fn, uint8_t tag, float f, char *num, size_t ncap,
                           char *unit, size_t ucap)
{
    if (fn >= MEAS_NFUNC) fn = 0;
    const char *name = (tag & 0x20) ? "POW" : rec_fn[fn];
    double v = f;
    unit[0] = 0;
    if (!isfinite(f)) { snprintf(num, ncap, "OVERLOAD"); return name; }
    if (tag & 0x20) { fmt_g(num, ncap, v, 6, 0, -1); snprintf(unit, ucap, "W"); return name; }   /* B21 */
    if (tag & 0x18) {                                   /* dBm / dB */
        fmt_fixed(num, ncap, v, 2, -1);
        snprintf(unit, ucap, "%s", (tag & 0x10) ? "dB" : "dBm");
        return name;
    }
    if (fn == MEAS_TEMP) {
        static const char *const tu[] = { "C", "F", "K" };
        fmt_fixed(num, ncap, v, 1, -1);
        snprintf(unit, ucap, "%s", tu[(tag & 3) % 3]);
        return name;
    }
    int code;
    if (fn == MEAS_FREQ) code = meas_freq_code(v, (tag & 4) != 0);
    else {
        int hi = meas_nranges((meas_fn_t)fn) - 1;      /* the smallest range that holds it */
        for (code = 0; code < hi; code++)
            if (!readout_overload((meas_fn_t)fn, code, v)) break;
    }
    double shown = (fn == MEAS_FREQ && (tag & 4)) ? (v != 0.0 ? 1.0 / v : 0.0) : v;
    readout_value(num, ncap, (meas_fn_t)fn, code, shown, false);
    snprintf(unit, ucap, "%s", readout_unit((meas_fn_t)fn, code, (tag & 4) != 0));
    return fn == MEAS_FREQ && (tag & 4) ? "PER" : name;
}

int app_save_point(app_t *a)
{
    int r;
    if (!a->slist.io) r = -2;
    else if (!a->have) r = -3;
    else {
        double v;
        float f = app_measurement(a, &v) ? (float)v : DLOG_OVERLOAD;
        if (a->power) f = a->pw_have ? (float)a->pw_w : DLOG_OVERLOAD;   /* B21: the watts */
        uint32_t now = a->p->clock_now ? a->p->clock_now() : 0;
        r = save_add(&a->slist, f, (uint8_t)a->fn, app_rec_tag(a), now);
    }
    if (r > 0) {
        snprintf(a->save_note, sizeof a->save_note, "SAVED #%d", r);
        a->save_sel = (int16_t)(r - 1);
        app_sound(a, SND_CLICK);
    } else
        snprintf(a->save_note, sizeof a->save_note, "SAVED: %s",
                 r == -1 ? "FULL" : r == -3 ? "NO READING" : a->slist.io ? "FLASH ERROR" : "NO STORAGE");
    a->save_note_until = a->p->millis() + 2000u;
    a->dirty = true;
    return r;
}

bool app_saved_row(const app_t *a, int i, char *lab, size_t ln, char *val, size_t vn)
{
    save_entry_t e;
    if (i < 0 || !save_get(&a->slist, (uint32_t)i, &e)) return false;
    char ct[24] = "";
    if (e.time) clock_fmt(ct, sizeof ct, e.time, ' ');
    snprintf(lab, ln, "#%d%s%s", i + 1, e.time ? "  " : "", e.time ? ct + 11 : "");   /* hh:mm:ss */
    char num[24], unit[16];
    app_point_text(e.fn, e.tag, e.value, num, sizeof num, unit, sizeof unit);
    snprintf(val, vn, "%s%s%s%s", num, unit[0] ? " " : "",
             e.fn == MEAS_TEMP && !(e.tag & 0x38) ? "\xC2\xB0" : "", unit);
    return true;
}

static void saved_view(app_t *a, app_view_t *v)
{
    if (!a->slist.io) snprintf(v->sub, sizeof v->sub, "SAVED: no storage");
    else snprintf(v->sub, sizeof v->sub, "SAVED %lu/%u", (unsigned long)save_count(&a->slist), SAVE_CAP);
    char num[16];
    snprintf(num, sizeof num, "%lu", (unsigned long)save_count(&a->slist));
    key(v, 0, "SAVE", num);
    key(v, 1, "DELETE", "LAST");
    key(v, 2, "CLEAR", a->save_clear_armed ? "SURE?" : "");
    key(v, 4, "EXIT", 0);
    if (!save_count(&a->slist)) v->key_off = (uint8_t)(1u << 1 | 1u << 2);
    v->key_off |= 1u << 3;
}

static void record_view(app_t *a, app_view_t *v)
{
    const dlog_t *d = &a->log;
    char b[16];
    rec_trace_build(a);
    if (!d->io)
        snprintf(v->sub, sizeof v->sub, "No log storage");
    else
        snprintf(v->sub, sizeof v->sub, "%s %lu/%lu",
                 d->active ? (d->wrap ? "ROLL" : "REC") : d->have && d->count >= dlog_capacity(d) ? "FULL" : "STOP",
                 (unsigned long)(d->have ? d->count : 0), (unsigned long)dlog_capacity(d));
    snprintf(v->unit, sizeof v->unit, "%s", d->have ? rec_unit(d->fn, d->tag) : "");
    v->cursor = -1;
    int tn = a->rec_trace.n;
    if (a->rec_cursor >= 0 && tn > 0 && d->have && d->count) {
        /* B36: the reading under the cursor, exactly (the plot shows
         * averages), its number and when it was taken. */
        int c = a->rec_cursor < tn ? a->rec_cursor : tn - 1;
        uint32_t i = tn > 1 ? (uint32_t)((uint64_t)c * (d->count - 1) / (uint32_t)(tn - 1)) : d->count - 1;
        float val = 0;
        dlog_get(d, i, &val);
        char vs[16], ts[32] = "";              /* hours can run to 7 digits */
        if (isinf(val)) snprintf(vs, sizeof vs, "OVERLOAD");
        else if (isnan(val)) snprintf(vs, sizeof vs, "-");
        else fmt_si(vs, sizeof vs, val);
        if (d->interval_ms) {
            uint32_t s = (uint32_t)((uint64_t)i * d->interval_ms / 1000u);
            if (d->start_time) {                  /* B33: the clock time it was taken */
                char ct[24];
                clock_fmt(ct, sizeof ct, d->start_time + s, ' ');
                snprintf(ts, sizeof ts, "  %s", ct + 11);           /* hh:mm:ss */
            } else
                snprintf(ts, sizeof ts, "  +%lu:%02lu:%02lu", (unsigned long)(s / 3600u),
                         (unsigned long)(s / 60u % 60u), (unsigned long)(s % 60u));
        }
        snprintf(v->sub, sizeof v->sub, "#%lu: %s%s", (unsigned long)(i + 1), vs, ts);
        v->cursor = (int16_t)c;
    }
    key(v, 0, "RECORD", d->active ? "ON" : "OFF");
    key(v, 1, "MODE", a->rec_manual ? "MANUAL" : "AUTO");
    if (a->rec_manual) key(v, 2, "INTERVAL", "-");
    else { fmt_interval(b, sizeof b, app_rec_interval_ms[a->rec_int_idx]); key(v, 2, "INTERVAL", b); }
    if (a->rec_manual && d->active) key(v, 3, "TAKE", "POINT");
    else if (!a->rec_manual) key(v, 3, "WHEN FULL", a->rec_roll ? "ROLL" : "STOP");
    key(v, 4, "EXIT", 0);
    /* The settings are fixed while a recording runs (record_key ignores
     * them): grey them, as the owner asked 2026-11-16. TAKE POINT works. */
    if (d->active) v->key_off = (uint8_t)(1u << 1 | 1u << 2 | (a->rec_manual ? 0u : 1u << 3));
}

/* B47: state of charge from the cell voltage: two 18650s in parallel, a
 * typical Li-ion curve under a light load (~0.1-0.2 A here), so a guide, not
 * a fuel gauge. Read while charging it shows high (the charger's 4.2 V). */
int app_battery_pct(int mv)
{
    static const int16_t pts[][2] = {
        { 3300, 0 }, { 3500, 5 }, { 3600, 10 }, { 3680, 20 }, { 3740, 30 }, { 3780, 40 },
        { 3820, 50 }, { 3870, 60 }, { 3930, 70 }, { 4000, 80 }, { 4080, 90 }, { 4150, 100 },
    };
    const int n = (int)(sizeof pts / sizeof pts[0]);
    if (mv < 0) return -1;
    if (mv <= pts[0][0]) return 0;
    if (mv >= pts[n - 1][0]) return 100;
    for (int i = 1; i < n; i++)
        if (mv < pts[i][0])
            return pts[i - 1][1] + (pts[i][1] - pts[i - 1][1]) * (mv - pts[i - 1][0]) /
                                   (pts[i][0] - pts[i - 1][0]);
    return 100;
}

/* B48: only a meter the factory record names as an XDM1241 has a cell to
 * protect. An XDM1041 (mains) or an unreadable model never switches off for
 * the battery: its PB0 can read anything. */
bool app_cell_known(const app_t *a)
{
    const char *m = a->p->model;
    return m && strncmp(m, "XDM1241", 7) == 0;
}

bool app_battery_none(const app_t *a, int mv)
{
    const char *m = a->p->model;
    if (m && m[0] && strncmp(m, "XDM1241", 7) != 0) return true;   /* XDM1041, XDM2041 */
    return mv >= 0 && mv < APP_BATT_NONE_MV;
}

/* The gauge in the top bar: hidden with no reading, with the setting OFF,
 * or (AUTO) on a meter without a cell, where it would sit red at 0%. */
static int gauge_pct(const app_t *a)
{
    int mv = a->p->battery_mv ? a->p->battery_mv() : -1;
    if (mv < 0 || a->batt_gauge == APP_GAUGE_OFF) return -1;
    if (a->batt_gauge == APP_GAUGE_AUTO && app_battery_none(a, mv)) return -1;
    return app_battery_pct(mv);
}

/* B48: the power-off warning, over whatever screen is up. */
static void power_notice(const app_t *a, char *out, size_t cap)
{
    uint32_t now = a->p->millis();
    int left = pwr_warn_left_s(&a->pwr, now);
    switch (a->pwr.st) {
    case PWR_WARN_IDLE: snprintf(out, cap, "POWER OFF IN %d s - ANY KEY KEEPS IT ON", left); break;
    case PWR_WARN_BATT: snprintf(out, cap, "BATTERY EMPTY - OFF IN %d s", left); break;
    case PWR_ASKED:
    case PWR_GOING:     snprintf(out, cap, "POWERING OFF"); break;
    case PWR_FAILED:
        if (a->pwr_note_until) snprintf(out, cap, "POWER-OFF DID NOT TAKE");
        break;
    default: break;
    }
}

/* Issue #24: HI-RES's extra digit, DC volts on 5 V and up at LOW's rate. */
static int hires_extra(const app_t *a, int code)
{
    return a->hires && a->fn == MEAS_DCV && code >= 2 && app_ad1_rate(a) == APP_SPEED_LOW;
}

/* REL: the range whose format shows the difference. The input's own, as
 * before, for as long as the difference fits the reading's field, sign
 * included; past that, the next range up that it fits. Back down only
 * once it fits with 5% to spare, so a difference dithering at the limit
 * keeps one format. */
static int rel_code(app_t *a, int r, double shown)
{
    if (a->fn == MEAS_TEMP || a->fn == MEAS_FREQ || a->fn == MEAS_CONT || a->fn == MEAS_DIODE) return r;
    int n = meas_nranges(a->fn), prev = a->rel_code;
    if (prev < r || prev >= n) prev = r;
    for (int c = r; c < n; c++)
        if (readout_fits(a->fn, c, shown, hires_extra(a, c), c < prev ? 0.95 : 1.0)) return c;
    return n > 0 ? n - 1 : r;
}

void app_build_view(app_t *a)
{
    app_view_t *v = &a->view;
    memset(v, 0, sizeof *v);
    v->battery = (int8_t)gauge_pct(a);
    ui_set_battery(v->battery);           /* in the view, so a change redraws */
    power_notice(a, v->notice, sizeof v->notice);
    int r = a->range[a->fn];
    double d = displayed(a);
    bool over = a->overload;
    if (a->autohold && a->ah_holding) {          /* B15: the held reading */
        r = a->ah_range;
        d = rel_volts(a) ? a->ah_value - a->rel_value : a->ah_value;
        over = false;
    }
    int code = r;
    double shown = d;
    bool low = false;

    if (a->fn == MEAS_FREQ) {
        code = meas_freq_code(d, a->period);
        shown = a->period ? (d != 0.0 ? 1.0 / d : 0.0) : d;
    } else if (a->fn == MEAS_ACV || a->fn == MEAS_ACI || a->fn == MEAS_CAP) {
        /* Issue #71 (forum #358): below 1% of the range stock shows 0; in AC
         * the display says LOW. SCPI, recording and SAVE keep stock's 0
         * (app_measurement); capacitance keeps its 0 on the display too. */
        if (meas_below_floor(a->fn, r, d, false, rel_volts(a))) {
            shown = 0.0;
            low = !over && a->fn != MEAS_CAP;
        }
    } else if (a->fn == MEAS_TEMP) {
        shown = meas_temp_unit(d, a->temp_unit);
    }
    if (rel_volts(a) && !over) a->rel_code = (int8_t)(code = rel_code(a, code, shown));   /* fit the difference */
    else if (!rel_volts(a)) a->rel_code = -1;

    if (!a->have && !(a->autohold && a->ah_holding))   /* a held reading outlives a ranging restart */
        snprintf(v->reading, sizeof v->reading, "-----");
    else {
        /* Issue #24 (EEVblog #341): HI-RES, one digit more in DC volts, 5 V
         * range and up at SPEED LOW only (and VLO and ULO, which convert at
         * LOW's rate: issue #70). There the noise measured on our meter is
         * 1-2 counts of the extra digit; on 50 and 500 mV it is ~6, so they
         * stay as stock (docs/measurement.md). */
        v->hires = hires_extra(a, code) && !over;
        readout_value_ex(v->reading, sizeof v->reading, a->fn, code, shown, over, v->hires);
        if (low) snprintf(v->reading, sizeof v->reading, "LOW");    /* issue #71: not a number */
        v->low = low;
    }
    v->overload = over;

    /* B37: the bar, for functions with a full scale (not frequency or
     * temperature), on the range shown. Issue #38: from the last
     * conversion on that range (the digits may be a window's mean); in
     * HOLD, auto-hold and continuity from the value shown. */
    double fs = readout_fullscale(a->fn, r);
    if (a->bargraph && a->have && fs > 0 && a->fn != MEAS_FREQ && a->fn != MEAS_TEMP) {
        v->bar = true;
        v->bar_mode = a->bargraph == APP_BAR_ON ? UI_BAR_SIGNED
                    : a->fn == MEAS_DCV || a->fn == MEAS_DCI || a->rel ? UI_BAR_CENTRE : UI_BAR_LEFT;
        double bv = shown;
        bool bo = over;
        if (a->bar_range == r && a->fn != MEAS_CONT) {
            bv = rel_volts(a) ? a->bar_val - a->rel_value : a->bar_val;
            bo = a->bar_over;
            if ((a->fn == MEAS_ACV || a->fn == MEAS_ACI || a->fn == MEAS_CAP) &&
                meas_below_floor(a->fn, r, bv, false, rel_volts(a))) bv = 0.0;
        }
        /* past full scale: the whole bar in the warning colour (ON: with the sign) */
        v->bar_frac = !bo ? (float)(bv / fs) : v->bar_mode == UI_BAR_SIGNED && bv < 0 ? -1.1f : 1.1f;
    }

    static const char *const tunits[] = { "\xC2\xB0" "C", "\xC2\xB0" "F", "K" };   /* shown, not SCPI */
    snprintf(v->unit, sizeof v->unit, "%s", a->fn == MEAS_TEMP ? tunits[a->temp_unit]
                                              : readout_unit(a->fn, code, a->period));
    snprintf(v->func, sizeof v->func, "%s", readout_fn_name(a->fn));
    if (db_on(a)) {
        /* Issue #28 (EEVblog #380): dBm or dB in the big digits, as stock;
         * the volts and the reference on the line under them. LOW, overload
         * and no reading stay words. */
        char vt[44] = "";
        if (v->reading[0] != '-' || v->reading[1] != '-') {      /* not "-----" */
            if (!over && !low) snprintf(vt, sizeof vt, "%s %s   ", v->reading, v->unit);
            else if (low) snprintf(vt, sizeof vt, "LOW   ");
        }
        char db[16];
        if (a->rel) {                                            /* issue #29: dB against REL's level */
            fmt_fixed(db, sizeof db, no_minus_zero(meas_dbm(a->rel_value, meas_dbm_rref[a->rref_idx])), 2, -1);
            snprintf(v->sub, sizeof v->sub, "%sREL %s dBm", vt, db);
        }
        else if (a->db_mode) {
            fmt_fixed(db, sizeof db, a->db_ref_centi / 100.0, 2, -1);
            snprintf(v->sub, sizeof v->sub, "%sREF %s dBm", vt, db);
        }
        else snprintf(v->sub, sizeof v->sub, "%sREF %u " "\xCE\xA9", vt, meas_dbm_rref[a->rref_idx]);
        if (vt[0] && !low) fmt_fixed(v->reading, sizeof v->reading, no_minus_zero(db_of(a, shown)), 2, -1);
        snprintf(v->unit, sizeof v->unit, "%s", a->db_mode || a->rel ? "dB" : "dBm");
        v->hires = false;
        v->bar = false;                                          /* a bar of volts under dB: no */
    }
    char rl[20];
    readout_range_label(rl, sizeof rl, a->fn, r);
    bool ranged = readout_autoranges(a->fn);
    snprintf(v->range, sizeof v->range, "%s%s", ranged && a->autorange ? "AUTO " : "", rl);
    snprintf(v->status, sizeof v->status, "%s%s%s%s%s%s%s%s%s",
             ucal_active(&a->ucal, a->fn, r) ? "UCAL " : "",
             a->log.active ? "REC " : "", a->power ? "POWER " : a->dual ? "DUAL " : "",
             a->remote ? "RMT " : "", a->hold ? "HOLD " : "", a->autohold ? "A-HOLD " : "",
             a->rel ? "REL " : "", v->hires ? "HI-RES " : "",
             a->math == MATH_STATS ? "STATS" : a->math == MATH_DBM ? (a->db_mode ? "dB" : "dBm") : "");
    for (size_t n = strlen(v->status); n && v->status[n - 1] == ' '; n--) v->status[n - 1] = 0;
    v->hold = a->hold || (a->autohold && a->ah_holding && !a->ah_trig);

    char b1[16], b2[16], b3[16];
    uint32_t now = a->p->millis();
    if (!a->p->afe_bus) {                 /* no reading will come: say why */
        snprintf(v->sub, sizeof v->sub, "PIN CHECK FAILED");
    } else if (a->high_a && now - a->high_a_since >= APP_HIGH_A_ON_MS) {      /* B19: before anything */
        snprintf(v->sub, sizeof v->sub, "Over 7 A for %lu s: remove the load",
                 (unsigned long)((now - a->high_a_since) / 1000u));
    } else if (a->high_a_rest) {
        uint32_t left = APP_HIGH_A_REST_MS - (now - a->high_a_off_at);
        snprintf(v->sub, sizeof v->sub, "10 A input: rest %lu s", (unsigned long)(left / 1000u + 1u));
    } else if (a->power) {
        /* B21: watts big; volts and current below, then energy, charge and
         * the time they cover. */
        char iv[48], vv[48], u[16];
        snprintf(u, sizeof u, "%s", v->unit);
        char *dc = strstr(u, " DC");
        if (dc) *dc = 0;                  /* "mA", not "mA DC": both are DC here */
        snprintf(iv, sizeof iv, "%s %s", v->reading, u);
        if (!a->sec_have) snprintf(vv, sizeof vv, "----- V");
        else {
            char t[24];
            readout_value(t, sizeof t, MEAS_DCV, a->pw_vrange, a->sec_value, a->sec_over);
            snprintf(u, sizeof u, "%s", readout_unit(MEAS_DCV, a->pw_vrange, false));
            if ((dc = strstr(u, " DC"))) *dc = 0;
            snprintf(vv, sizeof vv, "%s %s", t, u);
        }
        snprintf(v->sub, sizeof v->sub, "%.36s   %.36s", vv, iv);
        if (!a->pw_have) {
            snprintf(v->reading, sizeof v->reading, a->overload ? "overload" : "-----");
            snprintf(v->unit, sizeof v->unit, "W");
        } else si5(a->pw_w, "W", v->reading, sizeof v->reading, v->unit, sizeof v->unit);
        v->overload = !a->pw_have && a->overload;
        v->bar = false;
        char e[16], q[16];
        si5(a->pw_wh, "Wh", e, sizeof e, b1, sizeof b1);
        si5(a->pw_ah, "Ah", q, sizeof q, b2, sizeof b2);
        uint32_t s = a->pw_ms / 1000u;
        snprintf(v->sub2, sizeof v->sub2, "%s %s   %s %s   %02lu:%02lu:%02lu", e, b1, q, b2,
                 (unsigned long)(s / 3600u), (unsigned long)(s / 60u % 60u), (unsigned long)(s % 60u));
    } else if (a->dual) {
        /* Stock's bar under the reading: "50.032 Hz | 5 V | Freq". Swapped,
         * the frequency is the main reading and the AC value goes below. */
        char fv[24], fu[16];
        app_dual_sec_text(a, fv, sizeof fv, fu, sizeof fu);
        if (a->dual_swapped) {
            char main_val[24], main_unit[16];
            snprintf(main_val, sizeof main_val, "%s", v->reading);
            snprintf(main_unit, sizeof main_unit, "%s", v->unit);
            snprintf(v->reading, sizeof v->reading, "%s", fv);
            snprintf(v->unit, sizeof v->unit, "%s", fu);
            v->overload = false;
            v->hires = false;             /* the DC reading went below */
            v->low = false;               /* so did a LOW: it says so in the line below */
            snprintf(v->sub, sizeof v->sub, "%s %s   %s   %s", main_val, main_unit, rl, readout_fn_name(a->fn));
        } else {
            snprintf(v->sub, sizeof v->sub, "%s %s   %s   %s", fv, fu, rl,
                     a->dual_fn == MEAS_FREQ ? "FREQ" : readout_fn_name(a->dual_fn));
        }
        if (a->dual_fn == MEAS_FREQ && a->sec_have && a->sec_value > APP_AC_BAND_HZ) {   /* B20 */
            size_t n = strlen(v->sub);
            snprintf(v->sub + n, sizeof v->sub - n, "   > 4 kHz: AC reads low");
        }
    } else if (a->math == MATH_STATS && a->st_n) {
        fmt_si(b1, sizeof b1, a->st_min);
        fmt_si(b2, sizeof b2, a->st_max);
        fmt_si(b3, sizeof b3, a->st_sum / a->st_n);
        snprintf(v->sub, sizeof v->sub, "MIN %s  MAX %s  AVG %s", b1, b2, b3);
    } else if (db_on(a)) {
        /* issue #28: written with the reading, above */
    } else if (a->fn == MEAS_FREQ && a->have) {
        char duty[24];
        fmt_fixed(duty, sizeof duty, a->aux, 1, -1);
        snprintf(v->sub, sizeof v->sub, "DUTY %s%%", duty);
    } else if (a->fn == MEAS_TEMP && r == 0 && a->acq.have_cj) {
        /* B26: the raw EMF beside the cold junction, to check a probe
         * against a reference without the meter's conversion. */
        char cj[24], emf[24];
        fmt_fixed(cj, sizeof cj, meas_temp_unit(a->acq.t_cj, a->temp_unit), 1, -1);
        int n = snprintf(v->sub, sizeof v->sub, "CJ %s %s", cj, tunits[a->temp_unit]);
        if (isfinite(a->tc_emf_mv) && n > 0 && (size_t)n < sizeof v->sub) {
            fmt_fixed(emf, sizeof emf, a->tc_emf_mv, 3, -1);
            snprintf(v->sub + n, sizeof v->sub - (size_t)n, "   EMF %s mV", emf);
        }
    } else if (a->fn == MEAS_TEMP && r >= 1 && isfinite(a->rtd_ohm)) {
        /* B27: the sensor's resistance and the lead correction in use */
        char r[24];
        fmt_fixed(r, sizeof r, a->rtd_ohm, 2, -1);
        snprintf(v->sub, sizeof v->sub, "R %s \xCE\xA9   LEADS %u.%02u \xCE\xA9", r,
                 a->rtd_lead_mohm / 1000u, (a->rtd_lead_mohm % 1000u) / 10u);
    } else if (a->rel) {
        fmt_si(b1, sizeof b1, a->rel_value);
        snprintf(v->sub, sizeof v->sub, "REL %s", b1);
    }

    if (a->dual_menu) {                  /* the choice of secondary, as stock */
        snprintf(v->sub, sizeof v->sub, "Second reading: pick one");
        if (a->fn == MEAS_ACV || a->fn == MEAS_ACI) key(v, 0, "DUAL", "FREQ");
        meas_fn_t pf = app_dual_partner(a->fn);
        if (pf < MEAS_NFUNC && (!a->p->fn_avail || a->p->fn_avail(pf)))
            key(v, 1, "DUAL", pf == MEAS_DCV || pf == MEAS_DCI ? "DC" : "AC");   /* B23 */
        if (power_possible(a)) key(v, 2, "DUAL", "POWER");                          /* B21 */
        key(v, 4, "CANCEL", 0);
        return;
    }
    if (a->menu_open && a->wifi_page) {  /* B42 */
        wifi_page_view(a);
        return;
    }
    if (a->menu_open) {
        for (int i = 0; i < MI_COUNT; i++)
            menu_value(a, (menu_item_t)i, v->menu_value[i], sizeof v->menu_value[i]);
        key(v, 0, "ITEM", "UP");
        key(v, 1, "ITEM", "DOWN");
        key(v, 2, "VALUE", "+");
        key(v, 3, "VALUE", "-");
        key(v, 4, "EXIT", 0);
        return;
    }
    if (a->screen == SCREEN_RECORD) {
        record_view(a, v);
        return;
    }
    if (a->screen == SCREEN_SAVED) {
        saved_view(a, v);
        return;
    }
    if (a->panel_level && panel_view(a) == PANEL_VIEW_RAIL) {
        /* A rail page: the rows are the softkeys, and the measurement stays
         * on screen behind them (docs/ui-panel-framework.md). The rail owns
         * all four of them, so the screen's own keys are cleared. */
        int cur = panel_rail_cursor(a);
        bool any = false;
        for (int i = 0; i < PANEL_RAIL_ROWS; i++) {
            const char *lab = NULL;
            char val[16];
            if (panel_rail_row(a, i, &lab, val, sizeof val)) {
                key(v, i, lab, val);
                if (i == cur) v->key_sel |= 1u << i;
                any = true;
            }
        }
        if (!any) key(v, 4, "BACK", 0);    /* a page with no rows at all */
    }
    else if (a->screen == SCREEN_GRAPH) {
        uint32_t sec = app_span_seconds(a, a->span_idx);
        if (sec < 120) snprintf(b1, sizeof b1, "%lu s", (unsigned long)sec);
        else snprintf(b1, sizeof b1, "%lu min", (unsigned long)((sec + 30) / 60));
        key(v, 0, "SPAN", b1);
        key(v, 1, "SCALE", a->graph_fixed ? "RANGE" : "AUTO");
        key(v, 4, "PAUSE", a->graph_paused ? "ON" : "OFF");
    } else {
        key(v, 0, "REL", a->rel ? "ON" : "OFF");
        key(v, 1, "RANGE", ranged ? (a->autorange ? "AUTO" : "MAN") : "-");
    }
    static const char *const mini_name[3] = { "NUM", "NUM+G", "NUM+H" };
    if (a->panel_level && panel_view(a) == PANEL_VIEW_RAIL) {
        /* the rail owns the softkeys: the screen's own VIEW and CLEAR are
         * not drawn (docs/ui-panel-framework.md) */
    }
    else {
        key(v, 2, "VIEW", a->screen != SCREEN_GRAPH ? mini_name[a->mini % 3] : a->graph_hist ? "HISTO" : "GRAPH");
        key(v, 3, "CLEAR", "");
    }
    if (a->panel_level && panel_view(a) == PANEL_VIEW_RAIL) { }
    else if (a->screen == SCREEN_GRAPH) { }
    else if (a->panel_level) {                                 /* a full page owns the keys */
        key(v, 0, "UP", 0);
        key(v, 1, "DOWN", 0);
        key(v, 2, "+", 0);
        key(v, 3, "-", 0);
        key(v, 4, "BACK", 0);
    }
    else if (panel_page_for(a) != PANEL_NONE) key(v, 4, "MORE", 0);   /* the function's own menu */
    else if (a->fn == MEAS_DCI || a->fn == MEAS_ACI) {
        key(v, 4, "INPUT", r >= READOUT_CURRENT_A_FIRST ? "A" : "mA");
        if (!app_jack_avail(a)) v->key_off |= 1u << 4;          /* the board has no A-jack rows */
    }
    else if (a->math == MATH_DBM) { snprintf(b1, sizeof b1, "%u", meas_dbm_rref[a->rref_idx]); key(v, 4, "REF", b1); }
    else key(v, 4, 0, 0);
    /* Our panel has five softkeys (docs/hardware.md): the theme lives in the
     * UTILITY menu, and in dual mode the last key is EXIT. */
    /* while a page is open it owns the softkeys, so the screen's own
     * labels do not fight it */
    if (!a->panel_level && a->dual && a->screen == SCREEN_MEASURE)
        key(v, 4, "EXIT", a->power ? "POWER" : "DUAL");
    if (!a->panel_level && a->power && a->screen == SCREEN_MEASURE)
        key(v, 3, "CLEAR", "Wh");
    if (a->save_note[0] && a->screen == SCREEN_MEASURE) {      /* "SAVED #3", for a moment */
        if ((int32_t)(a->p->millis() - a->save_note_until) < 0)
            snprintf(v->sub, sizeof v->sub, "%s", a->save_note);
        else a->save_note[0] = 0;
    }
}

/* ---- rendering --------------------------------------------------------------- */

/* Fixed graph scale: the current range's full scale, in the units the trace
 * holds (SI). Functions without a meaningful full scale stay on auto. */
static bool graph_scale(const app_t *a, float out[2])
{
    if (!readout_autoranges(a->fn) || a->fn == MEAS_FREQ || a->fn == MEAS_TEMP) return false;
    if (db_on(a)) return false;           /* issue #28: the trace is in dBm or dB, not volts */
    int r = a->range[a->fn];
    double fs = meas_to_si(a->fn, r, meas_fullscale(a->fn, r));    /* nominal: 5 V, not 5.5 */
    bool bipolar = a->fn == MEAS_DCV || a->fn == MEAS_DCI || a->rel;
    out[0] = bipolar ? (float)-fs : 0.0f;
    out[1] = (float)fs;
    return true;
}

/* The bar under the reading (B37); it draws in BARG_H + UI_BAR_BELOW rows. */
#define BARG_X 12
#define BARG_Y (SCR_H - FOOT_H - 24)
#define BARG_W (SCR_W - RAIL_W - 24)
#define BARG_H 10

static void draw_screen(const app_t *a, fb_t *f)
{
    const app_view_t *v = &a->view;
    const theme_t *th = a->theme;
    softkey_t keys[UI_NKEYS];
    for (int i = 0; i < UI_NKEYS; i++) {
        keys[i].label = v->key_label[i][0] ? v->key_label[i] : 0;
        keys[i].value = v->key_value[i][0] ? v->key_value[i] : 0;
        keys[i].off = (v->key_off >> i) & 1u;
        keys[i].sel = (v->key_sel >> i) & 1u;
    }
    if (a->panel_level && panel_view(a) != PANEL_VIEW_RAIL) {
        panel_draw(a, f, th, keys, UI_NKEYS);   /* a full page over the screen */
        return;
    }
    if (a->menu_open && a->wifi_page) {  /* B42 */
        const char *lp[WIFI_NLINES];
        for (int i = 0; i < v->wifi_nlines; i++) lp[i] = v->wifi_line[i];
        screen_qr_info(f, th, "WI-FI", lp, v->wifi_nlines,
                       a->wifi_qr[0], v->wifi_qr ? a->wifi_qr_size[0] : 0,
                       a->wifi_qr[1], v->wifi_qr ? a->wifi_qr_size[1] : 0, keys, UI_NKEYS);
        return;
    }
    if (a->menu_open && a->cal_page) {   /* B32: only the visible rows are formatted */
        int n = app_cal_rows(), rows = screen_menu_rows(), sel = a->cal_sel;
        int first = sel - rows / 2;
        if (first > n - rows) first = n - rows;
        if (first < 0) first = 0;
        int m = n - first < rows ? n - first : rows;
        char lab[12][24], val[12][40];
        const char *lp[12], *vp[12];
        if (m > 12) m = 12;
        for (int i = 0; i < m; i++) {
            app_cal_row(a, first + i, NULL, NULL, lab[i], sizeof lab[i], val[i], sizeof val[i]);
            lp[i] = lab[i]; vp[i] = val[i];
        }
        screen_menu_ex(f, th, "CALIBRATION", lp, vp, m, sel - first, keys, UI_NKEYS, NULL);
        return;
    }
    if (a->menu_open) {
        const char *labels[MI_COUNT], *vals[MI_COUNT];
        bool div[MI_COUNT];
        int n = 0, sel = 0;
        bool carry = false;                               /* a hidden row's group divider */
        for (int i = 0; i < MI_COUNT; i++) {
            if (!menu_item_visible(a, i)) { carry |= menu_divider[i]; continue; }
            if (i == a->menu_sel) sel = n;
            labels[n] = menu_labels[i];
            vals[n] = v->menu_value[i];
            div[n++] = menu_divider[i] || carry;
            carry = false;
        }
        screen_menu_ex(f, th, "UTILITY", labels, vals, n, sel, keys, UI_NKEYS, div);
        return;
    }
    if (a->screen == SCREEN_SAVED) {         /* forum #331: only the visible rows are formatted */
        int n = (int)save_count(&a->slist), rows = screen_menu_rows(), sel = a->save_sel;
        int first = sel - rows / 2;
        if (first > n - rows) first = n - rows;
        if (first < 0) first = 0;
        int m = n - first < rows ? n - first : rows;
        char lab[12][32], val[12][40];
        const char *lp[12], *vp[12];
        if (m > 12) m = 12;
        for (int i = 0; i < m; i++) {
            app_saved_row(a, first + i, lab[i], sizeof lab[i], val[i], sizeof val[i]);
            lp[i] = lab[i]; vp[i] = val[i];
        }
        if (!n) {                            /* the keys aren't labelled: say which, by the screen */
            static const char *const off[] = { "Nothing saved yet.", "The SAVE key saves the",
                                               "reading you are taking.", "It is on the saved",
                                               "readings screen.", "" };
            m = 5;
            for (int i = 0; i < m; i++) { lp[i] = off[i]; vp[i] = ""; }
            sel = -1; first = 0;               /* no row highlighted */
        }
        screen_menu_ex(f, th, v->sub, lp, vp, m, sel - first, keys, UI_NKEYS, NULL);
        return;
    }
    if (a->screen == SCREEN_RECORD) {
        screen_plot_ex(f, th, &a->rec_trace, v->sub, v->hold, v->unit, keys, UI_NKEYS, NULL, v->cursor);
        return;
    }
    if (a->screen == SCREEN_GRAPH) {
        char title[80];                   /* reading (24) + two spaces + status (48) */
        snprintf(title, sizeof title, "%s%s%s", v->reading, v->status[0] ? "  " : "", v->status);
        if (a->graph_hist) {
            screen_hist(f, th, &a->trace, title, v->hold, v->unit, keys, UI_NKEYS);
            return;
        }
        float fixed[2];
        bool fx = a->graph_fixed && graph_scale(a, fixed);
        screen_plot(f, th, &a->trace, title, v->hold, v->unit, keys, UI_NKEYS, fx ? fixed : NULL);
        return;
    }
    theme_t low;                          /* the energy line sits low: only a thin horizon under it */
    if (v->sub2[0] && th->glow_h > 8) { low = *th; low.glow_h = 8; th = &low; }
    if (a->mini) {                        /* B58: the unit goes small, the history under the digits */
        const int w = SCR_W - RAIL_W, uw = fb_text_w(v->unit, 3);
        screen_measure(f, th, v->low ? "" : v->reading, "", v->status, v->hold, keys, UI_NKEYS, v->range, v->func, a->fixed_digits);
        fb_text(f, w - 12 - uw, BAR_H + 128, v->unit, 3, th->accent);
        int mx = 12, my = BAR_H + 118, mw = w - 24 - uw - 16, mh = 46;
        if (a->mini == 1) ui_mini_trend(f, th, &a->trace, mx, my, mw, mh);
        else ui_mini_hist(f, th, &a->trace, mx, my, mw, mh);
    } else
        screen_measure(f, th, v->low ? "" : v->reading, v->unit, v->status, v->hold, keys, UI_NKEYS, v->range, v->func, a->fixed_digits);
    if (v->low)       /* issue #71: the big font has no L or W; the word, dim, where the digits go */
        fb_word_right(f, SCR_W - RAIL_W - 12, BAR_H + 48, v->reading, 4, th->dim);   /* centred on the big font's 96 rows */
    if (v->hires) {   /* issue #24: the extra digit again, dim, on its own pixels: resolution, not accuracy */
        const char *d = v->reading + strlen(v->reading) - 1;
        fb_stock_text(f, SCR_W - RAIL_W - 12 - fb_stock_w(d, 6, 1, a->fixed_digits), UI_READ_Y,
                      d, 6, 1, a->fixed_digits, th->dim);
    }
    if (v->bar) ui_bar(f, th, BARG_X, BARG_Y, BARG_W, BARG_H, v->bar_frac, (ui_bar_mode_t)v->bar_mode);
    if (v->sub[0]) {                      /* small when it would run under the rail */
        int ss = fb_text_w(v->sub, 2) <= SCR_W - RAIL_W - 24 ? 2 : 1;
        fb_text(f, 12, BAR_H + 172 + (fb_text_h(2) - fb_text_h(ss)) / 2, v->sub, ss, th->dim);
    }
    if (v->sub2[0]) {                     /* B21: energy, charge, time */
        int ss = fb_text_w(v->sub2, 2) <= SCR_W - RAIL_W - 24 ? 2 : 1;
        fb_text(f, 12, BAR_H + 198 + (fb_text_h(2) - fb_text_h(ss)) / 2, v->sub2, ss, th->fg);
    }
    if (a->panel_level) panel_draw_picker(a, f, th);   /* the modal over the measurement */
}

/* B48: a power-off notice goes over every screen, a band across the middle. */
void app_draw(const app_t *a, fb_t *f)
{
    draw_screen(a, f);
    const char *n = a->view.notice;
    if (!n[0]) return;
    const theme_t *th = a->theme;
    int s = fb_text_w(n, 2) <= SCR_W - 40 ? 2 : 1;
    int h = fb_text_h(s) + 28, y = (SCR_H - h) / 2;
    fb_rect(f, 0, y, SCR_W, h, th->warn);
    fb_rect(f, 4, y + 4, SCR_W - 8, h - 8, th->bar);
    fb_text(f, (SCR_W - fb_text_w(n, s)) / 2, y + 14, n, s, th->chrome_fg);
}

APP_HOT static uint32_t fnv1a_more(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

APP_HOT static uint32_t fnv1a(const rgb565_t *px, size_t n)
{
    return fnv1a_more(2166136261u, px, n * sizeof *px);
}

/* A fingerprint of everything app_draw reads except the reading and the
 * bar: the rest of the view (cleared before each build, so its bytes are
 * stable), the theme, which screen and menu row, and for the graph screens
 * the trace and its scale. About 1 KB to hash, against 300 KB of pixels for
 * a full compose. frame_key adds the reading and bar_key. */
_Static_assert(offsetof(app_view_t, reading) < offsetof(app_view_t, bar_frac) &&
               offsetof(app_view_t, bar_mode) < offsetof(app_view_t, unit) &&
               offsetof(app_view_t, bar) < offsetof(app_view_t, unit), "the bar's fields follow the reading");
static uint32_t frame_rest_key(const app_t *a)
{
    const size_t at = offsetof(app_view_t, reading), after = offsetof(app_view_t, unit);
    uint32_t h = fnv1a_more(2166136261u, &a->view, at);
    h = fnv1a_more(h, (const uint8_t *)&a->view + after, sizeof a->view - after);
    struct {
        const theme_t *theme;
        int screen, menu_sel, fn, range;
        bool menu_open, graph_fixed, graph_hist, rel, fixed_digits;
        uint8_t mini, cal_sel;
        bool cal_page, wifi_page;
        int16_t save_sel;
        uint32_t save_used, save_count;
        uint8_t panel_level, panel_sel, panel_pick, panel_stack[PANEL_STACK];
        int16_t pset[MEAS_NFUNC][PANEL_NSLOT];
    } s;
    memset(&s, 0, sizeof s);              /* padding too: hashed as bytes */
    s.theme = a->theme;
    s.screen = (int)a->screen;
    s.menu_sel = a->menu_sel;
    s.fn = (int)a->fn;
    s.range = a->range[a->fn];
    s.menu_open = a->menu_open;
    s.graph_fixed = a->graph_fixed;
    s.graph_hist = a->graph_hist;
    s.rel = a->rel;
    s.fixed_digits = a->fixed_digits;
    s.mini = a->mini;
    s.cal_page = a->cal_page;
    s.wifi_page = a->wifi_page;
    s.cal_sel = a->cal_sel;
    s.save_sel = a->save_sel;
    s.save_used = a->slist.used;
    s.save_count = a->slist.count;
    s.panel_level = a->panel_level;
    s.panel_sel = a->panel_sel;
    s.panel_pick = a->panel_pick;
    memcpy(s.panel_stack, a->panel_stack, sizeof s.panel_stack);
    memcpy(s.pset, a->pset, sizeof s.pset);
    h = fnv1a_more(h, &s, sizeof s);
    if (!a->menu_open && (a->screen == SCREEN_GRAPH || (a->screen == SCREEN_MEASURE && a->mini)))
        h = fnv1a_more(h, &a->trace, sizeof a->trace);
    if (!a->menu_open && a->screen == SCREEN_RECORD) h = fnv1a_more(h, &a->rec_trace, sizeof a->rec_trace);
    return h;
}

/* The bar as the view has it (issue #38): it can change without the rest. */
static uint32_t bar_key(const app_t *a)
{
    const app_view_t *v = &a->view;
    if (!v->bar) return 0;
    struct { float frac; uint32_t mode; } b = { v->bar_frac, v->bar_mode };
    return fnv1a_more(2166136261u, &b, sizeof b) | 1u;
}

static uint32_t frame_key(const app_t *a, uint32_t rest, uint32_t bar)
{
    uint32_t h = fnv1a_more(rest, a->view.reading, sizeof a->view.reading);
    return fnv1a_more(h, &bar, sizeof bar);
}

/* Piece (x, y) of a frame: rows-high bands, except the main reading's rows,
 * which go in vertical strips as tall as the digits and as wide as one
 * band's pixels (issue #78). Pieces go along a row of strips, then down. */
static void piece_at(int rows, int x, int y, int *w, int *h)
{
    int sw = SCR_W * rows / UI_READ_H;
    *w = SCR_W; *h = rows;
    if (y == UI_READ_Y && sw < SCR_W) { *h = UI_READ_H; *w = sw < SCR_W - x ? sw : SCR_W - x; }
    else if (y < UI_READ_Y && y + *h > UI_READ_Y) *h = UI_READ_Y - y;
    if (*h > SCR_H - y) *h = SCR_H - y;
}
#define FOR_PIECES(rows, b, x, y, w, h) \
    for (int b = 0, x = 0, y = 0, w, h; y < SCR_H && b < APP_NBANDS_MAX && (piece_at(rows, x, y, &w, &h), 1); \
         b++, (x += w) < SCR_W || (x = 0, y += h))

/* The pieces a rectangle drawn on its own lies in: their hashes no longer
 * match the panel, so the next full frame sends them. */
static uint64_t pieces_over(int rows, int rx, int ry, int rw, int rh)
{
    uint64_t m = 0;
    FOR_PIECES(rows, b, x, y, w, h)
        if (x < rx + rw && rx < x + w && y < ry + rh && ry < y + h) m |= (uint64_t)1 << b;
    return m;
}

/* Between two pieces of a frame (bands, the reading's strips, digit
 * cells): keep the front end and the keypad going. in_reading: the gap
 * is inside the big reading (after its first strip or cell). */
static void render_gap(app_t *a, bool in_reading)
{
    const platform_t *p = a->p;
    /* While ranging, a frame (~150 ms on the meter) would hold up the
     * hunt: keep the front end's settle, discards and fast conversions
     * moving between bands (B10d). Not in steady state: each poll read
     * INTF over the bus then (now only with the interrupt line up:
     * acquire.c, ready). The sample itself waits for the next step, so
     * the frame stays whole. */
    /* At SPEED M and F (B11) too: a reading every 62-125 ms, and a frame
     * takes ~150 ms, so drawing would cap them at ~5 a second (on our
     * meter, 2026-11-16: 5.0/s at both). Queue them; while ranging, one. */
    /* Continuity at every SPEED (issue #2): the beeper acts on each
     * sample as it is read, and once the queue is full later samples
     * still drive it (they are dropped after: the display averages
     * anyway). */
    /* Issue #78: SPEED's polls skip the gaps between the reading's
     * strips (in_reading), so the number goes out in one run; a sample (61 ms
     * apart at HIGH) waits the run (~40 ms). Ranging, 15 ms recording
     * and continuity (a re-touch while "Open" is drawn: 29 ms) keep
     * them, and so do the keys (~20 us a scan). */
    bool fast = a->hunting || acq_timing_critical(&a->acq);
    bool cont = a->fn == MEAS_CONT;
    uint8_t room = fast ? 1 : a->rec_fast ? APP_NPEND_REC : APP_NPEND;
    if (fast || a->rec_fast || (app_ad1_rate(a) && !in_reading) || cont) {
        acq_sample_t spare, *s = a->npend < room ? &a->pend[a->npend] : cont ? &spare : 0;
        if (s && acq_poll(&a->acq, p, s)) {
            if (cont) { cont_beeper(a, s); sound_out(a, p->millis()); }
            if (s != &spare) a->npend++;
        }
    }
    /* Keep scanning the keypad mid-frame: it needs two scans 20 ms apart,
     * and a tap is shorter than a frame. */
    if (p->key_poll && a->nkeyq < sizeof a->keyq / sizeof a->keyq[0]) {
        app_key_t kk = p->key_poll();
        if (kk != KEY_NONE) a->keyq[a->nkeyq++] = kk;
    }
}

/* Only digits of the big reading changed, nothing else on the screen, and
 * each changed digit's cell is where the old one was (always with FIXED
 * digits; with STOCK only when the new digit is as wide as the old):
 * compose and send just those cells, each in one burst. Sending the reading
 * band by band, composing each band in between, spreads a change over tens
 * of milliseconds, and the panel's refresh scan can show it half drawn
 * (the flicker, "tearing", of forum #334). A cell is composed by the same
 * app_draw, clipped to it, so the panel ends up as a full frame would. */
_Static_assert(sizeof ((app_t *)0)->drawn_reading == sizeof ((app_view_t *)0)->reading, "drawn_reading");
static bool draw_digit_cells(app_t *a)
{
    const platform_t *p = a->p;
    const char *now = a->view.reading, *was = a->drawn_reading;
    const bool tab = a->fixed_digits;
    if (a->menu_open || a->screen != SCREEN_MEASURE || strlen(now) != strlen(was)) return false;
    int changed = 0;
    for (int i = 0; now[i]; i++) {
        if (now[i] == was[i]) continue;
        if (now[i] < '0' || now[i] > '9' || was[i] < '0' || was[i] > '9') return false;
        int x, y, w, h, x0, y0, w0, h0;
        if (!screen_measure_cell(now, i, tab, &x, &y, &w, &h) ||
            !screen_measure_cell(was, i, tab, &x0, &y0, &w0, &h0) ||
            x != x0 || y != y0 || w != w0 || h != h0 || w * h > SCR_W * p->band_rows)
            return false;
        changed++;
    }
    if (!changed) return false;
    bool first = true;
    for (int i = 0; now[i]; i++) {
        if (now[i] == was[i]) continue;
        if (!first) render_gap(a, true);
        first = false;
        int x, y, w, h;
        screen_measure_cell(now, i, tab, &x, &y, &w, &h);
        fb_t f;
        fb_init_band(&f, p->band, w, h, x, y);
        app_draw(a, &f);
        lcd_blit((uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h, p->band, (uint16_t)w);
        a->cells_sent++;
        /* Those pieces' hashes no longer match the panel: send them next time. */
        a->band_stale |= pieces_over(p->band_rows, x, y, w, h);
    }
    return true;
}

/* Issue #38: only the bar changed (the reading's cells may have too): the
 * bar's rectangle, composed by the same app_draw clipped to it, in one
 * blit, and only when its pixels differ from what the panel has. */
static bool bar_alone_ok(const app_t *a)
{
    return !a->menu_open && a->screen == SCREEN_MEASURE &&
           BARG_W * (BARG_H + UI_BAR_BELOW) <= SCR_W * a->p->band_rows;
}

static void draw_bar_alone(app_t *a, bool gap)
{
    const platform_t *p = a->p;
    const int x = BARG_X, y = BARG_Y, w = BARG_W, h = BARG_H + UI_BAR_BELOW;
    if (gap) render_gap(a, false);
    fb_t f;
    fb_init_band(&f, p->band, w, h, x, y);
    app_draw(a, &f);
    uint32_t px = fnv1a(p->band, (size_t)w * h) | 1u;
    if (px == a->bar_px) return;                  /* the same pixels: a sub-pixel change */
    lcd_blit((uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h, p->band, (uint16_t)w);
    a->bar_px = px;
    a->bars_sent++;
    a->band_stale |= pieces_over(p->band_rows, x, y, w, h);
}

/* Draw the screen one band at a time and push only the bands that changed.
 * The same drawing code runs once per band, clipped to that band. Skipped
 * entirely when nothing app_draw reads has changed since the last frame;
 * clearing hash_valid forces a full redraw.
 * Issue #78: the main reading's rows go in vertical strips instead, as
 * tall as the digits and as wide as the band buffer allows (100 px), so a
 * column of a digit is replaced in one blit: no top-new, bottom-old tear. */
APP_HOT void app_render(app_t *a)
{
    const platform_t *p = a->p;
    int rows = p->band_rows;
    if (!p->band || rows <= 0) return;
    /* Nothing on screen changed: skip the compose (B56; 84 ms on the meter). */
    uint32_t rest = frame_rest_key(a), bar = bar_key(a), key = frame_key(a, rest, bar);
    if (a->hash_valid && key == a->frame_key) { a->frames_skipped++; return; }
    a->frames_drawn++;
    /* Only the reading's digits and the bar changed: those alone. */
    bool part = a->hash_valid && rest == a->frame_rest;
    bool digits = memcmp(a->drawn_reading, a->view.reading, sizeof a->drawn_reading) != 0;
    bool barred = bar != a->frame_bar;
    if (part && barred && !bar_alone_ok(a)) part = false;
    if (part && digits) part = draw_digit_cells(a);
    if (part && barred) draw_bar_alone(a, digits);
    a->frame_key = key;
    a->frame_rest = rest;
    a->frame_bar = bar;
    memcpy(a->drawn_reading, a->view.reading, sizeof a->drawn_reading);
    if (part) return;
    a->bar_px = 0;                                /* the full frame decides the bar's pixels */
    FOR_PIECES(rows, b, x, y, w, h) {
        if (b) render_gap(a, x > 0);
        fb_t f;
        fb_init_band(&f, p->band, w, h, x, y);
        app_draw(a, &f);
        uint32_t hash = fnv1a(p->band, (size_t)w * h);
        uint64_t bit = (uint64_t)1 << b;
        if (a->hash_valid && a->band_hash[b] == hash && !(a->band_stale & bit)) continue;
        /* Composing and sending a band together can take longer than a
         * conversion at 15 ms recording. */
        if (a->rec_fast) render_gap(a, false);
        a->band_hash[b] = hash;
        a->band_stale &= ~bit;
        lcd_blit((uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h, p->band, (uint16_t)w);
        a->bands_sent++;
    }
    a->hash_valid = true;
}
