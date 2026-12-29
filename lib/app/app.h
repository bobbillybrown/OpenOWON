/* The meter application: function selection, ranging, the reading pipeline
 * (filter -> REL -> overload -> autorange -> math), keys, and the screen.
 *
 * Runs unchanged on the meter and in the host simulator: everything it
 * touches is in platform_t. Call app_init() once and app_step() forever; it
 * never blocks.
 */
#ifndef APP_H
#define APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "acquire.h"
#include "datalog.h"
#include "savelist.h"
#include "link.h"
#include "wifipage.h"
#include "meas.h"
#include "meas_temp.h"
#include "menu.h"
#include "panel.h"
#include "platform.h"
#include "power.h"
#include "sound.h"
#include "scpi.h"
#include "settings.h"
#include "store.h"
#include "ui.h"

#define APP_DISPLAY_MS   200u    /* display update period */
#define APP_NPEND          4u    /* samples read during one frame (~150 ms; 16/s at SPEED F) */
#define APP_NPEND_REC      24u   /* the same at 15 ms recording: one comes every 13.3 ms on a
                                    4.9152 MHz front end, and the record screen takes up to 265 ms to draw */
#define APP_CLICK_MS      30u    /* key click (sound.c): stock beeps on every key press */
#define APP_DIODE_TH_MIN    1     /* diode threshold, 0.1 V steps: 0.1 .. 3.0 V */
#define APP_DIODE_TH_MAX   30
#define APP_DIODE_TH_DEF    7
#define APP_RTD_LEAD_MAX_MOHM 5000   /* PT100 lead correction up to 5 ohm (B27) */
#define APP_RTD_LEAD_STEP     50     /* menu step, milliohms */
#define APP_CJ_OFFSET_MAX     50     /* +-5.0 C, in 0.1 C (B29) */
#define APP_UCAL_N            16     /* readings averaged for a user-calibration step (B31) */
#define APP_DB_REF_MAX_CENTI 20000   /* dB REFERENCE: -200.00 .. +200.00 dBm, as CALC:DB:REF (issue #28) */
typedef enum { UCAL_JOB_IDLE = 0, UCAL_JOB_BUSY, UCAL_JOB_DONE, UCAL_JOB_ERR } ucal_job_state_t;
/* AC above the usable band (B20): under 1% error to ~4 kHz, -3 dB at
 * 8.4 kHz on stock (#288). Flagged when dual display knows the frequency.
 * The 5 V range had its own 500 Hz limit until #11 (the factory's ACC
 * trim): now flat within 0.5% to 8 kHz on the meter (2026-12-16). */
#define APP_AC_BAND_HZ      4000.0
/* 10 A input duty (B19): the spec allows above 7 A for 30 s, then 30 s off. */
#define APP_HIGH_A           7.0
#define APP_HIGH_A_ON_MS     30000u
#define APP_HIGH_A_REST_MS   30000u
#define APP_HIGH_A_BEEP_MS   1000u   /* the high-current warning beep */
/* Auto-hold (B15): freeze the display on a stable reading and beep. */
#define APP_AH_STABLE_N     5     /* display updates in tolerance (~1 s at 200 ms) */
#define APP_AH_STABLE_SLOW_N 2    /* ... at VLO and ULO: each is a 1-2 s mean (issue #70) */
#define APP_AH_TOL_FRAC     0.001 /* stable: within 0.1% of the reading ... */
#define APP_AH_TOL_COUNTS   10    /* ... or 10 counts of the range, whichever is more */
#define APP_AH_MIN_FRAC     0.02  /* a measurement, not idle leads: 2% of full scale */
#define APP_AH_NEW_FRAC     0.005 /* a new hold needs a reading 0.5% (or 50 counts) away */
/* Capacitance: one gate to the next scatters about +-0.3 % on the meter (10 uF
 * on 50 uF, 2026-12-16), so 0.1 % never held five in a row. Steady within 1 %,
 * and a new hold 1 % away, so the scatter alone does not re-latch. */
#define APP_AH_CAP_TOL_FRAC 0.01
#define APP_AH_CAP_NEW_FRAC 0.01

#define APP_NBANDS_MAX    64
#define APP_NTHEMES        8
#define APP_DIM_PCT       10     /* backlight while dimmed */
#define APP_NSPAN          3     /* graph time spans */
#define APP_RATE_REC       3     /* platform_t.afe_rate: the 15 ms rate for fast recording (B24) */
/* SPEED (B11; VLO and ULO: issue #70, EEVblog #359/#361). The stored codes
 * (settings byte 20, SYST:SETT speed): append only. VLO and ULO convert at
 * LOW's rate and show the mean of each 1 s / 2 s window. */
enum { APP_SPEED_LOW = 0, APP_SPEED_MID, APP_SPEED_HIGH, APP_SPEED_VLO, APP_SPEED_ULO, APP_NSPEED };
#define APP_VLO_MS      1000u
#define APP_ULO_MS      2000u
/* AC volts and current (issue #77): R22 stays, so SPEED averages the RMS
 * sums (one every ~240 ms on our meter) over a window: MID ~2, LOW ~3. */
#define APP_AC_MID_MS    500u
#define APP_AC_LOW_MS    750u
/* Issue #32: autoranging's anti-hunting guard. After leaving a range
 * upwards, going back down onto it waits this long after the overload (and
 * after arriving on the range it is on) and takes two samples in a row
 * under 90% of its full scale; after twice this long on one range the
 * guard lapses. Leaving the same range upwards again within APP_RG_TRIP_MS
 * of the guard letting go of it is a hunt: the wait doubles, up to
 * 2^APP_RG_TRIPS_MAX times. */
#define APP_RG_HOLD_MS  2000u
#define APP_CAP_BACK_MS 10000u         /* capacitance: up on over range and back down within this: called too soon */
#define APP_RG_TRIP_MS 10000u
#define APP_RG_TRIPS_MAX   3
#define APP_RLOG_N         8     /* DIAG:RANGE?: the autorange steps kept */
#define APP_NREC_INT       9     /* recording intervals (the first, 15 ms, is B24 fast recording) */

#ifndef APP_VERSION
#define APP_VERSION "OpenOWON-0.2.6-rc2"   /* tools tell us from stock by "OpenOWON" (older builds: "XDM1241-OPEN") */
#endif

typedef enum { SCREEN_MEASURE = 0, SCREEN_GRAPH, SCREEN_RECORD, SCREEN_SAVED } app_screen_t;
typedef enum { MATH_OFF = 0, MATH_STATS, MATH_DBM } app_math_t;

/* Everything that ends up on screen, as text. Tests assert on this; the
 * renderer draws only from this. */
typedef struct {
    char reading[24];
    /* The bar under the reading (B37; issue #38). frame_rest_key leaves
     * these out (bar_key has them, so the bar can be redrawn on its own):
     * keep them together, between reading and unit. */
    float   bar_frac;         /* reading / full scale */
    bool    bar;
    uint8_t bar_mode;         /* ui_bar_mode_t */
    char unit[16];
    char status[48];          /* "UCAL REC DUAL RMT HOLD A-HOLD REL HI-RES STATS" is 46 */
    char range[32];
    char func[16];
    char sub[80];             /* secondary line: stats, duty, cold junction, dBm, dual */
    char sub2[128];           /* a second line (power: energy, charge, time) */
    char key_label[UI_NKEYS][12];
    char key_value[UI_NKEYS][16];
    uint8_t key_off;                  /* bit i: soft key i does nothing now (drawn greyed) */
    uint8_t key_sel;                  /* bit i: soft key i is under the cursor */
    bool overload;
    bool hold;
    bool hires;               /* the reading's last digit is HI-RES's extra one (issue #24) */
    bool low;                 /* AC below 1% of the range: reading is "LOW", drawn as a word (issue #71) */
    int8_t  battery;          /* B47: 0-100, -1 not measured */
    int16_t cursor;           /* record screen: plot point under the cursor, -1 none (B36) */
    char menu_value[MI_COUNT][20];   /* Utility menu, when open */
    char wifi_line[WIFI_NLINES][48]; /* B42: Utility -> WI-FI page */
    uint8_t wifi_nlines;
    bool wifi_qr;                    /* the page shows its two QR codes */
    char notice[48];          /* B48: a power-off warning, over every screen */
} app_view_t;

typedef struct app {
    const platform_t *p;
    acq_t          acq;
    /* A sample completed while a frame was drawing (acquisition keeps
     * running between bands); handled at the start of the next step. */
    uint8_t        npend;             /* how many, in pend[] below */
    meas_filter_t  filt;

    meas_fn_t fn;
    int       range[MEAS_NFUNC];      /* remembered per function */
    bool      autorange;
    bool      period;                 /* frequency: show period */

    /* latest display update */
    bool      have;
    double    value;                  /* SI, before REL */
    double    aux;
    double    tc_emf_mv;              /* type K: last EMF as measured, mV; NaN if none (B26) */
    double    rtd_ohm;                /* PT100: last resistance as measured; NaN if none (B27) */
    uint16_t  rtd_lead_mohm;          /* preference: PT100 lead resistance, milliohms (B27) */
    int8_t    cj_offset_dc;           /* preference: cold-junction offset, 0.1 C steps (B29) */
    bool      rec_roll;               /* preference: when the log is full, overwrite the oldest (B35) */
    bool      terminal;               /* preference: SCPI terminal mode, echo and editing (B45) */
    ucal_t    ucal;                   /* user calibration (B31) */
    struct {
        ucal_job_state_t st;
        bool      gain;               /* gain step (else zero) */
        meas_fn_t fn;
        int       range;
        double    target, sum;
        int       n, err;
    } cal_job;
    int16_t   rec_cursor;             /* B36: plot point under the cursor, -1 = none */
    uint8_t   rec_step;               /* B36: cursor step, 1 or 16 points */
    bool      high_a;                 /* B19: above APP_HIGH_A on the A jack */
    uint32_t  high_a_since;
    uint32_t  high_a_off_at;          /* when it last dropped below (rest timer) */
    bool      high_a_rest;            /* resting after a long high-current run */
    uint32_t  high_a_beep_at;          /* the last high-current warning beep */
    bool      overload;
    bool      sample_over;            /* a conversion flagged over-range since the last update */
    uint8_t   rate_set;               /* SPEED last given to the board, +1 (0: never) */
    bool      hunting;                /* autoranging: decide on every sample until a range holds */
    uint8_t   low_run;                /* consecutive samples clearly below the range */
    double    hunt_prev;              /* ohms hunting: a fast sample >= 40 ms old (it must agree) */
    uint32_t  hunt_prev_at;
    uint32_t  cap_over_at;            /* capacitance: when a range was called over range without a value; 0: no more */
    int8_t    cap_over_r;             /* ... and which one */
    int8_t    hunt_from;              /* hunting: the range the last step came from (-1: none) */
    bool      hunt_prev_over, hunt_have;
    bool      show_now;               /* a range has just held: update the display at once */
    /* Issue #32: the range autoranging last left upwards (an overload, or
     * over 105%), -1 for none, and when; samples in a row under 90% and
     * under 50% of its full scale. */
    int8_t    rg_k;
    uint8_t   rg_low, rg_vlow;
    uint32_t  rg_at;                  /* the overload, or arriving on the present range since */
    uint8_t   rg_trips;               /* hunts caught: the wait is APP_RG_HOLD_MS << rg_trips */
    int8_t    rg_down_k;              /* the range the guard last let a step down onto (-1: none) */
    uint32_t  rg_down_at;
    struct {                          /* DIAG:RANGE?: the last autorange steps */
        uint32_t t;                   /* ms */
        float    v;                   /* the reading that moved it, SI */
        uint8_t  fn, from, to, flags; /* flags: 1 overload, 2 hunting */
    } rlog[APP_RLOG_N];
    uint16_t  rlog_n;                 /* steps since power-on: the next slot is rlog_n % APP_RLOG_N */

    bool      hold;
    bool      autohold;               /* preference: auto-hold on (B15) */
    uint8_t   bargraph;               /* preference: APP_BAR_OFF / _ON / _CENTRE (B37, issue #38) */
    bool      fixed_digits;           /* preference: equal-width digits (forum #327; 0.2.0) */
    bool      hires;                  /* preference: one digit more in DC volts (issue #24) */
    uint8_t   batt_gauge;             /* preference: APP_GAUGE_AUTO / _ON / _OFF (issue #1) */
    uint8_t   serial_show;            /* preference: APP_SERIAL_FULL / _LAST4 / _HIDDEN (issue #19) */
    /* Issue #38: the bar follows every conversion, not the display tick:
     * the last one, on the range it was taken on (-1: none since a restart). */
    double    bar_val;                /* SI, before REL */
    int8_t    bar_range;
    bool      bar_over;
    bool      ah_holding;             /* the display shows ah_value */
    double    ah_value;               /* held raw reading (before REL), SI */
    int       ah_range;
    double    ah_prev;                /* last reading, for the stability test */
    uint8_t   ah_stable;              /* consecutive readings in tolerance */
    bool      ah_trig;                /* auto-hold: this reading took a hold (status green once) */
    bool      ah_away;                /* auto-hold: the reading left (not real) since the hold */
    bool      rel;
    int8_t    rel_code;               /* REL: the range the difference was last formatted on (-1: none) */
    double    rel_value;
    app_math_t math;
    int       rref_idx;               /* dBm reference impedance */
    double    st_min, st_max, st_sum;
    uint32_t  st_n;

    uint16_t  cont_threshold;         /* ohms, default 50 (stock prefs +0x14) */
    uint8_t   diode_th_dv;            /* diode beep threshold, 0.1 V steps (B18), default 7 */
    bool      beeper;
    bool      beeping;                /* continuity wants the tone */
    sound_t   snd;                    /* beeper: pitch, volume, style (B57) */
    bool      junction;               /* diode: a forward drop is across the leads */

    uint8_t   backlight_pct;
    uint8_t   dim_idx;                /* menu_dim_s[] */
    bool      dimmed;
    uint32_t  last_key_at;
    /* B48: switching itself off (power.h) */
    uint8_t   auto_off_idx;           /* preference: pwr_auto_min[], 0 = never */
    bool      low_batt_off;           /* preference: off on an empty cell (default on) */
    pwr_t     pwr;
    uint32_t  last_active_at;         /* a key or a command */
    bool      pwr_off_due;            /* ask the board once the frame showing it is drawn */
    int8_t    pwr_left_shown;         /* the warning's seconds last drawn */
    uint32_t  pwr_note_until;         /* "did not take" shown until */
    uint8_t   baud_idx;               /* menu_baud[] */
    uint32_t  baud_set;               /* last rate given to the board */
    int       theme_idx;
    uint8_t   rate;                   /* SPEED: APP_SPEED_* (0 S, 1 M, 2 F, 3 VLO, 4 ULO) */
    meas_tunit_t temp_unit;
    bool      db_mode;                /* MATH_DBM shows dB relative to db_ref */
    int32_t   db_ref_centi;           /* preference: dB reference, 0.01 dBm (issue #28) */

    /* remote control */
    scpi_t    scpi;
    bool      remote;                 /* front panel locked except RUN/STOP = local */

    /* link mode (B42): the ESP32 front end's stream */
    bool      link;                   /* claimed (SYST:LINK ON); never at power-on */
    bool      link_seen;              /* an ESP32 Link reported Wi-Fi since power-on: the WI-FI rows show (0.2.0) */
    uint32_t  link_seq;               /* R records sent */
    uint32_t  link_state_hash;        /* of the last S record */
    uint32_t  link_view_hash;         /* of the last D record */
    uint32_t  link_state_at;          /* last state check, ms */
    uint32_t  link_state_sent;        /* last S record sent, ms (a keepalive every 2 s) */
    double    link_sec;               /* latest secondary reading, for R records */
    bool      link_have_sec;
    uint8_t   wifi_on;                /* preference: the ESP32's radio on (1) or off */
    uint8_t   wifi_setup_req;         /* Utility -> WI-FI SETUP presses (the ESP32 watches it) */
    link_wifi_t wifi;                 /* status the ESP32 reports */
    bool      wifi_page;              /* Utility -> WI-FI SETUP is open */
    uint8_t   wifi_qr[2][WIFI_QR_BYTES]; /* from the ESP32: join, open the page */
    uint8_t   wifi_qr_size[2];        /* modules a side, 0: none yet */

    /* persistence */
    store_t   store;
    uint8_t   saved[SETTINGS_MAX_LEN];
    size_t    saved_len;
    bool      save_pending;
    uint32_t  changed_at;
    uint32_t  saves;                  /* statistics */

    /* dual display (stock parity: ACV/ACI + frequency, manual p. 27) */
    bool      dual;
    bool      dual_menu;              /* choosing the secondary on the softkeys */
    bool      dual_swapped;           /* the secondary is shown as the main reading */
    meas_fn_t dual_fn;                /* the secondary: MEAS_FREQ, or the same input's AC/DC (B23) */
    bool      sec_over;               /* the secondary overloaded its range */
    bool      sec_have;
    double    sec_value;              /* secondary reading, SI */

    /* B21: power. DC current is the main reading, DC volts the secondary
     * (alternating one for one, its own autoranging), watts shown big, and
     * energy and charge integrated over time (trapezoid on millis()). */
    bool      power;
    int       pw_vrange;              /* the volts range */
    bool      pw_have;                /* pw_w is valid */
    double    pw_w;                   /* latest V x I, W, signed */
    double    pw_wh, pw_ah;           /* since entering power or the last clear, signed */
    uint32_t  pw_ms;                  /* time integrated, ms */
    bool      pw_prev_ok;
    double    pw_prev_w, pw_prev_a;
    uint32_t  pw_prev_at;

    app_screen_t screen;
    bool      menu_open;
    int       menu_sel;
    bool      menu_armed;             /* LOAD DEFAULTS waits for a second press */
    bool      cal_page;               /* B32: the calibration page, from Utility -> CALIBRATION */

    /* The panel framework (docs/ui-panel-framework.md): a second level of
     * menu for the function being measured. level 0 is closed; the stack
     * holds the pages of the open levels. */
    uint8_t   panel_level;
    uint8_t   panel_stack[PANEL_STACK];
    uint8_t   panel_sel;              /* the row under the cursor */
    uint8_t   panel_pick;             /* 0: none; else the row + 1 that opened the picker */
    app_key_t panel_owner;            /* the key that opened the picker: it cycles the choices */
    int16_t   pset[MEAS_NFUNC][PANEL_NSLOT];   /* the functions' own settings */
    uint8_t   cal_sel;

    /* graph */
    uint8_t   span_idx;               /* app_span_decim[] */
    bool      graph_fixed;            /* scale: the range's full scale, not the trace */
    bool      graph_hist;             /* the graph screen shows a histogram (B38) */
    uint8_t   mini;                   /* B58, measure screen: 0 none, 1 trend, 2 histogram under the reading */
    bool      graph_paused;
    double    acc_sum;                /* averaging readings into one trace point */
    uint16_t  acc_n;

    /* recording (lib/datalog) */
    dlog_t    log;
    uint8_t   rec_int_idx;            /* app_rec_interval_ms[] */
    bool      rec_manual;             /* a point per F4 press instead of a timer */
    uint32_t  rec_next_at;
    bool      rec_fast;               /* B24: recording every 15 ms conversion */
    uint32_t  last_frame_at;          /* B24: frames are paced while rec_fast */
    app_key_t keyq[4];                /* keys scanned between bands, run next step */
    uint8_t   nkeyq;
    trace_t   rec_trace;              /* the session, resampled for the screen */
    uint32_t  rec_trace_count;        /* log.count when rec_trace was built */
    uint32_t  rec_trace_session;

    /* saved readings (lib/savelist; forum #331) */
    savelist_t slist;
    int16_t   save_sel;               /* SAVED screen: the row under the cursor */
    bool      save_clear_armed;       /* CLEAR pressed once: the second press clears */
    char      save_note[24];          /* "SAVED #3" for a moment on the measure screen */
    uint32_t  save_note_until;

    const theme_t *theme;
    trace_t   trace;

    uint32_t  last_update;
    bool      dirty;
    uint32_t  band_hash[APP_NBANDS_MAX];
    bool      hash_valid;
    uint64_t  band_stale;             /* bands digit cells were drawn into: send them on the next full frame */
    uint32_t  frame_rest;             /* frame_key without the reading */
    char      drawn_reading[24];      /* the reading as last drawn */
    uint32_t  cells_sent;             /* statistics: digit cells sent on their own */
    uint32_t  frame_bar;              /* bar_key of the last frame */
    uint32_t  bar_px;                 /* hash of the bar's pixels on the panel, 0 unknown */
    uint32_t  bars_sent;              /* statistics: the bar sent on its own (issue #38) */
    uint32_t  bands_sent;             /* statistics: bands pushed to the panel */
    uint32_t  frame_key;              /* fingerprint of what the last frame drew */
    uint32_t  frames_drawn;           /* statistics: frames composed */
    uint32_t  frames_skipped;         /* statistics: frames skipped, nothing changed */
    uint32_t  samples;                /* statistics: samples taken (B11: SPEED on the meter) */

    app_view_t view;
    acq_sample_t   pend[APP_NPEND_REC];   /* read between bands of a frame; last, as it is long: the code to reach what follows would grow */
} app_t;

extern const theme_t *const app_themes[APP_NTHEMES];
extern const uint8_t app_span_decim[APP_NSPAN];     /* readings per trace point */
extern const uint32_t app_rec_interval_ms[APP_NREC_INT];

void app_init(app_t *a, const platform_t *p);
void app_step(app_t *a);

/* Exposed for tests and the simulator. */
void app_key(app_t *a, app_key_t k);
/* Play a one-shot beeper sound, if the beeper is on (B57). */
void app_sound(app_t *a, snd_event_t e);
/* B31: start a user-calibration step on the current function and range
 * (manual range); it averages APP_UCAL_N uncorrected readings, then
 * stores. Returns 0, or -1 (function not calibrated), -7 (autoranging),
 * -8 (a step is already running). Progress in a->cal_job. */
int  app_ucal_start(app_t *a, bool gain, double target);
void app_select(app_t *a, meas_fn_t fn);
/* Reconfigure the front end for the current function and range: the AFE, the
 * filter and the measurement window start again. */
void app_restart(app_t *a);
/* Does the board offer the A jack for the current functions? (On our meter AC
 * current has only the mA jack's lower ranges, 2026-11-16.) */
bool app_jack_avail(const app_t *a);
/* B32: the calibration page's rows: every factory slot, its gain and zero,
 * the user correction on it, and BAD if implausible. */
int  app_cal_rows(void);
bool app_cal_row(const app_t *a, int i, meas_fn_t *fn, int *range,
                 char *label, size_t lcap, char *val, size_t vcap);
/* The board measures fn (platform_t.fn_avail). */
bool app_fn_avail(const app_t *a, meas_fn_t fn);
void app_build_view(app_t *a);
int  app_battery_pct(int mv);     /* B47: 0-100 from the cell's mV, -1 if unknown */
/* BAR GRAPH (B37; issue #38, EEVblog #390), settings byte 29: ON is the
 * reading's size over the whole width, either sign, a minus at the left for
 * negative; CENTRE is B37's bar, zero in the middle for DC and REL. */
#define APP_BAR_OFF     0
#define APP_BAR_ON      1
#define APP_BAR_CENTRE  2
#define APP_NBAR        3
extern const char *const app_bar_name[APP_NBAR];         /* OFF, ON, CENTRE */
/* Issue #1: meters without a cell. The battery gauge setting: */
#define APP_GAUGE_AUTO  0         /* shown unless the meter has no cell */
#define APP_GAUGE_ON    1
#define APP_GAUGE_OFF   2
#define APP_NGAUGE      3
/* Issue #19: how much of the serial number the Utility menu shows (display
 * only; *IDN? keeps it whole). Stored: append only. */
#define APP_SERIAL_FULL   0
#define APP_SERIAL_LAST4  1
#define APP_SERIAL_HIDDEN 2
#define APP_NSERIAL       3
extern const char *const app_serial_show[APP_NSERIAL];   /* FULL, LAST 4, HIDDEN */
/* Below this the meter can't be running on a Li-ion cell (protection cuts
 * it off well above), so it runs from USB with none fitted. */
#define APP_BATT_NONE_MV 2800
/* True when the meter has no cell: its factory record names a model other
 * than the XDM1241 (the XDM1041 and XDM2041 have none), or the battery
 * reads below APP_BATT_NONE_MV. An unknown model goes by the reading. */
bool app_battery_none(const app_t *a, int mv);
bool app_cell_known(const app_t *a);   /* B48: the model is an XDM1241 */
void app_draw(const app_t *a, fb_t *f);    /* draw the view into any window */
void app_render(app_t *a);                 /* draw + push changed bands to the panel */

/* Remote control (app_scpi.c). */
void app_scpi_init(app_t *a);
/* The value MEAS? reports: SI (or C/F/K, or dB/dBm in that math mode). */
bool app_measurement(const app_t *a, double *v);
/* FUNC? names without quotes: "VOLT", "VOLT AC", "RES", ... */
const char *app_scpi_fn_name(meas_fn_t fn);
/* RANGE? reply text, in stock's exact form ("5 V", "5 K\u03a9", "500 uA", "Hz"). */
size_t app_scpi_range_text(char *out, size_t cap, meas_fn_t fn, int range, bool period);
void app_reset_defaults(app_t *a);       /* measurement state (*RST) */
/* Dual display: is fn able to have a secondary (stock: ACV, ACI), and switch
 * it on with frequency as the secondary, or off. */
bool app_dual_possible(meas_fn_t fn);
/* The other half of the same input (B23): DC for AC volts/current and back;
 * MEAS_NFUNC if none. */
meas_fn_t app_dual_partner(meas_fn_t fn);
/* Dual display with fn2 as the secondary: MEAS_FREQ (AC only, as stock) or
 * app_dual_partner(). Returns false if not possible. */
bool app_dual_on_fn(app_t *a, meas_fn_t fn2);
/* The secondary as displayed: value and unit ("50.000", "Hz"). */
void app_dual_sec_text(const app_t *a, char *val, size_t vcap, char *unit, size_t ucap);
void app_dual_on(app_t *a);
void app_dual_off(app_t *a);
/* B21: power and energy on DC current (DUAL -> F3 POWER, SCPI FUNC2 POW).
 * False if the board can't, or the main function isn't DC current. */
bool app_power_on(app_t *a);
void app_power_clear(app_t *a);   /* energy, charge and time back to 0 */
void app_factory_defaults(app_t *a);     /* that, plus every preference */
/* MATH (issue #28): MATH_OFF, MATH_STATS, or MATH_DBM showing dBm (db
 * false) or dB against db_ref_centi (db true). dBm and dB only in DC and AC
 * volts (elsewhere: off). Statistics start again, and the graph when its
 * unit changes. The MATH key and CALC:FUNC both come here. */
void app_math_set(app_t *a, app_math_t m, bool db);
void app_apply_prefs(app_t *a);          /* push backlight, theme, baud to the board */
/* Recording. The value logged is app_measurement()'s, or DLOG_OVERLOAD. */
int  app_rec_start(app_t *a);           /* 0, or -1 with no log storage */
void app_rec_stop(app_t *a);
int  app_rec_point(app_t *a);           /* one point now (manual mode) */
uint8_t app_rec_tag(const app_t *a);    /* what else decides the logged unit */
/* Saved readings: save what the display shows now. Returns the new count,
 * -1 full, -2 flash refused or no storage, -3 nothing to save yet. */
int  app_save_point(app_t *a);
/* Row i of the SAVED screen, oldest first: "#12  14:05:32" and "1.2345 V DC". */
bool app_saved_row(const app_t *a, int i, char *lab, size_t ln, char *val, size_t vn);
/* A logged value as the display shows it, on the range that holds it: the
 * number and unit (with spaces), and stock's function name for INT:RECord?. */
const char *app_point_text(uint8_t fn, uint8_t tag, float f, char *num, size_t ncap,
                           char *unit, size_t ucap);
/* Time shown across the graph for span index i, in seconds (a point a
 * display tick: VLO and ULO stretch it). */
uint32_t app_span_seconds(const app_t *a, int i);

/* SPEED (issue #70). Names by stored code ("LOW", ..., "VLO", "ULO"). */
extern const char *const app_speed_name[APP_NSPEED];
/* One step along ULO < VLO < LOW < MID < HIGH: the menu stops at the ends,
 * F5 wraps from HIGH to ULO. */
uint8_t  app_speed_step(uint8_t code, int dir, bool wrap);
/* The AD1 rate SPEED asks of the board (platform_t.afe_rate): VLO and ULO
 * convert at LOW's. */
int      app_ad1_rate(const app_t *a);
/* The averaging window, ms: 1000 at VLO, 2000 at ULO in the functions
 * SPEED applies to (DC volts, DC current, ohms, temperature, AC volts and
 * current), not in power (its watts and integrals follow every V/I pair);
 * in AC also 750 at LOW and 500 at MID (issue #77); 0 elsewhere, where the
 * display ticks every APP_DISPLAY_MS. */
uint32_t app_window_ms(const app_t *a);
/* Start a new window now (a REL change; a restart does it too). */
void     app_window_restart(app_t *a);

#endif
