/* lib/app on the simulated board.
 *
 * Unit tests for readout (limits from the manual, formatting, autorange),
 * then end to end: a physical input on the simulated HY3131 goes through the
 * real driver, the bit-level bus model, acquisition, lib/measure, the app,
 * band rendering, the real LCD driver and the panel decoder.
 */
#include <unity.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "clock.h"
#include "hy3131.h"
#include "readout.h"
#include "meas_temp.h"
#include "sim_board.h"
#include "sim_flash.h"
#include "setreg.h"
#include "wifipage.h"
#include "power.h"

static app_t app;
static sim_world_t *w;

void setUp(void)
{
    sim_board_init(NULL);
    w = sim_hy3131_world();
    app_init(&app, sim_board_platform());
}
void tearDown(void) {}

#define READS(s)  TEST_ASSERT_EQUAL_STRING((s), app.view.reading)

/* The current functions have a panel of their own (docs/ui-panel-framework.md):
 * F5 opens it ("MORE"), F3 switches the INPUT row between the mA jack and the
 * A jack, F5 goes back. */
static void pick_jack(app_t *a, int want)  /* 0: the mA jack, 1: the A jack */
{
    app_key(a, KEY_F5);                     /* MORE: the rail opens */
    app_key(a, KEY_F1);                     /* INPUT: the modal with the jacks */
    int cur = a->range[MEAS_DCI] >= READOUT_CURRENT_A_FIRST ? 1 : 0;
    if (cur != want) {
        /* the modal's cursor moves and the value moves with it; the Range
         * key takes the choice and closes */
        app_key(a, want ? KEY_DOWN : KEY_UP);
        app_key(a, KEY_LEFT);
    }
    app_key(a, KEY_F5);                     /* close the modal */
    app_key(a, KEY_F5);                     /* back to the measurement */
}
static void pick_a_jack(app_t *a) { pick_jack(a, 1); }

/* ---- readout -------------------------------------------------------------- */

static void test_overload_limits_from_manual(void)
{
    TEST_ASSERT_EQUAL_DOUBLE(1050.0, readout_limit(MEAS_DCV, 5));
    TEST_ASSERT_EQUAL_DOUBLE(787.5, readout_limit(MEAS_ACV, 4));
    TEST_ASSERT_EQUAL_DOUBLE(10.5, readout_limit(MEAS_DCI, 5));
    TEST_ASSERT_EQUAL_DOUBLE(55e6, readout_limit(MEAS_OHM2, 5));
    TEST_ASSERT_EQUAL_DOUBLE(50500e-6, readout_limit(MEAS_CAP, 6));
    TEST_ASSERT_DOUBLE_WITHIN(1e-12, 5.5, readout_limit(MEAS_DCV, 2));      /* 10% over */
    TEST_ASSERT_DOUBLE_WITHIN(1e-15, 55e-3, readout_limit(MEAS_DCV, 0));
    TEST_ASSERT_TRUE(readout_overload(MEAS_DCV, 2, 5.51));
    TEST_ASSERT_FALSE(readout_overload(MEAS_DCV, 2, -5.49));
}

static void test_value_resolution(void)
{
    char b[24];
    readout_value(b, sizeof b, MEAS_DCV, 0, 12.3456e-3, false); TEST_ASSERT_EQUAL_STRING("12.346", b);
    readout_value(b, sizeof b, MEAS_DCV, 1, 0.12345, false);    TEST_ASSERT_EQUAL_STRING("123.45", b);
    readout_value(b, sizeof b, MEAS_DCV, 2, 1.23456, false);    TEST_ASSERT_EQUAL_STRING("1.2346", b);
    readout_value(b, sizeof b, MEAS_DCV, 5, 999.94, false);     TEST_ASSERT_EQUAL_STRING("999.9", b);
    readout_value(b, sizeof b, MEAS_DCV, 2, -0.00001, false);   TEST_ASSERT_EQUAL_STRING("0.0000", b);
    readout_value(b, sizeof b, MEAS_OHM2, 4, 1.5e6, false);     TEST_ASSERT_EQUAL_STRING("1.5000", b);
    readout_value(b, sizeof b, MEAS_DCV, 2, 9.0, true);         TEST_ASSERT_EQUAL_STRING("overload", b);
    readout_value(b, sizeof b, MEAS_CONT, 0, 2000.0, true);     TEST_ASSERT_EQUAL_STRING("Open", b);
    readout_value(b, sizeof b, MEAS_FREQ, 1, 1234.5, false);    TEST_ASSERT_EQUAL_STRING("1.2345", b);
    /* only glyphs the stock big font has */
    const char *ok = "-.0123456789overladOpn ";
    readout_value(b, sizeof b, MEAS_DCV, 3, -12.3, false);
    for (const char *c = b; *c; c++) TEST_ASSERT_NOT_NULL(strchr(ok, *c));
}

/* readout_value_ex's numeric branches as they were, with pow(): the
 * power-of-ten table must format every reading identically. */
static void value_ref(char *out, size_t cap, meas_fn_t fn, int range, double si, int extra)
{
    if (fn == MEAS_FREQ) {
        double v = si / pow(10.0, meas_unit_exp(fn, range));
        int dec = 5, a = (int)fabs(v);
        while (a >= 10) { a /= 10; dec--; }
        snprintf(out, cap, "%.*f", dec - 1 < 0 ? 0 : dec - 1, v);
        return;
    }
    int dec = 5, fs = meas_fullscale(fn, range);
    while (fs >= 10) { fs /= 10; dec--; }
    dec -= 1;
    if (dec < 0) dec = 0;
    dec += extra;
    double v = si / pow(10.0, meas_unit_exp(fn, range));
    if (fabs(v) < 0.5 * pow(10.0, -dec)) v = 0.0;
    snprintf(out, cap, "%.*f", dec, v);
}

static void test_value_matches_pow(void)
{
    static const meas_fn_t fns[] = { MEAS_DCV, MEAS_ACV, MEAS_DCI, MEAS_ACI, MEAS_OHM2, MEAS_OHM4,
                                     MEAS_CAP, MEAS_FREQ };
    char got[48], want[48], m[96];
    for (unsigned k = 0; k < sizeof fns / sizeof fns[0]; k++)
        for (int r = 0; r < meas_nranges(fns[k]); r++)
            for (int extra = 0; extra <= 2; extra++)
                for (int i = 0; i <= 22 * 100; i++)
                    for (int sign = -1; sign <= 1; sign += 2) {
                        double si = sign * pow(10.0, -13.0 + i / 100.0);   /* 0.1 pA .. 1 GHz */
                        readout_value_ex(got, sizeof got, fns[k], r, si, false, extra);
                        value_ref(want, sizeof want, fns[k], r, si, extra);
                        if (strcmp(got, want)) {
                            snprintf(m, sizeof m, "fn %d range %d extra %d: %.17g", fns[k], r, extra, si);
                            TEST_ASSERT_EQUAL_STRING_MESSAGE(want, got, m);
                        }
                    }
}

static void test_units_and_labels(void)
{
    char b[24];
    TEST_ASSERT_EQUAL_STRING("mV DC", readout_unit(MEAS_DCV, 0, false));
    TEST_ASSERT_EQUAL_STRING("uA AC", readout_unit(MEAS_ACI, 0, false));
    TEST_ASSERT_EQUAL_STRING("MOhm", readout_unit(MEAS_OHM2, 5, false));
    TEST_ASSERT_EQUAL_STRING("nF", readout_unit(MEAS_CAP, 0, false));
    TEST_ASSERT_EQUAL_STRING("ms", readout_unit(MEAS_FREQ, 4, true));
    readout_range_label(b, sizeof b, MEAS_DCV, 2);  TEST_ASSERT_EQUAL_STRING("5 V", b);
    readout_range_label(b, sizeof b, MEAS_OHM2, 3); TEST_ASSERT_EQUAL_STRING("500 kOhm", b);
}

static void test_autorange_rules(void)
{
    TEST_ASSERT_EQUAL_INT(5, readout_autorange(MEAS_DCV, 2, 6.0, true));      /* overload: to the top */
    TEST_ASSERT_EQUAL_INT(2, readout_autorange(MEAS_DCV, 2, 5.2, false));     /* 104%: stays, shows 5.2000 */
    TEST_ASSERT_EQUAL_INT(3, readout_autorange(MEAS_DCV, 2, 5.3, false));     /* 106%, not overload: +1 */
    TEST_ASSERT_EQUAL_INT(4, readout_autorange(MEAS_DCV, 5, 400.0, false));   /* down: straight to 500 V */
    TEST_ASSERT_EQUAL_INT(0, readout_autorange(MEAS_DCV, 3, 0.01, false));    /* 50 V -> 50 mV in one jump */
    /* 10 mV read on the 1000 V range is +-60 mV (3 counts): 50 mV could
     * overload and bounce back to the top, so stop at 500 mV first. */
    TEST_ASSERT_EQUAL_INT(1, readout_autorange(MEAS_DCV, 5, 0.01, false));
    TEST_ASSERT_EQUAL_INT(0, readout_autorange(MEAS_DCV, 1, 0.01, false));
    TEST_ASSERT_EQUAL_INT(5, readout_autorange(MEAS_OHM2, 0, 1e12, true));    /* open: top */
    TEST_ASSERT_EQUAL_INT(3, readout_autorange(MEAS_CAP, 2, 1.0, true));      /* cap: one step */
    TEST_ASSERT_EQUAL_INT(2, readout_autorange(MEAS_DCV, 2, 4.9, false));     /* stays */
    TEST_ASSERT_EQUAL_INT(2, readout_autorange(MEAS_DCV, 2, 0.46, false));    /* above 90% of 500 mV */
    TEST_ASSERT_EQUAL_INT(1, readout_autorange(MEAS_DCV, 2, 0.44, false));    /* below: down */
    TEST_ASSERT_EQUAL_INT(5, readout_autorange(MEAS_DCV, 5, 2000.0, true));   /* top stays */
    TEST_ASSERT_EQUAL_INT(0, readout_autorange(MEAS_DCV, 0, 0.0, false));
    TEST_ASSERT_EQUAL_INT(5, readout_autorange(MEAS_CAP, 4, 1.0, true));      /* on to the slope ranges */
    TEST_ASSERT_EQUAL_INT(4, readout_autorange(MEAS_CAP, 4, 510e-6, false));  /* up past 105%, as the other functions */
    TEST_ASSERT_EQUAL_INT(5, readout_autorange(MEAS_CAP, 4, 530e-6, false));
    TEST_ASSERT_EQUAL_INT(6, readout_autorange(MEAS_CAP, 6, 1.0, true));      /* top stays */
}

/* Issue #32: in AC a reading's uncertainty when going down is 1% of the
 * range it was read on (issue #71's LOW floor), not three counts: 0.6 V
 * on 750 V never picks 500 mV, it goes to 50 V, then 5 V. DC keeps the
 * three counts. */
static void test_autorange_ac_down_allows_the_low_floor(void)
{
    TEST_ASSERT_EQUAL_INT(2, readout_autorange(MEAS_ACV, 4, 0.6, false));     /* 750 V -> 50 V */
    TEST_ASSERT_EQUAL_INT(1, readout_autorange(MEAS_ACV, 2, 0.6, false));     /* 50 V -> 5 V */
    TEST_ASSERT_EQUAL_INT(1, readout_autorange(MEAS_ACV, 1, 0.6, false));     /* holds on 5 V */
    TEST_ASSERT_EQUAL_INT(2, readout_autorange(MEAS_ACV, 4, 0.0, false));     /* LOW on 750 V: 50 V, not 500 mV */
    TEST_ASSERT_EQUAL_INT(0, readout_autorange(MEAS_ACV, 1, 0.3, false));     /* 5 V -> 500 mV */
    TEST_ASSERT_EQUAL_INT(1, readout_autorange(MEAS_ACV, 1, 0.446, false));   /* 0.446 + 1% of 5 V > 500 mV */
    TEST_ASSERT_EQUAL_INT(2, readout_autorange(MEAS_ACI, 3, 1e-3, false));    /* 1 mA on 500 mA: 50 mA */
    TEST_ASSERT_EQUAL_INT(1, readout_autorange(MEAS_DCI, 3, 1e-3, false));    /* DC: straight to 5 mA */
    TEST_ASSERT_EQUAL_INT(2, readout_autorange(MEAS_DCV, 5, 0.6, false));     /* DC: 1000 V -> 5 V */
    TEST_ASSERT_EQUAL_INT(3, readout_autorange(MEAS_ACV, 3, 300.0, false));   /* in range: unchanged */
}

/* ---- bus and display plumbing ---------------------------------------------- */

static void test_bus_model_round_trips_through_driver(void)
{
    hy3131_init(&sim_hy3131_io);
    hy3131_write8(HY_R22, 0xA5);
    TEST_ASSERT_EQUAL_HEX8(0xA5, sim_hy3131_reg(HY_R22));
    TEST_ASSERT_EQUAL_HEX8(0xA5, hy3131_read8(HY_R22));
    uint8_t in[3] = { 1, 2, 3 }, out[3];
    hy3131_write_burst(HY_R2A, in, 3);
    hy3131_read_burst(HY_R2A, out, 3);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(in, out, 3);
}

static rgb565_t full[SCR_W * SCR_H];

/* The panel, assembled band by band through the LCD driver, must equal one
 * full-screen draw of the same view. */
static void test_band_render_matches_full_render(void)
{
    w->dcv = 3.3;
    sim_board_run(&app, 1000);
    fb_t f;
    fb_init(&f, full, SCR_W, SCR_H);
    app_draw(&app, &f);
    TEST_ASSERT_EQUAL_MEMORY(full, sim_lcd_pixels(), sizeof full);
}

static void test_only_changed_bands_are_sent(void)
{
    w->dcv = 1.0;
    sim_board_run(&app, 1000);
    uint32_t sent = app.bands_sent;
    app.dirty = true;
    sim_board_run(&app, 1);                  /* same view: nothing to send */
    TEST_ASSERT_EQUAL_UINT32(sent, app.bands_sent);
    w->dcv = 2.0;
    sim_board_run(&app, 500);
    uint32_t delta = app.bands_sent - sent;   /* a digit alone goes as its cell, no band */
    TEST_ASSERT_TRUE((delta > 0 || app.cells_sent > 0) && delta < (SCR_H / SIM_BAND_ROWS));
}

/* ---- end to end ---------------------------------------------------------------- */

static void test_dcv_reading(void)
{
    w->dcv = 1.2345;
    sim_board_run(&app, 1000);
    READS("1.2345");
    TEST_ASSERT_EQUAL_STRING("V DC", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("AUTO 5 V", app.view.range);
    TEST_ASSERT_EQUAL_UINT8(100, sim_board_backlight());
}

static void test_dcv_autoranges_down_and_up(void)
{
    w->dcv = 0.012;
    sim_board_run(&app, 2000);
    READS("12.000");
    TEST_ASSERT_EQUAL_STRING("mV DC", app.view.unit);
    w->dcv = 42.0;
    sim_board_run(&app, 3000);
    READS("42.000");
    TEST_ASSERT_EQUAL_STRING("AUTO 50 V", app.view.range);
}

static void test_dcv_manual_range_overload(void)
{
    app_key(&app, KEY_DOWN);                    /* manual, 500 mV */
    w->dcv = 0.7;
    sim_board_run(&app, 1000);
    READS("overload");
    TEST_ASSERT_EQUAL_STRING("500 mV", app.view.range);
    w->dcv = -0.25;
    sim_board_run(&app, 1000);
    READS("-250.00");
}

static void test_acv_and_dbm(void)
{
    app_key(&app, KEY_V);
    w->acv = 0.25;
    sim_board_run(&app, 2000);
    READS("250.00");
    TEST_ASSERT_EQUAL_STRING("mV AC", app.view.unit);
    w->acv = sqrt(0.6);                          /* 0 dBm into 600 ohm */
    app_key(&app, KEY_MATH);
    app_key(&app, KEY_MATH);
    sim_board_run(&app, 4500);                   /* overload, the top range, 50 V, then 5 V (issue #32) */
    READS("0.00");                               /* issue #28: dBm in the big digits */
    TEST_ASSERT_EQUAL_STRING("dBm", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("0.7746 V AC   REF 600 \xCE\xA9", app.view.sub);
}

static void test_current(void)
{
    app_key(&app, KEY_I);
    w->dci = 0.0123;
    sim_board_run(&app, 1000);
    READS("12.300");
    TEST_ASSERT_EQUAL_STRING("mA DC", app.view.unit);
}

static void test_resistance_continuity_diode(void)
{
    app_key(&app, KEY_OHM);
    w->ohm = 4700.0;
    sim_board_run(&app, 1000);
    READS("4.7000");
    TEST_ASSERT_EQUAL_STRING("kOhm", app.view.unit);

    app_key(&app, KEY_OHM);                      /* continuity */
    w->ohm = 10.0;
    sim_board_run(&app, 500);
    READS("10.0");
    TEST_ASSERT_TRUE(sim_board_beeping());
    w->ohm = 1e9;
    sim_board_run(&app, 500);
    READS("Open");
    TEST_ASSERT_FALSE(sim_board_beeping());

    app_key(&app, KEY_OHM);                      /* diode */
    unsigned before = sim_board_beeps();
    w->diode = 0.65;
    sim_board_run(&app, 500);
    READS("0.6500");
    /* one short beep for a good junction, then quiet while it stays */
    TEST_ASSERT_EQUAL_UINT(before + 1, sim_board_beeps());
    TEST_ASSERT_FALSE(sim_board_beeping());
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_UINT(before + 1, sim_board_beeps());
    w->diode = 1e9;                              /* leads open: re-arms */
    sim_board_run(&app, 500);
    READS("Open");
    w->diode = 0.65;
    sim_board_run(&app, 500);
    TEST_ASSERT_EQUAL_UINT(before + 2, sim_board_beeps());
}

/* The unit size of the label font is a subset (scripts/make-label-font.py):
 * every unit the app can show must be in it, or it draws a gap. */
static void test_every_unit_renders_in_the_unit_font(void)
{
    for (int fn = 0; fn < MEAS_NFUNC; fn++)
        for (int r = 0; r < 16; r++)
            for (int per = 0; per < 2; per++) {
                const char *u = readout_unit((meas_fn_t)fn, r, per);
                TEST_ASSERT_EQUAL_INT_MESSAGE(0, fb_text_missing(u, 4), u);
            }
    static const char *const more[] = { "\xC2\xB0" "C", "\xC2\xB0" "F", "K", "dB", "dBm",
                                        "\xCE\xA9", "V DC", "A AC" };
    for (size_t i = 0; i < sizeof more / sizeof more[0]; i++)
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, fb_text_missing(more[i], 4), more[i]);
}

static void test_capacitance_and_frequency(void)
{
    app_key(&app, KEY_CAP);
    w->cap = 1e-6;
    sim_board_run(&app, 4000);                   /* ~1.1 s gates, as the meter */
    READS("1.0000");
    TEST_ASSERT_EQUAL_STRING("uF", app.view.unit);

    app_key(&app, KEY_FREQ);
    w->freq = 1000.0;
    w->duty = 25.0;
    sim_board_run(&app, 2000);
    READS("1.0000");
    TEST_ASSERT_EQUAL_STRING("kHz", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("DUTY 25.0%", app.view.sub);
    app_key(&app, KEY_FREQ);                     /* again: period */
    sim_board_run(&app, 2000);
    READS("1.0000");
    TEST_ASSERT_EQUAL_STRING("ms", app.view.unit);
}

/* A meter whose HY3131 runs on the datasheet's 4.9152 MHz crystal, not
 * 4 MHz: its factory record says so (+0x86 = 1, as stock reads it), and
 * a 1 kHz input still reads 1 kHz. Seen on a meter: 813.78 Hz for 1 kHz,
 * the counter's ticks taken as 4 MHz ones. */
static void test_frequency_on_a_4m9_clock(void)
{
    static uint8_t rec[MEAS_CAL_RECORD_LEN];
    meas_cal_t def;
    meas_cal_defaults(&def);
    for (size_t i = 0; i < MEAS_NFUNC * MEAS_NSLOT; i++) {
        uint32_t v = 1000000u;
        for (int k = 0; k < 4; k++) rec[MEAS_CAL_COEF_OFF + i * 4 + (size_t)k] = (uint8_t)(v >> (8 * k));
    }
    for (int k = 0; k < 4; k++) rec[MEAS_CAL_CJG_OFF + (size_t)k] = (uint8_t)((uint32_t)def.cj_g >> (8 * k));
    rec[0x86] = 1;
    meas_cal_t c;
    TEST_ASSERT_EQUAL_INT(0, meas_cal_parse(&c, rec, sizeof rec));
    sim_board_init(&c);
    w = sim_hy3131_world();
    w->sysclk_hz = 4915200.0;
    app_init(&app, sim_board_platform());

    app_key(&app, KEY_FREQ);
    w->freq = 1000.0;
    w->duty = 25.0;
    sim_board_run(&app, 2000);
    READS("1.0000");
    TEST_ASSERT_EQUAL_STRING("kHz", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("DUTY 25.0%", app.view.sub);
}

/* While the counter runs the chip is left alone: reading any register of it
 * shortens the charge cycles, whenever it happens (world.cap_cut). */
static void test_capacitance_is_counted_quietly(void)
{
    static const char *const range[5] = { "50E-9", "500E-9", "5E-6", "50E-6", "500E-6" };
    static const double share[4] = { 0.12, 0.33, 0.62, 0.80 };
    double fs = 50e-9;
    for (int r = 0; r < 5; r++, fs *= 10.0)
        for (int i = 0; i < 4; i++) {
            char c[32];
            double v = 0;
            w->cap = fs * share[i];
            w->cap_cut = 0.024;
            snprintf(c, sizeof c, "CONF:CAP %s", range[r]);
            sim_board_serial_send(c);
            sim_board_run(&app, 30000);
            TEST_ASSERT_TRUE(app_measurement(&app, &v));
            TEST_ASSERT_DOUBLE_WITHIN(0.0001 * w->cap, w->cap, v);
        }
    /* On auto, counts that end shortly before the limit: a few looks only. */
    static const double near[9] = { 3.95e-6, 4.1e-6, 4.25e-6, 39.5e-6, 41e-6, 42.5e-6, 270e-6, 272e-6, 275e-6 };
    for (int k = 0; k < 9 * 12; k++) {
        int i = k / 12, seen = 0;
        setUp();
        w->cap_cut = 0.024;
        sim_board_serial_send("CONF:CAP AUTO");
        sim_board_run(&app, 3000 + 97 * (uint32_t)(k % 12));      /* at any moment of a count */
        w->cap = near[i];
        for (int t = 0; t < 600; t++) {
            double v = 0;
            sim_board_run(&app, 50);
            if (!app_measurement(&app, &v) || v == 0.0) continue;
            seen++;
            TEST_ASSERT_DOUBLE_WITHIN(0.003 * w->cap, w->cap, v);
        }
        TEST_ASSERT_GREATER_THAN_INT(0, seen);
    }
}

/* The interrupt line stuck low: a reading only comes late, at the over-range
 * limit, as the flag is looked for before that is called. Stuck high: the flag
 * is looked for all the time, as it used to be. */
static void test_capacitance_with_a_stuck_interrupt_line(void)
{
    for (int irq = -1; irq <= 1; irq += 2) {
        double v = 0;
        w->irq = irq;
        w->cap = 10e-9;
        sim_board_serial_send("CONF:CAP 50E-9");
        sim_board_run(&app, 12000);
        TEST_ASSERT_TRUE(app_measurement(&app, &v));
        TEST_ASSERT_DOUBLE_WITHIN(0.01 * 10e-9, 10e-9, v);
        w->cap = 1e-3;
        sim_board_run(&app, 12000);
        TEST_ASSERT_TRUE(app.overload);
    }
}

/* A count that ends without its done flag is still read, before over range is
 * called: the counters stand still (acquire.c, ct_stopped). */
static void test_capacitance_with_a_lost_flag(void)
{
    w->cap = 10e-9;
    w->ct_flag_lost = true;
    sim_board_serial_send("CONF:CAP 50E-9");
    sim_board_run(&app, 9000);
    for (int i = 0; i < 100; i++) {
        double v = 0;
        sim_board_run(&app, 100);
        TEST_ASSERT_TRUE(app_measurement(&app, &v));
        TEST_ASSERT_FALSE(app.overload);
        TEST_ASSERT_DOUBLE_WITHIN(0.01 * 10e-9, 10e-9, v);
    }
}

/* The same right after DC volts, which left the interrupt line trusted: the
 * first count is a quick one, and its end must not pass for over range. */
static void test_capacitance_with_a_lost_flag_after_volts(void)
{
    w->dcv = 1.0;
    sim_board_run(&app, 3000);
    w->cap = 10e-9;
    w->ct_flag_lost = true;
    sim_board_serial_send("CONF:CAP 50E-9");
    double v = 0;
    for (int i = 0; i < 400; i++) {
        sim_board_run(&app, 5);
        TEST_ASSERT_FALSE(app.overload);
    }
    TEST_ASSERT_TRUE(app_measurement(&app, &v));
    TEST_ASSERT_DOUBLE_WITHIN(0.01 * 10e-9, 10e-9, v);
}

/* Capacitance 5 / 50 mF (charge slope): autoranging climbs from the
 * counter ranges, a reading fits the charge, and a small capacitor goes
 * back down. The sim charges like the meter (sim_hy3131.c cap_step_ms). */
static void test_capacitance_charge_slope(void)
{
    app_key(&app, KEY_CAP);
    w->cap = 18e-3;
    sim_board_run(&app, 45000);
    TEST_ASSERT_EQUAL_INT(6, app.range[MEAS_CAP]);
    TEST_ASSERT_FALSE(app.overload);
    double v = 0;
    TEST_ASSERT_TRUE(app_measurement(&app, &v));
    TEST_ASSERT_FLOAT_WITHIN(0.18e-3, 18e-3, v);                  /* 1% */
    TEST_ASSERT_EQUAL_STRING("mF", app.view.unit);

    w->cap = 1e-3;                                                /* down to 5 mF */
    sim_board_run(&app, 30000);
    TEST_ASSERT_EQUAL_INT(5, app.range[MEAS_CAP]);
    TEST_ASSERT_TRUE(app_measurement(&app, &v));
    TEST_ASSERT_FLOAT_WITHIN(0.01e-3, 1e-3, v);

    w->cap = 200e-6;                                              /* back to the counters */
    sim_board_run(&app, 20000);
    TEST_ASSERT_EQUAL_INT(4, app.range[MEAS_CAP]);
    TEST_ASSERT_TRUE(app_measurement(&app, &v));
    TEST_ASSERT_FLOAT_WITHIN(2e-6, 200e-6, v);

    w->cap = 80e-3;                                               /* past 50 mF: overload */
    sim_board_run(&app, 60000);                                   /* from a capacitor left high */
    TEST_ASSERT_EQUAL_INT(6, app.range[MEAS_CAP]);
    TEST_ASSERT_TRUE(app.overload);
}

static const char *ask(const char *cmd, uint32_t ms);

/* A part connected while the 5 mF range charges what was there before, and
 * one after a short: no value from a mixed charge, whenever
 * the change comes. */
static void test_capacitance_charge_with_a_change_in_it(void)
{
    static const double to[] = { 570e-6, 1000e-6, 1570e-6 };
    for (size_t i = 0; i < 3; i++)
        for (uint32_t shorted = 0; shorted < 4000; shorted += 1300)
            for (uint32_t at = 0; at < 3200; at += 200) {
                double was = shorted ? 800e-6 : 50e-3;                /* 50 mF: flat at this scale, as a short is */
                setUp();
                w->cap = was;
                ask("CONF:CAP 5E-3", 50);
                sim_board_run(&app, 4000 + at);
                if (shorted) { w->cap_leak_ohm = 22.4; sim_board_run(&app, shorted); w->cap_leak_ohm = 0.0; }
                w->cap = to[i];
                app.have = false;
                for (uint32_t t = 0; t < 12000; t += 50) {
                    sim_board_run(&app, 50);
                    double v;
                    if (!app.have || app.overload || !app_measurement(&app, &v)) continue;
                    if (t < 2500 && fabs(v / was - 1.0) < 0.2) { app.have = false; continue; }   /* the charge before, whole */
                    if (v == 0.0) continue;             /* too few points: AUTO steps down */
                    char m[60]; snprintf(m, sizeof m, "%g at %u, %u: %g", to[i], (unsigned)at, (unsigned)shorted, v);
                    TEST_ASSERT_TRUE_MESSAGE(fabs(v / to[i] - 1.0) < 0.03, m);
                }
                TEST_ASSERT_TRUE(app.have);
            }
}

/* 1000 uF on 5 mF by hand, another part put in its place at 24 moments 1/8 s
 * apart, as on an XDM1241 (0.2.6-rc1: a value of neither part in 8 of 24 with
 * 10 uF and 8 of 24 with 47 uF, 460 to 1246 uF). The new part comes with its
 * own charge, and the conversion the exchange falls into is a mean of both. At
 * the simulator's unity gain 1260 uF charges as the meter's 1000 uF does
 * (0.079 a conversion), and 12.6 and 59 uF as its 10 and 47 uF. */
static void test_capacitance_exchanged_while_5mf_charges(void)
{
    static const double to[] = { 12.6e-6, 59e-6 };
    const double from = 1260e-6;
    meas_cal_t cal;
    meas_cal_defaults(&cal);
    cal.sysclk_hz = MEAS_SYSCLK_4M9152;
    char m[80], bad[80] = "";
    unsigned n = 0;
    for (size_t i = 0; i < 2; i++)
        for (uint32_t at = 0; at < 3000; at += 125) {
            sim_board_init(&cal);
            w = sim_hy3131_world();
            w->sysclk_hz = MEAS_SYSCLK_4M9152;
            app_init(&app, sim_board_platform());
            w->cap = from;
            ask("CONF:CAP 5E-3", 50);
            sim_board_run(&app, 9000 + at);
            sim_hy3131_cap_part(to[i], MEAS_CAP_V_REST);
            bool off = false;
            for (uint32_t t = 0; t < 6000; t += 25) {
                sim_board_run(&app, 25);
                double v;
                if (!app.have || app.overload || !app_measurement(&app, &v)) continue;
                if (v == 0.0 || fabs(v / from - 1.0) < 0.025) continue;   /* too small for 5 mF, or the part before, whole */
                if (!off) { n++; snprintf(bad, sizeof bad, "%u of 48, e.g. %g F for %g F at %u ms", n, v, to[i], (unsigned)at); }
                off = true;
            }
        }
    snprintf(m, sizeof m, "%s", bad);
    TEST_ASSERT_TRUE_MESSAGE(!bad[0], m);
}

/* A leaky part bends every charge the same way: it still reads, from the second charge on each time. */
static void test_capacitance_leaky_part_still_reads(void)
{
    ask("CONF:CAP 5E-3", 50);
    w->cap = 1000e-6;
    w->cap_leak_ohm = 1000.0;
    sim_board_run(&app, 8000);
    TEST_ASSERT_TRUE(app.have && !app.overload);
    uint32_t n = app.samples;
    sim_board_run(&app, 20000);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(5, app.samples - n);
}

/* 1 or 3 kohm across 1000 uF, connected at any moment of a charge, and every third
 * charge without its first point, as on an XDM1241 now and then: that one bends
 * less and reads higher. The first value comes with the third charge at the
 * latest, the second for most, and then every charge gives one, but one now
 * and then with 3 kohm at 4 MHz. (1260 uF: see above.) */
static void test_capacitance_leaky_part_with_a_point_missing(void)
{
    char bad[90] = "";
    for (int i = 0; i < 4; i++) {
        double ohm = i & 1 ? 3000.0 : 1000.0;
        meas_cal_t cal;
        meas_cal_defaults(&cal);
        cal.sysclk_hz = i & 2 ? 4000000.0 : MEAS_SYSCLK_4M9152;
        uint32_t sum = 0, n = 0, longest = 0;
        for (uint32_t at = 0; at < 3000; at += 250, n++) {
            sim_board_init(&cal);
            w = sim_hy3131_world();
            w->sysclk_hz = cal.sysclk_hz;
            app_init(&app, sim_board_platform());
            w->cap = 1e-9;
            ask("CONF:CAP 5E-3", 50);
            sim_board_run(&app, 6000 + at);
            w->cap_leak_ohm = ohm;
            sim_hy3131_cap_part(1260e-6, 0.0);
            app.have = false;
            uint32_t first = 0, last = 0, had = app.samples;
            bool was = false;
            for (uint32_t t = 1, k = 0; t <= 45000; t++) {
                sim_board_run(&app, 1);
                if (app.acq.cap_charging && !was && ++k % 3 == 0) app.acq.discard++;
                was = app.acq.cap_charging;
                double v;
                if (app.samples == had) continue;
                had = app.samples;
                if (!first && !(app.have && app_measurement(&app, &v) && v > 1e-3)) continue;   /* open leads until now */
                if (!first) first = t;
                else if (t - last > longest) longest = t - last;
                last = t;
            }
            TEST_ASSERT_NOT_EQUAL_UINT32(0, first);
            sum += first;
        }
        char m[90]; snprintf(m, sizeof m, "%g ohm, %g MHz: first value after %u ms on average, longest gap %u ms", ohm, cal.sysclk_hz / 1e6, (unsigned)(sum / n), (unsigned)longest);
        TEST_MESSAGE(m);
        if (sum / n > 7000 || longest > (i == 3 ? 6500u : 4000u)) strcpy(bad, m);
    }
    TEST_ASSERT_TRUE_MESSAGE(!bad[0], bad);
}

/* One charge of 1260 uF with these as its smallest and largest step, after one
 * with this share and so many not shown: how many aren't shown now. */
static int bends_after(float smin, float smax, float share, int bends)
{
    meas_cal_t cal;
    meas_cal_defaults(&cal);
    cal.sysclk_hz = MEAS_SYSCLK_4M9152;
    sim_board_init(&cal);
    w = sim_hy3131_world();
    w->sysclk_hz = MEAS_SYSCLK_4M9152;
    app_init(&app, sim_board_platform());
    w->cap = 1260e-6;
    ask("CONF:CAP 5E-3", 50);
    for (int t = 0; t < 9000 && !(app.acq.cap_charging && app.acq.cap_n >= 3); t++) sim_board_run(&app, 1);
    TEST_ASSERT_TRUE(app.acq.cap_charging);
    app.acq.cap_shape = share;
    app.acq.cap_bends = bends;
    for (int t = 0; t < 3000 && app.acq.cap_charging; t++) {
        app.acq.cap_smin = smin;
        app.acq.cap_smax = smax;
        sim_board_run(&app, 1);
    }
    TEST_ASSERT_FALSE(app.acq.cap_charging);
    return app.acq.cap_bends;
}

/* Which charges count as bent alike (a step is 0.079 V). */
static void test_capacitance_charges_that_bend_alike(void)
{
    TEST_ASSERT_EQUAL_INT(1, bends_after(0.040f, 0.118f, 0.0f, 0));        /* bent by 99%, the first */
    TEST_ASSERT_EQUAL_INT(0, bends_after(0.040f, 0.118f, 1.15f, 1));       /* alike */
    TEST_ASSERT_EQUAL_INT(2, bends_after(0.040f, 0.118f, 1.60f, 1));       /* not alike */
    TEST_ASSERT_EQUAL_INT(0, bends_after(0.040f, 0.118f, 1.60f, 2));       /* ... but two weren't shown already */
    TEST_ASSERT_EQUAL_INT(1, bends_after(-0.5f, 0.1f, -3.0f, 0));          /* on the whole falling: like no other */
    TEST_ASSERT_EQUAL_INT(0, bends_after(0.0755f, 0.0825f, 0.0f, 0));      /* 9%: straight, ... */
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 0.0886f, app.acq.cap_shape);          /* ... and what the next is held against */
    TEST_ASSERT_EQUAL_INT(0, bends_after(0.0747f, 0.0833f, 0.0886f, 0));   /* 11% */
}

/* One that is never the same twice can't be told from a part being changed:
 * two charges aren't shown, the third is. */
static void test_capacitance_unsteady_part_still_reads(void)
{
    ask("CONF:CAP 5E-3", 50);
    w->cap = 1000e-6;
    sim_board_run(&app, 8000);
    uint32_t n = app.samples, rnd = 1;
    for (uint32_t t = 0; t < 60000; t += 300) {
        rnd = rnd * 1103515245u + 12345u;
        w->cap = (400.0 + (rnd >> 16) % 3000u) * 1e-6;
        sim_board_run(&app, 300);
    }
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(6, app.samples - n);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(12, app.samples - n);
}

/* 22.4 ohm on 5 mF: flat but for noise. That is no part being changed: overload
 * with the first charge. */
static void test_capacitance_short_shows_at_once(void)
{
    ask("CONF:CAP 5E-3", 50);
    w->cap = 200e-6;                      /* small enough to be flat at the first point */
    w->cap_leak_ohm = 22.4;
    w->noise_counts = 200.0;
    app.have = false;
    uint32_t n = app.samples;
    sim_board_run(&app, 14000);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(4, app.samples - n);
}

/* A large part rises little from point to point: what is off by the same few mV
 * in every charge is then a large share of a step, but no part being changed.
 * As many values as without any noise. */
static void test_capacitance_large_part_is_not_delayed(void)
{
    static const double c[] = { 10e-3, 47e-3 };
    for (size_t i = 0; i < 2; i++) {
        uint32_t n[2];
        for (int noisy = 0; noisy < 2; noisy++) {
            setUp();
            ask("CONF:CAP 50E-3", 50);
            w->cap = c[i];
            w->noise_counts = noisy ? 8000.0 : 0.0;       /* steps up to 4 or 5 mV apart, 1.5 mV each at 47 mF */
            sim_board_run(&app, 20000);
            n[noisy] = app.samples;
            sim_board_run(&app, 120000);
            n[noisy] = app.samples - n[noisy];
        }
        TEST_ASSERT_GREATER_THAN_UINT32(5, n[0]);
        TEST_ASSERT_EQUAL_UINT32(n[0], n[1]);
    }
}

/* 6 kohm across 1000 uF: the steps get smaller by 9 mV within a charge, more
 * than a large part's noise, but only 8% of a step of 105. That is no part
 * being changed: every charge is shown. */
static void test_capacitance_slightly_leaky_part_is_not_delayed(void)
{
    ask("CONF:CAP 5E-3", 50);
    w->cap = 1000e-6;
    w->cap_leak_ohm = 6000.0;
    for (uint32_t t = 0; t < 30000; t += 10) {
        sim_board_run(&app, 10);
        TEST_ASSERT_EQUAL_INT(0, app.acq.cap_bends);
    }
    TEST_ASSERT_GREATER_THAN_UINT32(8, app.samples);
}

/* A small part put across a large one, 160 uF on 1260: the steps change by 9 mV
 * of 79 only. Still no value from between the two, 3% off both or more. */
static void test_capacitance_small_change_in_a_charge(void)
{
    const double from = 1260e-6, to = 1420e-6;
    meas_cal_t cal;
    meas_cal_defaults(&cal);
    cal.sysclk_hz = MEAS_SYSCLK_4M9152;
    for (uint32_t at = 0; at < 3000; at += 125) {
        sim_board_init(&cal);
        w = sim_hy3131_world();
        w->sysclk_hz = MEAS_SYSCLK_4M9152;
        app_init(&app, sim_board_platform());
        w->cap = from;
        ask("CONF:CAP 5E-3", 50);
        sim_board_run(&app, 9000 + at);
        w->cap = to;
        for (uint32_t t = 0; t < 6000; t += 25) {
            sim_board_run(&app, 25);
            double v;
            if (!app.have || app.overload || !app_measurement(&app, &v)) continue;
            char m[60]; snprintf(m, sizeof m, "%g F at %u ms", v, (unsigned)at);
            TEST_ASSERT_TRUE_MESSAGE(v < 1.03 * from || v > 0.97 * to, m);
        }
    }
}

/* The charges not shown belong to their range: after another function the count starts again. */
static void test_capacitance_bent_charge_is_forgotten(void)
{
    ask("CONF:CAP 5E-3", 50);
    w->cap = 1000e-6;
    w->cap_leak_ohm = 1000.0;
    for (uint32_t t = 0; t < 10000 && app.acq.cap_bends == 0; t++) sim_board_run(&app, 1);
    TEST_ASSERT_EQUAL_INT(1, app.acq.cap_bends);
    TEST_ASSERT_TRUE(app.acq.cap_shape > 0.0f);
    app_key(&app, KEY_V);
    TEST_ASSERT_EQUAL_INT(0, app.acq.cap_bends);
    TEST_ASSERT_TRUE(app.acq.cap_shape == 0.0f);
}

/* 5 / 50 mF on both HY3131 clocks: AD1 converts every 246 ms at 4 MHz and
 * every 200 ms at 4.9152 MHz, and the fit takes the period from the clock
 * the factory record names. Timed as 246 ms, 200 ms points bend the fit by
 * an amount that depends on how many there are (on a 4.9152 MHz meter, a
 * 570 uF part read 594 uF with four points and 754 uF with three). Every
 * reading counts, not only the last. */
static void test_capacitance_charge_slope_on_both_clocks(void)
{
    static const struct { const char *conf; int range; double c; } k[] = {
        { "CONF:CAP 5E-3", 5, 1e-3 },     { "CONF:CAP 5E-3", 5, 1.2e-3 },
        { "CONF:CAP 5E-3", 5, 1.5e-3 },   { "CONF:CAP 5E-3", 5, 2.2e-3 },
        { "CONF:CAP 5E-3", 5, 4.7e-3 },   { "CONF:CAP 50E-3", 6, 1e-3 },
        { "CONF:CAP 50E-3", 6, 4.7e-3 },  { "CONF:CAP 50E-3", 6, 18e-3 },
    };
    static const uint32_t clk[2] = { MEAS_SYSCLK_4M, MEAS_SYSCLK_4M9152 };
    char msg[96], bad[96] = "";
    for (size_t h = 0; h < 2; h++)
        for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
            meas_cal_t c;
            meas_cal_defaults(&c);
            c.sysclk_hz = clk[h];
            sim_board_init(&c);
            w = sim_hy3131_world();
            w->sysclk_hz = clk[h];
            w->cap = k[i].c;
            app_init(&app, sim_board_platform());
            ask(k[i].conf, 50);
            int n = 0;
            double worst = 0.0;
            for (uint32_t t = 0, last = app.samples; t < 30000; t += 50) {
                sim_board_run(&app, 50);
                double v;
                if (app.samples == last) continue;
                last = app.samples;
                if (!app_measurement(&app, &v)) continue;    /* none shown yet */
                n++;
                double e = v / k[i].c - 1.0;
                if (fabs(e) > fabs(worst)) worst = e;
            }
            snprintf(msg, sizeof msg, "%lu Hz, range %d, %g F: %d readings, worst %+.1f%%",
                     (unsigned long)clk[h], app.range[MEAS_CAP], k[i].c, n, worst * 100.0);
            TEST_MESSAGE(msg);
            TEST_ASSERT_EQUAL_INT(k[i].range, app.range[MEAS_CAP]);
            TEST_ASSERT_TRUE(n >= 4);
            if (fabs(worst) > 0.01 && !bad[0]) snprintf(bad, sizeof bad, "%s", msg);
        }
    TEST_ASSERT_TRUE_MESSAGE(!bad[0], bad);
}

/* Fast capacitance autoranging (B60): from CAP selected with the part
 * already on the leads, how long until a reading on the right range is
 * shown. Each case from a fresh meter (start range 5 uF). */
static uint32_t cap_settle_ms(double c, int want, double tol)
{
    setUp();
    w->cap = c;
    app_key(&app, KEY_CAP);
    for (uint32_t t = 0; t <= 60000; t += 50) {
        double v;
        if (app.range[MEAS_CAP] == want && !app.hunting && app_measurement(&app, &v)
            && fabs(v - c) <= tol * c)
            return t;
        sim_board_run(&app, 50);
    }
    return 999999;
}

static void test_capacitance_autorange_fast(void)
{
    static const struct { double c; int range; uint32_t max_ms; } k[] = {
        { 30e-9, 0, 500 }, { 300e-9, 1, 800 }, { 3e-6, 2, 1200 }, { 20e-6, 3, 1300 },
        { 100e-6, 4, 2300 }, { 470e-6, 4, 7500 }, { 500e-6, 4, 8000 },
        { 1000e-6, 5, 7500 }, { 18e-3, 6, 13000 },
    };
    char msg[80], worst[80] = "";
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        uint32_t t = cap_settle_ms(k[i].c, k[i].range, 0.02);
        snprintf(msg, sizeof msg, "%g F: range %d after %lu ms", k[i].c, k[i].range, (unsigned long)t);
        TEST_MESSAGE(msg);
        if (t > k[i].max_ms && !worst[0]) snprintf(worst, sizeof worst, "%s", msg);
    }
    TEST_ASSERT_TRUE_MESSAGE(!worst[0], worst);
}

static const char *ask(const char *cmd, uint32_t ms);

/* A part touched while autoranging idles with open leads, at any moment of a
 * count: the first value shown is the part's, not a mix with the leads. */
static void test_capacitance_touched_shows_no_mixed_value(void)
{
    static const struct { double c; uint32_t max_ms; } k[] = {
        { 10e-9, 2500 }, { 300e-9, 2500 }, { 1e-6, 2500 }, { 10e-6, 2500 }, { 100e-6, 3000 }, { 470e-6, 9000 },
    };
    char msg[96], bad[96] = "";
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        for (uint32_t at = 0; at < 1000; at += 90) {
            setUp();
            app_key(&app, KEY_CAP);
            sim_board_run(&app, 6000 + at);
            TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_CAP]);
            w->cap = k[i].c;
            double v = 0.0;
            uint32_t t = 0;
            while (t < 60000 && (!app_measurement(&app, &v) || fabs(v) < 1e-12)) { sim_board_run(&app, 10); t += 10; }
            if (!bad[0] && (t > k[i].max_ms || fabs(v / k[i].c - 1.0) > 0.02))
                snprintf(bad, sizeof bad, "%g F at %lu ms: first %g after %lu ms", k[i].c, (unsigned long)at, v, (unsigned long)t);
        }
    snprintf(msg, sizeof msg, "%s", bad);
    TEST_ASSERT_TRUE_MESSAGE(!bad[0], msg);
}

/* Over range is called when the comparator stands still: soon for a part far
 * too large, never for one the range still shows (to 110%). */
static void test_capacitance_over_range_by_the_comparator(void)
{
    static const struct { const char *conf; double c; bool over; uint32_t ms; } k[] = {
        { "CONF:CAP 500E-9", 540e-9, false, 5000 },  { "CONF:CAP 500E-9", 1e-6, true, 400 },
        { "CONF:CAP 5E-6", 5.4e-6, false, 8000 },    { "CONF:CAP 5E-6", 10e-6, true, 900 },
        { "CONF:CAP 50E-6", 54e-6, false, 8000 },    { "CONF:CAP 50E-6", 100e-6, true, 1000 },
        { "CONF:CAP 500E-6", 540e-6, false, 20000 }, { "CONF:CAP 500E-6", 1e-3, true, 3500 },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        setUp();
        w->cap = k[i].c;
        ask(k[i].conf, 50);
        sim_board_run(&app, k[i].ms);
        TEST_ASSERT_TRUE_MESSAGE(app.have, k[i].conf);
        TEST_ASSERT_EQUAL_MESSAGE(k[i].over, app.overload, k[i].conf);
        double v;
        if (!k[i].over && app_measurement(&app, &v)) TEST_ASSERT_DOUBLE_WITHIN(0.01 * k[i].c, k[i].c, v);
    }
}

/* A meter whose oscillator is slower than the limits allow for calls over
 * range on parts the range holds. It waits longer the next time, and settles. */
static void test_capacitance_slower_oscillator_settles(void)
{
    static const double slow[] = { 1.3, 1.8, 2.5 }, c[] = { 330e-9, 400e-9, 470e-9, 4.7e-6, 47e-6, 330e-6, 470e-6 };
    for (size_t k = 0; k < 3; k++)
        for (size_t i = 0; i < 7; i++) {
            static meas_cal_t cal;                                /* its calibration makes up for it */
            meas_cal_defaults(&cal);
            for (int r = 0; r < 5; r++) cal.coef[MEAS_CAP][r] = (int32_t)(1e6 / slow[k]);
            setUp();
            sim_board_init(&cal);
            app_init(&app, sim_board_platform());
            w = sim_hy3131_world();
            app_key(&app, KEY_CAP);
            w->cap_osc_slow = slow[k];
            sim_board_run(&app, 6000);
            w->cap = c[i];
            sim_board_run(&app, 60000);
            char m[60]; snprintf(m, sizeof m, "%g F, %gx slower", c[i], slow[k]);
            int r = app.range[MEAS_CAP];
            for (int t = 0; t < 200; t++) {
                sim_board_run(&app, 100);
                double v = 0.0;
                TEST_ASSERT_EQUAL_INT_MESSAGE(r, app.range[MEAS_CAP], m);
                TEST_ASSERT_TRUE_MESSAGE(app.have && !app.overload && app_measurement(&app, &v), m);
                TEST_ASSERT_TRUE_MESSAGE(fabs(v / c[i] - 1.0) < 0.03, m);
            }
        }
}

/* Parts one after another, the leads shorted and open in between, is no slow oscillator:
 * parts don't wait for limits made longer, but for one now and then
 * whose connection falls into a long count. */
static void test_capacitance_parts_in_a_row(void)
{
    unsigned late = 0;
    static const double c[] = { 1000e-6, 100e-6, 1570e-6, 10e-6, 1000e-6, 470e-6, 1e-6 };
    app_key(&app, KEY_CAP);
    for (uint32_t n = 0; n < 42; n++) {
        w->cap = 10.0;                                            /* shorted */
        sim_board_run(&app, 300 + 370 * (n % 12));
        w->cap = 0.0;
        sim_board_run(&app, 300 + 430 * (n % 11));
        w->cap = c[n % 7];
        uint32_t t = 0;
        double v = 0.0;
        while (t < 30000 && !(app.have && !app.overload && app_measurement(&app, &v) && fabs(v / c[n % 7] - 1.0) < 0.03)) { sim_board_run(&app, 50); t += 50; }
        char m[60]; snprintf(m, sizeof m, "part %u, %g F: %u ms", (unsigned)n, c[n % 7], (unsigned)t);
        TEST_ASSERT_TRUE_MESSAGE(t <= 21000, m);
        if (t > 9000) { TEST_MESSAGE(m); late++; }
        sim_board_run(&app, 1000 + 1300 * (n % 9));
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT(2, late);
}

/* A known part exchanged for another that the same range holds: never over
 * range, also when it takes two counts of two cycles each. */
static void test_capacitance_exchanged_on_the_same_range(void)
{
    static const struct { const char *conf; double from, to; uint32_t ms; } k[] = {
        { "CONF:CAP 5E-6", 1e-6, 0.47e-6, 6000 }, { "CONF:CAP 50E-6", 10e-6, 4.7e-6, 6000 },
        { "CONF:CAP 500E-6", 100e-6, 47e-6, 6000 }, { "CONF:CAP 500E-6", 100e-6, 490e-6, 16000 },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        for (uint32_t at = 0; at < 1500; at += 130) {
            setUp();
            w->cap = k[i].from;
            ask(k[i].conf, 50);
            sim_board_run(&app, 12000 + at);
            w->cap = k[i].to;
            char m[60]; snprintf(m, sizeof m, "%g to %g at %u", k[i].from, k[i].to, (unsigned)at);
            for (uint32_t t = 0; t < k[i].ms; t += 10) {
                sim_board_run(&app, 10);
                TEST_ASSERT_FALSE_MESSAGE(app.overload, m);
            }
            double v = 0.0;
            TEST_ASSERT_TRUE_MESSAGE(app_measurement(&app, &v), m);
            TEST_ASSERT_DOUBLE_WITHIN(0.01 * k[i].to, k[i].to, v);
        }
}

/* A cycle of 530 uF is 17 million ticks at 4.9152 MHz, more than CTA's 24
 * bits: the first count is still known for a long one, and needs no second. */
static void test_capacitance_first_count_longer_than_the_counter(void)
{
    meas_cal_t c;
    meas_cal_defaults(&c);
    c.sysclk_hz = MEAS_SYSCLK_4M9152;
    for (uint32_t at = 0; at < 1000; at += 210) {
        sim_board_init(&c);
        w = sim_hy3131_world();
        w->sysclk_hz = MEAS_SYSCLK_4M9152;
        app_init(&app, sim_board_platform());
        w->cap = 530e-6;
        sim_board_run(&app, at);
        ask("CONF:CAP 500E-6", 50);
        sim_board_run(&app, 8000);
        double v = 0.0;
        TEST_ASSERT_TRUE(app.have && !app.overload && app_measurement(&app, &v));
        TEST_ASSERT_DOUBLE_WITHIN(5e-6, 530e-6, v);
    }
}

/* The limits are only made longer when the comparator called a range too soon
 * for the part it holds: not after a short on a known part, not for another
 * part, not long after; and another function forgets it. */
static void test_capacitance_limits_stay(void)
{
    app_key(&app, KEY_CAP);
    w->cap = 330e-6;
    sim_board_run(&app, 15000);
    w->cap = 10.0;                                                /* a short in a count: it never ends */
    for (int t = 0; t < 20000 && app.range[MEAS_CAP] < 5 && !(app.have && app.overload); t++) sim_board_run(&app, 1);
    w->cap = 330e-6;
    sim_board_run(&app, 15000);
    TEST_ASSERT_EQUAL_INT(4, app.range[MEAS_CAP]);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, app.acq.cap_slack, "short");

    setUp();
    app_key(&app, KEY_CAP);
    sim_board_run(&app, 3000);
    w->cap = 1000e-6;
    for (int t = 0; t < 20000 && !(app.range[MEAS_CAP] == 5 && app.have); t++) sim_board_run(&app, 1);
    w->cap = 300e-6;                                              /* the range above had held the first */
    sim_board_run(&app, 9000);
    TEST_ASSERT_EQUAL_INT(4, app.range[MEAS_CAP]);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, app.acq.cap_slack, "another part");

    setUp();
    app_key(&app, KEY_CAP);
    sim_board_run(&app, 3000);
    w->cap = 4e-6;                                                /* called over range up to 5 uF */
    sim_board_run(&app, 6000);
    w->cap = 5.6e-6;                                              /* over it by its value */
    for (int t = 0; t < 20000 && app.range[MEAS_CAP] != 3; t++) sim_board_run(&app, 1);
    w->cap = 1.4e-6;
    sim_board_run(&app, 9000);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_CAP]);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, app.acq.cap_slack, "by its value");

    setUp();
    app_key(&app, KEY_CAP);
    sim_board_run(&app, 3000);
    w->cap = 1000e-6;
    for (int t = 0; t < 20000 && app.range[MEAS_CAP] != 5; t++) sim_board_run(&app, 1);
    app_key(&app, KEY_RUNSTOP);                                   /* HOLD for longer than APP_CAP_BACK_MS */
    w->cap = 300e-6;
    sim_board_run(&app, APP_CAP_BACK_MS + 1000);
    app_key(&app, KEY_RUNSTOP);
    app_key(&app, KEY_RUNSTOP);
    sim_board_run(&app, 9000);
    TEST_ASSERT_EQUAL_INT(4, app.range[MEAS_CAP]);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, app.acq.cap_slack, "much later");

    app.acq.cap_slack = 2;
    app_key(&app, KEY_V);
    app_key(&app, KEY_CAP);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, app.acq.cap_slack, "another function");
}

/* A range chosen again is looked at as soon as it has settled, not a quarter of
 * the limit after the last look before it. */
static void test_capacitance_first_look_at_once(void)
{
    for (uint32_t at = 0; at < 600; at += 70) {
        setUp();
        w->cap = 10.0;                                            /* shorted */
        ask("CONF:CAP 500E-6", 50);
        sim_board_run(&app, 5000 + at);
        ask("CONF:CAP 500E-6", 1);
        uint32_t t = 0, n = app.samples;
        while (app.samples == n && t < 5000) { sim_board_run(&app, 1); t++; }
        TEST_ASSERT_UINT32_WITHIN(20, 2060 + ACQ_SETTLE_MS, t);
    }
}

/* Open leads are looked at between counts' ends, but never right after one:
 * that would disturb the first cycles of the next. */
static void test_capacitance_no_look_after_a_count(void)
{
    ask("CONF:CAP 500E-6", 50);
    sim_board_run(&app, 3000);
    unsigned looks = 0;
    uint32_t last = app.acq.cap_look;
    for (int t = 0; t < 10000; t++) {
        sim_board_run(&app, 1);
        if (app.acq.cap_look == last) continue;
        last = app.acq.cap_look;
        if (last == app.acq.ct_gate_at) continue;                 /* a count's end */
        looks++;
        TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2060 / 4, last - app.acq.ct_gate_at);
    }
    TEST_ASSERT_GREATER_THAN(0, looks);
}

/* Limits made longer: a count that is running isn't looked at before their
 * last quarter either, though half a cycle of 520 uF is over 3/4 of the plain
 * one. */
static void test_capacitance_no_early_looks_with_longer_limits(void)
{
    for (uint32_t at = 0; at < 4000; at += 330) {
        setUp();
        w->cap = 520e-6;
        sim_board_run(&app, at);
        ask("CONF:CAP 500E-6", 5);
        app.acq.cap_slack = 1;
        int looks = 0;
        uint32_t last = app.acq.cap_look;
        while (isnan(app.acq.ct_last)) {
            sim_board_run(&app, 1);
            if (app.acq.cap_look != last && app.acq.cap_seen != UINT32_MAX && app.acq.cap_seen > 1u) looks++;
            last = app.acq.cap_look;
        }
        TEST_ASSERT_EQUAL_INT(1, looks);
    }
}

/* Leads with a little capacitance of their own (0.2 nF) aren't a part: the
 * next one is still seen by the comparator, not by the 4 s timeout. */
static void test_capacitance_of_the_leads_is_no_part(void)
{
    for (uint32_t at = 0; at < 1200; at += 110) {
        setUp();
        w->cap = 0.2e-9;
        app_key(&app, KEY_CAP);
        sim_board_run(&app, 6000 + at);
        TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_CAP]);
        w->cap = 100e-6;
        sim_board_run(&app, 3000);
        double v = 0.0;
        TEST_ASSERT_TRUE(app_measurement(&app, &v));
        TEST_ASSERT_DOUBLE_WITHIN(1e-6, 100e-6, v);
    }
}

/* A known part exchanged for one ten times larger, the leads never open: the
 * count that mixed the two is in doubt, so the next is watched again. */
static void test_capacitance_exchanged_without_a_gap(void)
{
    static const struct { double from, to; uint32_t max_ms; } k[] = { { 1e-6, 10e-6, 5500 }, { 10e-6, 100e-6, 7000 } };
    for (size_t i = 0; i < 2; i++)
        for (uint32_t at = 0; at < 1500; at += 130) {
            setUp();
            app_key(&app, KEY_CAP);
            w->cap = k[i].from;
            sim_board_run(&app, 12000 + at);
            w->cap = k[i].to;
            uint32_t t = 0;
            double v = 0.0;
            while (t < 30000 && !(app.have && !app.overload && app_measurement(&app, &v) && fabs(v / k[i].to - 1.0) < 0.025)) { sim_board_run(&app, 50); t += 50; }
            char m[60]; snprintf(m, sizeof m, "%g to %g at %u: %u ms", k[i].from, k[i].to, (unsigned)at, (unsigned)t);
            TEST_ASSERT_TRUE_MESSAGE(t <= k[i].max_ms, m);
        }
}

/* A known part shorted for a while, then taken off: its count goes on through
 * the short and ends with open leads, and must not show. */
static void test_capacitance_short_in_a_count_shows_nothing(void)
{
    static const double c[] = { 1e-6, 10e-6, 100e-6, 470e-6 };
    for (size_t i = 0; i < 4; i++)
        for (uint32_t ms = 100; ms < 3500; ms += 210) {
            setUp();
            app_key(&app, KEY_CAP);
            w->cap = c[i];
            sim_board_run(&app, 16000 + 3 * ms);
            w->cap = 10.0;                                        /* shorted */
            sim_board_run(&app, ms);
            w->cap = 0.0;
            for (uint32_t t = 0; t < 4000; t += 20) {
                sim_board_run(&app, 20);
                double v;
                if (!app.have || app.overload || !app_measurement(&app, &v) || v < 1e-9) continue;
                char m[60]; snprintf(m, sizeof m, "%g shorted %u ms: %g", c[i], (unsigned)ms, v);
                TEST_ASSERT_TRUE_MESSAGE(fabs(v / c[i] - 1.0) < 0.02, m);
            }
        }
}

/* Once a value says that a part fits, the chip is left alone until the count is
 * over: what is left are the transfers of reading and starting it again. */
static void test_capacitance_no_looks_at_a_known_part(void)
{
    static const struct { const char *conf; double c; } k[] = {
        { "CONF:CAP 500E-9", 0.1e-6 }, { "CONF:CAP 5E-6", 1e-6 }, { "CONF:CAP 50E-6", 10e-6 }, { "CONF:CAP 500E-6", 470e-6 },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        setUp();
        w->cap = k[i].c;
        ask(k[i].conf, 50);
        sim_board_run(&app, 12000);
        uint32_t n = sim_hy3131_transactions(), s = app.samples;
        sim_board_run(&app, 20000);
        s = app.samples - s;
        TEST_ASSERT_TRUE_MESSAGE(s >= 2, k[i].conf);
        TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(9 * (s + 1), sim_hy3131_transactions() - n, k[i].conf);
    }
}

/* B25: the cold junction is re-measured every 10 s while it moves and
 * backs off to once a minute while steady, so readings stop far less
 * often than the old fixed 10 s (each refresh costs ~2 s of readings). */
static void test_cold_junction_refresh_adapts(void)
{
    app_key(&app, KEY_TEMP);
    w->temp_c = 100.0;
    w->cj_c = 25.0;
    sim_board_run(&app, 600000);                       /* 10 min, steady */
    uint32_t steady = app.acq.cj_count;
    TEST_ASSERT_TRUE_MESSAGE(steady <= 14, "fixed 10 s would be 60");
    TEST_ASSERT_EQUAL_UINT32(ACQ_CJ_PERIOD_MAX_MS, app.acq.cj_period);
    READS("100.0");

    w->cj_c = 28.0;                                    /* a hand on the terminals */
    sim_board_run(&app, ACQ_CJ_PERIOD_MAX_MS + 5000);
    TEST_ASSERT_DOUBLE_WITHIN(0.2, 28.0, app.acq.t_cj);
    READS("100.0");                                    /* compensated */
    TEST_ASSERT_TRUE(app.acq.cj_period < ACQ_CJ_PERIOD_MAX_MS);   /* tracking closely again */
}

static void test_temperature(void)
{
    app_key(&app, KEY_TEMP);                     /* type K, needs the cold junction */
    w->temp_c = 500.0;
    w->cj_c = 30.0;
    sim_board_run(&app, 4000);
    READS("500.0");
    /* B26: the EMF the probe produces with its cold end at 30 C */
    double emf = meas_tc_k_mv(500.0) - meas_tc_k_mv(30.0);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, emf, app.tc_emf_mv);
    char want[64];
    snprintf(want, sizeof want, "CJ 30.0 \xC2\xB0" "C   EMF %.3f mV", app.tc_emf_mv);
    TEST_ASSERT_EQUAL_STRING(want, app.view.sub);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, emf, atof(ask("TEMP:TC:EMF?", 5)));
    TEST_ASSERT_DOUBLE_WITHIN(0.2, 30.0, atof(ask("TEMPERATURE:TCOUPLE:CJUNCTION?", 5)));

    app_key(&app, KEY_TEMP);                     /* PT100 */
    w->temp_c = 100.0;
    sim_board_run(&app, 1000);
    READS("100.0");
    TEST_ASSERT_EQUAL_STRING("PT100", app.view.range);
}

static void test_rel_hold_stats(void)
{
    w->dcv = 1.0;
    sim_board_run(&app, 1000);
    app_key(&app, KEY_F1);                       /* REL */
    sim_board_run(&app, 500);
    READS("0.0000");
    w->dcv = 1.5;
    sim_board_run(&app, 1000);
    READS("0.5000");

    app_key(&app, KEY_RUNSTOP);                  /* HOLD */
    w->dcv = 3.0;
    sim_board_run(&app, 1000);
    READS("0.5000");
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "HOLD"));
    app_key(&app, KEY_RUNSTOP);                  /* auto-hold */
    app_key(&app, KEY_RUNSTOP);                  /* run */

    app_key(&app, KEY_F1);                       /* REL off */
    app_key(&app, KEY_MATH);                     /* stats */
    sim_board_run(&app, 1000);
    w->dcv = 2.0;
    sim_board_run(&app, 1000);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "MIN 2"));
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "MAX 3"));
}

/* REL taken at 4 V, the input back near 0: autoranging picks 50 mV, and
 * the difference (-4 V) formatted on 50 mV was "-3999.300" mV: nine
 * characters, 397 pixels wide where the reading has 376, so the minus sign
 * ran off the left of the screen and it read as positive. It is shown on
 * the next range whose format fits, sign included: 500 mV. */
static void test_rel_difference_on_its_range(void)
{
    const int field = SCR_W - RAIL_W - 12;
    app_select(&app, MEAS_DCV);
    w->dcv = 4.0;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_F1);                                        /* REL */
    sim_board_run(&app, 500);
    TEST_ASSERT_TRUE(app.rel);
    w->dcv = 0.0007;
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_DCV]);               /* the input's range: 50 mV */
    TEST_ASSERT_EQUAL_STRING("-3999.30", app.view.reading);
    TEST_ASSERT_EQUAL_STRING("mV DC", app.view.unit);
    TEST_ASSERT_TRUE(fb_stock_w(app.view.reading, 6, 1, false) <= field);
    TEST_ASSERT_TRUE(fb_stock_w(app.view.reading, 6, 1, true) <= field);
    /* MEAS:SHOW? pads by the range the difference is shown on, as the
     * display: 500 mV, whose three integer digits it already has. */
    TEST_ASSERT_EQUAL_STRING("-3999.30mVDC", ask("MEAS:SHOW?", 5));
    w->dcv = 4.0123;                                              /* fits the input's range (5 V): as before */
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_DCV]);
    TEST_ASSERT_EQUAL_STRING("0.0123", app.view.reading);
    TEST_ASSERT_EQUAL_STRING("V DC", app.view.unit);
    app_key(&app, KEY_F1);                                        /* REL off */
}

/* MEAS:SHOW? pads the integer part by the range the difference is shown on:
 * REL at 20 kOhm, then 100 Ohm in (500 Ohm range, three integer digits) is
 * "-19.9000" kOhm on 5 kOhm's format (one), not "-019.9000". */
static void test_rel_difference_show_pads_as_displayed(void)
{
    app_select(&app, MEAS_OHM2);
    w->ohm = 20000.0;
    sim_board_run(&app, 6000);
    app_key(&app, KEY_F1);                                        /* REL */
    sim_board_run(&app, 500);
    w->ohm = 100.0;
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_OHM2]);              /* the input's range: 500 Ohm */
    TEST_ASSERT_EQUAL_STRING("-19.9000", app.view.reading);
    TEST_ASSERT_EQUAL_STRING("-19.9000K\xa6\xb8", ask("MEAS:SHOW?", 5));
    app_key(&app, KEY_F1);                                        /* REL off */
}

/* The reading's field holds eight characters of the big font, sign and
 * point included, in either digit style, whatever the digits; nine wide
 * ones never fit (READOUT_FIELD_CHARS). */
static void test_reading_field_holds_eight_characters(void)
{
    const int field = SCR_W - RAIL_W - 12;
    static const char *const fit[] = { "-888.888", "-000.000", "-8888.88", "-8.88888", "-88888.8" };
    for (unsigned i = 0; i < sizeof fit / sizeof fit[0]; i++) {
        TEST_ASSERT_TRUE_MESSAGE(fb_stock_w(fit[i], 6, 1, false) <= field, fit[i]);
        TEST_ASSERT_TRUE_MESSAGE(fb_stock_w(fit[i], 6, 1, true) <= field, fit[i]);
    }
    TEST_ASSERT_TRUE(fb_stock_w("-8888.888", 6, 1, false) > field);   /* nine wide digits never fit */
    TEST_ASSERT_TRUE(fb_stock_w("-8888.888", 6, 1, true) > field);
    TEST_ASSERT_EQUAL_INT(8, READOUT_FIELD_CHARS);
}

/* A difference past the input's full scale keeps the input's format while
 * it fits: REL at -20 mV, the input at 37 mV (50 mV range), 57 mV shows
 * with 50 mV's three decimals, as on main (not 500 mV's two). */
static void test_rel_difference_keeps_the_input_format_while_it_fits(void)
{
    app_select(&app, MEAS_DCV);
    w->dcv = -0.020;
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_DCV]);
    app_key(&app, KEY_F1);                                        /* REL */
    sim_board_run(&app, 500);
    w->dcv = 0.037;
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_DCV]);
    TEST_ASSERT_EQUAL_STRING("57.000", app.view.reading);
    TEST_ASSERT_EQUAL_STRING("mV DC", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("57.000mVDC", ask("MEAS:SHOW?", 5));
    w->dcv = -0.037;                                              /* -17 mV */
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_STRING("-17.000", app.view.reading);
    app_key(&app, KEY_F1);                                        /* REL off */
}

/* At the fit limit (here 1000 mV on the 50 mV range: "-999.999" is the
 * widest that fits) a difference dithering across it keeps one format:
 * past it, 500 mV's (two decimals); back to 50 mV's three only once it is
 * 5% inside. */
static int decimals(const char *r) { const char *d = strchr(r, '.'); return d ? (int)strlen(d + 1) : 0; }
static void test_rel_difference_at_the_fit_limit_does_not_flip(void)
{
    app_select(&app, MEAS_DCV);
    w->dcv = -0.960;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_F1);                                        /* REL at -0.96 V */
    sim_board_run(&app, 500);
    w->dcv = 0.0399;                                              /* 999.9 mV */
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_DCV]);
    TEST_ASSERT_EQUAL_STRING("999.900", app.view.reading);
    int flips = 0, dec = decimals(app.view.reading);
    for (int i = 0; i < 20; i++) {
        w->dcv = i % 2 ? 0.0399 : 0.0401;                          /* 999.9 / 1000.1 mV */
        for (int k = 0; k < 10; k++) {
            sim_board_run(&app, 100);
            if (decimals(app.view.reading) != dec) { flips++; dec = decimals(app.view.reading); }
        }
    }
    TEST_ASSERT_EQUAL_INT(1, flips);                              /* onto 500 mV's format once, and it stays */
    TEST_ASSERT_EQUAL_STRING("999.90", app.view.reading);
    TEST_ASSERT_EQUAL_STRING("mV DC", app.view.unit);
    w->dcv = 0.0;                                                 /* 960 mV: not yet 5% inside */
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_STRING("960.00", app.view.reading);
    w->dcv = -0.020;                                              /* 940 mV: clearly inside */
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_STRING("940.000", app.view.reading);
    app_key(&app, KEY_F1);                                        /* REL off */
}

/* Issue #69 (forum #361): the STATS line keeps its digits. "%.6g" dropped a
 * trailing zero (9.99860 read "9.9986"), the line got shorter and the draw
 * switched it to the large font; from one reading to the next it changed
 * size. Two averages that differ only by a trailing zero must give lines of
 * the same width, drawn at the same size. */
static void test_stats_line_keeps_its_width(void)
{
    const int room = SCR_W - RAIL_W - 24;            /* draw_screen's rule */
    app.math = MATH_STATS;
    app.st_min = 9.99852;
    app.st_max = 9.99871;
    app.st_n = 1;
    app.st_sum = 9.99861;
    app_build_view(&app);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "AVG 9.99861"));
    int w1 = fb_text_w(app.view.sub, 2);
    app.st_sum = 9.99860;
    app_build_view(&app);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "AVG 9.99860"));
    int w2 = fb_text_w(app.view.sub, 2);
    TEST_ASSERT_EQUAL_INT(w1, w2);
    TEST_ASSERT_EQUAL(w1 <= room, w2 <= room);       /* same font size */
    app.st_min = 2.0;                                /* round values keep theirs too */
    app.st_max = 3.0;
    app.st_sum = 2.5;
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("MIN 2.00000  MAX 3.00000  AVG 2.50000", app.view.sub);
}

static void test_noise_is_averaged(void)
{
    w->dcv = 2.5;
    w->noise_counts = 200.0;                     /* ~0.18 mV per sample on 5 V */
    sim_board_run(&app, 8000);                   /* ~32 conversions at 246 ms */
    TEST_ASSERT_DOUBLE_WITHIN(2e-4, 2.5, app.value);
}

/* The simulated front end's noise is normal with the RMS asked for: over
 * 20,000 AD1 conversions the mean, the standard deviation and the share
 * within 1 and 2 sd match a normal distribution's, within sampling error.
 * The Box-Muller generator this replaced gave mean -10.7, sd 998.0, 0.6852
 * and 0.9535 here; the polar method 11.3, 997.7, 0.6810 and 0.9545. */
static void test_sim_noise_is_normal(void)
{
    enum { N = 20000 };
    const double rms = 1000.0;
    static int32_t c[N];
    sim_hy3131_reset();
    sim_hy3131_world()->noise_counts = rms;          /* dcv 0: the counts are the noise */
    sim_hy3131_configure(MEAS_DCV, 2, AFE_AUX_NONE);
    sim_hy3131_set_rate(3);                          /* a conversion every 15 ms */
    double sum = 0.0, sq = 0.0;
    for (int i = 0; i < N; i++) {
        for (int t = 0; t < 15; t++) sim_hy3131_tick_ms();
        uint32_t u = (uint32_t)sim_hy3131_reg(HY_AD1_DATA) | (uint32_t)sim_hy3131_reg(HY_AD1_DATA + 1) << 8 |
                     (uint32_t)sim_hy3131_reg(HY_AD1_DATA + 2) << 16;
        c[i] = (int32_t)(u << 8) >> 8;
        sum += c[i];
    }
    double mean = sum / N;
    for (int i = 0; i < N; i++) sq += (c[i] - mean) * (c[i] - mean);
    double sd = sqrt(sq / (N - 1));
    int in1 = 0, in2 = 0;
    for (int i = 0; i < N; i++) {
        in1 += fabs(c[i] - mean) <= sd;
        in2 += fabs(c[i] - mean) <= 2.0 * sd;
    }
    TEST_ASSERT_DOUBLE_WITHIN(4.0 * rms / sqrt(N), 0.0, mean);     /* 4 standard errors */
    TEST_ASSERT_DOUBLE_WITHIN(0.03 * rms, rms, sd);                 /* se of sd: 0.5 % */
    TEST_ASSERT_DOUBLE_WITHIN(0.013, 0.6827, (double)in1 / N);      /* se 0.0033 */
    TEST_ASSERT_DOUBLE_WITHIN(0.006, 0.9545, (double)in2 / N);      /* se 0.0015 */
    printf("  sim noise: mean %.1f  sd %.1f  within 1 sd %.4f  2 sd %.4f\n",
           mean, sd, (double)in1 / N, (double)in2 / N);
}

/* ---- Utility menu, dimming, graph ------------------------------------------ */

static void reboot(void);

static void menu_goto(menu_item_t it)
{
    if (!app.menu_open) app_key(&app, KEY_UTILITY);
    while (app.menu_sel != (int)it) app_key(&app, KEY_DOWN);
}

/* The theme is a menu item: there is no sixth softkey on our panel. */
static void set_theme_dark(void)
{
    menu_goto(MI_THEME);
    app_key(&app, KEY_RIGHT);
    app_key(&app, KEY_UTILITY);
}

/* B56: a frame whose content did not change is not composed at all. */
static void test_unchanged_frame_is_not_composed(void)
{
    w->dcv = 1.0;
    sim_board_run(&app, 1000);
    uint32_t drawn = app.frames_drawn, skipped = app.frames_skipped;
    for (int i = 0; i < 5; i++) { app.dirty = true; sim_board_run(&app, 1); }
    TEST_ASSERT_EQUAL_UINT32(drawn, app.frames_drawn);
    TEST_ASSERT_TRUE(app.frames_skipped >= skipped + 5);
    w->dcv = 2.0;                                    /* a change is drawn */
    sim_board_run(&app, 500);
    TEST_ASSERT_TRUE(app.frames_drawn > drawn);
}

/* The panel must equal a fresh full draw after every kind of change: a
 * field app_draw reads that the frame fingerprint misses would leave stale
 * pixels here. */
static void panel_is_current(const char *what)
{
    sim_board_run(&app, 600);
    fb_t f;
    fb_init(&f, full, SCR_W, SCR_H);
    app_draw(&app, &f);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(full, sim_lcd_pixels(), sizeof full, what);
}

/* Forum #334: when only digits of the reading change, just their cells
 * go to the panel, no bands, and the panel ends up exactly as a full draw
 * would leave it. */
static void panel_matches_draw(const char *what)
{
    fb_t f;
    fb_init(&f, full, SCR_W, SCR_H);
    app_draw(&app, &f);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(full, sim_lcd_pixels(), sizeof full, what);
}

static void show(const char *reading)      /* the view as the pipeline would leave it */
{
    snprintf(app.view.reading, sizeof app.view.reading, "%s", reading);
    app_render(&app);
}

static void test_digit_change_sends_only_its_cells(void)
{
    char m[96];
    w->dcv = 1.2345;
    sim_board_run(&app, 1000);
    panel_is_current("before");
    READS("1.2345");
    uint32_t bands = app.bands_sent, cells = app.cells_sent;
    w->dcv = 1.2346;                                   /* end to end: one digit */
    panel_is_current("one digit");
    READS("1.2346");
    snprintf(m, sizeof m, "bands %u -> %u, cells %u -> %u", (unsigned)bands, (unsigned)app.bands_sent,
             (unsigned)cells, (unsigned)app.cells_sent);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(bands, app.bands_sent, m);
    TEST_ASSERT_TRUE_MESSAGE(app.cells_sent > cells, m);

    /* Two digits: two cells. Then the old reading again with something else
     * changed: a full frame, and the bands the cells went into must be sent
     * even though their hashes match what was there before the cells. */
    app.hash_valid = false;                            /* a full frame: these bands' hashes */
    show("1.2346");
    cells = app.cells_sent;
    bands = app.bands_sent;
    show("1.2399");
    TEST_ASSERT_EQUAL_UINT32(cells + 2, app.cells_sent);
    TEST_ASSERT_EQUAL_UINT32(bands, app.bands_sent);
    panel_matches_draw("two cells");
    app.view.overload = !app.view.overload;               /* anything but the reading and the bar */
    show("1.2346");
    TEST_ASSERT_TRUE(app.bands_sent > bands);
    panel_matches_draw("a band a cell went into was skipped");

    /* A point that moves, a sign, a longer reading: a full frame. */
    cells = app.cells_sent;
    show("12.346");
    show("-2.346");
    show("-2.3461");
    TEST_ASSERT_EQUAL_UINT32(cells, app.cells_sent);
    panel_matches_draw("full frames");

    /* Every digit to every other, in both DIGITS modes. FIXED: always a
     * cell. STOCK: a cell when the new digit is as wide as the old (nothing
     * else moves), else a full frame. Either way the panel is right. */
    for (int fixed = 1; fixed >= 0; fixed--) {
        app.fixed_digits = fixed;
        show("1.2340");
        for (char a = '0'; a <= '9'; a++)
            for (char b = '0'; b <= '9'; b++) {
                if (a == b) continue;
                char ra[8] = "1.2340", rb[8] = "1.2340";
                ra[5] = a; rb[5] = b;
                show(ra);
                int xa, ya, wa, ha, xb, yb, wb, hb;
                TEST_ASSERT_TRUE(screen_measure_cell(ra, 5, fixed, &xa, &ya, &wa, &ha));
                TEST_ASSERT_TRUE(screen_measure_cell(rb, 5, fixed, &xb, &yb, &wb, &hb));
                cells = app.cells_sent;
                show(rb);
                snprintf(m, sizeof m, "%s %s -> %s", fixed ? "FIXED" : "STOCK", ra, rb);
                TEST_ASSERT_EQUAL_UINT32_MESSAGE(cells + (fixed || wa == wb), app.cells_sent, m);
                panel_matches_draw(m);
            }
    }
}

/* HI-RES draws the extra digit again, dim, over the last cell: a change
 * there (or in any digit before it) still goes as cells, and the panel
 * ends up as a full draw, dim digit included, in both DIGITS modes. */
static void test_hires_digit_change_sends_only_its_cells(void)
{
    char m[96];
    app.hires = true;
    w->dcv = 1.23456;
    sim_board_run(&app, 1000);
    panel_is_current("before");
    READS("1.23456");
    TEST_ASSERT_TRUE(app.view.hires);
    uint32_t bands = app.bands_sent, cells = app.cells_sent;
    w->dcv = 1.23457;                                  /* end to end: the dim digit */
    panel_is_current("dim digit");
    READS("1.23457");
    snprintf(m, sizeof m, "bands %u -> %u, cells %u -> %u", (unsigned)bands, (unsigned)app.bands_sent,
             (unsigned)cells, (unsigned)app.cells_sent);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(bands, app.bands_sent, m);
    TEST_ASSERT_TRUE_MESSAGE(app.cells_sent > cells, m);

    for (int fixed = 1; fixed >= 0; fixed--) {
        app.fixed_digits = fixed;
        for (int at = 6; at >= 5; at--)                /* the dim digit, the one before it */
            for (char a = '0'; a <= '9'; a++)
                for (char b = '0'; b <= '9'; b++) {
                    if (a == b) continue;
                    char ra[8] = "1.23456", rb[8] = "1.23456";
                    ra[at] = a; rb[at] = b;
                    show(ra);
                    int xa, ya, wa, ha, xb, yb, wb, hb;
                    TEST_ASSERT_TRUE(screen_measure_cell(ra, at, fixed, &xa, &ya, &wa, &ha));
                    TEST_ASSERT_TRUE(screen_measure_cell(rb, at, fixed, &xb, &yb, &wb, &hb));
                    cells = app.cells_sent;
                    show(rb);
                    snprintf(m, sizeof m, "HI-RES %s %s -> %s", fixed ? "FIXED" : "STOCK", ra, rb);
                    TEST_ASSERT_EQUAL_UINT32_MESSAGE(cells + (fixed || wa == wb), app.cells_sent, m);
                    panel_matches_draw(m);
                }
    }
}

static void test_panel_stays_current_through_every_screen(void)
{
    w->dcv = 1.234;
    panel_is_current("measure");
    app_key(&app, KEY_F1);           panel_is_current("REL on");
    app_key(&app, KEY_F1);           panel_is_current("REL off");
    app_key(&app, KEY_MATH);         panel_is_current("stats");
    app_key(&app, KEY_MATH);         panel_is_current("dBm");
    app_key(&app, KEY_MATH);         panel_is_current("dB");
    app_key(&app, KEY_MATH);         panel_is_current("math off");
    app_key(&app, KEY_DOWN);         panel_is_current("manual range");
    app_key(&app, KEY_F2);           panel_is_current("auto again");
    app_key(&app, KEY_F3);           panel_is_current("number + mini trend (B58)");
    app_key(&app, KEY_F3);           panel_is_current("number + mini histogram (B58)");
    app_key(&app, KEY_F3);           panel_is_current("graph");
    app_key(&app, KEY_F1);           panel_is_current("graph span");
    app_key(&app, KEY_F2);           panel_is_current("graph scale");
    w->dcv = 4.0;                    panel_is_current("graph, new reading");
    app_key(&app, KEY_F3);           panel_is_current("histogram");
    app_key(&app, KEY_F3);           panel_is_current("back to numbers");
    app_key(&app, KEY_RECORD);       panel_is_current("record screen");
    app_key(&app, KEY_F5);           panel_is_current("record exit");
    menu_goto(MI_BACKLIGHT);         panel_is_current("menu open");
    menu_goto(MI_BEEPER);            panel_is_current("menu, row moved on a drawn menu");
    app_key(&app, KEY_RIGHT);        panel_is_current("menu, value changed");
    app_key(&app, KEY_RIGHT);        panel_is_current("menu, value back");
    app_key(&app, KEY_UTILITY);      panel_is_current("menu closed");
    set_theme_dark();                panel_is_current("theme");
    app_key(&app, KEY_V);            panel_is_current("AC V");
    app_key(&app, KEY_OHM);          panel_is_current("ohms");
    app_key(&app, KEY_TEMP);         panel_is_current("temperature");
    app_key(&app, KEY_DUAL);         panel_is_current("dual");
}

/* Five softkeys (docs/hardware.md): nothing is ever put in a sixth. */
static void test_no_screen_uses_a_sixth_softkey(void)
{
    TEST_ASSERT_EQUAL_INT(5, UI_NKEYS);
    app_key(&app, KEY_F5);                                        /* measure: nothing to exit */
    TEST_ASSERT_EQUAL_INT(SCREEN_MEASURE, app.screen);
    TEST_ASSERT_FALSE(app.menu_open);
}

/* Stock beeps on every key press. A physical press (through key_poll)
 * clicks for APP_CLICK_MS, unless the beeper is off in the menu. */
static void test_key_click(void)
{
    sim_board_press(KEY_V);
    sim_board_run(&app, 5);
    TEST_ASSERT_TRUE(sim_board_beeping());
    sim_board_run(&app, APP_CLICK_MS + 5);
    TEST_ASSERT_FALSE(sim_board_beeping());

    app.beeper = false;
    sim_board_press(KEY_V);
    sim_board_run(&app, 5);
    TEST_ASSERT_FALSE(sim_board_beeping());
}

/* A click during continuity doesn't silence it: afterwards the beeper goes
 * back to what the reading wants. */
static void test_click_returns_to_the_continuity_tone(void)
{
    app_key(&app, KEY_OHM);
    app_key(&app, KEY_OHM);                                       /* continuity */
    sim_hy3131_world()->ohm = 10.0;
    sim_board_run(&app, 500);
    TEST_ASSERT_TRUE(sim_board_beeping());
    sim_board_press(KEY_RUNSTOP);
    sim_board_run(&app, APP_CLICK_MS + 200);
    TEST_ASSERT_TRUE(sim_board_beeping());
}

/* Issue #2: the continuity beeper follows the leads within a few
 * conversions, at every SPEED, even while the screen is being drawn (a
 * frame takes ~150 ms on the meter; the sim charges the panel's bytes to
 * the clock). Leads that touch never read steady (10-13 ohm here), so the
 * screen redraws at every display tick while they do. Touches and lifts
 * come at staggered moments, from the tick hook, so many land mid-frame.
 * Returns the worst delay, touch or lift, in ms. */
static uint32_t lead_at;                 /* the next touch or lift */
static bool     lead_touch;
static void leads(uint32_t now)
{
    if (now == lead_at) lead_touch = !lead_touch;
    w->ohm = lead_touch ? 10.0 + (double)(now / 30u % 4u) : 1e7;
}

static uint32_t cont_worst_latency(int speed)
{
    app.rate = (uint8_t)speed;
    app_apply_prefs(&app);
    app_key(&app, KEY_OHM);
    app_key(&app, KEY_OHM);                                       /* continuity */
    sim_board_set_panel_cost(2048);
    lead_touch = false;
    lead_at = 0;
    sim_board_set_tick_hook(leads);
    sim_board_run(&app, 1500);
    uint32_t worst = 0;
    for (int k = 0; k < 48; k++) {
        lead_at = sim_board_millis() + 237 + 13u * (unsigned)k;   /* stagger */
        bool want = !lead_touch;
        while ((int32_t)(sim_board_millis() - lead_at) < 0 ||
               (sim_board_beeping() != want && sim_board_millis() - lead_at < 2000u))
            sim_board_run(&app, 1);
        TEST_ASSERT_EQUAL(want, sim_board_beeping());
        uint32_t dt = sim_board_beep_edge_at() - lead_at;
        if (dt > worst) worst = dt;
    }
    sim_board_set_tick_hook(0);
    sim_board_set_panel_cost(0);
    return worst;
}

static void test_continuity_beeps_promptly_while_drawing(void)
{
    for (int speed = 0; speed <= APP_SPEED_HIGH; speed++) {   /* VLO, ULO: issue #70's test */
        setUp();
        uint32_t worst = cont_worst_latency(speed);
        char msg[64];
        snprintf(msg, sizeof msg, "SPEED %d: beeper %u ms behind the leads", speed, (unsigned)worst);
        TEST_MESSAGE(msg);
        TEST_ASSERT_TRUE_MESSAGE(worst <= 25, msg);
    }
}

/* PR #80: the bar runs on through HOLD, but continuity's bar keeps the
 * display's pace: with the bar on, the beeper is as prompt as with it off
 * (redrawing the bar at every continuity sample doubled the delay). */
static void test_continuity_beeps_promptly_with_the_bar(void)
{
    for (int speed = 0; speed <= APP_SPEED_HIGH; speed++) {
        setUp();
        uint32_t off = cont_worst_latency(speed);
        setUp();
        app.bargraph = 1;
        uint32_t on = cont_worst_latency(speed);
        char msg[80];
        snprintf(msg, sizeof msg, "SPEED %d: beeper %u ms behind the leads, bar on; %u off",
                 speed, (unsigned)on, (unsigned)off);
        TEST_MESSAGE(msg);
        TEST_ASSERT_TRUE_MESSAGE(on <= off, msg);
    }
}

/* Issue #78: a changing main reading must not tear through its digits.
 * The panel is snapshotted between blits (as each RAMWR starts) while the
 * reading changes at SPEED HIGH. No column of the reading's rectangle may
 * show new pixels over old ones: each column is replaced in one blit. */
#define RD_W (SCR_W - RAIL_W)
#define RD_PX (RD_W * UI_READ_H)
#define RD_SNAPS 24
static rgb565_t rd_old[RD_PX], rd_snap[RD_SNAPS][RD_PX];
static int      rd_nsnap, rd_mixed, rd_frames;
static uint32_t rd_frame;

static void rd_copy(rgb565_t *dst)
{
    const rgb565_t *p = sim_lcd_pixels();
    for (int y = 0; y < UI_READ_H; y++)
        memcpy(dst + y * RD_W, p + (UI_READ_Y + y) * SCR_W, RD_W * sizeof *dst);
}

/* The panel now holds the last frame whole: check that frame's snapshots. */
static void rd_check(void)
{
    static rgb565_t now[RD_PX];
    rd_copy(now);
    if (memcmp(now, rd_old, sizeof now)) rd_frames++;
    for (int k = 0; k < rd_nsnap; k++)
        for (int x = 0; x < RD_W; x++) {
            bool o = false, n = false;
            for (int y = 0; y < UI_READ_H; y++) {
                rgb565_t s = rd_snap[k][y * RD_W + x], a = rd_old[y * RD_W + x], b = now[y * RD_W + x];
                if (a == b) continue;
                if (s == a) o = true; else if (s == b) n = true;
            }
            if (o && n) rd_mixed++;
        }
}

static void rd_blit(int x0, int y0, int x1, int y1)
{
    (void)x0; (void)y0; (void)x1; (void)y1;
    if (app.frames_drawn != rd_frame) {           /* a new frame's first blit */
        rd_check();
        rd_frame = app.frames_drawn;
        rd_copy(rd_old);
        rd_nsnap = 0;
    } else if (rd_nsnap < RD_SNAPS) rd_copy(rd_snap[rd_nsnap++]);
}

static void rd_volts(uint32_t now) { w->dcv = 1.1111 * (double)(1 + now / 170u % 4u); }

static void test_reading_changes_without_tearing_through_digits(void)
{
    app.rate = APP_SPEED_HIGH;
    app_apply_prefs(&app);
    w->dcv = 1.1111;
    sim_board_set_panel_cost(2048);
    sim_board_run(&app, 1500);
    rd_frame = app.frames_drawn;
    rd_copy(rd_old);
    rd_nsnap = rd_mixed = rd_frames = 0;
    sim_lcd_set_hooks(rd_blit, 0);
    sim_board_set_tick_hook(rd_volts);
    sim_board_run(&app, 3000);
    rd_check();
    sim_board_set_tick_hook(0);
    sim_lcd_set_hooks(0, 0);
    sim_board_set_panel_cost(0);
    char msg[80];
    snprintf(msg, sizeof msg, "%d frames changed the reading; %d torn columns", rd_frames, rd_mixed);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(rd_frames >= 8, msg);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, rd_mixed, msg);
}

/* Issue #78: how long one column of the reading is half drawn (the panel's
 * bus time, sim_board's cost), how long the whole reading takes, and a full
 * frame no slower than bands. */
static uint32_t rd_first[RD_W], rd_last[RD_W], rd_worst, rd_span;
static void rd_px(int x, int y)
{
    if (x >= RD_W || y < UI_READ_Y || y >= UI_READ_Y + UI_READ_H) return;
    uint32_t t = sim_board_millis();
    if (app.frames_drawn != rd_frame) {
        for (int i = 0; i < RD_W; i++)
            if (rd_last[i] - rd_first[i] > rd_worst) rd_worst = rd_last[i] - rd_first[i];
        uint32_t lo = UINT32_MAX, hi = 0;
        for (int i = 0; i < RD_W; i++)
            if (rd_first[i]) { if (rd_first[i] < lo) lo = rd_first[i]; if (rd_last[i] > hi) hi = rd_last[i]; }
        if (hi && hi - lo > rd_span) rd_span = hi - lo;
        rd_frame = app.frames_drawn;
        for (int i = 0; i < RD_W; i++) rd_first[i] = rd_last[i] = 0;
    }
    if (!rd_first[x]) rd_first[x] = t;
    rd_last[x] = t;
}

static void test_reading_column_is_drawn_within_one_blit(void)
{
    app.rate = APP_SPEED_HIGH;
    app_apply_prefs(&app);
    w->dcv = 1.1111;
    sim_board_set_panel_cost(2048);
    sim_board_run(&app, 1500);
    uint32_t t0 = sim_board_millis();
    app.hash_valid = false;                       /* a full frame */
    app_render(&app);
    uint32_t full_ms = sim_board_millis() - t0;
    rd_frame = app.frames_drawn;
    rd_worst = rd_span = 0;
    sim_lcd_set_hooks(0, rd_px);
    sim_board_set_tick_hook(rd_volts);
    sim_board_run(&app, 3000);
    app.frames_drawn++;                           /* close the last frame */
    rd_px(0, UI_READ_Y);
    sim_board_set_tick_hook(0);
    sim_lcd_set_hooks(0, 0);
    sim_board_set_panel_cost(0);
    char msg[120];
    snprintf(msg, sizeof msg, "a column half drawn for up to %u ms; the reading in %u ms; a full frame %u ms",
             (unsigned)rd_worst, (unsigned)rd_span, (unsigned)full_ms);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(rd_worst <= 10, msg);  /* one 100 x 96 strip: 19,200 bytes */
    TEST_ASSERT_TRUE_MESSAGE(full_ms <= 151, msg);  /* bands: 150 ms */
}

/* Issue #78, owner 2026-12-15: the reading's strips go back to back, so the
 * whole number goes out in one run. On the meter an AFE poll reads INTF over
 * the isolated bus (~6 ms): none between the first and the last strip sent,
 * outside continuity, ranging and fast recording. */
static uint32_t rs_frame, rs_trans, rs_between;
static int      rs_runs;
static void rs_blit(int x0, int y0, int x1, int y1)
{
    if (y0 != UI_READ_Y || y1 != UI_READ_Y + UI_READ_H - 1 || x1 - x0 + 1 >= SCR_W) return;
    if (app.frames_drawn != rs_frame) { rs_frame = app.frames_drawn; rs_trans = sim_hy3131_transactions(); return; }
    rs_between += sim_hy3131_transactions() - rs_trans;
    rs_trans = sim_hy3131_transactions();
    rs_runs++;
}

static void test_reading_strips_go_back_to_back(void)
{
    app.rate = APP_SPEED_HIGH;
    app_apply_prefs(&app);
    w->dcv = 1.1111;
    sim_board_set_panel_cost(2048);
    sim_board_run(&app, 1500);
    rs_frame = app.frames_drawn;
    rs_between = 0; rs_runs = 0;
    sim_lcd_set_hooks(rs_blit, 0);
    sim_board_set_tick_hook(rd_volts);
    sim_board_run(&app, 3000);
    sim_board_set_tick_hook(0);
    sim_lcd_set_hooks(0, 0);
    sim_board_set_panel_cost(0);
    char msg[80];
    snprintf(msg, sizeof msg, "%u AFE transactions between %d strips sent after the first",
             (unsigned)rs_between, rs_runs);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(rs_runs >= 8, msg);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, rs_between, msg);
}

/* Issue #78 with issue #2: leads lifted, or touched again (a bouncing
 * probe), just as a strip of the reading starts going out are still heard
 * within 25 ms. The lift comes while a touched reading is drawn, the touch
 * while "Open" is: either way the frame sends every strip of the reading.
 * Returns the worst delay over 12 lifts and 12 touches. */
static bool     cs_touch, cs_armed;
static uint32_t cs_at;
/* Touching, the reading jumps between 11.11 and 44.44: every digit changes. */
static void cs_leads(uint32_t now) { w->ohm = cs_touch ? (now / 30u % 2u ? 44.44 : 11.11) : 1e7; }
static void cs_blit(int x0, int y0, int x1, int y1)
{
    if (!cs_armed || x1 - x0 + 1 >= SCR_W || y0 != UI_READ_Y || y1 != UI_READ_Y + UI_READ_H - 1) return;
    cs_armed = false;
    cs_touch = !cs_touch;
    cs_at = sim_board_millis();
}

static uint32_t cs_wait(bool beep)
{
    cs_armed = true;
    uint32_t t0 = sim_board_millis();
    while ((cs_armed || sim_board_beeping() != beep) && sim_board_millis() - t0 < 3000u) sim_board_run(&app, 1);
    TEST_ASSERT_FALSE(cs_armed);
    TEST_ASSERT_EQUAL(beep, sim_board_beeping());
    return sim_board_beep_edge_at() - cs_at;
}

static uint32_t cont_strip_latency(int speed)
{
    app.rate = (uint8_t)speed;
    app_apply_prefs(&app);
    app_key(&app, KEY_OHM);
    app_key(&app, KEY_OHM);                                       /* continuity */
    /* STOCK digits: 1 and 4 differ in width, so 11.11 <-> 44.44 goes out as
     * strips (with FIXED it would go as digit cells, OpenOWON#8). */
    app.fixed_digits = false;
    sim_board_set_panel_cost(2048);
    sim_board_set_tick_hook(cs_leads);
    sim_lcd_set_hooks(cs_blit, 0);
    uint32_t worst = 0;
    for (int k = 0; k < 12; k++) {
        cs_touch = true; cs_armed = false;
        sim_board_run(&app, 600 + 7u * (unsigned)k);
        TEST_ASSERT_TRUE(sim_board_beeping());
        uint32_t lift = cs_wait(false), touch = cs_wait(true);
        if (lift > worst) worst = lift;
        if (touch > worst) worst = touch;
    }
    sim_lcd_set_hooks(0, 0);
    sim_board_set_tick_hook(0);
    sim_board_set_panel_cost(0);
    return worst;
}

static void test_continuity_beeps_promptly_during_the_reading_strips(void)
{
    for (int speed = 0; speed <= APP_SPEED_HIGH; speed++) {
        setUp();
        uint32_t worst = cont_strip_latency(speed);
        char msg[64];
        snprintf(msg, sizeof msg, "SPEED %d: leads heard %u ms after a strip began", speed, (unsigned)worst);
        TEST_MESSAGE(msg);
        TEST_ASSERT_TRUE_MESSAGE(worst <= 25, msg);
    }
}

/* Issue #78: the keys are still scanned between the strips. The meter's scan
 * takes ~20 us and needs two scans 20 ms apart; a 40 ms gap would lose taps
 * shorter than ~80 ms. No gap longer than one band's bus time (9.4 ms). */
static void test_keys_are_scanned_while_the_reading_is_drawn(void)
{
    app.rate = APP_SPEED_HIGH;
    app_apply_prefs(&app);
    w->dcv = 1.1111;
    sim_board_set_panel_cost(2048);
    sim_board_run(&app, 1500);
    sim_board_key_gap();
    sim_board_set_tick_hook(rd_volts);
    sim_board_run(&app, 3000);
    sim_board_set_tick_hook(0);
    sim_board_set_panel_cost(0);
    uint32_t gap = sim_board_key_gap();
    char msg[48];
    snprintf(msg, sizeof msg, "keys unscanned for up to %u ms", (unsigned)gap);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(gap <= 10, msg);
}

static void test_menu_edits_preferences(void)
{
    app_key(&app, KEY_UTILITY);
    TEST_ASSERT_TRUE(app.menu_open);
    TEST_ASSERT_EQUAL_INT(MI_BACKLIGHT, app.menu_sel);
    for (int i = 0; i < 4; i++) app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(60, sim_board_backlight());           /* applied at once */
    for (int i = 0; i < 20; i++) app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(10, app.backlight_pct);               /* never fully dark */

    menu_goto(MI_BEEPER);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_FALSE(app.beeper);
    menu_goto(MI_THEME);
    app_key(&app, KEY_F3);                                        /* softkeys work too: F3 is + */
    TEST_ASSERT_EQUAL_STRING("dark", app.theme->name);
    menu_goto(MI_TEMP_UNIT);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_INT(MEAS_KELVIN, app.temp_unit);            /* wraps */
    menu_goto(MI_SPEED);
    app_key(&app, KEY_RIGHT); app_key(&app, KEY_RIGHT); app_key(&app, KEY_RIGHT);
    TEST_ASSERT_EQUAL_UINT8(2, app.rate);                         /* clamps at HIGH */

    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_STRING("HIGH", app.view.menu_value[MI_SPEED]);
    TEST_ASSERT_EQUAL_STRING("ITEM", app.view.key_label[0]);
    TEST_ASSERT_EQUAL_STRING("EXIT", app.view.key_label[4]);
    app_key(&app, KEY_F5);                                        /* EXIT: the fifth softkey */
    TEST_ASSERT_FALSE(app.menu_open);
    TEST_ASSERT_EQUAL_STRING("dark", app.theme->name);
}

static void test_menu_function_key_closes_and_acts(void)
{
    app_key(&app, KEY_UTILITY);
    app_key(&app, KEY_V);
    TEST_ASSERT_FALSE(app.menu_open);
    TEST_ASSERT_EQUAL_INT(MEAS_ACV, app.fn);
}

static void test_menu_threshold_steps_and_snaps(void)
{
    app.cont_threshold = 37;                                      /* e.g. set remotely */
    menu_goto(MI_THRESHOLD);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_EQUAL_UINT16(50, app.cont_threshold);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT16(30, app.cont_threshold);
    for (int i = 0; i < 12; i++) app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT16(5, app.cont_threshold);
}

static void test_menu_defaults_need_two_presses(void)
{
    set_theme_dark();
    app_key(&app, KEY_V);                                         /* ACV */
    app.cont_threshold = 200;
    menu_goto(MI_DEFAULTS);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_TRUE(app.menu_armed);
    TEST_ASSERT_EQUAL_STRING("dark", app.theme->name);            /* nothing yet */
    app_key(&app, KEY_DOWN); app_key(&app, KEY_UP);               /* moving away disarms */
    TEST_ASSERT_FALSE(app.menu_armed);
    app_key(&app, KEY_RIGHT);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_EQUAL_STRING("stock", app.theme->name);
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.fn);
    TEST_ASSERT_EQUAL_UINT16(50, app.cont_threshold);
}

static void test_menu_information_rows(void)
{
    char b[24];
    menu_value(&app, MI_VERSION, b, sizeof b);  TEST_ASSERT_EQUAL_STRING(APP_VERSION, b);
    menu_value(&app, MI_SERIAL, b, sizeof b);   TEST_ASSERT_EQUAL_STRING("SIM0001", b);
    menu_value(&app, MI_MODEL, b, sizeof b);    TEST_ASSERT_EQUAL_STRING("XDM1241", b);
    menu_value(&app, MI_CAL, b, sizeof b);      TEST_ASSERT_EQUAL_STRING("FACTORY >", b);
    menu_value(&app, MI_BATTERY, b, sizeof b);  TEST_ASSERT_EQUAL_STRING("NOT MEASURED", b);
    sim_board_set_battery_mv(3820);
    menu_value(&app, MI_BATTERY, b, sizeof b);  TEST_ASSERT_EQUAL_STRING("3.82 V  50%", b);
    /* B47: the gauge follows the cell; the view carries it, so it redraws. */
    TEST_ASSERT_EQUAL_INT(-1, app_battery_pct(-1));
    TEST_ASSERT_EQUAL_INT(0, app_battery_pct(3100));
    TEST_ASSERT_EQUAL_INT(100, app_battery_pct(4210));
    TEST_ASSERT_EQUAL_INT(10, app_battery_pct(3600));
    TEST_ASSERT_EQUAL_INT(85, app_battery_pct(4040));
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(50, app.view.battery);
    sim_board_set_battery_mv(3550);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(7, app.view.battery);
    sim_board_set_battery_mv(-1);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(-1, app.view.battery);
    menu_goto(MI_BATTERY);
    app_key(&app, KEY_RIGHT);                                     /* read-only: harmless */
    TEST_ASSERT_TRUE(app.menu_open);
    app_key(&app, KEY_DOWN);
    TEST_ASSERT_EQUAL_INT(0, app.menu_sel);                       /* wraps to the top */
}

/* Issue #1: an XDM1041 has no cell, so the gauge sat red at 0%. AUTO hides
 * it by the factory record's model, or by a reading no cell could give;
 * ON and OFF override both. */
static void test_battery_gauge_setting(void)
{
    char b[24];
    sim_board_set_battery_mv(3820);                               /* an XDM1241 with a cell */
    menu_value(&app, MI_BATT_GAUGE, b, sizeof b); TEST_ASSERT_EQUAL_STRING("AUTO", b);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(50, app.view.battery);

    sim_board_set_model("XDM1041");                               /* issue #1 */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(-1, app.view.battery);
    menu_value(&app, MI_MODEL, b, sizeof b);    TEST_ASSERT_EQUAL_STRING("XDM1041", b);
    menu_value(&app, MI_BATTERY, b, sizeof b);  TEST_ASSERT_EQUAL_STRING("NONE  3.82 V", b);
    sim_board_set_model("XDM2041");
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(-1, app.view.battery);

    sim_board_set_model("");                                      /* unknown: by the reading */
    menu_value(&app, MI_MODEL, b, sizeof b);    TEST_ASSERT_EQUAL_STRING("UNKNOWN", b);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(50, app.view.battery);
    sim_board_set_battery_mv(150);                                /* PB0 with no cell behind it */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(-1, app.view.battery);
    sim_board_set_battery_mv(3100);                               /* a flat cell still shows */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(0, app.view.battery);

    sim_board_set_model("XDM1241");
    menu_goto(MI_BATT_GAUGE);
    app_key(&app, KEY_RIGHT);                                     /* ON */
    menu_value(&app, MI_BATT_GAUGE, b, sizeof b); TEST_ASSERT_EQUAL_STRING("ON", b);
    sim_board_set_battery_mv(150);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(0, app.view.battery);                   /* forced on */
    app_key(&app, KEY_RIGHT);                                     /* OFF */
    menu_value(&app, MI_BATT_GAUGE, b, sizeof b); TEST_ASSERT_EQUAL_STRING("OFF", b);
    sim_board_set_battery_mv(4000);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_INT(-1, app.view.battery);                  /* forced off */
    sim_board_set_battery_mv(-1);
    app_key(&app, KEY_RIGHT);                                     /* wraps to AUTO */
    TEST_ASSERT_EQUAL_UINT8(APP_GAUGE_AUTO, app.batt_gauge);
    app_key(&app, KEY_LEFT);                                      /* and back to OFF */
    TEST_ASSERT_EQUAL_UINT8(APP_GAUGE_OFF, app.batt_gauge);

    /* It is a setting: kept across a power cycle, and an older record
     * (45 bytes) leaves it at AUTO. */
    app_key(&app, KEY_UTILITY);
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT8(APP_GAUGE_OFF, app.batt_gauge);
    uint8_t rec[SETTINGS_MAX_LEN];
    size_t n = settings_pack(&app, rec, sizeof rec);
    app_t fresh;
    app_init(&fresh, sim_board_platform());                      /* loads the saved OFF */
    fresh.batt_gauge = APP_GAUGE_AUTO;
    settings_apply(&fresh, rec, 45, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(APP_GAUGE_AUTO, fresh.batt_gauge);
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(APP_GAUGE_OFF, fresh.batt_gauge);
    rec[45] = 7;                                                  /* out of range: ignored */
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(APP_GAUGE_OFF, fresh.batt_gauge);
}

static void test_baud_from_menu(void)
{
    TEST_ASSERT_EQUAL_UINT32(115200, sim_board_baud());
    menu_goto(MI_BAUD);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT32(57600, sim_board_baud());
}

static void test_backlight_dims_and_first_key_only_wakes(void)
{
    menu_goto(MI_DIM);
    app_key(&app, KEY_RIGHT);                                     /* 1 minute */
    app_key(&app, KEY_UTILITY);
    sim_board_press(KEY_RUNSTOP);                                 /* activity via the panel: */
    sim_board_press(KEY_RUNSTOP);                                 /* hold, then auto-hold */
    sim_board_run(&app, 59000);
    TEST_ASSERT_EQUAL_UINT8(100, sim_board_backlight());
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_UINT8(APP_DIM_PCT, sim_board_backlight());
    sim_board_press(KEY_V);
    sim_board_run(&app, 10);
    TEST_ASSERT_EQUAL_UINT8(100, sim_board_backlight());
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.fn);                      /* swallowed */
    sim_board_press(KEY_V);
    sim_board_run(&app, 10);
    TEST_ASSERT_EQUAL_INT(MEAS_ACV, app.fn);
}

static void test_graph_softkeys(void)
{
    w->dcv = 1.0;
    for (int i = 0; i < 3; i++) app_key(&app, KEY_F3);           /* NUM+G, NUM+H, GRAPH */
    TEST_ASSERT_EQUAL_INT(SCREEN_GRAPH, app.screen);
    app_key(&app, KEY_F1);                                        /* span, not REL */
    TEST_ASSERT_FALSE(app.rel);
    TEST_ASSERT_EQUAL_UINT8(1, app.span_idx);
    sim_board_run(&app, 10000);                                   /* ~40 readings at 246 ms */
    TEST_ASSERT_EQUAL_STRING("4 min", app.view.key_value[0]);
    TEST_ASSERT_INT_WITHIN(2, 40 / 5, app.trace.n);               /* 5 readings per point */
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.0f, trace_at(&app.trace, 0));

    app_key(&app, KEY_F5);                                        /* pause */
    int n = app.trace.n;
    sim_board_run(&app, 5000);
    TEST_ASSERT_EQUAL_INT(n, app.trace.n);
    app_key(&app, KEY_F2);
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_STRING("RANGE", app.view.key_value[1]);
    TEST_ASSERT_EQUAL_STRING("ON", app.view.key_value[4]);
    TEST_ASSERT_EQUAL_STRING("1.0000", app.view.reading);         /* live reading still updates */

    app_key(&app, KEY_F3);                                        /* histogram (B38) */
    app_key(&app, KEY_F3);                                        /* back: F1 is REL again */
    app_key(&app, KEY_F1);
    TEST_ASSERT_TRUE(app.rel);
}

static void test_new_preferences_persist_and_old_records_load(void)
{
    menu_goto(MI_DIM);   app_key(&app, KEY_RIGHT); app_key(&app, KEY_RIGHT);
    menu_goto(MI_BAUD);  app_key(&app, KEY_LEFT);
    app_key(&app, KEY_UTILITY);
    for (int i = 0; i < 3; i++) app_key(&app, KEY_F3);
    app_key(&app, KEY_F1); app_key(&app, KEY_F1);
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT8(2, app.dim_idx);
    TEST_ASSERT_EQUAL_UINT32(57600, sim_board_baud());
    TEST_ASSERT_EQUAL_UINT8(2, app.span_idx);

    uint8_t rec[SETTINGS_MAX_LEN];
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 47);                                     /* grows by appending (0.2.0) */
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    fresh.dim_idx = 0;
    settings_apply(&fresh, rec, 22, SETTINGS_VERSION);            /* a pre-menu record */
    TEST_ASSERT_EQUAL_UINT8(0, fresh.dim_idx);                    /* new fields untouched */
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(2, fresh.dim_idx);
}

/* B18: the diode beep threshold is a setting (stock has one; was fixed at
 * 0.7 V). An LED's 1.8 V drop beeps only once the threshold is above it. */
static void test_diode_threshold_setting(void)
{
    char v[20];
    menu_value(&app, MI_DIODE_TH, v, sizeof v);
    TEST_ASSERT_EQUAL_STRING("0.7 V", v);
    app_key(&app, KEY_OHM); app_key(&app, KEY_OHM); app_key(&app, KEY_OHM);   /* diode */
    unsigned before = sim_board_beeps();
    w->diode = 1.8;                                       /* a red LED */
    sim_board_run(&app, 600);
    TEST_ASSERT_EQUAL_UINT(before, sim_board_beeps());    /* above 0.7 V: silent */

    menu_goto(MI_DIODE_TH);
    for (int i = 0; i < 12; i++) app_key(&app, KEY_RIGHT); /* 0.7 -> 1.9 V */
    menu_value(&app, MI_DIODE_TH, v, sizeof v);
    TEST_ASSERT_EQUAL_STRING("1.9 V", v);
    app_key(&app, KEY_UTILITY);
    w->diode = 1e9;                                       /* leads off, then the LED again */
    sim_board_run(&app, 600);
    w->diode = 1.8;
    sim_board_run(&app, 600);
    TEST_ASSERT_EQUAL_UINT(before + 1, sim_board_beeps());

    for (int i = 0; i < 40; i++) menu_adjust(&app, MI_DIODE_TH, +1);
    TEST_ASSERT_EQUAL_UINT8(APP_DIODE_TH_MAX, app.diode_th_dv);   /* clamped at 3.0 V */
    for (int i = 0; i < 40; i++) menu_adjust(&app, MI_DIODE_TH, -1);
    TEST_ASSERT_EQUAL_UINT8(APP_DIODE_TH_MIN, app.diode_th_dv);
    menu_adjust(&app, MI_DIODE_TH, +1);
    app.dirty = true;
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT8(2, app.diode_th_dv);                  /* persisted */
}

/* B15: auto-hold freezes the display on a stable reading and beeps once;
 * it keeps the reading when the probes come off and takes a new stable
 * one. Only the display holds: SCPI stays live. */
static void test_auto_hold(void)
{
    app_key(&app, KEY_RUNSTOP);                              /* Run -> Hold */
    TEST_ASSERT_TRUE(app.hold);
    app_key(&app, KEY_RUNSTOP);                              /* Hold -> Auto-hold */
    TEST_ASSERT_FALSE(app.hold);
    TEST_ASSERT_TRUE(app.autohold);
    sim_board_run(&app, 50);
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "A-HOLD"));

    unsigned b0 = sim_board_beeps();
    w->dcv = 3.3;
    sim_board_run(&app, 2500);
    READS("3.3000");
    TEST_ASSERT_TRUE(app.ah_holding);
    TEST_ASSERT_EQUAL_UINT(b0 + 1, sim_board_beeps());       /* one beep for the hold */
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_UINT(b0 + 1, sim_board_beeps());       /* steady: no more */

    w->dcv = 0.0;                                            /* probes off */
    sim_board_run(&app, 3000);
    READS("3.3000");                                         /* still held */
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 0.0, atof(ask("MEAS?", 5)));   /* SCPI live */
    TEST_ASSERT_EQUAL_UINT(b0 + 1, sim_board_beeps());       /* idle leads don't hold */

    w->dcv = 1.5;                                            /* a new point */
    sim_board_run(&app, 3000);
    READS("1.5000");
    TEST_ASSERT_EQUAL_UINT(b0 + 2, sim_board_beeps());

    w->dcv = 0.0;                                            /* probes off */
    sim_board_run(&app, 3000);
    READS("1.5000");                                         /* still held */
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 0.0, atof(ask("MEAS?", 5)));   /* SCPI live */
    TEST_ASSERT_EQUAL_UINT(b0 + 2, sim_board_beeps());       /* idle leads don't hold */

    w->dcv = 1.5001;                                         /* a new point close to the previous one */
    sim_board_run(&app, 3000);
    READS("1.5001");
    TEST_ASSERT_EQUAL_UINT(b0 + 3, sim_board_beeps());

    app_key(&app, KEY_RUNSTOP);                              /* Auto-hold -> Run: live again */
    w->dcv = 0.7;
    sim_board_run(&app, 1500);
    READS("0.7000");
    TEST_ASSERT_NULL(strstr(app.view.status, "A-HOLD"));
}

/* PR #79: the status is red while auto-hold shows a held value. At SPEED
 * VLO a reading takes a second or two, so probes lifted at the beep land
 * in the very next reading: the status must turn red all the same. */
static void test_auto_hold_red_when_lifted_at_the_beep(void)
{
    app.rate = APP_SPEED_VLO;
    app_apply_prefs(&app);
    app_key(&app, KEY_RUNSTOP);                              /* Run -> Hold -> Auto-hold */
    app_key(&app, KEY_RUNSTOP);
    TEST_ASSERT_TRUE(app.autohold);
    sim_board_run(&app, 500);
    TEST_ASSERT_FALSE(app.view.hold);                        /* nothing held: green */
    unsigned b0 = sim_board_beeps();
    w->dcv = 3.3;
    for (int t = 0; t < 20000 && sim_board_beeps() == b0; t++) sim_board_run(&app, 1);
    TEST_ASSERT_EQUAL_UINT(b0 + 1, sim_board_beeps());
    w->dcv = 0.0;                                            /* probes off at the beep */
    sim_board_run(&app, 8000);
    READS("3.3000");
    TEST_ASSERT_TRUE_MESSAGE(app.view.hold, "a held reading shown with a green status");
}

/* PR #79: a held, steady reading that wavers once and settles back where it
 * was is the same reading: no new hold and no second beep. Probes lifted
 * and put back on a close value do take a new hold (test_auto_hold). */
static void test_auto_hold_waver_is_not_a_new_hold(void)
{
    app_key(&app, KEY_RUNSTOP);
    app_key(&app, KEY_RUNSTOP);
    w->dcv = 3.3;
    sim_board_run(&app, 3000);
    TEST_ASSERT_TRUE(app.ah_holding);
    unsigned b0 = sim_board_beeps();
    w->dcv = 3.36;                                           /* one waver, still a real reading */
    sim_board_run(&app, 250);
    w->dcv = 3.3;
    sim_board_run(&app, 4000);
    READS("3.3000");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(b0, sim_board_beeps(), "a waver re-held the same value and beeped");
    TEST_ASSERT_TRUE(app.view.hold);
}

/* Auto-hold in capacitance: the meter's readings of a 10 uF part scatter
 * about +-0.3 % from one gate to the next (10.03, 10.00, 10.05, 9.995 uF...
 * on 2026-12-16), so five in a row within 0.1 % almost never came and the
 * display never latched: with the part taken off it went to ----- and 0.
 * Capacitance needs its own steadiness band. */
static const double ah_cap_seq[] = { 10.030e-6, 10.001e-6, 10.049e-6, 9.996e-6, 10.043e-6, 10.017e-6, 10.056e-6 };
static void ah_cap_noise(uint32_t now) { w->cap = ah_cap_seq[(now / 1000u) % 7u]; }
static void test_auto_hold_capacitance(void)
{
    app_key(&app, KEY_CAP);
    w->cap = 0.0;
    sim_board_run(&app, 4000);
    app_key(&app, KEY_RUNSTOP);                              /* Run -> Hold -> Auto-hold */
    app_key(&app, KEY_RUNSTOP);
    TEST_ASSERT_TRUE(app.autohold);
    unsigned b0 = sim_board_beeps();
    sim_board_set_tick_hook(ah_cap_noise);                   /* the part on, readings scattering */
    sim_board_run(&app, 20000);
    sim_board_set_tick_hook(0);
    TEST_ASSERT_TRUE_MESSAGE(app.ah_holding, "auto-hold never latched on a scattering capacitance reading");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(b0 + 1, sim_board_beeps(), "one beep: scatter alone is not a new reading");
    double held = app.ah_value;
    TEST_ASSERT_DOUBLE_WITHIN(0.05e-6, 10.03e-6, held);

    w->cap = 0.0;                                            /* part off */
    sim_board_run(&app, 10000);
    TEST_ASSERT_TRUE(app.ah_holding);
    TEST_ASSERT_EQUAL_DOUBLE(held, app.ah_value);
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 10.03, atof(app.view.reading));   /* still shows the part, in uF */
    TEST_ASSERT_EQUAL_STRING("uF", app.view.unit);
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 0.0, atof(ask("MEAS?", 5)));       /* SCPI live */

    w->cap = 22e-6;                                          /* a different part: a new hold */
    sim_board_run(&app, 20000);
    TEST_ASSERT_DOUBLE_WITHIN(0.1e-6, 22e-6, app.ah_value);
    TEST_ASSERT_EQUAL_UINT(b0 + 2, sim_board_beeps());
    app_key(&app, KEY_RUNSTOP);                              /* back to Run */
}

/* B37: the bar graph under the reading, off by default. Issue #38: BAR
 * GRAPH cycles OFF -> ON -> CENTRE; ON is full width for either sign. */
static void test_bar_graph(void)
{
    char b[24];
    w->dcv = 2.5;
    sim_board_run(&app, 1500);
    TEST_ASSERT_FALSE(app.view.bar);                         /* off by default */
    menu_value(&app, MI_BARGRAPH, b, sizeof b); TEST_ASSERT_EQUAL_STRING("OFF", b);
    menu_goto(MI_BARGRAPH);
    app_key(&app, KEY_RIGHT);
    menu_value(&app, MI_BARGRAPH, b, sizeof b); TEST_ASSERT_EQUAL_STRING("ON", b);
    app_key(&app, KEY_UTILITY);
    sim_board_run(&app, 600);
    TEST_ASSERT_TRUE(app.view.bar);
    TEST_ASSERT_EQUAL_INT(UI_BAR_SIGNED, app.view.bar_mode);    /* DC too: full width */
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.5f, app.view.bar_frac);      /* 2.5 V of 5 V */
    w->dcv = -1.0;
    sim_board_run(&app, 1500);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -0.2f, app.view.bar_frac);     /* the sign for the minus */
    TEST_ASSERT_EQUAL_INT(UI_BAR_SIGNED, app.view.bar_mode);
    app_key(&app, KEY_OHM);
    w->ohm = 4000.0;
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(UI_BAR_SIGNED, app.view.bar_mode);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.8f, app.view.bar_frac);      /* 4 k of 5 k */
    app_key(&app, KEY_FREQ);
    sim_board_run(&app, 2000);
    TEST_ASSERT_FALSE(app.view.bar);                         /* no full scale */

    /* CENTRE: B37's bar as it was, zero in the middle for DC and REL */
    menu_goto(MI_BARGRAPH);
    app_key(&app, KEY_RIGHT);
    menu_value(&app, MI_BARGRAPH, b, sizeof b); TEST_ASSERT_EQUAL_STRING("CENTRE", b);
    app_key(&app, KEY_UTILITY);
    TEST_ASSERT_EQUAL_UINT8(2, app.bargraph);
    app_key(&app, KEY_V);
    w->dcv = -1.0;
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(UI_BAR_CENTRE, app.view.bar_mode);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -0.2f, app.view.bar_frac);
    app_key(&app, KEY_OHM);
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(UI_BAR_LEFT, app.view.bar_mode);      /* ohms from the left */
    app_key(&app, KEY_F1);                                   /* REL */
    sim_board_run(&app, 600);
    TEST_ASSERT_EQUAL_INT(UI_BAR_CENTRE, app.view.bar_mode);    /* REL: centred */
    app_key(&app, KEY_F1);

    /* and round to OFF */
    menu_goto(MI_BARGRAPH);
    app_key(&app, KEY_RIGHT);
    menu_value(&app, MI_BARGRAPH, b, sizeof b); TEST_ASSERT_EQUAL_STRING("OFF", b);
    app_key(&app, KEY_UTILITY);
    sim_board_run(&app, 600);
    TEST_ASSERT_FALSE(app.view.bar);
}

/* B57: beeper pitch, volume and style from the menu and SCPI; continuity
 * sounds at the chosen pitch; settings persist. */
static void test_beep_tone_control(void)
{
    menu_goto(MI_BEEP_PITCH);
    app_key(&app, KEY_LEFT);                                 /* 3000 -> 2500 Hz */
    sim_board_run(&app, 20);
    TEST_ASSERT_EQUAL_UINT16(2500, sim_board_tone_hz());     /* the preview plays */
    TEST_ASSERT_TRUE(sim_board_beeping());
    menu_goto(MI_BEEP_VOL);
    for (int i = 0; i < 5; i++) app_key(&app, KEY_LEFT);     /* 100 -> 50% */
    sim_board_run(&app, 20);
    TEST_ASSERT_EQUAL_UINT8(50, sim_board_tone_level());
    menu_goto(MI_BEEP_STYLE);
    app_key(&app, KEY_RIGHT);                                /* CLASSIC -> SOFT */
    char v[20];
    menu_value(&app, MI_BEEP_STYLE, v, sizeof v);
    TEST_ASSERT_EQUAL_STRING("SOFT", v);
    app_key(&app, KEY_UTILITY);
    sim_board_run(&app, 1000);
    TEST_ASSERT_FALSE(sim_board_beeping());                  /* previews end */

    app_key(&app, KEY_OHM); app_key(&app, KEY_OHM);          /* continuity */
    w->ohm = 5.0;
    sim_board_run(&app, 500);
    TEST_ASSERT_TRUE(sim_board_beeping());
    TEST_ASSERT_EQUAL_UINT16(2500, sim_board_tone_hz());
    TEST_ASSERT_EQUAL_UINT8(50, sim_board_tone_level());

    ask("SYST:BEEP:FREQ 1234", 5);                           /* SCPI: any pitch */
    TEST_ASSERT_EQUAL_STRING("1234", ask("SYST:BEEP:FREQ?", 5));
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_UINT16(1234, sim_board_tone_hz());
    ask("SYST:BEEP:VOL 80", 5);
    TEST_ASSERT_EQUAL_STRING("80", ask("SYST:BEEP:VOL?", 5));
    ask("SYST:BEEP:STYL CHIRP", 5);
    TEST_ASSERT_EQUAL_STRING("CHIRP", ask("SYST:BEEP:STYL?", 5));
    TEST_ASSERT_EQUAL_STRING("50", ask("SYST:BEEP:GLID?", 5));      /* the preset's glide */
    ask("SYST:BEEP:REL 120", 5);                              /* any value: CUSTOM */
    TEST_ASSERT_EQUAL_STRING("CUSTOM", ask("SYST:BEEP:STYL?", 5));
    TEST_ASSERT_EQUAL_STRING("120", ask("SYST:BEEP:REL?", 5));
    ask("SYST:BEEP:CLIC 50", 5);
    menu_goto(MI_BEEP_ATTACK);
    app_key(&app, KEY_RIGHT);                                 /* menu: 8 -> 15 ms */
    app_key(&app, KEY_UTILITY);
    char ev[20];
    menu_value(&app, MI_BEEP_ATTACK, ev, sizeof ev);
    TEST_ASSERT_EQUAL_STRING("15 ms", ev);
    ask("SYST:BEEP:FREQ 20", 5);                             /* out of range: refused */
    TEST_ASSERT_EQUAL_STRING("1234", ask("SYST:BEEP:FREQ?", 5));
    TEST_ASSERT_EQUAL_STRING("-224", strtok((char *)ask("SYST:ERR?", 5), ","));

    w->ohm = 1e9;                                            /* quiet, then play one */
    sim_board_run(&app, 500);
    unsigned b = sim_board_beeps();
    ask("SYST:BEEP:PLAY HOLD", 5);
    sim_board_run(&app, 20);
    TEST_ASSERT_EQUAL_UINT(b + 1, sim_board_beeps());

    app.dirty = true;
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT16(1234, app.snd.pitch_hz);
    TEST_ASSERT_EQUAL_UINT8(80, app.snd.volume);
    TEST_ASSERT_EQUAL_INT(SND_CUSTOM, app.snd.style);
    TEST_ASSERT_EQUAL_UINT8(15, app.snd.attack_ms);
    TEST_ASSERT_EQUAL_UINT16(120, app.snd.release_ms);
    TEST_ASSERT_EQUAL_UINT8(50, app.snd.glide_pct);
    TEST_ASSERT_EQUAL_UINT8(50, app.snd.click_ms);
}

/* B27: two-wire PT100 reads the leads too (about 2.6 C per ohm). The lead
 * resistance is subtracted: set in the menu, or nulled over SCPI with the
 * probe's leads shorted at the sensor. */
static void test_pt100_lead_correction(void)
{
    app_key(&app, KEY_TEMP);
    app_key(&app, KEY_TEMP);                                  /* PT100 */
    w->temp_c = 100.0;
    w->lead_ohm = 0.8;
    sim_board_run(&app, 3000);
    double off = atof(app.view.reading);
    TEST_ASSERT_DOUBLE_WITHIN(0.3, 102.1, off);              /* 0.8 ohm reads ~2 C hot */
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "LEADS 0.00"));

    ask("TEMP:RTD:LEAD NULL", 5);                             /* not shorted: refused */
    TEST_ASSERT_EQUAL_STRING("-221", strtok((char *)ask("SYST:ERR?", 5), ","));
    w->rtd_shorted = 1;                                       /* short the probe's leads */
    sim_board_run(&app, 3000);
    ask("TEMP:RTD:LEAD NULL", 5);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 0.8, atof(ask("TEMP:RTD:LEAD?", 5)));
    w->rtd_shorted = 0;
    sim_board_run(&app, 3000);
    READS("100.0");                                           /* corrected */

    menu_goto(MI_RTD_LEADS);                                  /* the menu steps 0.05 ohm */
    app_key(&app, KEY_LEFT);
    app_key(&app, KEY_UTILITY);
    char v[20];
    menu_value(&app, MI_RTD_LEADS, v, sizeof v);
    TEST_ASSERT_EQUAL_STRING("0.75 \xCE\xA9", v);
    app.dirty = true;
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT16(750, app.rtd_lead_mohm);         /* persisted */
    w->lead_ohm = 0.0;
}

/* B19: the 10 A input may carry over 7 A for 30 s, then needs 30 s off.
 * After 30 s the meter warns and beeps every second; once the load is off
 * it counts down the rest. Below 7 A, or on the mA jack, nothing. */
static void test_ten_amp_duty_warning(void)
{
    app_key(&app, KEY_I);
    pick_a_jack(&app);                                        /* INPUT: the A jack */
    w->jack_a = 1;
    w->dci = 5.0;
    sim_board_run(&app, 40000);
    TEST_ASSERT_NULL(strstr(app.view.sub, "7 A"));            /* 5 A: no limit */
    unsigned b = sim_board_beeps();
    w->dci = 8.0;
    sim_board_run(&app, 25000);
    TEST_ASSERT_EQUAL_UINT(b, sim_board_beeps());             /* under 30 s: quiet */
    sim_board_run(&app, 10000);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "remove the load"));
    TEST_ASSERT_TRUE(sim_board_beeps() >= b + 4);             /* warning beep each second */
    w->dci = 0.0;
    sim_board_run(&app, 2000);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "rest"));
    unsigned quiet = sim_board_beeps();
    sim_board_run(&app, 30000);
    TEST_ASSERT_EQUAL_STRING("", app.view.sub);               /* rested */
    TEST_ASSERT_EQUAL_UINT(quiet, sim_board_beeps());
    w->jack_a = 0;
}

/* B29: a cold-junction offset for a meter whose on-chip sensor reads off
 * from the terminals (the bench measures it: docs/test-plan.md T-TEMP-CJ). */
static void test_cold_junction_offset(void)
{
    app_key(&app, KEY_TEMP);
    w->temp_c = 100.0;
    w->cj_c = 25.0;
    sim_board_run(&app, 4000);
    READS("100.0");
    menu_goto(MI_CJ_OFFSET);
    for (int i = 0; i < 15; i++) app_key(&app, KEY_RIGHT);   /* +1.5 C */
    app_key(&app, KEY_UTILITY);
    char v[20];
    menu_value(&app, MI_CJ_OFFSET, v, sizeof v);
    TEST_ASSERT_EQUAL_STRING("+1.5 \xC2\xB0" "C", v);
    sim_board_run(&app, 4000);
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 26.5, app.acq.t_cj);       /* re-measured with it */
    TEST_ASSERT_DOUBLE_WITHIN(0.15, 101.5, atof(app.view.reading));
    app.dirty = true;
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_INT8(15, app.cj_offset_dc);
}

/* B20: with the frequency known (dual display), AC above ~4 kHz is flagged:
 * the analog front end reads low there. Since #11 (the factory's ACC trim)
 * the 5 V range is flat to 8 kHz, so it takes the same 4 kHz limit. */
static void test_ac_band_flag(void)
{
    app_key(&app, KEY_V);                                     /* AC volts */
    w->acv = 10.0;                                            /* the 50 V range */
    w->freq = 1000.0;
    app_key(&app, KEY_DUAL);
    app_key(&app, KEY_F1);                                    /* the frequency */
    sim_board_run(&app, 4000);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_ACV]);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "FREQ"));
    TEST_ASSERT_NULL(strstr(app.view.sub, "reads low"));
    w->freq = 6000.0;
    sim_board_run(&app, 4000);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(app.view.sub, "> 4 kHz: AC reads low"), app.view.sub);
    w->acv = 1.0;                                             /* the 5 V range */
    w->freq = 300.0;
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(1, app.range[MEAS_ACV]);
    TEST_ASSERT_NULL_MESSAGE(strstr(app.view.sub, "reads low"), app.view.sub);
    w->freq = 3000.0;
    sim_board_run(&app, 4000);
    TEST_ASSERT_NULL_MESSAGE(strstr(app.view.sub, "reads low"), app.view.sub);
    w->freq = 6000.0;
    sim_board_run(&app, 4000);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(app.view.sub, "> 4 kHz: AC reads low"), app.view.sub);
}

/* B28: PT1000 is the third sensor (TEMP cycles K -> PT100 -> PT1000),
 * read on the 5 kohm range. */
static void test_pt1000(void)
{
    app_key(&app, KEY_TEMP);
    app_key(&app, KEY_TEMP);
    app_key(&app, KEY_TEMP);
    w->temp_c = 100.0;
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_STRING("PT1000", app.view.range);
    READS("100.0");
    TEST_ASSERT_DOUBLE_WITHIN(0.5, 1385.1, app.rtd_ohm);
    TEST_ASSERT_EQUAL_STRING("PT1000", ask("TEMP:RTD:TYP?", 5));
    app_key(&app, KEY_TEMP);                                  /* back to K */
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_STRING("TYPE K", app.view.range);
    ask("CONF:TEMP PT1000", 5);
    sim_board_run(&app, 3000);
    READS("100.0");
}

/* B35: a recording can roll over its oldest readings instead of stopping
 * when the log is full. */
static void test_rolling_recording(void)
{
    app_key(&app, KEY_RECORD);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_STRING("STOP", app.view.key_value[3]);   /* WHEN FULL */
    app_key(&app, KEY_F4);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_STRING("ROLL", app.view.key_value[3]);
    TEST_ASSERT_EQUAL_STRING("ROLL", ask("LOG:FULL?", 5));
    app_key(&app, KEY_F1);                                     /* start */
    TEST_ASSERT_TRUE(app.log.active && app.log.wrap);
    for (uint32_t i = 0; i < dlog_capacity(&app.log) + 2000; i++) dlog_append(&app.log, (float)i);
    float v;
    dlog_get(&app.log, app.log.count - 1, &v);
    TEST_ASSERT_EQUAL_FLOAT((float)(dlog_capacity(&app.log) + 1999), v);   /* the newest is kept */
    sim_board_run(&app, 300);
    TEST_ASSERT_TRUE(app.log.active);                          /* never full */
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "ROLL"));
    ask("LOG:FULL STOP", 5);                                   /* not while recording */
    TEST_ASSERT_EQUAL_STRING("-221", strtok((char *)ask("SYST:ERR?", 5), ","));
    app_key(&app, KEY_F1);
}

/* B36: browse a recording on the meter: UP/DOWN move a cursor along the
 * plot, RANGE switches fine/coarse steps; the title shows the exact reading
 * under it, its number and its time. */
static void test_browse_recording(void)
{
    app_key(&app, KEY_RECORD);
    app_key(&app, KEY_F1);                                     /* start, 1 s interval */
    dlog_t *d = &app.log;
    while (d->count < 1000) dlog_append(d, (float)d->count * 0.01f);   /* 0.00 .. 9.99 */
    app_key(&app, KEY_F1);                                     /* stop */
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_INT(-1, app.view.cursor);
    app_key(&app, KEY_DOWN);                                   /* cursor on: the newest */
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_INT(app.rec_trace.n - 1, app.view.cursor);
    TEST_ASSERT_EQUAL_STRING_LEN("#1000: 9.99", app.view.sub, 11);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "+0:16:39"));    /* reading 1000 at 1 s */
    app_key(&app, KEY_LEFT);                                   /* RANGE: coarse */
    for (int i = 0; i < 40; i++) app_key(&app, KEY_DOWN);      /* to the start */
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_INT(0, app.view.cursor);
    TEST_ASSERT_EQUAL_STRING_LEN("#1: 0.00000 ", app.view.sub, 12);   /* issue #69: digits kept */
    app_key(&app, KEY_LEFT);                                   /* fine again */
    app_key(&app, KEY_UP);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_INT(1, app.view.cursor);
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.fn);                   /* UP/DOWN didn't change range */
    app_key(&app, KEY_F5);                                     /* EXIT clears it */
    TEST_ASSERT_EQUAL_INT(-1, app.rec_cursor);
}

/* B38/B58: VIEW cycles NUM -> NUM+G -> NUM+H -> GRAPH -> HISTO -> NUM; the
 * histogram is drawn from the graph's trace (and the panel stays current
 * through the cycle). */
static void test_histogram_view(void)
{
    w->dcv = 2.5;
    w->noise_counts = 600;
    for (int i = 0; i < 4; i++) app_key(&app, KEY_F3);
    sim_board_run(&app, 20000);
    TEST_ASSERT_EQUAL_STRING("HISTO", app.view.key_value[2]);
    panel_is_current("histogram");
    app_key(&app, KEY_F3);
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_STRING("NUM", app.view.key_value[2]);
    TEST_ASSERT_EQUAL_INT(SCREEN_MEASURE, app.screen);
    w->noise_counts = 0;
}

/* B31: user calibration over SCPI. Zero with the leads shorted, gain against
 * a reference; stored, survives a reboot, cleared back to factory; bounded. */
static void wait_cal(void)
{
    for (int i = 0; i < 40 && !strcmp(ask("CAL:USER:STAT?", 5), "BUSY"); i++) sim_board_run(&app, 500);
}

static void test_user_calibration(void)
{
    ask("CAL:USER:ZERO", 5);                                  /* autoranging: refused */
    TEST_ASSERT_EQUAL_STRING("-221", strtok((char *)ask("SYST:ERR?", 5), ","));
    ask("CONF:VOLT:DC 5", 5);                                  /* 5 V range, manual */
    w->dcv = 0.0012;                                           /* "shorted" leads read 1.2 mV */
    sim_board_run(&app, 2000);
    ask("CAL:USER:ZERO", 5);
    wait_cal();
    TEST_ASSERT_EQUAL_STRING("DONE", ask("CAL:USER:STAT?", 5));
    sim_board_run(&app, 2000);
    TEST_ASSERT_DOUBLE_WITHIN(20e-6, 0.0, atof(ask("MEAS?", 5)));
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "UCAL"));

    w->dcv = 4.0012;                                           /* the reference says 4.0400 V */
    sim_board_run(&app, 2000);
    ask("CAL:USER:GAIN 4.04", 5);
    wait_cal();
    TEST_ASSERT_EQUAL_STRING("DONE", ask("CAL:USER:STAT?", 5));
    sim_board_run(&app, 2000);
    TEST_ASSERT_DOUBLE_WITHIN(100e-6, 4.04, atof(ask("MEAS?", 5)));
    w->dcv = 0.0012;                                           /* zero still holds with the gain */
    sim_board_run(&app, 2000);
    TEST_ASSERT_DOUBLE_WITHIN(20e-6, 0.0, atof(ask("MEAS?", 5)));
    TEST_ASSERT_NOT_NULL(strstr(ask("CAL:USER:LIST?", 5), "VOLT/3:"));

    reboot();                                                  /* stored */
    TEST_ASSERT_TRUE(ucal_active(&app.ucal, MEAS_DCV, 2));
    char v[24];
    menu_value(&app, MI_CAL, v, sizeof v);
    TEST_ASSERT_NOT_NULL(strstr(v, "USER 1") ? v : NULL);

    ask("CONF:VOLT:DC 5", 5);
    w->dcv = 4.0012;
    sim_board_run(&app, 2000);
    ask("CAL:USER:GAIN 4.5", 5);                               /* 12%: refused, nothing stored */
    wait_cal();
    TEST_ASSERT_EQUAL_STRING("ERR,-4", ask("CAL:USER:STAT?", 5));
    ask("CAL:USER:CLEAR", 5);                                  /* back to factory */
    sim_board_run(&app, 2000);
    TEST_ASSERT_DOUBLE_WITHIN(100e-6, 4.0012, atof(ask("MEAS?", 5)));
    TEST_ASSERT_EQUAL_STRING("NONE", ask("CAL:USER:LIST?", 5));
    w->dcv = 0.0;
}

/* B31 on a meter that recorded before: the user-calibration pages were the
 * top of the old 23-page log and hold its data. They read as no
 * calibration, and the first save takes them over. */
static void test_user_calibration_over_old_log_data(void)
{
    for (uint32_t a = UCAL_PAGE0; a < UCAL_PAGE1 + STORE_PAGE_SIZE; a += 4)
        sim_flash_io.program_word(a, 0x3F800000u + (a & 0xFFu));   /* floats, as the log wrote */
    reboot();
    TEST_ASSERT_EQUAL_INT(0, ucal_count(&app.ucal));
    app.ucal.slot[MEAS_DCV][2].g_ppm = 1234;
    TEST_ASSERT_EQUAL_INT(0, ucal_save(&app.ucal));
    reboot();
    TEST_ASSERT_EQUAL_INT32(1234, app.ucal.slot[MEAS_DCV][2].g_ppm);
}

/* HOLD freezes ranging, per sample as well as on the display update: with
 * HOLD on and a part far above the range, the range stays put (before, the
 * over-range timeouts climbed 50 nF -> 500 nF -> 5 uF -> 50 uF behind a
 * frozen display, and a DC volts input far below the range stepped down).
 * Released, ranging resumes. */
static void test_hold_freezes_ranging(void)
{
    app_key(&app, KEY_CAP);
    w->cap = 0.0;                                     /* open leads: down to 50 nF */
    sim_board_run(&app, 8000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_CAP]);
    app_key(&app, KEY_RUNSTOP);                       /* HOLD */
    TEST_ASSERT_TRUE(app.hold);
    w->cap = 10e-6;
    for (uint32_t t = 0; t < 60000; t += 50) {
        sim_board_run(&app, 50);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, app.range[MEAS_CAP], "capacitance range moved under HOLD");
    }
    app_key(&app, KEY_RUNSTOP);                       /* auto-hold */
    app_key(&app, KEY_RUNSTOP);                       /* run */
    TEST_ASSERT_FALSE(app.hold || app.autohold);
    sim_board_run(&app, 20000);
    TEST_ASSERT_EQUAL_INT(3, app.range[MEAS_CAP]);
    double v = 0.0;
    TEST_ASSERT_TRUE(app_measurement(&app, &v));
    TEST_ASSERT_DOUBLE_WITHIN(0.2e-6, 10e-6, v);
    /* The settling gates after a restart (the function key again) range
     * too, when they read clearly out of the range: not under HOLD. */
    app_key(&app, KEY_RUNSTOP);                       /* HOLD on 50 uF */
    w->cap = 10e-9;
    app_key(&app, KEY_CAP);
    TEST_ASSERT_TRUE(app.hold);
    for (uint32_t t = 0; t < 10000; t += 50) {
        sim_board_run(&app, 50);
        TEST_ASSERT_EQUAL_INT_MESSAGE(3, app.range[MEAS_CAP], "settling gate moved the range under HOLD");
    }

    setUp();                                          /* DC volts: far below, then far above the range */
    w->dcv = 4.0;
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_DCV]);
    app_key(&app, KEY_RUNSTOP);
    w->dcv = 0.01;
    for (uint32_t t = 0; t < 5000; t += 10) {
        sim_board_run(&app, 10);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, app.range[MEAS_DCV], "DC volts range moved under HOLD (down)");
    }
    w->dcv = 40.0;
    for (uint32_t t = 0; t < 5000; t += 10) {
        sim_board_run(&app, 10);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, app.range[MEAS_DCV], "DC volts range moved under HOLD (up)");
    }
    app_key(&app, KEY_RUNSTOP);
    app_key(&app, KEY_RUNSTOP);
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(3, app.range[MEAS_DCV]);
}

/* ... except in power mode (B21): the energy integrates on under HOLD, so
 * the current keeps ranging (and the volts, on their own range). 12 V, the
 * current steps from 20 mA to 500 mA under HOLD for a minute: 0.1 Wh. */
static void test_hold_power_keeps_ranging(void)
{
    app_key(&app, KEY_I);
    w->dci = 0.02; w->dcv = 12.0;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_DUAL);
    sim_board_run(&app, 50);
    app_key(&app, KEY_F3);
    TEST_ASSERT_TRUE(app.power);
    sim_board_run(&app, 15000);
    int ir = app.range[MEAS_DCI];
    app_key(&app, KEY_RUNSTOP);                       /* HOLD */
    TEST_ASSERT_TRUE(app.hold);
    double wh = app.pw_wh;
    w->dci = 0.5;
    sim_board_run(&app, 60000);
    TEST_ASSERT_GREATER_THAN_INT(ir, app.range[MEAS_DCI]);
    TEST_ASSERT_TRUE(app.pw_have);
    TEST_ASSERT_DOUBLE_WITHIN(0.005, 0.1, app.pw_wh - wh);
    w->dcv = 3.7;                                     /* volts: down to 5 V under HOLD */
    sim_board_run(&app, 15000);
    TEST_ASSERT_EQUAL_INT(2, app.pw_vrange);
}

/* A board with rows for only some ranges (the meter's capacitance: 2-4):
 * selecting, autoranging and the range keys stay inside them. */
static bool cap_2_to_4(meas_fn_t fn, int r) { return fn != MEAS_CAP || (r >= 2 && r <= 4); }

static void test_board_range_limits(void)
{
    sim_board_set_range_avail(cap_2_to_4);
    app_key(&app, KEY_CAP);
    w->cap = 10e-9;                                            /* belongs on range 0 */
    sim_board_run(&app, 4000);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_CAP]);             /* lowest offered */
    w->cap = 2e-3;                                             /* belongs on range 5 */
    sim_board_run(&app, 14000);                                /* 2 and 3 time out (4 s each) */
    TEST_ASSERT_EQUAL_INT(4, app.range[MEAS_CAP]);
    TEST_ASSERT_TRUE(app.overload);                            /* says so, stays on 4 */
    app_key(&app, KEY_F2);                                     /* manual */
    app_key(&app, KEY_UP);
    TEST_ASSERT_EQUAL_INT(4, app.range[MEAS_CAP]);
    for (int i = 0; i < 4; i++) app_key(&app, KEY_DOWN);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_CAP]);
    sim_board_set_range_avail(NULL);
}

/* A board offering AC current on the mA jack's 500 uA-50 mA only (our
 * meter until 2026-11-17): autoranging stops at 50 mA with an overload,
 * and the INPUT key (A jack) is greyed and does nothing. DC current keeps
 * both jacks. */
static bool aci_low(meas_fn_t fn, int r) { return fn != MEAS_ACI || r <= 2; }

static void test_board_aci_low_ranges(void)
{
    sim_board_set_range_avail(aci_low);
    app_key(&app, KEY_I);
    app_key(&app, KEY_I);
    TEST_ASSERT_EQUAL_INT(MEAS_ACI, app.fn);
    w->aci = 0.2;                                              /* belongs on 500 mA */
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_ACI]);
    TEST_ASSERT_TRUE(app.overload);
    app_key(&app, KEY_F5);                                     /* A jack: not offered */
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_ACI]);
    app_build_view(&app);
    /* F5 is always "More": the function's own page is not offered here, so
     * the common page is, and the key is there. */
    TEST_ASSERT_FALSE(app.view.key_off & (1u << 4));
    app_key(&app, KEY_I);                                      /* DC current: both jacks */
    TEST_ASSERT_EQUAL_INT(MEAS_DCI, app.fn);
    app_build_view(&app);
    TEST_ASSERT_FALSE(app.view.key_off & (1u << 4));
    w->aci = 0;
    sim_board_set_range_avail(NULL);
}

/* A function the board can't measure yet (the meter's AC current) is never
 * selected: its key does nothing, SCPI refuses it, and a saved selection
 * falls back to DC volts. A simulated reading would look real. */
static bool no_aci(meas_fn_t fn) { return fn != MEAS_ACI; }

static void test_board_function_limits(void)
{
    sim_board_set_fn_avail(no_aci);
    app_key(&app, KEY_I);
    TEST_ASSERT_EQUAL_INT(MEAS_DCI, app.fn);
    app_key(&app, KEY_I);                                      /* would be AC current */
    TEST_ASSERT_EQUAL_INT(MEAS_DCI, app.fn);
    ask("CONF:CURR:AC", 50);
    TEST_ASSERT_EQUAL_INT(MEAS_DCI, app.fn);
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 50));
    sim_board_set_fn_avail(NULL);
}

/* A meter whose front end failed its pin check at boot has no bus
 * (platform_t.afe_bus NULL): with an input connected, no function may give
 * a reading, not even an overload or 0 Hz from a counter that never
 * finishes, and the screen says why. Keys, menu and SCPI go on. */
static unsigned configures;
static void count_configure(meas_fn_t fn, int range, afe_aux_t aux)
{
    (void)fn; (void)range; (void)aux;
    configures++;
}

static void test_failed_pin_check_measures_nothing(void)
{
    static platform_t p;
    p = *sim_board_platform();
    p.afe_bus = NULL;
    p.afe_configure = count_configure;
    configures = 0;
    w->dcv = 1.0; w->acv = 1.0; w->ohm = 100.0; w->cap = 1e-6; w->freq = 1000.0;
    app_init(&app, &p);
    static const struct { const char *conf; meas_fn_t fn; } f[] = {
        { "CONF:VOLT", MEAS_DCV }, { "CONF:VOLT:AC", MEAS_ACV }, { "CONF:CURR", MEAS_DCI },
        { "CONF:CURR:AC", MEAS_ACI }, { "CONF:RES", MEAS_OHM2 }, { "CONF:CONT", MEAS_CONT },
        { "CONF:DIOD", MEAS_DIODE }, { "CONF:CAP", MEAS_CAP }, { "CONF:FREQ", MEAS_FREQ },
        { "CONF:TEMP", MEAS_TEMP },
    };
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++) {
        ask(f[i].conf, 50);
        TEST_ASSERT_EQUAL_INT(f[i].fn, app.fn);
        sim_board_run(&app, 30000);                            /* past every timeout */
        TEST_ASSERT_EQUAL_STRING_MESSAGE("9.91E+37", ask("MEAS?", 50), f[i].conf);
        TEST_ASSERT_EQUAL_STRING("-----", ask("MEAS:SHOW?", 50));
        READS("-----");
        TEST_ASSERT_EQUAL_STRING("PIN CHECK FAILED", app.view.sub);
        TEST_ASSERT_FALSE(app.view.overload);
    }
    TEST_ASSERT_EQUAL_UINT32(0, app.samples);
    TEST_ASSERT_EQUAL_UINT32(0, configures);
    app_key(&app, KEY_V);
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.fn);
    app_key(&app, KEY_UTILITY);
    TEST_ASSERT_TRUE(app.menu_open);
}

/* AC waits for a fresh RMS sum (RMSF), not for AD2F, which the chip raises
 * at the AD2 rate: waiting on AD2F re-reads a stale sum (on the meter,
 * 2026-11-13). The model raises AD2F every ms and RMSF every 240 ms. */
static uint32_t fake_ms;
static uint32_t fake_millis(void) { return fake_ms; }

static void test_ac_waits_for_rms(void)
{
    platform_t p = *sim_board_platform();
    p.millis = fake_millis;
    acq_t a;
    acq_init(&a);
    acq_select(&a, MEAS_ACV, 2);
    w->acv = 1.0;
    int n = 0;
    acq_sample_t s;
    for (fake_ms = 0; fake_ms < 4800; fake_ms++) {
        sim_hy3131_tick_ms();
        if (acq_poll(&a, &p, &s)) {
            n++;
            TEST_ASSERT_DOUBLE_WITHIN(0.01, 1.0, s.value);
        }
    }
    TEST_ASSERT_INT_WITHIN(1, 17, n);          /* 20 sums in 4.8 s, 3 dropped (#61) */
}

/* Touching the probes: a brief low reading can send the hunt one range too
 * far down (on the meter, 50 Mohm -> 5 kohm for a 10 kohm part). The
 * overload that follows goes back up one range, not to the top. */
static void test_hunt_overshoot_goes_back_up_one(void)
{
    app_key(&app, KEY_OHM);
    w->ohm = 1e12;                                   /* open: the top range */
    sim_board_run(&app, 3000);
    int top = app.range[MEAS_OHM2];
    w->ohm = 1000.0;                                 /* the touch, briefly low */
    int went_below = 0, back_to_top = 0;
    for (int t = 0; t < 3000; t++) {
        sim_board_run(&app, 1);
        int r = app.range[MEAS_OHM2];
        if (r < 2 && !went_below) w->ohm = 10000.0;  /* gone by the time the hunt lands */
        if (r < 2) went_below = 1;
        if (went_below && r == top) back_to_top = 1;
    }
    TEST_ASSERT_TRUE_MESSAGE(went_below, "the brief low reading should take it below 50 kohm");
    TEST_ASSERT_FALSE_MESSAGE(back_to_top, "the overshoot should not climb back to the top range");
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_OHM2]);  /* 50 kohm */
    TEST_ASSERT_DOUBLE_WITHIN(20.0, 10000.0, app.value);
}

/* ---- issue #32: the anti-hunting guard ------------------------------------ */

/* Run until the next primary sample has been taken. */
static void next_sample(void)
{
    uint32_t n = app.samples;
    for (int t = 0; t < 2000 && app.samples == n; t++) sim_board_run(&app, 1);
}

/* DC volts on 500 mV, then v (0.6 V unless given): overload, up to 5 V.
 * Returns with the meter on 5 V and the guard holding 500 mV. */
static void guard_setup_at(double v)
{
    w->dcv = 0.3;
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(1, app.range[MEAS_DCV]);
    w->dcv = v;
    for (int t = 0; t < 3000 && app.range[MEAS_DCV] != 2; t++) sim_board_run(&app, 1);
    TEST_ASSERT_EQUAL_INT(2, app.range[MEAS_DCV]);
    TEST_ASSERT_EQUAL_INT(1, app.rg_k);                    /* 500 mV remembered */
}
static void guard_setup(void) { guard_setup_at(0.6); }

/* Within the wait, a reading under 90% of 500 mV (but over 50%: not a
 * real drop) doesn't step back onto it, however many there are; the
 * wait is up 2 s after arriving on 5 V, and two in a row then do. */
static void test_autorange_guard_waits_after_an_overload(void)
{
    guard_setup();
    uint32_t arrived = sim_board_millis();
    w->dcv = 0.3;
    while (sim_board_millis() - arrived < APP_RG_HOLD_MS - 100u) {
        sim_board_run(&app, 10);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, app.range[MEAS_DCV], "stepped back onto 500 mV within the wait");
    }
    sim_board_run(&app, 800);                              /* the wait, then two samples */
    TEST_ASSERT_EQUAL_INT(1, app.range[MEAS_DCV]);
    TEST_ASSERT_EQUAL_INT(-1, app.rg_k);                   /* forgotten once it lets go */
    sim_board_run(&app, 1000);
    READS("300.00");
}

/* After the wait, one low sample on its own doesn't step down: the next
 * one must agree. (The old ranging acted on one at the display update: a
 * step over 10% of full scale restarts the filter, and its first mean
 * decided.) */
static void test_autorange_guard_needs_two_low_samples(void)
{
    guard_setup_at(4.0);
    sim_board_run(&app, APP_RG_HOLD_MS + 100u);            /* the wait is up, the guard still on */
    TEST_ASSERT_EQUAL_INT(1, app.rg_k);
    next_sample();
    w->dcv = 0.3;                                          /* exactly one low conversion */
    next_sample();
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, app.range[MEAS_DCV], "one low sample took it down");
    w->dcv = 4.0;
    for (int t = 0; t < 600; t++) {                        /* (and not down and back up) */
        sim_board_run(&app, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(2, app.range[MEAS_DCV], "one low sample took it down");
    }
    READS("4.0000");
    w->dcv = 0.3;                                          /* now two (or more) */
    sim_board_run(&app, 800);
    TEST_ASSERT_EQUAL_INT(1, app.range[MEAS_DCV]);
}

/* A real drop (two readings under half of 500 mV) goes down at once; a
 * function change, HOLD and manual ranging forget the guard; and after
 * twice the wait on one range it lapses by itself. */
static void test_autorange_guard_lets_go(void)
{
    guard_setup();
    uint32_t t0 = sim_board_millis();
    w->dcv = 0.01;                                         /* leads lifted: a real drop */
    while (app.range[MEAS_DCV] != 0 && sim_board_millis() - t0 < 3000u) sim_board_run(&app, 1);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_DCV]);         /* 50 mV ... */
    TEST_ASSERT_LESS_THAN_UINT32(APP_RG_HOLD_MS - 500u, sim_board_millis() - t0);   /* ... without the wait */
    TEST_ASSERT_EQUAL_INT(-1, app.rg_k);

    guard_setup();
    app_key(&app, KEY_V);                                  /* AC volts */
    TEST_ASSERT_EQUAL_INT(-1, app.rg_k);
    app_key(&app, KEY_V);
    sim_board_run(&app, 1000);

    guard_setup();
    app_key(&app, KEY_RUNSTOP);                            /* HOLD */
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_INT(-1, app.rg_k);
    app_key(&app, KEY_RUNSTOP);                            /* auto-hold */
    app_key(&app, KEY_RUNSTOP);                            /* run */
    sim_board_run(&app, 1000);

    guard_setup();
    app_key(&app, KEY_UP);                                 /* manual range */
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_INT(-1, app.rg_k);
    app_key(&app, KEY_F2);                                 /* auto again */
    w->dcv = 0.3;
    sim_board_run(&app, 3000);

    guard_setup();
    sim_board_run(&app, 2u * APP_RG_HOLD_MS + 300u);       /* twice the wait on 5 V: lapsed */
    TEST_ASSERT_EQUAL_INT(-1, app.rg_k);
    w->dcv = 0.3;
    sim_board_run(&app, 600);
    TEST_ASSERT_EQUAL_INT(1, app.range[MEAS_DCV]);         /* the ordinary rules: quick */
}

/* A reading the down-step would put on k but over 90% of it (two ranges
 * up, where three counts are small): the guard sends it to the range above
 * k at once, it doesn't sit waiting for a low sample that never comes. */
static void test_autorange_guard_never_stalls(void)
{
    w->dcv = 30.0;
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_INT(3, app.range[MEAS_DCV]);         /* 50 V */
    w->dcv = 600.0;                                        /* overload: the top */
    sim_board_run(&app, 2500);
    TEST_ASSERT_EQUAL_INT(5, app.range[MEAS_DCV]);
    TEST_ASSERT_EQUAL_INT(3, app.rg_k);
    w->dcv = 47.0;                                         /* 94% of 50 V */
    uint32_t t0 = sim_board_millis();
    while (app.range[MEAS_DCV] == 5 && sim_board_millis() - t0 < 3000u) sim_board_run(&app, 1);
    TEST_ASSERT_EQUAL_INT(4, app.range[MEAS_DCV]);         /* 500 V, not onto 50 V yet */
    TEST_ASSERT_LESS_THAN_UINT32(800u, sim_board_millis() - t0);
    sim_board_run(&app, 2000);
    READS("47.00");
}

/* EEVblog #388 in the simulator: AC volts with an RMS floor and RMS sums
 * that rise after each range change (lib/sim, issue #32). At 0.6 V the old
 * ranging hunted between 500 mV and 5 V for good; now 500 mV -> 750 V ->
 * 50 V -> 5 V, and it stays. */
static void test_autorange_ac_no_hunt_at_0v6(void)
{
    w->ac_floor = 0.005;
    w->ac_rise_ms = 1000.0;
    app_key(&app, KEY_V);
    w->acv = 0.5;
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_ACV]);
    w->acv = 0.6;
    int moves = 0, r = app.range[MEAS_ACV];
    for (int t = 0; t < 20000; t++) {
        sim_board_run(&app, 1);
        if (app.range[MEAS_ACV] != r) { moves++; r = app.range[MEAS_ACV]; }
    }
    TEST_ASSERT_EQUAL_INT(1, app.range[MEAS_ACV]);
    TEST_ASSERT_EQUAL_INT(3, moves);
    READS("0.5995");
}

/* The guard repeats itself if the meter hunts anyway (a slower rise than
 * the wait): each time it leaves the same range upwards soon after going
 * back down onto it, the wait doubles. */
static void test_autorange_guard_doubles_on_a_hunt(void)
{
    w->ac_rise_ms = 3000.0;                                /* far slower than the 2 s wait */
    app_key(&app, KEY_V);
    w->acv = 0.5;
    sim_board_run(&app, 15000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_ACV]);
    w->acv = 0.6;
    int moves = 0, r = app.range[MEAS_ACV];
    for (int t = 0; t < 60000; t++) {
        sim_board_run(&app, 1);
        if (app.range[MEAS_ACV] != r) { moves++; r = app.range[MEAS_ACV]; }
    }
    TEST_ASSERT_EQUAL_INT(1, app.range[MEAS_ACV]);
    TEST_ASSERT_TRUE(app.rg_trips >= 1);
    TEST_ASSERT_LESS_OR_EQUAL_INT(6, moves);               /* old ranging: one every ~4 s */
}

/* DIAG:RANGE? (issue #32): the last steps, oldest first, read-only. */
static void test_diag_range_query(void)
{
    char line[1024];
    sim_board_serial_send("DIAG:RANGE?");
    sim_board_run(&app, 50);
    TEST_ASSERT_TRUE(sim_board_serial_take(line, sizeof line));
    TEST_ASSERT_EQUAL_STRING("NONE", line);
    guard_setup();
    sim_board_serial_send("diag:range?");
    sim_board_run(&app, 50);
    TEST_ASSERT_TRUE(sim_board_serial_take(line, sizeof line));
    TEST_ASSERT_NOT_NULL(strstr(line, "fn=DCV,from=1,to=5,"));    /* 0.6 V overloads 500 mV: the top */
    TEST_ASSERT_NOT_NULL(strstr(line, "ovl=1,hunt=0"));
    char *last = strrchr(line, ';');
    TEST_ASSERT_NOT_NULL(last);
    TEST_ASSERT_NOT_NULL(strstr(last, "fn=DCV,from=5,to=2,v=6.000E-01,ovl=0,hunt=1"));   /* newest last */
    for (int i = 0; i < 6; i++) {                          /* more steps than the ring holds */
        w->dcv = i & 1 ? 0.6 : 20.0;
        sim_board_run(&app, 3000);
    }
    sim_board_serial_send("DIAG:RANGE?");
    sim_board_run(&app, 50);
    TEST_ASSERT_TRUE(sim_board_serial_take(line, sizeof line));
    int n = 1;
    for (const char *c = line; *c; c++) n += *c == ';';
    TEST_ASSERT_EQUAL_INT(APP_RLOG_N, n);
    sim_board_serial_send("DIAG:RANGE");                   /* a query only */
    sim_board_run(&app, 50);
    TEST_ASSERT_FALSE(sim_board_serial_take(line, sizeof line));
}

/* B58: the mini views keep the big reading and draw the trend or its
 * histogram under it; the panel redraws as the trace grows. */
static void test_mini_views_under_the_reading(void)
{
    w->dcv = 1.0;
    app_key(&app, KEY_F3);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_STRING("NUM+G", app.view.key_value[2]);
    TEST_ASSERT_EQUAL_INT(SCREEN_MEASURE, app.screen);
    sim_board_run(&app, 3000);
    w->dcv = 2.0;
    sim_board_run(&app, 3000);
    TEST_ASSERT_TRUE(app.trace.n >= 2);
    TEST_ASSERT_EQUAL_STRING("2.0000", app.view.reading);       /* the big reading is still there */
    panel_is_current("mini trend");
    app_key(&app, KEY_F3);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_STRING("NUM+H", app.view.key_value[2]);
    panel_is_current("mini histogram");
    app_key(&app, KEY_F3);
    TEST_ASSERT_EQUAL_INT(SCREEN_GRAPH, app.screen);
    TEST_ASSERT_EQUAL_UINT8(0, app.mini);
}

/* B33: calendar arithmetic against known Unix times. */
static void test_clock_calendar(void)
{
    static const struct { clock_civil_t c; uint32_t t; } k[] = {
        { { 2000, 1, 1, 0, 0, 0 }, 946684800u },
        { { 2024, 2, 29, 23, 59, 59 }, 1709251199u },
        { { 2026, 11, 15, 3, 12, 45 }, 1794712365u },
        { { 2105, 12, 31, 23, 59, 59 }, 4291747199u },
    };
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) {
        TEST_ASSERT_EQUAL_UINT32(k[i].t, clock_from_civil(&k[i].c));
        clock_civil_t c;
        clock_to_civil(k[i].t, &c);
        TEST_ASSERT_EQUAL_INT(k[i].c.year, c.year);
        TEST_ASSERT_EQUAL_INT(k[i].c.month, c.month);
        TEST_ASSERT_EQUAL_INT(k[i].c.day, c.day);
        TEST_ASSERT_EQUAL_INT(k[i].c.sec, c.sec);
    }
    clock_civil_t bad = { 2025, 2, 29, 0, 0, 0 };               /* not a leap year */
    TEST_ASSERT_EQUAL_UINT32(0, clock_from_civil(&bad));
    char b[24];
    clock_fmt(b, sizeof b, 1794712365u, 'T');
    TEST_ASSERT_EQUAL_STRING("2026-11-15T03:12:45", b);
}

/* B33: the clock is set over SCPI, survives a reboot (the RTC's cell), and
 * stamps recordings: LOG:TIME? and the browse cursor show clock time. */
static void test_clock_and_recording_timestamps(void)
{
    TEST_ASSERT_EQUAL_STRING("0,0,0", ask("SYST:DATE?", 50));
    TEST_ASSERT_EQUAL_STRING("NONE", ask("LOG:TIME?", 50));
    ask("SYST:DATE 2026,11,15", 50);
    ask("SYST:TIME 3,12,45", 50);
    TEST_ASSERT_EQUAL_STRING("0,\"No error\"", ask("SYST:ERR?", 50));
    TEST_ASSERT_EQUAL_STRING("2026,11,15", ask("SYST:DATE?", 50));
    ask("SYST:DATE 2025,2,29", 50);                             /* refused */
    TEST_ASSERT_EQUAL_STRING("-224,\"Illegal parameter value\"", ask("SYST:ERR?", 50));

    w->dcv = 1.0;
    ask("LOG:INT 1", 50);
    ask("LOG:STAR", 50);
    sim_board_run(&app, 5500);
    ask("LOG:STOP", 50);
    const char *t = ask("LOG:TIME?", 50);
    TEST_ASSERT_EQUAL_INT(0, strncmp(t, "2026-11-15T03:12:", 17));

    reboot();                                                   /* the clock runs on */
    TEST_ASSERT_EQUAL_STRING("2026,11,15", ask("SYST:DATE?", 50));
    TEST_ASSERT_EQUAL_INT(0, strncmp(ask("LOG:TIME?", 50), "2026-11-15T03:12:", 17));

    menu_goto(MI_CLOCK);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_INT(0, strncmp(app.view.menu_value[MI_CLOCK], "2026-11-15 03:1", 15));
    app_key(&app, KEY_UTILITY);
}

/* B32: Utility -> CALIBRATION, RIGHT: a page of every factory slot, with
 * the user correction on it and BAD for an implausible gain. */
static void test_calibration_page(void)
{
    TEST_ASSERT_EQUAL_INT(6 + 4 + 6 + 6 + 6 + 7, app_cal_rows());
    char l[24], v[40];
    meas_fn_t fn; int r;
    TEST_ASSERT_TRUE(app_cal_row(&app, 0, &fn, &r, l, sizeof l, v, sizeof v));
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, fn);
    TEST_ASSERT_EQUAL_INT(0, r);
    TEST_ASSERT_EQUAL_STRING("G +0.00%  Z 0", v);               /* the simulator: unity */
    TEST_ASSERT_FALSE(app_cal_row(&app, app_cal_rows(), NULL, NULL, l, sizeof l, v, sizeof v));
    const char *fl = ask("CAL:FACT:LIST?", 50);
    TEST_ASSERT_EQUAL_INT(0, strncmp(fl, "DCV 50 mV,1.000000,0,OK;", 24));

    app.ucal.slot[MEAS_DCV][2].g_ppm = 120;                      /* a user correction: +0.012% */
    app_cal_row(&app, 2, NULL, NULL, l, sizeof l, v, sizeof v);
    TEST_ASSERT_NOT_NULL(strstr(v, "U +0.012%"));
    app.ucal.slot[MEAS_DCV][2].g_ppm = 0;

    /* #17: a slot that was dropped runs on unity and says BAD */
    meas_cal_t odd;
    meas_cal_defaults(&odd);
    odd.coef[MEAS_CAP][4] = 100000;
    TEST_ASSERT_EQUAL_INT(1, meas_cal_accept(&odd));
    platform_t dropped = *app.p;
    const platform_t *was = app.p;
    dropped.cal = &odd;
    app.p = &dropped;
    app_cal_row(&app, 6 + 4 + 6 + 6 + 6 + 4, &fn, &r, l, sizeof l, v, sizeof v);
    app.p = was;
    TEST_ASSERT_EQUAL_INT(MEAS_CAP, fn);
    TEST_ASSERT_EQUAL_STRING("G +0.00%  Z 0  BAD", v);

    menu_goto(MI_CAL);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_TRUE(app.cal_page);
    app_key(&app, KEY_DOWN); app_key(&app, KEY_DOWN);
    TEST_ASSERT_EQUAL_UINT8(2, app.cal_sel);
    panel_is_current("calibration page");
    app_key(&app, KEY_F5);                                       /* back to the menu */
    TEST_ASSERT_FALSE(app.cal_page);
    TEST_ASSERT_TRUE(app.menu_open);
    app_key(&app, KEY_UTILITY);
}

/* The INTF race (sim_hy3131_set_intf_race): a conversion's flag raised while
 * INTF is being read is lost, on an XDM1241 about 1 in 30. Every conversion must
 * still give a reading, whatever the function's rate; and no conversion two. */
static void every_conversion_counts(const char *what, uint32_t period_ms, double wiped_share)
{
    char msg[120];
    w->noise_counts = 200.0;                     /* as a real converter: no two results alike */
    sim_board_run(&app, 3000);                   /* past the discards */
    sim_hy3131_set_intf_race(wiped_share);
    uint32_t n0 = app.samples, ms = 400u * period_ms;
    for (uint32_t t = 0; t < ms; t += period_ms) {
        w->acv = 1.0 + 1e-4 * (t / period_ms % 7u);   /* the RMS model has no noise of its own */
        sim_board_run(&app, period_ms);
    }
    int n = (int)(app.samples - n0), wiped = (int)sim_hy3131_wiped();
    snprintf(msg, sizeof msg, "%s: %d readings of 400 conversions, %d flags wiped", what, n, wiped);
    if (w->irq == 0) TEST_ASSERT_TRUE_MESSAGE(n >= 399 && wiped == 0, msg);     /* INTF is only read with the flag up */
    else TEST_ASSERT_TRUE_MESSAGE(wiped >= 8 && n + wiped >= 398, msg);         /* no worse than polling */
    TEST_ASSERT_TRUE_MESSAGE(n <= 401, msg);
    sim_hy3131_set_intf_race(0.0);
    w->noise_counts = 0;
}

static void every_function_counts(double wiped_share)
{
    w->dcv = 1.0; w->ohm = 100.0; w->dci = 1e-4; w->aci = 0;
    app_select(&app, MEAS_DCV);
    ask("RATE S", 50); every_conversion_counts("DC V, SPEED LOW", 246, wiped_share);
    ask("RATE M", 50); every_conversion_counts("DC V, SPEED MID", 123, wiped_share);
    ask("RATE F", 50); every_conversion_counts("DC V, SPEED HIGH", 61, wiped_share);
    app_select(&app, MEAS_OHM2); every_conversion_counts("ohms, SPEED HIGH", 61, wiped_share);
    ask("RATE S", 50);
    app_select(&app, MEAS_ACV);  every_conversion_counts("AC V", 240, wiped_share);
    app_select(&app, MEAS_CONT); every_conversion_counts("continuity", 4, wiped_share);
}

/* With the interrupt line, and where it is stuck low or high: then INTF is
 * polled, and flags do get wiped. */
static void test_no_reading_lost_to_the_intf_race(void)
{
    for (w->irq = -1; w->irq <= 1; w->irq++) every_function_counts(0.05);
    w->irq = 0;
}

/* How soon after power-on the interrupt line is trusted, at SPEED LOW, if 60%
 * of the flags come between the look at it and the read of INTF. */
static void test_the_interrupt_line_is_trusted_within_seconds(void)
{
    w->dcv = 1.0;
    w->noise_counts = 200.0;
    sim_hy3131_set_line_race(0.6);
    uint32_t ms = 0;
    while (!app.acq.line_ok && ms < 60000) { sim_board_run(&app, 100); ms += 100; }
    TEST_ASSERT_TRUE(ms <= 5000);
    sim_board_run(&app, 60000);
    TEST_ASSERT_TRUE(app.acq.line_ok);   /* and stays so */
    uint32_t n = app.samples, t = sim_hy3131_transactions();
    sim_board_run(&app, 24600);
    TEST_ASSERT_INT_WITHIN(1, 100, app.samples - n);
    TEST_ASSERT_TRUE(sim_hy3131_transactions() - t < 1000);
    sim_hy3131_set_line_race(0.0);
    w->noise_counts = 0;
}

/* After a change of function the trusted line is waited for from the start:
 * the filter still fills, longer than ACQ_LINE_MS after the last reading. */
static void test_a_change_does_not_poll_the_chip(void)
{
    static const char *const to[4] = { "CONF:RES 500", "CONF:VOLT:DC 5", "CONF:VOLT:AC 5", "CONF:VOLT:DC 5" };
    ask("CONF:VOLT:DC 5", 50);
    sim_board_run(&app, 10000);
    TEST_ASSERT_TRUE(app.acq.line_ok);
    for (int i = 0; i < 4; i++) {
        uint32_t t = sim_hy3131_transactions();
        ask(to[i], 50);
        sim_board_run(&app, 1500);
        TEST_ASSERT_TRUE(sim_hy3131_transactions() - t < 100);
        TEST_ASSERT_TRUE(app.acq.line_ok);
    }
}

/* A slow count takes longer than ACQ_LINE_MS, so it is asked for, and often
 * found without the line: that must not end the trust in it. */
static void test_a_slow_count_keeps_the_trust_in_the_line(void)
{
    w->freq = 5.0;
    ask("CONF:VOLT:DC 5", 5000);
    TEST_ASSERT_TRUE(app.acq.line_ok);
    sim_hy3131_set_line_race(0.6);
    for (int i = 0; i < 10; i++) {
        ask("CONF:FREQ", 2000 + 150 * i);
        TEST_ASSERT_TRUE(app.acq.line_ok);
    }
    sim_hy3131_set_line_race(0.0);
}

/* The flag that the interrupt line shows, by function. */
static void test_the_interrupt_line_shows_the_functions_flag(void)
{
    static const struct { const char *conf; uint8_t flag; } is[] = {
        { "CONF:VOLT:DC 5", HY_F_AD1 }, { "CONF:VOLT:AC 5", HY_F_RMS }, { "CONF:RES 500", HY_F_AD1 }, { "CONF:CAP 50E-6", HY_F_CT },
        { "CONF:CAP 5E-3", HY_F_AD1 }, { "CONF:CAP 50E-3", HY_F_AD1 }, { "CONF:FREQ", HY_F_CT }, { "CONF:VOLT:DC 5", HY_F_AD1 },
    };
    for (size_t i = 0; i < sizeof is / sizeof is[0]; i++) {
        ask(is[i].conf, 200);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(is[i].flag, sim_hy3131_reg(HY_INTE), is[i].conf);
    }
}

/* The interrupt line fails while it is trusted: one pause of ACQ_LINE_MS,
 * then every conversion again. And it is trusted again when it recovers. */
static void test_the_interrupt_line_fails_and_recovers(void)
{
    ask("RATE F", 50);
    w->dcv = 1.0;
    w->noise_counts = 200.0;
    for (int turn = 0; turn < 2; turn++) {
        sim_board_run(&app, 5000);
        TEST_ASSERT_TRUE(app.acq.line_ok);
        w->irq = -1;
        uint32_t n = app.samples, longest = 0, since = 0;
        for (int ms = 0; ms < 6100; ms++) {
            sim_board_run(&app, 1);
            since = app.samples == n ? since + 1 : 0;
            if (since > longest) longest = since;
            n = app.samples;
            if (ms == 1000) longest = 0;                   /* the pause is over */
            if (ms == 999) TEST_ASSERT_TRUE(longest <= ACQ_LINE_MS + 61u);
        }
        TEST_ASSERT_TRUE(longest <= 62);
        TEST_ASSERT_FALSE(app.acq.line_ok);
        w->irq = 0;
    }
    w->noise_counts = 0;
}

/* B11: SPEED sets the AD1 rate. Over SCPI (RATE S/M/F) the board hook is
 * called, and samples arrive every ~246 / 123 / 61 ms. */
static int dcv_samples_in(uint32_t ms)
{
    platform_t p = *sim_board_platform();
    p.millis = fake_millis;
    acq_t a;
    acq_init(&a);
    acq_select(&a, MEAS_DCV, 2);
    w->dcv = 1.0;
    int n = 0;
    acq_sample_t s;
    for (fake_ms = 0; fake_ms < ms; fake_ms++) {
        sim_hy3131_tick_ms();
        if (acq_poll(&a, &p, &s)) n++;
    }
    return n;
}

static void test_speed_sets_the_conversion_rate(void)
{
    ask("RATE S", 50);
    int slow = dcv_samples_in(5000);
    ask("RATE F", 50);
    TEST_ASSERT_EQUAL_STRING("F", ask("RATE?", 50));
    int fast = dcv_samples_in(5000);
    ask("RATE M", 50);
    int mid = dcv_samples_in(5000);
    ask("RATE S", 50);
    TEST_ASSERT_INT_WITHIN(2, 18, slow);        /* 20 conversions in 5 s, 2 discarded */
    TEST_ASSERT_INT_WITHIN(2, 38, mid);
    TEST_ASSERT_INT_WITHIN(3, 79, fast);
}

/* While recording, the settings keys do nothing: they are drawn greyed
 * (owner, 2026-11-16). RECORD and EXIT stay live; TAKE POINT in manual. */
static void test_record_settings_greyed_while_recording(void)
{
    app_key(&app, KEY_RECORD);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_UINT8(0, app.view.key_off);
    app_key(&app, KEY_F1);                                    /* start */
    TEST_ASSERT_TRUE(app.log.active);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_UINT8(0x0E, app.view.key_off);          /* MODE, INTERVAL, WHEN FULL */
    app_key(&app, KEY_F1);                                    /* stop */
    app_key(&app, KEY_F2);                                    /* manual */
    app_key(&app, KEY_F1);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_UINT8(0x06, app.view.key_off);          /* TAKE POINT stays live */
    app_key(&app, KEY_F1);
    app_key(&app, KEY_F2);                                    /* back to auto */
    app_key(&app, KEY_F5);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_UINT8(0, app.view.key_off);
}

/* B24: the 15 ms interval records every conversion with the AD1 at
 * R22 0x12 (~65 a second); stopping puts SPEED's rate back. Functions off
 * the AD1 (AC volts) skip it. */
static void test_fast_recording(void)
{
    w->dcv = 1.25;
    sim_board_run(&app, 2000);
    ask("LOG:INT 0.015", 50);
    TEST_ASSERT_EQUAL_STRING("0.015", ask("LOG:INT?", 50));
    ask("LOG:STAR", 50);
    TEST_ASSERT_TRUE(app.rec_fast);
    uint32_t f0 = app.frames_drawn;
    sim_board_run(&app, 2000);
    /* Frames are paced (~150 ms each on the meter, which starved the keys). */
    TEST_ASSERT_TRUE_MESSAGE(app.frames_drawn - f0 <= 6, "a frame every 0.5 s while recording fast");
    uint32_t n = app.log.count;
    TEST_ASSERT_TRUE_MESSAGE(n > 100 && n < 140, "about 2 s / 15 ms readings");
    float f = 0;
    TEST_ASSERT_TRUE(dlog_get(&app.log, n - 1, &f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.25f, f);
    ask("LOG:STOP", 50);
    TEST_ASSERT_FALSE(app.rec_fast);
    TEST_ASSERT_EQUAL_INT(18, dcv_samples_in(5000) - 0);       /* back to ~246 ms (SPEED low) */

    app_key(&app, KEY_V);                                      /* AC volts: 15 ms is skipped */
    app_key(&app, KEY_RECORD);
    for (int i = 0; i < APP_NREC_INT; i++) {
        app_key(&app, KEY_F3);
        TEST_ASSERT_TRUE(app_rec_interval_ms[app.rec_int_idx] != 15u);
    }
    app_key(&app, KEY_F5);
}


/* The record screen is open while it records at 15 ms, as after a start with
 * the RECORD key, and none of the readings may go missing. On a steady
 * voltage the noise fills the plot, so nearly every band is composed (10 ms)
 * and sent (7 ms): the frame takes up to 260 ms on an XDM1241, and a band
 * more than a conversion. The log is read at half the speed of the meter, so
 * that a gap there shows too. */
static void test_fast_recording_on_the_record_screen(void)
{
    w->dcv = 0.03;
    w->noise_counts = 100;
    sim_board_run(&app, 2000);
    ask("LOG:INT 0.015", 50);
    app_key(&app, KEY_RECORD);
    sim_board_set_panel_cost(2700);
    sim_board_set_compose_cost(10);
    sim_board_set_log_cost(250);
    ask("LOG:STAR", 50);
    uint32_t t0 = sim_board_millis(), longest = 0;
    while (sim_board_millis() - t0 < 120500u) {
        uint32_t t = sim_board_millis();
        sim_board_run(&app, 1);
        if (sim_board_millis() - t > longest) longest = sim_board_millis() - t;
    }
    sim_board_set_panel_cost(0);
    sim_board_set_compose_cost(0);
    sim_board_set_log_cost(0);
    ask("LOG:STOP", 50);
    app_build_view(&app);
    app_key(&app, KEY_UP);                                     /* the cursor, on the last point */
    app_build_view(&app);
    char msg[120];
    snprintf(msg, sizeof msg, "frames up to %lu ms; %s", (unsigned long)longest, app.view.sub);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(longest > 200 && longest < 330, msg);
    TEST_ASSERT_UINT32_WITHIN_MESSAGE(30, 8020, app.log.count, msg);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(app.view.sub, "+0:02:00"), msg);
}

/* A piece of a frame draws only its own part of the plot's line: together the
 * pieces must give the same picture as the screen drawn in one go. The noise
 * makes nearly every stretch of the line a steep one. */
static void test_record_plot_drawn_in_pieces(void)
{
    w->dcv = 0.03;
    w->noise_counts = 100;
    sim_board_run(&app, 2000);
    ask("LOG:INT 0.015", 50);
    app_key(&app, KEY_RECORD);
    ask("LOG:STAR", 50);
    for (int i = 0; i < 20; i++) {                             /* 20 different lines: some cross each edge */
        sim_board_run(&app, 500);
        app_build_view(&app);
        app.hash_valid = false;                                /* every piece anew */
        app_render(&app);
        panel_matches_draw("the record screen's plot");
    }
}

/* The longer queue is for 15 ms recording only: continuity, whose readings
 * come faster still, keeps the first 4 of a frame as before. */
static void test_continuity_keeps_the_short_queue(void)
{
    ask("CONF:CONT", 50);
    w->ohm = 5;
    sim_board_run(&app, 1000);
    sim_board_set_panel_cost(2048);
    app.hash_valid = false;
    app_render(&app);
    sim_board_set_panel_cost(0);
    TEST_ASSERT_EQUAL_UINT8(4, app.npend);
}

/* ---- persistence ---------------------------------------------------------- */

static void reboot(void)
{
    sim_board_reboot();
    app_init(&app, sim_board_platform());
}

static void test_settings_survive_a_reboot(void)
{
    app_key(&app, KEY_OHM);            /* resistance */
    app_key(&app, KEY_DOWN);           /* manual, 500 ohm */
    set_theme_dark();
    menu_goto(MI_BACKLIGHT);           /* menu: backlight 100 -> 60 */
    for (int i = 0; i < 4; i++) app_key(&app, KEY_LEFT);
    app_key(&app, KEY_UTILITY);
    sim_board_run(&app, 4000);
    TEST_ASSERT_EQUAL_UINT32(1, app.saves);

    reboot();
    TEST_ASSERT_EQUAL_INT(MEAS_OHM2, app.fn);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_OHM2]);
    TEST_ASSERT_FALSE(app.autorange);
    TEST_ASSERT_EQUAL_STRING("dark", app.theme->name);
    TEST_ASSERT_EQUAL_UINT8(60, sim_board_backlight());
    w->ohm = 220.0;
    sim_board_run(&app, 1000);
    READS("220.00");
}

static void test_saves_are_debounced(void)
{
    for (int i = 0; i < 4; i++) { app_key(&app, KEY_UP); sim_board_run(&app, 500); }
    TEST_ASSERT_EQUAL_UINT32(0, app.saves);            /* still changing */
    sim_board_run(&app, 3500);
    TEST_ASSERT_EQUAL_UINT32(1, app.saves);            /* one save for the burst */
    sim_board_run(&app, 5000);
    TEST_ASSERT_EQUAL_UINT32(1, app.saves);            /* nothing new to save */
}

static void test_power_cut_during_save_keeps_old_settings(void)
{
    app_key(&app, KEY_V);                              /* ACV */
    sim_board_run(&app, 4000);
    app_key(&app, KEY_I);                              /* DCI, then cut power mid-save */
    TEST_ASSERT_EQUAL_UINT32(1, app.saves);
    static uint8_t before[SIM_FLASH_END - SIM_FLASH_BASE], after[sizeof before];
    sim_flash_io.read(SIM_FLASH_BASE, before, sizeof before);
    sim_flash_cut_after(3);
    sim_board_run(&app, 4000);
    sim_flash_cut_after(-1);
    sim_flash_io.read(SIM_FLASH_BASE, after, sizeof after);
    TEST_ASSERT_EQUAL_UINT32(1, app.saves);            /* the save did not complete... */
    TEST_ASSERT_TRUE(memcmp(before, after, sizeof before) != 0);   /* ...but was under way */
    reboot();
    TEST_ASSERT_EQUAL_INT(MEAS_ACV, app.fn);
}

static void test_fresh_board_boots_defaults(void)
{
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.fn);
    TEST_ASSERT_TRUE(app.autorange);
    TEST_ASSERT_EQUAL_STRING("stock", app.theme->name);
    TEST_ASSERT_EQUAL_UINT32(0, sim_flash_violations());
}

/* ---- SCPI over the simulated serial port ------------------------------------ */

static char reply[128];

static const char *ask(const char *cmd, uint32_t ms)
{
    sim_board_serial_send(cmd);
    sim_board_run(&app, ms);
    reply[0] = 0;
    if (!sim_board_serial_take(reply, sizeof reply)) snprintf(reply, sizeof reply, "<none>");
    return reply;
}

/* ---- listable settings (B42): the front end builds its panel from these -- */

static void test_setreg_names_unique_and_cover_menu(void)
{
    bool seen[MI_COUNT] = { 0 };
    for (int i = 0; i < setreg_count(); i++) {
        const sr_def_t *d = setreg_def(i);
        TEST_ASSERT_NOT_NULL(d);
        TEST_ASSERT_TRUE(d->item < MI_COUNT);
        seen[d->item] = true;
        for (int j = 0; j < i; j++) TEST_ASSERT_TRUE(strcmp(d->name, setreg_def(j)->name) != 0);
        TEST_ASSERT_EQUAL_PTR(d, setreg_find(d->name));
    }
    seen[MI_DB_REF_FINE] = true;               /* dB REFERENCE's own setting, 0.01 dB a press */
    for (int m = 0; m < MI_COUNT; m++) TEST_ASSERT_TRUE_MESSAGE(seen[m], menu_labels[m]);
    TEST_ASSERT_NULL(setreg_find("nonsense"));
}

static void test_setreg_set_backlight_persists(void)
{
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, setreg_find("backlight"), 40));
    TEST_ASSERT_EQUAL_UINT8(40, app.backlight_pct);
    TEST_ASSERT_EQUAL_UINT8(40, sim_board_backlight());
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT8(40, app.backlight_pct);
    TEST_ASSERT_EQUAL_INT(40, setreg_get(&app, setreg_find("backlight")));
}

static void test_setreg_enum_cycle_theme(void)
{
    const sr_def_t *d = setreg_find("theme");
    TEST_ASSERT_EQUAL_INT(SR_ENUM, d->type);
    TEST_ASSERT_EQUAL_INT(APP_NTHEMES - 1, d->max);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, 2));
    TEST_ASSERT_EQUAL_INT(2, app.theme_idx);
    char t[32];
    setreg_text(&app, d, t, sizeof t);
    TEST_ASSERT_EQUAL_STRING(app_themes[2]->name, t);
    char o[256];
    setreg_options(&app, d, o, sizeof o);
    TEST_ASSERT_NOT_NULL(strstr(o, app_themes[0]->name));
    TEST_ASSERT_NOT_NULL(strstr(o, app_themes[APP_NTHEMES - 1]->name));
}

/* EEVblog #345: the Live view page's Bench theme, appended so the five
 * stored before it keep their indices, and kept across a restart. */
static void test_bench_theme_appended_and_persists(void)
{
    static const char *const before[] = { "stock", "dark", "amber", "paper", "synthwave" };
    for (int i = 0; i < 5; i++) TEST_ASSERT_EQUAL_STRING(before[i], app_themes[i]->name);
    TEST_ASSERT_EQUAL_STRING("bench", app_themes[5]->name);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, setreg_find("theme"), 5));
    TEST_ASSERT_EQUAL_STRING("bench", app.theme->name);
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_STRING("bench", app.theme->name);
}

/* Themes are stored by index, so the list only grows at the end. Studio is
 * the Live view page's light theme, on the meter too (EEVblog #345). */
static void test_theme_list_append_only_studio_last(void)
{
    static const char *const names[] = { "stock", "dark", "amber", "paper", "synthwave", "bench",
                                          "studio" };
    const int n = (int)(sizeof names / sizeof names[0]);
    TEST_ASSERT_TRUE(APP_NTHEMES >= n);
    for (int i = 0; i < n; i++) TEST_ASSERT_EQUAL_STRING(names[i], app_themes[i]->name);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, setreg_find("theme"), n - 1));
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_STRING("studio", app.theme->name);
}

/* EEVblog #345: the Live view page's Phosphor theme on the meter too.
 * Themes are stored by index, so it is appended: the first five keep
 * their places and a saved theme keeps its look. */
static void test_theme_phosphor_appended_and_kept(void)
{
    static const char *const order[] = { "stock", "dark", "amber", "paper", "synthwave", "bench",
                                          "studio", "phosphor" };
    TEST_ASSERT_EQUAL_INT(8, APP_NTHEMES);
    for (int i = 0; i < APP_NTHEMES; i++) TEST_ASSERT_EQUAL_STRING(order[i], app_themes[i]->name);
    TEST_ASSERT_EQUAL_HEX16(RGB(0x33,0xff,0x66), theme_phosphor.fg);          /* the page's accent */
    TEST_ASSERT_TRUE(theme_phosphor.warn != theme_phosphor.fg);
    TEST_ASSERT_TRUE(theme_phosphor.warn != theme_phosphor.accent);

    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, setreg_find("theme"), 7));
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_STRING("phosphor", app.theme->name);
}

static void test_setreg_out_of_range_rejected(void)
{
    TEST_ASSERT_EQUAL_INT(-222, setreg_set(&app, setreg_find("backlight"), 5));
    TEST_ASSERT_EQUAL_INT(-222, setreg_set(&app, setreg_find("theme"), APP_NTHEMES));
    TEST_ASSERT_EQUAL_INT(-222, setreg_set(&app, setreg_find("beeper"), 2));
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, setreg_find("beep_attack"), 17));    /* any value in range */
    TEST_ASSERT_EQUAL_UINT8(17, app.snd.attack_ms);
    TEST_ASSERT_EQUAL_INT(SND_CUSTOM, app.snd.style);
}

static void test_setreg_readonly_rejected(void)
{
    TEST_ASSERT_EQUAL_INT(-221, setreg_set(&app, setreg_find("version"), 1));
    char t[32];
    setreg_text(&app, setreg_find("version"), t, sizeof t);
    TEST_ASSERT_EQUAL_STRING(APP_VERSION, t);
}

static void test_scpi_setting_list_parses(void)
{
    static char big[4096];
    sim_board_serial_send("SYST:SETT:LIST?");
    sim_board_run(&app, 20);
    TEST_ASSERT_TRUE(sim_board_serial_take(big, sizeof big));
    int n = 0;
    for (char *e = strtok(big, ";"); e; e = strtok(NULL, ";"), n++) {
        int bars = 0;
        for (char *p = e; *p; p++) bars += *p == '|';
        TEST_ASSERT_EQUAL_INT_MESSAGE(4, bars, e);
        char name[24];
        TEST_ASSERT_EQUAL_INT(1, sscanf(e, "%23[^|]", name));
        TEST_ASSERT_NOT_NULL_MESSAGE(setreg_find(name), name);
    }
    TEST_ASSERT_EQUAL_INT(setreg_count(), n);
    TEST_ASSERT_EQUAL_STRING("100,100%", ask("SYST:SETT? backlight", 5));
    ask("SYST:SETT backlight,30", 5);
    TEST_ASSERT_EQUAL_UINT8(30, app.backlight_pct);
    ask("SYST:SETT backlight,3", 5);
    TEST_ASSERT_EQUAL_STRING("-222,\"Data out of range\"", ask("SYST:ERR?", 5));
}

static void test_settings_len_47_and_old_46_record_defaults_wifi_on(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, app.wifi_on);
    uint8_t rec[SETTINGS_MAX_LEN];
    app.wifi_on = 0;
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 47);                                     /* 0.2.0 appends after it */
    TEST_ASSERT_EQUAL_UINT8(0, rec[46]);
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    fresh.wifi_on = 1;
    settings_apply(&fresh, rec, 46, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(1, fresh.wifi_on);
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(0, fresh.wifi_on);
}

/* A record written by an older firmware is a 128 byte slot. The boot reads
 * it with the old layout and carries it over, so the preferences survive
 * the change of the record's size - and the record can grow again later
 * without a migration, because a shorter record is still applied field by
 * field. */
static void test_an_old_record_is_carried_over_at_boot(void)
{
    sim_flash_reset();
    uint8_t old[SETTINGS_MAX_LEN];
    app_t seed;
    app_init(&seed, sim_board_platform());
    seed.backlight_pct = 42;
    seed.theme_idx = 3;
    size_t n = settings_pack(&seed, old, sizeof old);
    TEST_ASSERT_TRUE(n >= 56);

    /* an old record: the preferences only, in a 128 byte slot */
    store_t s;
    /* the flash is empty: the old store finds nothing */
    TEST_ASSERT_FALSE(store_open_sized(&s, &sim_flash_io, STORE_PAGE0, STORE_PAGE1, 128));
    TEST_ASSERT_EQUAL_INT(0, store_save(&s, old, 56, SETTINGS_VERSION));

    /* The old store finds it again, and it holds what was written. */
    store_t again;
    TEST_ASSERT_TRUE(store_open_sized(&again, &sim_flash_io, STORE_PAGE0, STORE_PAGE1, 128));
    uint8_t back[SETTINGS_MAX_LEN];
    uint16_t ver = 0;
    TEST_ASSERT_EQUAL_INT(56, store_load(&again, back, sizeof back, &ver));
    TEST_ASSERT_EQUAL_UINT8(42, back[18]);              /* the backlight */
    TEST_ASSERT_EQUAL_UINT8(3, back[19]);               /* the theme */

    /* The new store, looking at 256 byte slots, sees the same record as a
     * short one - which is why the boot reads the old layout first. */
    store_t wide;
    TEST_ASSERT_TRUE(store_open_sized(&wide, &sim_flash_io, STORE_PAGE0, STORE_PAGE1, 256));
    TEST_ASSERT_EQUAL_INT(56, store_load(&wide, back, sizeof back, &ver));

    /* And the boot carries the old record over. */
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    TEST_ASSERT_EQUAL_UINT8(42, fresh.backlight_pct);
    TEST_ASSERT_EQUAL_UINT8(3, fresh.theme_idx);
}

/* The functions' own settings - the panel's per-function slots - survive a
 * power cycle, and each function keeps its own. */
static void test_settings_function_slots_round_trip(void)
{
    uint8_t rec[SETTINGS_MAX_LEN];
    app_t fresh;
    app_init(&fresh, sim_board_platform());

    app.pset[MEAS_DCV][0] = 3;
    app.pset[MEAS_DCV][1] = -2;
    app.pset[MEAS_OHM2][0] = 7;
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n > 56);

    fresh.pset[MEAS_DCV][0] = 0;
    fresh.pset[MEAS_OHM2][0] = 0;
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_INT16(3, fresh.pset[MEAS_DCV][0]);
    TEST_ASSERT_EQUAL_INT16(-2, fresh.pset[MEAS_DCV][1]);
    TEST_ASSERT_EQUAL_INT16(7, fresh.pset[MEAS_OHM2][0]);
    TEST_ASSERT_EQUAL_INT16(0, fresh.pset[MEAS_OHM2][1]);   /* not the other one's */

    /* a record from before the slots keeps its own values */
    fresh.pset[MEAS_DCV][0] = 5;
    settings_apply(&fresh, rec, 56, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_INT16(5, fresh.pset[MEAS_DCV][0]);
}

/* ---- 0.2.0: CLICK VOLUME (forum #325) -------------------------------------- */

static void test_settings_click_volume_round_trip(void)
{
    uint8_t rec[SETTINGS_MAX_LEN];
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    const uint8_t ok[] = { 0, 10, 100 };
    for (int i = 0; i < 3; i++) {
        app.snd.click_vol = ok[i];
        size_t n = settings_pack(&app, rec, sizeof rec);
        TEST_ASSERT_TRUE(n >= 48);
        TEST_ASSERT_EQUAL_UINT8(ok[i], rec[47]);
        fresh.snd.click_vol = 55;
        settings_apply(&fresh, rec, n, SETTINGS_VERSION);
        TEST_ASSERT_EQUAL_UINT8(ok[i], fresh.snd.click_vol);
    }
    size_t n = settings_pack(&app, rec, sizeof rec);
    fresh.snd.click_vol = 40;
    rec[47] = 5;   settings_apply(&fresh, rec, n, SETTINGS_VERSION); TEST_ASSERT_EQUAL_UINT8(40, fresh.snd.click_vol);
    rec[47] = 101; settings_apply(&fresh, rec, n, SETTINGS_VERSION); TEST_ASSERT_EQUAL_UINT8(40, fresh.snd.click_vol);
}

static void test_settings_old_record_keeps_click_default(void)
{
    uint8_t rec[SETTINGS_MAX_LEN];
    app.snd.click_vol = 0;
    settings_pack(&app, rec, sizeof rec);
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    sound_init(&fresh.snd);                                       /* as a fresh meter */
    settings_apply(&fresh, rec, 47, SETTINGS_VERSION);            /* a 0.1.2 record */
    TEST_ASSERT_EQUAL_UINT8(50, fresh.snd.click_vol);
}

static void test_menu_click_volume_steps(void)
{
    char b[24];
    menu_value(&app, MI_CLICK_VOL, b, sizeof b); TEST_ASSERT_EQUAL_STRING("50%", b);   /* default */
    TEST_ASSERT_EQUAL_STRING("CLICK VOLUME", menu_labels[MI_CLICK_VOL]);
    app_key(&app, KEY_UTILITY);
    menu_goto(MI_CLICK_VOL);
    for (int i = 0; i < 6; i++) app_key(&app, KEY_RIGHT);
    TEST_ASSERT_EQUAL_UINT8(100, app.snd.click_vol);              /* stops at 100% */
    for (int i = 0; i < 9; i++) app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(10, app.snd.click_vol);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(0, app.snd.click_vol);
    menu_value(&app, MI_CLICK_VOL, b, sizeof b); TEST_ASSERT_EQUAL_STRING("OFF", b);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(0, app.snd.click_vol);                /* stops at OFF */
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_EQUAL_UINT8(10, app.snd.click_vol);
    TEST_ASSERT_EQUAL_UINT8(100, app.snd.volume);                 /* beep volume untouched */
}

static void test_setreg_click_volume(void)
{
    const sr_def_t *d = setreg_find("click_volume");
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, 0));
    TEST_ASSERT_EQUAL_UINT8(0, app.snd.click_vol);
    TEST_ASSERT_EQUAL_INT(0, setreg_get(&app, d));
    TEST_ASSERT_EQUAL_INT(-222, setreg_set(&app, d, 5));
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, 70));
    TEST_ASSERT_EQUAL_STRING("70,70%", ask("SYST:SETT? click_volume", 5));
}

/* ---- 0.2.0: the F5 shortcut key (forum #326) ------------------------------- */

static void test_f5_opens_more_and_the_speed_row_steps(void)
{
    app_select(&app, MEAS_DCV);
    TEST_ASSERT_EQUAL_UINT8(0, app.rate);
    app_key(&app, KEY_F5);                                       /* MORE */
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SPEED", app.view.key_label[0]);   /* the rail: the row */
    TEST_ASSERT_EQUAL_STRING("LOW", app.view.key_value[0]);
    app_key(&app, KEY_LEFT);                                   /* the Range key: the modal */
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_pick);
    app_key(&app, KEY_DOWN);                                   /* and the modal moves it */
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_VLO, app.rate);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("VLO", app.view.key_value[0]);
    TEST_ASSERT_TRUE(app.dirty);                                /* saved like a menu change */
    app_key(&app, KEY_F5);                                      /* close the modal */
    app_key(&app, KEY_F5);                                      /* BACK */
    TEST_ASSERT_EQUAL_UINT8(0, app.panel_level);
}

/* Frequency (EEVblog #345): F5 does the shortcut; SHOW stays on the Freq key. */
static void test_f5_shortcut_in_frequency(void)
{
    app_select(&app, MEAS_FREQ);
    bool per = app.period;
    app_key(&app, KEY_F5);
    TEST_ASSERT_TRUE(app.period == per);                              /* F5 does not touch it */
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);                      /* MORE */
    app_key(&app, KEY_F5);
    app_key(&app, KEY_FREQ);                                          /* SHOW: the Freq key */
    TEST_ASSERT_TRUE(app.period != per);
    TEST_ASSERT_EQUAL_INT(MEAS_FREQ, app.fn);
    per = app.period;
    app_key(&app, KEY_F5);
    TEST_ASSERT_TRUE(app.period == per);
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("BACK", app.view.key_label[4]);   /* the rail's last key */
}

static void test_f5_keeps_its_own_jobs(void)
{
    app_select(&app, MEAS_DCI);
    int ri = app.range[MEAS_DCI];
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("MORE", app.view.key_label[4]);   /* the function's own menu */
    app_key(&app, KEY_F5);
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);               /* the panel is open */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("INPUT", app.view.key_label[0]);  /* the rail: the row */
    TEST_ASSERT_EQUAL_STRING("BACK", app.view.key_label[4]);   /* and F5 goes back */
    app_key(&app, KEY_F1);                                      /* INPUT: the modal */
    app_key(&app, KEY_F1);                                      /* the same key: it cycles */
    TEST_ASSERT_TRUE(app.range[MEAS_DCI] != ri);               /* to the A jack */
    app_key(&app, KEY_F5);                                      /* close the modal */
    app_key(&app, KEY_F5);                                      /* back */
    TEST_ASSERT_EQUAL_UINT8(0, app.panel_level);
    app_select(&app, MEAS_ACV);
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);                 /* dBm */
    TEST_ASSERT_EQUAL_INT(MATH_DBM, app.math);
    int ref = app.rref_idx;
    app_key(&app, KEY_F5);                                            /* MORE */
    app_key(&app, KEY_F4);                                            /* the dBm reference row: the modal */
    TEST_ASSERT_EQUAL_UINT8(4, app.panel_pick);                       /* the dBm REF row, + 1 */
    app_key(&app, KEY_F4);                                            /* the same key: it cycles */
    TEST_ASSERT_EQUAL_INT(ref + 1, app.rref_idx);
    app_key(&app, KEY_F5);                                            /* close the modal */
    app_key(&app, KEY_F5);                                            /* back out */
    app.math = MATH_OFF;
    app_select(&app, MEAS_DCV);
    app.screen = SCREEN_GRAPH;
    bool paused = app.graph_paused;
    app_key(&app, KEY_F5);
    TEST_ASSERT_TRUE(app.graph_paused != paused);
    TEST_ASSERT_EQUAL_UINT8(0, app.rate);                             /* none of these touched speed */
}

/* Issue #10 (forum #345): in Temperature the TEMP key already steps the
 * sensor, so F5 takes the shortcut there too. */
static void test_f5_shortcut_in_temperature(void)
{
    app_select(&app, MEAS_TEMP);
    int r = app.range[MEAS_TEMP];
    app_key(&app, KEY_F5);
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);                     /* MORE */
    TEST_ASSERT_EQUAL_INT(r, app.range[MEAS_TEMP]);                   /* sensor untouched */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SPEED", app.view.key_label[0]);
    app_key(&app, KEY_F5);
    app_key(&app, KEY_TEMP);                                          /* TEMP: K -> PT100 -> PT1000 -> K */
    TEST_ASSERT_EQUAL_INT((r + 1) % 3, app.range[MEAS_TEMP]);
    app_key(&app, KEY_TEMP);
    TEST_ASSERT_EQUAL_INT((r + 2) % 3, app.range[MEAS_TEMP]);
    app_key(&app, KEY_TEMP);
    TEST_ASSERT_EQUAL_INT(r, app.range[MEAS_TEMP]);
}

static void test_f5_beeper_and_theme(void)
{
    app_select(&app, MEAS_OHM2);
    bool b = app.beeper;
    app_key(&app, KEY_F5);                                            /* MORE */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("BEEPER", app.view.key_label[1]);
    app_key(&app, KEY_F2);                                            /* the beeper's own key */
    app_key(&app, KEY_DOWN);                                          /* the other way round */
    TEST_ASSERT_TRUE(app.beeper != b);
    app_key(&app, KEY_LEFT);                                          /* take it */
    app_key(&app, KEY_F5);                                            /* back out */
    app_select(&app, MEAS_CAP);
    int th = app.theme_idx;
    app_key(&app, KEY_F5);                                            /* MORE */
    app_key(&app, KEY_F3);                                            /* the theme's own key */
    app_key(&app, KEY_DOWN);
    TEST_ASSERT_EQUAL_INT((th + 1) % APP_NTHEMES, app.theme_idx);
    TEST_ASSERT_EQUAL_PTR(app_themes[app.theme_idx], app.theme);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("THEME", app.view.key_label[2]);
}

/* ---- 0.2.0: saved readings (forum #329/#331) -------------------------------- */

static char srow_l[32], srow_v[40];
static const char *srow(int i)
{
    TEST_ASSERT_TRUE(app_saved_row(&app, i, srow_l, sizeof srow_l, srow_v, sizeof srow_v));
    return srow_v;
}

/* Save the reading as it stands: the saved screen's SAVE key. */
static void save_now(void)
{
    app_key(&app, KEY_RECORD);      /* the record screen */
    app_key(&app, KEY_RECORD);      /* the saved screen */
    app_key(&app, KEY_F1);          /* SAVE */
    app_key(&app, KEY_RECORD);      /* back to the measure screen */
}

static void test_f5_is_more_and_the_saved_screen_saves(void)
{
    app_select(&app, MEAS_DCV);
    app_key(&app, KEY_F5);
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);          /* MORE, not the speed */
    TEST_ASSERT_EQUAL_UINT8(0, app.rate);
    TEST_ASSERT_EQUAL_UINT32(0, save_count(&app.slist));
    app_key(&app, KEY_F5);
    app_key(&app, KEY_RECORD); app_key(&app, KEY_RECORD);  /* the saved screen */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SAVE", app.view.key_label[0]);
}

static void test_saved_mixed_units_in_one_list(void)
{
    w->dcv = 1.2345;
    sim_board_run(&app, 1000);
    save_now();
    TEST_ASSERT_EQUAL_UINT8(0, app.rate);                     /* not the shortcut */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SAVED #1", app.view.sub);
    app_key(&app, KEY_OHM);
    w->ohm = 4700.0;
    sim_board_run(&app, 1000);
    save_now();                                              /* the ohms */
    app_select(&app, MEAS_DCI);
    w->dci = 0.0123;
    sim_board_run(&app, 1500);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("MORE", app.view.key_label[4]);
    int r = app.range[MEAS_DCI];
    save_now();                                              /* the current */
    TEST_ASSERT_EQUAL_INT(r, app.range[MEAS_DCI]);            /* the jack stays */
    TEST_ASSERT_EQUAL_UINT32(3, save_count(&app.slist));
    TEST_ASSERT_EQUAL_STRING("1.2345 V DC", srow(0));
    TEST_ASSERT_EQUAL_STRING("#1", srow_l);                   /* no clock set */
    TEST_ASSERT_EQUAL_STRING("4.7000 kOhm", srow(1));
    TEST_ASSERT_NOT_NULL(strstr(srow(2), "A DC"));
    TEST_ASSERT_EQUAL_STRING("3", ask("SAVE:COUNt?", 5));
}

static void test_saved_scpi(void)
{
    w->dcv = 2.5;
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_STRING("169", ask("SAVE:CAPacity?", 5));
    ask("SAVE:TAKE", 5);
    app_key(&app, KEY_OHM);
    w->ohm = 4700.0;
    sim_board_run(&app, 1000);
    ask("SAVE:TAKE", 5);
    TEST_ASSERT_EQUAL_STRING("start:2,DCV,2.5000,VDC,RES,4.7000,kOhm,end", ask("SAVE:DATA?", 5));
    ask("SAVE:CLEar", 5);
    TEST_ASSERT_EQUAL_STRING("0", ask("SAVE:COUNt?", 5));
    TEST_ASSERT_EQUAL_STRING("start:0,end", ask("SAVE:DATA?", 5));
}

static void test_saved_temperature_and_frequency_save_too(void)
{
    app_select(&app, MEAS_TEMP);
    w->temp_c = 25.0;
    w->cj_c = 25.0;
    sim_board_run(&app, 4000);                                /* type K: the cold junction first */
    int r = app.range[MEAS_TEMP];
    save_now();
    TEST_ASSERT_EQUAL_INT(r, app.range[MEAS_TEMP]);           /* the sensor stays */
    TEST_ASSERT_EQUAL_STRING("SAVED #1", app.save_note);
    app_select(&app, MEAS_FREQ);
    w->freq = 1000.0;
    sim_board_run(&app, 2000);
    bool per = app.period;
    save_now();
    TEST_ASSERT_TRUE(per == app.period);
    TEST_ASSERT_EQUAL_STRING("SAVED #2", app.save_note);
    TEST_ASSERT_EQUAL_UINT32(2, save_count(&app.slist));
}

static void test_saved_screen_keys(void)
{
    app_key(&app, KEY_RECORD); TEST_ASSERT_EQUAL_INT(SCREEN_RECORD, app.screen);
    app_key(&app, KEY_RECORD); TEST_ASSERT_EQUAL_INT(SCREEN_SAVED, app.screen);
    app_key(&app, KEY_RECORD); TEST_ASSERT_EQUAL_INT(SCREEN_MEASURE, app.screen);
    app_key(&app, KEY_RECORD); app_key(&app, KEY_RECORD);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SAVE", app.view.key_label[0]);
    TEST_ASSERT_EQUAL_STRING("0", app.view.key_value[0]);
    w->dcv = 1.0;
    sim_board_run(&app, 1000);
    for (int i = 0; i < 3; i++) { app_key(&app, KEY_F1); TEST_ASSERT_TRUE(save_count(&app.slist) > 0); }
    app_key(&app, KEY_F2);                                    /* DELETE LAST */
    TEST_ASSERT_EQUAL_UINT32(2, save_count(&app.slist));
    app_key(&app, KEY_F3);                                    /* CLEAR: asks first */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SURE?", app.view.key_value[2]);
    TEST_ASSERT_EQUAL_UINT32(2, save_count(&app.slist));
    app_key(&app, KEY_F3);
    TEST_ASSERT_EQUAL_UINT32(0, save_count(&app.slist));
    app_key(&app, KEY_F5);                                    /* EXIT */
    TEST_ASSERT_EQUAL_INT(SCREEN_MEASURE, app.screen);
}

static void test_saved_overload_and_full(void)
{
    app.autorange = false;
    app.range[MEAS_DCV] = 0;
    w->dcv = 3.0;
    sim_board_run(&app, 1000);
    save_now();
    TEST_ASSERT_EQUAL_STRING("OVERLOAD", srow(0));
    while (save_add(&app.slist, 1.0f, MEAS_DCV, 0, 0) > 0) { }
    save_now();                                       /* the list is full now */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SAVED: FULL", app.view.sub);
}

static void test_saved_without_storage(void)
{
    static platform_t bare;
    bare = *sim_board_platform();
    bare.save_flash = NULL;
    app_init(&app, &bare);
    w->dcv = 1.0;
    sim_board_run(&app, 1000);
    save_now();
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("SAVED: NO STORAGE", app.view.sub);
    TEST_ASSERT_EQUAL_STRING("0", ask("SAVE:CAPacity?", 5));
}

static void test_f5_off_does_nothing(void)
{
    app_select(&app, MEAS_DCV);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("MORE", app.view.key_label[4]);
    app_key(&app, KEY_F5);
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);      /* MORE, on every screen */
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("BACK", app.view.key_label[4]);
    app_key(&app, KEY_F5);
    TEST_ASSERT_EQUAL_UINT8(0, app.panel_level);
}

static void test_settings_f5_round_trip_and_old_record(void)
{
    uint8_t rec[SETTINGS_MAX_LEN];
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 49);
    TEST_ASSERT_EQUAL_UINT8(0, rec[48]);              /* the old F5 shortcut: unused */
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    rec[48] = 2;                                    /* an old record: the shortcut */
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(app.theme_idx, fresh.theme_idx);   /* ignored, nothing changed */
    TEST_ASSERT_EQUAL_UINT8(app.rate, fresh.rate);
}

static void test_menu_and_setreg_f5_key(void)
{
    /* F5 is always "More" now, so the shortcut setting is gone: from the
     * Utility menu and from the SCPI registry alike. */
    TEST_ASSERT_NULL(setreg_find("f5_key"));
    for (int i = 0; i < MI_COUNT; i++) TEST_ASSERT_NOT_NULL_MESSAGE(menu_labels[i], menu_labels[i]);
}

/* ---- issue #19: fewer digits of the serial number (EEVblog #342) ---------- */

static void test_serial_show_menu(void)
{
    char b[24];
    TEST_ASSERT_EQUAL_INT(APP_SERIAL_FULL, app.serial_show);                 /* default: as before */
    TEST_ASSERT_EQUAL_STRING("  SHOW", menu_labels[MI_SERIAL_SHOW]);
    menu_value(&app, MI_SERIAL_SHOW, b, sizeof b); TEST_ASSERT_EQUAL_STRING("FULL", b);
    menu_goto(MI_SERIAL);
    app_key(&app, KEY_DOWN);
    TEST_ASSERT_EQUAL_INT(MI_SERIAL_SHOW, app.menu_sel);                     /* right under it */
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_EQUAL_INT(APP_SERIAL_LAST4, app.serial_show);
    TEST_ASSERT_TRUE(app.dirty);
    menu_value(&app, MI_SERIAL_SHOW, b, sizeof b); TEST_ASSERT_EQUAL_STRING("LAST 4", b);
    menu_value(&app, MI_SERIAL, b, sizeof b);      TEST_ASSERT_EQUAL_STRING("****0001", b);
    app_key(&app, KEY_RIGHT);
    menu_value(&app, MI_SERIAL_SHOW, b, sizeof b); TEST_ASSERT_EQUAL_STRING("HIDDEN", b);
    menu_value(&app, MI_SERIAL, b, sizeof b);      TEST_ASSERT_EQUAL_STRING("HIDDEN", b);
    app_key(&app, KEY_RIGHT);                                                /* wraps */
    TEST_ASSERT_EQUAL_INT(APP_SERIAL_FULL, app.serial_show);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_INT(APP_SERIAL_HIDDEN, app.serial_show);
    /* display only: *IDN? keeps the whole number */
    TEST_ASSERT_EQUAL_STRING("OWON,XDM1241,SIM0001," APP_VERSION, ask("*IDN?", 5));
}

static void test_serial_show_setreg_and_record(void)
{
    const sr_def_t *d = setreg_find("serial_show");
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_INT(SR_ENUM, d->type);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, APP_SERIAL_LAST4));
    TEST_ASSERT_EQUAL_STRING("1,LAST 4", ask("SYST:SETT? serial_show", 5));
    TEST_ASSERT_EQUAL_STRING("0,****0001", ask("SYST:SETT? serial", 5));    /* the Link page's row */
    TEST_ASSERT_EQUAL_INT(-222, setreg_set(&app, d, APP_NSERIAL));
    char o[48];
    setreg_options(&app, d, o, sizeof o);
    TEST_ASSERT_EQUAL_STRING("FULL/LAST 4/HIDDEN", o);

    uint8_t rec[SETTINGS_MAX_LEN];
    app.serial_show = APP_SERIAL_HIDDEN;
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 54);                                     /* later issues append */
    TEST_ASSERT_EQUAL_UINT8(APP_SERIAL_HIDDEN, rec[52]);
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_INT(APP_SERIAL_HIDDEN, fresh.serial_show);
    rec[52] = APP_NSERIAL;
    fresh.serial_show = APP_SERIAL_LAST4;
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_INT(APP_SERIAL_LAST4, fresh.serial_show);             /* out of range: ignored */
    fresh.serial_show = APP_SERIAL_FULL;
    settings_apply(&fresh, rec, 52, SETTINGS_VERSION);                       /* 0.2.1's record */
    TEST_ASSERT_EQUAL_INT(APP_SERIAL_FULL, fresh.serial_show);
}

/* ---- 0.2.0: DIGITS FIXED / STOCK (forum #327) ----------------------------- */

static void test_digits_option(void)
{
    char b[24];
    TEST_ASSERT_TRUE(app.fixed_digits);                           /* FIXED by default */
    TEST_ASSERT_EQUAL_STRING("DIGITS", menu_labels[MI_DIGITS]);
    menu_value(&app, MI_DIGITS, b, sizeof b); TEST_ASSERT_EQUAL_STRING("FIXED", b);
    app_key(&app, KEY_UTILITY);
    menu_goto(MI_DIGITS);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_FALSE(app.fixed_digits);
    menu_value(&app, MI_DIGITS, b, sizeof b); TEST_ASSERT_EQUAL_STRING("STOCK", b);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_TRUE(app.fixed_digits);
    const sr_def_t *d = setreg_find("fixed_digits");
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, 0));
    TEST_ASSERT_FALSE(app.fixed_digits);

    uint8_t rec[SETTINGS_MAX_LEN];
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 50);
    TEST_ASSERT_EQUAL_UINT8(0, rec[49]);
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    fresh.fixed_digits = true;
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_FALSE(fresh.fixed_digits);
    rec[49] = 2;
    fresh.fixed_digits = true;
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_TRUE(fresh.fixed_digits);                         /* out of range: ignored */
    rec[49] = 0;
    settings_apply(&fresh, rec, 49, SETTINGS_VERSION);            /* an older record */
    TEST_ASSERT_TRUE(fresh.fixed_digits);
}

/* ---- issue #24: HI-RES, one digit more in DC volts (EEVblog #341) ---------- */

static void test_hires_extra_digit(void)
{
    TEST_ASSERT_FALSE(app.hires);                                  /* off by default */
    w->dcv = 1.23456;
    sim_board_run(&app, 1000);
    READS("1.2346");
    TEST_ASSERT_FALSE(app.view.hires);
    app.hires = true;
    sim_board_run(&app, 1000);
    READS("1.23456");                                              /* 5 V: 10 uV */
    TEST_ASSERT_TRUE(app.view.hires);
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "HI-RES"));
    w->dcv = 12.3456;
    sim_board_run(&app, 3000);
    READS("12.3456");                                              /* 50 V: 100 uV */
    w->dcv = -0.12345;
    sim_board_run(&app, 3000);
    READS("-123.45");                                              /* 500 mV: noise, as before */
    TEST_ASSERT_FALSE(app.view.hires);
    TEST_ASSERT_NULL(strstr(app.view.status, "HI-RES"));
    w->dcv = 1.23456;
    app.rate = 1;                                                  /* SPEED MID: as before */
    sim_board_run(&app, 3000);
    READS("1.2346");
    TEST_ASSERT_FALSE(app.view.hires);
    app.rate = 0;
    w->dcv = 9.0;
    app_key(&app, KEY_DOWN);                                       /* manual: 5 V, overloaded */
    sim_board_run(&app, 1000);
    READS("overload");
    TEST_ASSERT_FALSE(app.view.hires);
    app_key(&app, KEY_V);                                          /* AC volts: as before */
    w->acv = 1.23456;
    sim_board_run(&app, 3000);
    TEST_ASSERT_FALSE(app.view.hires);
}

/* The extra digit is drawn dim: the digits before it stay the reading's colour. */
static void test_hires_digit_drawn_dim(void)
{
    app.hires = true;
    w->dcv = 1.23456;
    sim_board_run(&app, 1000);
    READS("1.23456");
    fb_t f;
    fb_init(&f, full, SCR_W, SCR_H);
    app_draw(&app, &f);
    const theme_t *th = app.theme;
    const int right = SCR_W - RAIL_W - 12, x = right - fb_stock_w("6", 6, 1, app.fixed_digits);
    int dim = 0, fg = 0, fg_before = 0;
    for (int y = BAR_H + 14; y < BAR_H + 14 + fb_stock_h(1); y++) {
        for (int i = x; i < right; i++) { dim += full[y * SCR_W + i] == th->dim; fg += full[y * SCR_W + i] == th->fg; }
        for (int i = 0; i < x - 6; i++) fg_before += full[y * SCR_W + i] == th->fg;
    }
    TEST_ASSERT_TRUE(dim > 100);
    TEST_ASSERT_EQUAL_INT(0, fg);
    TEST_ASSERT_TRUE(fg_before > 500);
}

static void test_hires_setting(void)
{
    char b[24];
    TEST_ASSERT_EQUAL_STRING("HI-RES", menu_labels[MI_HIRES]);
    menu_value(&app, MI_HIRES, b, sizeof b); TEST_ASSERT_EQUAL_STRING("OFF", b);
    app_key(&app, KEY_UTILITY);
    menu_goto(MI_HIRES);
    app_key(&app, KEY_RIGHT);
    TEST_ASSERT_TRUE(app.hires);
    menu_value(&app, MI_HIRES, b, sizeof b); TEST_ASSERT_EQUAL_STRING("DC V", b);
    const sr_def_t *d = setreg_find("hires");
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_INT(SR_BOOL, d->type);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, 0));
    TEST_ASSERT_FALSE(app.hires);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, 1));

    uint8_t rec[SETTINGS_MAX_LEN];
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 54);
    TEST_ASSERT_EQUAL_UINT8(1, rec[53]);                           /* 52 is the serial's SHOW */
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_TRUE(fresh.hires);
    rec[53] = 2;
    fresh.hires = false;
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_FALSE(fresh.hires);                                /* out of range: ignored */
    rec[53] = 1;
    settings_apply(&fresh, rec, 53, SETTINGS_VERSION);             /* an older record */
    TEST_ASSERT_FALSE(fresh.hires);
}

/* ---- 0.2.0: WI-FI rows only with a Link fitted ------------------------------ */

static bool menu_reaches(menu_item_t it)
{
    if (!app.menu_open) app_key(&app, KEY_UTILITY);
    for (int n = 0; n < 2 * MI_COUNT; n++) {
        if (app.menu_sel == (int)it) return true;
        app_key(&app, KEY_DOWN);
    }
    return false;
}

static void test_menu_hides_wifi_without_link(void)
{
    TEST_ASSERT_FALSE(app.link_seen);
    TEST_ASSERT_FALSE(menu_reaches(MI_WIFI));
    TEST_ASSERT_FALSE(menu_reaches(MI_WIFI_SETUP));
    TEST_ASSERT_TRUE(menu_reaches(MI_BAUD));
    app_key(&app, KEY_UP);                                        /* and not going up either */
    TEST_ASSERT_TRUE(app.menu_sel != MI_WIFI_SETUP && app.menu_sel != MI_WIFI);
    TEST_ASSERT_FALSE(menu_item_visible(&app, MI_WIFI));
    TEST_ASSERT_TRUE(menu_item_visible(&app, MI_BAUD));
    ask("SYST:LINK ON", 5);                                       /* the installer's Live view, no Link */
    ask("SYST:LINK OFF", 5);
    TEST_ASSERT_FALSE(app.link_seen);
    TEST_ASSERT_FALSE(menu_item_visible(&app, MI_WIFI));
}

static void test_menu_shows_wifi_after_link(void)
{
    ask("SYST:LINK:WIFI connected,home,openowon-1234,192.168.1.9", 5);
    TEST_ASSERT_TRUE(app.link_seen);
    TEST_ASSERT_TRUE(menu_reaches(MI_WIFI));
    TEST_ASSERT_TRUE(menu_reaches(MI_WIFI_SETUP));
    ask("SYST:LINK OFF", 5);
    TEST_ASSERT_TRUE(app.link_seen);                              /* stays: no flicker */
    TEST_ASSERT_TRUE(menu_reaches(MI_WIFI));
}

static void test_setreg_wifi_still_by_name(void)
{
    TEST_ASSERT_FALSE(app.link_seen);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, setreg_find("wifi"), 0));
    TEST_ASSERT_EQUAL_UINT8(0, app.wifi_on);
}

/* ---- the Wi-Fi page (B42) ------------------------------------------------- */

static void b64(const uint8_t *b, size_t n, char *o)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)b[i] << 16 | (i + 1 < n ? (uint32_t)b[i + 1] << 8 : 0) | (i + 2 < n ? b[i + 2] : 0);
        o[k++] = t[v >> 18 & 63];
        o[k++] = t[v >> 12 & 63];
        o[k++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        o[k++] = i + 2 < n ? t[v & 63] : '=';
    }
    o[k] = 0;
}

/* The ESP32 encodes the QR codes and sends the modules (no encoder fits
 * in the meter's flash). */
static void test_wifi_qr_bitmap_received(void)
{
    uint8_t bits[(21 * 21 + 7) / 8];
    for (size_t i = 0; i < sizeof bits; i++) bits[i] = (uint8_t)(i * 37);
    char enc[120], cmd[200];
    b64(bits, sizeof bits, enc);
    snprintf(cmd, sizeof cmd, "SYST:LINK:QR 0,21,\"%s\"", enc);
    ask(cmd, 5);
    TEST_ASSERT_EQUAL_UINT8(21, app.wifi_qr_size[0]);
    TEST_ASSERT_EQUAL_MEMORY(bits, app.wifi_qr[0], sizeof bits);
    b64(bits, sizeof bits - 1, enc);                     /* one byte short */
    snprintf(cmd, sizeof cmd, "SYST:LINK:QR 1,21,\"%s\"", enc);
    ask(cmd, 5);
    TEST_ASSERT_EQUAL_UINT8(0, app.wifi_qr_size[1]);
    TEST_ASSERT_EQUAL_STRING("-224,\"Illegal parameter value\"", ask("SYST:ERR?", 5));
    ask("SYST:LINK:QR 1,22,\"AAAA\"", 5);                /* not a QR size */
    TEST_ASSERT_EQUAL_UINT8(0, app.wifi_qr_size[1]);
}

static void send_qr(int slot, int size)
{
    static uint8_t bits[WIFI_QR_BYTES];
    static char enc[400], cmd[440];
    memset(bits, 0x5a, sizeof bits);
    b64(bits, ((size_t)size * (size_t)size + 7) / 8, enc);
    snprintf(cmd, sizeof cmd, "SYST:LINK:QR %d,%d,\"%s\"", slot, size, enc);
    ask(cmd, 5);
    TEST_ASSERT_EQUAL_UINT8(size, app.wifi_qr_size[slot]);
}

static void open_wifi_page(void)
{
    app_key(&app, KEY_UTILITY);
    app.menu_sel = MI_WIFI_SETUP;
    app_key(&app, KEY_RIGHT);
    sim_board_run(&app, 300);
}

static bool view_has(const char *needle)
{
    for (int i = 0; i < app.view.wifi_nlines; i++) if (strstr(app.view.wifi_line[i], needle)) return true;
    return false;
}

static void test_wifi_page_shows_setup_credentials(void)
{
    ask("SYST:LINK:WIFI \"setup\",\"\",\"bench-meter\",\"192.168.4.1\",0,\"OpenOWON-Setup-bench\",\"k7pq29xx\"", 20);
    open_wifi_page();
    TEST_ASSERT_TRUE(app.wifi_page);
    TEST_ASSERT_TRUE(view_has("OpenOWON-Setup-bench"));
    TEST_ASSERT_TRUE(view_has("k7pq29xx"));
    TEST_ASSERT_FALSE(app.view.wifi_qr);                /* no codes sent yet */
    send_qr(0, 33);
    send_qr(1, 41);                                     /* the largest: one 320-char line */
    sim_board_run(&app, 300);
    TEST_ASSERT_TRUE(app.view.wifi_qr);
    ask("SYST:LINK:WIFI \"connected\",\"Home\",\"bench-meter\",\"192.168.1.42\",-55,\"\",\"\"", 20);
    sim_board_run(&app, 300);
    TEST_ASSERT_TRUE(view_has("Home"));
    TEST_ASSERT_TRUE(view_has("bench-meter.local"));
    TEST_ASSERT_TRUE(view_has("192.168.1.42"));
    TEST_ASSERT_FALSE(app.view.wifi_qr);                /* QR codes only in setup mode */
}

static void test_wifi_page_setup_key_increments_request(void)
{
    open_wifi_page();
    TEST_ASSERT_TRUE(view_has("no ESP32"));            /* nothing has reported yet */
    uint8_t before = app.wifi_setup_req;
    app_key(&app, KEY_F1);
    TEST_ASSERT_EQUAL_UINT8(before + 1, app.wifi_setup_req);
    app_key(&app, KEY_F5);
    TEST_ASSERT_FALSE(app.wifi_page);
    TEST_ASSERT_TRUE(app.menu_open);
}

/* ---- link mode (B42): the ESP32 front end's stream ---------------------- */

#define LINK_LINES_MAX 600
static char link_lines[LINK_LINES_MAX][200];
static int link_n;

static void link_run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        sim_board_run(&app, 10);
        char l[200];
        while (sim_board_serial_take(l, sizeof l))
            if (link_n < LINK_LINES_MAX) snprintf(link_lines[link_n++], sizeof link_lines[0], "%s", l);
    }
}
static void link_clear(void) { link_n = 0; }
static int link_count(char kind)
{
    int n = 0;
    for (int i = 0; i < link_n; i++) if (link_lines[i][0] == '\x1e' && link_lines[i][1] == kind) n++;
    return n;
}
static const char *link_last(char kind)
{
    for (int i = link_n - 1; i >= 0; i--)
        if (link_lines[i][0] == '\x1e' && link_lines[i][1] == kind) return link_lines[i] + 3;   /* after "\x1eK," */
    return NULL;
}
static const char *link_reply(void)
{
    for (int i = 0; i < link_n; i++) if (link_lines[i][0] != '\x1e') return link_lines[i];
    return NULL;
}
static void link_on(void)
{
    link_clear();
    sim_board_serial_send("SYST:LINK ON");
    link_run(50);
}

static void test_link_off_by_default_no_records(void)
{
    link_clear();
    link_run(1000);
    for (int i = 0; i < link_n; i++) TEST_ASSERT_NOT_EQUAL('\x1e', link_lines[i][0]);
    sim_board_serial_send("SYST:LINK?");
    link_run(20);
    TEST_ASSERT_EQUAL_STRING("0", link_reply());
}

static void test_link_on_streams_R_with_increasing_seq(void)
{
    ask("RATE F", 50);
    w->dcv = 1.2345;
    link_on();
    link_clear();
    link_run(2000);
    TEST_ASSERT_GREATER_OR_EQUAL(25, link_count('R'));
    long prev = -1;
    for (int i = 0; i < link_n; i++) {
        if (link_lines[i][0] != '\x1e' || link_lines[i][1] != 'R') continue;
        long seq; char fn[16]; int range; unsigned flags; double v;
        TEST_ASSERT_EQUAL(5, sscanf(link_lines[i] + 3, "%ld,%15[^,],%d,%x,%lf", &seq, fn, &range, &flags, &v));
        if (prev >= 0) TEST_ASSERT_EQUAL(prev + 1, seq);
        prev = seq;
        TEST_ASSERT_EQUAL_STRING("VOLT", fn);
        if (!(flags & 2)) TEST_ASSERT_DOUBLE_WITHIN(0.01, 1.2345, v);   /* not a rough hunting sample */
    }
}

static void test_link_D_record_matches_view(void)
{
    w->dcv = 2.5;
    link_on();
    link_run(1500);
    const char *d = link_last('D');
    TEST_ASSERT_NOT_NULL(d);
    char reading[32], unit[32];
    TEST_ASSERT_EQUAL(2, sscanf(d, "%31[^,],%31[^,]", reading, unit));
    TEST_ASSERT_EQUAL_STRING(app.view.reading, reading);
    TEST_ASSERT_EQUAL_STRING(app.view.unit, unit);
}

/* Issue #71: the page gets LOW as the display shows it. */
static void test_link_D_record_says_low(void)
{
    app_key(&app, KEY_V);
    w->acv = 0.003;
    link_on();
    link_run(6000);
    const char *d = link_last('D');
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_STRING_LEN("LOW,mV AC,", d, 10);
}

static void test_link_S_record_on_function_change_and_on_menu_change(void)
{
    link_on();
    link_run(300);
    TEST_ASSERT_NOT_NULL(link_last('S'));
    TEST_ASSERT_NOT_NULL(strstr(link_last('S'), "fn=VOLT;"));
    link_clear();
    app_key(&app, KEY_OHM);
    link_run(200);
    TEST_ASSERT_NOT_NULL(link_last('S'));
    TEST_ASSERT_NOT_NULL(strstr(link_last('S'), "fn=RES;"));
    char before[200];
    snprintf(before, sizeof before, "%s", strstr(link_last('S'), "cfg="));
    link_clear();
    menu_adjust(&app, MI_BACKLIGHT, -1);
    link_run(200);
    TEST_ASSERT_NOT_NULL(link_last('S'));
    TEST_ASSERT_TRUE(strcmp(before, strstr(link_last('S'), "cfg=")) != 0);
}

static void test_state_query_matches_S(void)
{
    link_on();
    link_run(300);
    char last[200];
    snprintf(last, sizeof last, "%s", link_last('S'));
    link_clear();
    sim_board_serial_send("SYST:STAT?");
    link_run(20);
    TEST_ASSERT_EQUAL_STRING(last, link_reply());
}

static void test_key_injection_hold(void)
{
    TEST_ASSERT_FALSE(app.hold);
    ask("SYST:KEY RUNSTOP", 20);
    TEST_ASSERT_TRUE(app.hold);
    ask("SYST:KEY BOGUS", 20);
    TEST_ASSERT_EQUAL_STRING("-224,\"Illegal parameter value\"", ask("SYST:ERR?", 5));
}

static void test_link_wifi_stored(void)
{
    ask("SYST:LINK:WIFI \"setup\",\"Home;Net\",\"bench-meter\",\"192.168.4.1\",-55,\"OpenOWON-Setup-bench\",\"k7pq29xx\"", 20);
    TEST_ASSERT_EQUAL_STRING("setup", app.wifi.state);
    TEST_ASSERT_EQUAL_STRING("Home;Net", app.wifi.ssid);
    TEST_ASSERT_EQUAL_STRING("bench-meter", app.wifi.node);
    TEST_ASSERT_EQUAL_STRING("192.168.4.1", app.wifi.ip);
    TEST_ASSERT_EQUAL(-55, app.wifi.rssi);
    TEST_ASSERT_EQUAL_STRING("OpenOWON-Setup-bench", app.wifi.ap_ssid);
    TEST_ASSERT_EQUAL_STRING("k7pq29xx", app.wifi.ap_pass);
}

static void test_link_forces_115200_and_restores(void)
{
    for (int i = 0; i < 5; i++) menu_adjust(&app, MI_BAUD, -1);
    TEST_ASSERT_EQUAL_UINT32(9600, sim_board_baud());
    link_on();
    TEST_ASSERT_EQUAL_UINT32(115200, sim_board_baud());
    menu_adjust(&app, MI_BAUD, +1);                     /* a change while claimed */
    TEST_ASSERT_EQUAL_UINT32(115200, sim_board_baud());
    ask("SYST:LINK OFF", 20);
    TEST_ASSERT_EQUAL_UINT32(19200, sim_board_baud());
}

/* Review fixes (B42): the link must be unambiguous for the ESP32. */
static void test_link_suppresses_terminal_echo(void)
{
    ask("SYST:SETT terminal,1", 20);
    link_on();
    link_clear();
    sim_board_serial_send("SYST:LINK?");
    link_run(20);
    TEST_ASSERT_EQUAL_STRING("1", link_reply());          /* the answer, not the echo */
    ask("SYST:LINK OFF", 20);
    TEST_ASSERT_TRUE(app.scpi.terminal);                  /* back for the person at the terminal */
}

static void test_link_state_repeats_as_keepalive(void)
{
    link_on();
    link_run(3000);                                       /* let ranging settle */
    link_clear();
    link_run(5000);                                       /* nothing changes */
    TEST_ASSERT_GREATER_OR_EQUAL(2, link_count('S'));     /* at least every 2 s */
}

static void test_link_mark_closes_every_query(void)
{
    link_on();
    link_clear();
    sim_board_serial_send("BOGUS?;SYST:LINK:MARK? 42");  /* an unanswered query, then the mark */
    link_run(20);
    TEST_ASSERT_EQUAL_STRING("MARK 42", link_reply());
}

static void test_scpi_identity_and_errors(void)
{
    TEST_ASSERT_EQUAL_STRING("OWON,XDM1241,SIM0001," APP_VERSION, ask("*IDN?", 5));
    sim_board_set_model("XDM1041");                  /* the record's model, as stock */
    TEST_ASSERT_EQUAL_STRING("OWON,XDM1041,SIM0001," APP_VERSION, ask("*IDN?", 5));
    sim_board_set_model("");                         /* unreadable: XDM1241 */
    TEST_ASSERT_EQUAL_STRING("OWON,XDM1241,SIM0001," APP_VERSION, ask("*IDN?", 5));
    sim_board_set_model("XDM1241");
    TEST_ASSERT_EQUAL_STRING("0,\"No error\"", ask("SYST:ERR?", 5));
    sim_board_serial_send("BOGUS:CMD");
    TEST_ASSERT_EQUAL_STRING("-113,\"Undefined header\"", ask("SYST:ERR?", 5));
}

static void test_scpi_measure_formats(void)
{
    w->dcv = 1.2345;
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_STRING("1.234500E+00", ask("MEAS?", 5));     /* stock's %E, SI */
    TEST_ASSERT_EQUAL_STRING("NONe", ask("MEAS2?", 5));           /* stock's string */
    ask("CONF:VOLT 0.5", 1500);                                   /* manual 500 mV */
    w->dcv = 0.7;
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_STRING("1E+9", ask("MEAS?", 5));            /* stock's overload */
    TEST_ASSERT_EQUAL_STRING("500 mV", ask("RANGE?", 5));       /* stock's form, "5 V" */
    /* Every form stock V4.3.0 was seen to send (2026-11-08) */
    char t[24];
    static const struct { meas_fn_t fn; int r; bool per; const char *want; } st[] = {
        { MEAS_DCV, 1, false, "500 mV" }, { MEAS_DCV, 2, false, "5 V" },
        { MEAS_ACV, 1, false, "5 V" },    { MEAS_OHM2, 0, false, "500 \xce\xa9" },
        { MEAS_OHM2, 1, false, "5 K\xce\xa9" }, { MEAS_OHM2, 2, false, "50 K\xce\xa9" },
        { MEAS_DCI, 0, false, "500 uA" }, { MEAS_DCI, 4, false, "5 A" },
        { MEAS_ACI, 0, false, "500 uA" }, { MEAS_CAP, 0, false, "50 nF" },
        { MEAS_FREQ, 0, false, "Hz" },    { MEAS_TEMP, 0, false, "KITS90" },
        /* second session */
        { MEAS_OHM2, 3, false, "500 K\xce\xa9" }, { MEAS_OHM2, 4, false, "5 M\xce\xa9" },
        { MEAS_OHM2, 5, false, "50 M\xce\xa9" },  { MEAS_DCI, 5, false, "10 A" },
        { MEAS_ACI, 5, false, "10 A" },     { MEAS_CAP, 1, false, "500 nF" },
        { MEAS_CAP, 2, false, "5uF" },      { MEAS_CAP, 3, false, "50uF" },
        { MEAS_CAP, 4, false, "500uF" },    { MEAS_CAP, 5, false, "5 mF" },
        { MEAS_CAP, 6, false, "50 mF" },    { MEAS_FREQ, 0, true, "s" },
        { MEAS_TEMP, 1, false, "Pt100" },
    };
    for (unsigned i = 0; i < sizeof st / sizeof st[0]; i++) {
        app_scpi_range_text(t, sizeof t, st[i].fn, st[i].r, st[i].per);
        TEST_ASSERT_EQUAL_STRING(st[i].want, t);
    }
    TEST_ASSERT_EQUAL_STRING("0", ask("AUTO?", 5));
}

static void test_scpi_functions_and_func_query(void)
{
    static const struct { const char *conf, *func; } t[] = {
        { "CONF:VOLT:AC", "\"VOLT AC\"" }, { "CONF:CURR", "\"CURR\"" },
        { "CONF:RES", "\"RES\"" }, { "CONF:FRES", "\"RES\"" },    /* no 4-wire, as stock */
        { "CONF:CONT", "\"CONT\"" }, { "CONF:DIOD", "\"DIOD\"" },  /* not swapped */
        { "CONF:CAP", "\"CAP\"" }, { "CONF:FREQ", "\"FREQ\"" },
        { "CONF:PER", "\"PER\"" }, { "CONF:TEMP PT100", "\"TEMP\"" },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        sim_board_serial_send(t[i].conf);
        TEST_ASSERT_EQUAL_STRING(t[i].func, ask("FUNC?", 5));
    }
    w->temp_c = 100.0;
    ask("TEMP:RTD:UNIT F", 1500);
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 212.0, atof(ask("MEAS?", 5)));   /* ADC quantisation */
    TEST_ASSERT_EQUAL_STRING("\xC2\xB0" "F", app.view.unit);
}

static void test_scpi_rate_rel_stats_remote(void)
{
    TEST_ASSERT_EQUAL_STRING("S", ask("RATE?", 5));
    ask("RATE f", 5);                                             /* either case, as stock */
    TEST_ASSERT_EQUAL_STRING("F", ask("RATE?", 5));

    w->dcv = 2.0;
    sim_board_run(&app, 1000);
    ask("CALC:FUNC NULL", 5);
    w->dcv = 2.5;
    sim_board_run(&app, 1000);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 0.5, atof(ask("MEAS?", 5)));
    TEST_ASSERT_EQUAL_STRING("NULL", ask("CALC:FUNC?", 5));
    ask("CALC:STAT OFF", 5);
    ask("CALC:FUNC AVER", 2000);
    TEST_ASSERT_EQUAL_STRING("2.500000", ask("CALC:AVER:AVER?", 5));      /* stock's %f */

    ask("SYST:REM", 5);
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "RMT"));
    sim_board_press(KEY_V);                                       /* locked */
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.fn);
    sim_board_press(KEY_RUNSTOP);                                 /* back to local */
    sim_board_run(&app, 50);
    TEST_ASSERT_FALSE(app.remote);
}

/* Replies observed on stock V4.3.0 over serial (docs/scpi.md, 2026-11-08). */
static void test_scpi_matches_stock_v430(void)
{
    /* RANGE takes a 1-based range number; numbers off the ladder are refused */
    ask("RANGE 1", 1000);
    TEST_ASSERT_EQUAL_STRING("50 mV", ask("RANGE?", 5));
    TEST_ASSERT_EQUAL_STRING("0", ask("AUTO?", 5));
    ask("RANGE 6", 1000);
    TEST_ASSERT_EQUAL_STRING("1000 V", ask("RANGE?", 5));
    ask("RANGE 7", 1000);
    TEST_ASSERT_EQUAL_STRING("1000 V", ask("RANGE?", 5));
    ask("SYST:ERR?", 5);                                          /* drop the -224 */
    ask("AUTO 1", 1000);
    ask("CONF:VOLT:DC 50", 1000);                                 /* CONF still takes a value */
    TEST_ASSERT_EQUAL_STRING("50 V", ask("RANGE?", 5));
    ask("AUTO 1", 5);

    /* math */
    TEST_ASSERT_EQUAL_STRING("<none>", ask("CALC:FUNC?", 5));    /* silent when off */
    TEST_ASSERT_EQUAL_STRING("nan", ask("CALC:AVER:MIN?", 5));
    TEST_ASSERT_EQUAL_STRING("   0.00", ask("CALC:NULL:OFFS?", 5));
    TEST_ASSERT_EQUAL_STRING("00600", ask("CALC:DB:REF?", 5));   /* the dBm reference ohms */
    w->dcv = -0.0001;
    sim_board_run(&app, 1500);
    ask("CALC:FUNC AVER", 1500);
    TEST_ASSERT_EQUAL_STRING("AVERage", ask("CALC:FUNC?", 5));
    TEST_ASSERT_EQUAL_STRING("-0.000100", ask("CALC:AVER:MIN?", 5));
    ask("CALC:STAT OFF", 5);

    /* beeper: stock says NO for on */
    TEST_ASSERT_EQUAL_STRING("NO", ask("SYST:BEEP?", 5));
    ask("SYST:BEEP OFF", 5);
    TEST_ASSERT_EQUAL_STRING("OFF", ask("SYST:BEEP?", 5));
    ask("SYST:BEEP ON", 5);

    /* MEAS:SHOW?: the display, with its unit. Stock sat on 5 V for this
     * reading (ours autoranges to 50 mV), so compare on that range. */
    ask("RANGE 3", 1500);
    TEST_ASSERT_EQUAL_STRING("-0.0001VDC", ask("MEAS:SHOW?", 5));
    ask("RANGE 1", 1500);
    TEST_ASSERT_EQUAL_STRING("-00.100mVDC", ask("MEAS:SHOW?", 5));    /* padded to the range */
    ask("AUTO 1", 5);
    ask("CONF:VOLT:AC", 5);
    w->acv = 0.0;
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_STRING("000.00mVAC", ask("MEAS:SHOW?", 5));
    ask("CONF:RES", 5);
    w->ohm = 1e12;                                                /* open */
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_STRING("overload", ask("MEAS:SHOW?", 5));
    TEST_ASSERT_EQUAL_STRING("1E+9", ask("MEAS?", 5));
    w->ohm = 2.2e6;                                               /* MOhm, GB2312 omega */
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_STRING("2.2000M\xa6\xb8", ask("MEAS:SHOW?", 5));
    ask("CONF:FREQ", 5);
    w->freq = 50; w->duty = 50;
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_STRING("NONe", ask("MEAS2?", 5));          /* stock: NONe unless dual is on */
    ask("CONF:TEMP KITS90", 5);
    w->temp_c = 184.58; w->cj_c = 25.0;
    sim_board_run(&app, 4000);
    TEST_ASSERT_EQUAL_STRING("0", ask("AUTO?", 5));               /* stock: 0 where nothing ranges */
    const char *t = ask("MEAS:SHOW?", 5);
    TEST_ASSERT_EQUAL_STRING("\xa1\xe6", t + strlen(t) - 2);     /* GB2312 degree-C */
}

static void test_scpi_dbm(void)
{
    ask("CONF:VOLT:AC", 5);
    w->acv = sqrt(0.6);
    sim_board_run(&app, 2000);
    ask("CALC:FUNC DBM", 5);
    ask("CALC:DBM:REF 600", 1000);
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 0.0, atof(ask("MEAS?", 5)));
    ask("CALC:DB:REF -3", 5);
    ask("CALC:FUNC DB", 1000);
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 3.0, atof(ask("MEAS?", 5)));
    sim_board_serial_send("CONF:CURR");
    ask("CALC:FUNC DBM", 5);                                      /* not for current */
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 5));
}

/* ---- issue #28 (EEVblog #380, #382): dB and dBm in the big digits ----------- */

/* 0 dBm into 600 ohm, AC volts, settled on the 5 V range. */
static void acv_at_0dbm(void)
{
    app_key(&app, KEY_V);
    w->acv = sqrt(0.6);
    sim_board_run(&app, 3000);
}

static void test_math_key_cycles_stats_dbm_db(void)
{
    acv_at_0dbm();
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_STATS, app.math);
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_DBM, app.math);
    TEST_ASSERT_FALSE(app.db_mode);
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_DBM, app.math);
    TEST_ASSERT_TRUE(app.db_mode);
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_OFF, app.math);
    TEST_ASSERT_FALSE(app.db_mode);
    app_key(&app, KEY_OHM);                                       /* not volts: no dBm or dB */
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_STATS, app.math);
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_OFF, app.math);
}

static void test_dbm_and_db_in_the_big_digits(void)
{
    app.db_ref_centi = 992;
    acv_at_0dbm();
    READS("0.7746");
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);              /* dBm */
    sim_board_run(&app, 1000);
    READS("0.00");
    TEST_ASSERT_EQUAL_STRING("dBm", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("0.7746 V AC   REF 600 \xCE\xA9", app.view.sub);
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "dBm"));
    TEST_ASSERT_FALSE(app.view.bar);
    TEST_ASSERT_FALSE(app.view.hires);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("MORE", app.view.key_label[4]);      /* F5 is always More */

    app_key(&app, KEY_MATH);                                      /* dB, against 9.92 dBm */
    sim_board_run(&app, 1000);
    READS("-9.92");
    TEST_ASSERT_EQUAL_STRING("dB", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("0.7746 V AC   REF 9.92 dBm", app.view.sub);
    TEST_ASSERT_EQUAL_STRING("MORE", app.view.key_label[4]);
    app_key(&app, KEY_F5);                                        /* MORE */
    app_key(&app, KEY_F4);                                        /* the dBm reference row: the modal */
    app_key(&app, KEY_F4);                                        /* the same key: it cycles, 600 -> 800 ohm */
    app_key(&app, KEY_F5);                                        /* close the modal */
    app_key(&app, KEY_F5);                                        /* back out */
    sim_board_run(&app, 1000);
    READS("-11.17");

    app_key(&app, KEY_MATH);                                      /* off: volts again */
    sim_board_run(&app, 1000);
    READS("0.7746");
    TEST_ASSERT_EQUAL_STRING("V AC", app.view.unit);
}

/* DC volts too, either sign; -0.00 never shows. */
static void test_dbm_in_dc_volts(void)
{
    w->dcv = -sqrt(0.6);
    sim_board_run(&app, 2000);
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);
    sim_board_run(&app, 1000);
    READS("0.00");
    TEST_ASSERT_EQUAL_STRING("dBm", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("-0.7746 V DC   REF 600 \xCE\xA9", app.view.sub);
}

/* No reading and overload stay words: never -inf, nan or a dBm of nothing. */
static void test_db_overload_and_no_reading(void)
{
    app_key(&app, KEY_V);
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);
    app_build_view(&app);
    READS("-----");
    TEST_ASSERT_EQUAL_STRING("dBm", app.view.unit);
    app_key(&app, KEY_DOWN);                                      /* manual, 500 mV */
    w->acv = 2.0;
    sim_board_run(&app, 3000);
    READS("overload");
    TEST_ASSERT_EQUAL_STRING("dBm", app.view.unit);
    TEST_ASSERT_TRUE(app.view.overload);
    TEST_ASSERT_NULL(strstr(app.view.sub, "inf"));
    TEST_ASSERT_NULL(strstr(app.view.sub, "nan"));
    TEST_ASSERT_EQUAL_STRING("overload", ask("MEAS:SHOW?", 5));
}

static void test_db_reference_from_the_menu(void)
{
    TEST_ASSERT_EQUAL_INT32(0, app.db_ref_centi);
    menu_goto(MI_DB_REF);
    char b[24];
    menu_value(&app, MI_DB_REF, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("0.00 dBm", b);
    for (int i = 0; i < 10; i++) app_key(&app, KEY_RIGHT);        /* 1 dB a press */
    TEST_ASSERT_EQUAL_INT32(1000, app.db_ref_centi);
    menu_goto(MI_DB_REF_FINE);
    for (int i = 0; i < 8; i++) app_key(&app, KEY_LEFT);          /* 0.01 dB a press */
    TEST_ASSERT_EQUAL_INT32(992, app.db_ref_centi);
    menu_value(&app, MI_DB_REF, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("9.92 dBm", b);
    menu_value(&app, MI_DB_REF_FINE, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("9.92 dBm", b);
    app.db_ref_centi = APP_DB_REF_MAX_CENTI - 50;                 /* the ends hold */
    menu_adjust(&app, MI_DB_REF, +1);
    TEST_ASSERT_EQUAL_INT32(APP_DB_REF_MAX_CENTI, app.db_ref_centi);
    menu_adjust(&app, MI_DB_REF_FINE, +1);
    TEST_ASSERT_EQUAL_INT32(APP_DB_REF_MAX_CENTI, app.db_ref_centi);
    app.db_ref_centi = -APP_DB_REF_MAX_CENTI + 1;
    menu_adjust(&app, MI_DB_REF_FINE, -1);
    menu_adjust(&app, MI_DB_REF_FINE, -1);
    TEST_ASSERT_EQUAL_INT32(-APP_DB_REF_MAX_CENTI, app.db_ref_centi);
    menu_value(&app, MI_DB_REF, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("-200.00 dBm", b);
    /* the Link page's setting: 0.01 dBm units */
    const sr_def_t *d = setreg_find("db_ref");
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_INT(SR_INT, d->type);
    TEST_ASSERT_EQUAL_INT(0, setreg_set(&app, d, -350));
    TEST_ASSERT_EQUAL_INT32(-350, app.db_ref_centi);
    TEST_ASSERT_EQUAL_INT(-350, setreg_get(&app, d));
    TEST_ASSERT_EQUAL_INT(SCPI_E_RANGE, setreg_set(&app, d, APP_DB_REF_MAX_CENTI + 1));
    /* LOAD DEFAULTS puts it back to 0 */
    app_factory_defaults(&app);
    TEST_ASSERT_EQUAL_INT32(0, app.db_ref_centi);
}

static void test_db_reference_persists_and_old_records_load(void)
{
    menu_goto(MI_DB_REF);
    for (int i = 0; i < 3; i++) app_key(&app, KEY_LEFT);         /* -3.00 dBm */
    app_key(&app, KEY_UTILITY);
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_INT32(-300, app.db_ref_centi);

    uint8_t rec[SETTINGS_MAX_LEN];
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 56);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(-300 & 0xFF), rec[54]);    /* int16 LE */
    TEST_ASSERT_EQUAL_UINT8((uint8_t)((-300 >> 8) & 0xFF), rec[55]);
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    fresh.db_ref_centi = 0;
    settings_apply(&fresh, rec, 54, SETTINGS_VERSION);           /* a 0.2.4 record */
    TEST_ASSERT_EQUAL_INT32(0, fresh.db_ref_centi);
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_INT32(-300, fresh.db_ref_centi);
    rec[54] = 0x30; rec[55] = 0x75;                              /* 30000: out of range, ignored */
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_INT32(-300, fresh.db_ref_centi);
}

/* SCPI and the keys agree: the same mode, reference and value. */
static void test_db_scpi_agrees_with_the_keys(void)
{
    acv_at_0dbm();
    ask("CALC:DB:REF 9.92", 5);
    TEST_ASSERT_EQUAL_INT32(992, app.db_ref_centi);
    char b[24];
    menu_value(&app, MI_DB_REF, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("9.92 dBm", b);
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);              /* dBm */
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_STRING("DBM", ask("CALC:FUNC?", 5));
    TEST_ASSERT_DOUBLE_WITHIN(0.006, atof(app.view.reading), atof(ask("MEAS?", 5)));
    char show[32];
    snprintf(show, sizeof show, "%sdBm", app.view.reading);
    TEST_ASSERT_EQUAL_STRING(show, ask("MEAS:SHOW?", 5));
    app_key(&app, KEY_MATH);                                      /* dB */
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_STRING("DB", ask("CALC:FUNC?", 5));
    TEST_ASSERT_DOUBLE_WITHIN(0.006, atof(app.view.reading), atof(ask("MEAS?", 5)));
    TEST_ASSERT_DOUBLE_WITHIN(0.006, -9.92, atof(ask("MEAS?", 5)));
    snprintf(show, sizeof show, "%sdB", app.view.reading);
    TEST_ASSERT_EQUAL_STRING(show, ask("MEAS:SHOW?", 5));
    ask("CALC:FUNC DBM", 1000);                                   /* and SCPI moves the keys' view */
    TEST_ASSERT_EQUAL_STRING("dBm", app.view.unit);
    app_key(&app, KEY_MATH);                                      /* the next press: dB */
    TEST_ASSERT_TRUE(app.db_mode);
    ask("CALC:STAT OFF", 1000);
    TEST_ASSERT_EQUAL_STRING("V AC", app.view.unit);
}

/* SAVE, recording and the graph keep what the display shows. */
static void test_db_saved_recorded_and_graphed(void)
{
    app.db_ref_centi = 992;
    acv_at_0dbm();
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);   /* dB */
    sim_board_run(&app, 3000);
    READS("-9.92");
    int n = app_save_point(&app);
    TEST_ASSERT_TRUE(n > 0);
    char lab[32], val[40];
    TEST_ASSERT_TRUE(app_saved_row(&app, n - 1, lab, sizeof lab, val, sizeof val));
    TEST_ASSERT_EQUAL_STRING("-9.92 dB", val);
    TEST_ASSERT_TRUE(app.trace.n > 0);                            /* the graph is in dB too */
    TEST_ASSERT_FLOAT_WITHIN(0.05f, -9.92f, trace_at(&app.trace, app.trace.n - 1));
    TEST_ASSERT_TRUE(trace_at(&app.trace, 0) < 0.0f);             /* no volts left from before */
    app.rec_manual = true;
    TEST_ASSERT_EQUAL_INT(0, app_rec_start(&app));
    TEST_ASSERT_EQUAL_INT(0, app_rec_point(&app));
    app_rec_stop(&app);
    char num[24], unit[16];
    float f;
    TEST_ASSERT_TRUE(dlog_get(&app.log, app.log.count - 1, &f));
    app_point_text(app.log.fn, app.log.tag, f, num, sizeof num, unit, sizeof unit);
    TEST_ASSERT_EQUAL_STRING("-9.92", num);
    TEST_ASSERT_EQUAL_STRING("dB", unit);
}

/* The Link page draws the D record's reading and unit: dB there too. */
static void test_link_D_record_in_db(void)
{
    app.db_ref_centi = 992;
    acv_at_0dbm();
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);
    link_on();
    link_run(1500);
    const char *d = link_last('D');
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_STRING_LEN("-9.92,dB,", d, 9);
    TEST_ASSERT_NOT_NULL(strstr(link_last('S'), "math=DB;"));
}

/* ---- issue #29 (EEVblog #382): REL in dBm and dB works on the dB figure ----- */

static void test_rel_in_dbm_reads_0db_then_6db(void)
{
    app_key(&app, KEY_V);
    w->acv = 0.5;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);              /* dBm */
    sim_board_run(&app, 1000);
    READS("-3.80");                                               /* 0.5 V into 600 ohm */
    app_key(&app, KEY_F1);                                        /* REL: this level is 0 dB */
    sim_board_run(&app, 1500);
    TEST_ASSERT_TRUE(app.rel);
    READS("0.00");
    TEST_ASSERT_EQUAL_STRING("dB", app.view.unit);
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "REL"));
    TEST_ASSERT_EQUAL_STRING("0.5000 V AC   REL -3.80 dBm", app.view.sub);   /* the level REL took */
    w->acv = 1.0;                                                 /* twice the voltage */
    sim_board_run(&app, 3000);
    READS("6.02");
    TEST_ASSERT_EQUAL_STRING("1.0000 V AC   REL -3.80 dBm", app.view.sub);   /* volts un-REL'd */
    app_key(&app, KEY_F5);                                        /* MORE */
    app_key(&app, KEY_F4);                                        /* the dBm reference row: the modal */
    app_key(&app, KEY_F4);                                        /* the same key: it cycles */
    app_key(&app, KEY_F5);                                        /* close the modal */
    app_key(&app, KEY_F5);                                        /* back out */
    sim_board_run(&app, 1000);
    READS("6.02");
    app_key(&app, KEY_F1);                                        /* REL off: dBm again, at 800 ohm */
    sim_board_run(&app, 1500);
    TEST_ASSERT_FALSE(app.rel);
    READS("0.97");                                                /* 1 V into 800 ohm */
    TEST_ASSERT_EQUAL_STRING("dBm", app.view.unit);
    TEST_ASSERT_EQUAL_INT(MATH_DBM, app.math);
    TEST_ASSERT_FALSE(app.db_mode);
}

/* In dB the same, and REL off goes back to dB against the stored reference,
 * which REL never changes. */
static void test_rel_in_db_leaves_the_db_reference(void)
{
    app.db_ref_centi = 992;
    app_key(&app, KEY_V);
    w->acv = 0.5;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);   /* dB */
    sim_board_run(&app, 1000);
    READS("-13.72");
    app_key(&app, KEY_F1);
    sim_board_run(&app, 1500);
    READS("0.00");
    w->acv = 0.25;                                                /* half: -6.02 dB */
    sim_board_run(&app, 3000);
    READS("-6.02");
    TEST_ASSERT_EQUAL_INT32(992, app.db_ref_centi);
    app_key(&app, KEY_F1);
    sim_board_run(&app, 1500);
    READS("-19.74");                                              /* 0.25 V: -9.82 dBm - 9.92 */
    TEST_ASSERT_EQUAL_STRING("dB", app.view.unit);
    TEST_ASSERT_TRUE(app.db_mode);
}

/* SCPI says what the keys did and gives what the display shows. */
static void test_rel_in_db_over_scpi(void)
{
    app_key(&app, KEY_V);
    w->acv = 0.5;
    sim_board_run(&app, 3000);
    ask("CALC:FUNC DBM", 1000);
    app_key(&app, KEY_F1);
    w->acv = 1.0;
    sim_board_run(&app, 3000);
    READS("6.02");
    TEST_ASSERT_EQUAL_STRING("NULL", ask("CALC:FUNC?", 5));      /* REL first, as stock */
    TEST_ASSERT_DOUBLE_WITHIN(0.006, 6.02, atof(ask("MEAS?", 5)));
    TEST_ASSERT_EQUAL_STRING("6.02dB", ask("MEAS:SHOW?", 5));
    int n = app_save_point(&app);                                 /* SAVE keeps it as shown */
    TEST_ASSERT_TRUE(n > 0);
    char lab[32], val[40];
    TEST_ASSERT_TRUE(app_saved_row(&app, n - 1, lab, sizeof lab, val, sizeof val));
    TEST_ASSERT_EQUAL_STRING("6.02 dB", val);
    app_key(&app, KEY_F1);                                        /* REL off */
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_STRING("DBM", ask("CALC:FUNC?", 5));
    TEST_ASSERT_DOUBLE_WITHIN(0.006, 2.22, atof(ask("MEAS?", 5)));
    ask("CALC:FUNC NULL", 1500);                                  /* the same as F1 */
    TEST_ASSERT_TRUE(app.rel);
    READS("0.00");
    TEST_ASSERT_DOUBLE_WITHIN(0.006, 0.0, atof(ask("MEAS?", 5)));
    ask("CALC:STAT OFF", 1000);
    TEST_ASSERT_FALSE(app.rel);
    TEST_ASSERT_EQUAL_INT(MATH_OFF, app.math);
}

/* A REL belongs to the figure it was taken on: MATH moving into, out of or
 * between dBm and dB clears it; dBm and dB never come from REL'd volts. */
static void test_math_change_clears_rel_across_db(void)
{
    app_key(&app, KEY_V);
    w->acv = 1.0;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_MATH);                                      /* STATS */
    app_key(&app, KEY_F1);                                        /* a volts REL: 0 V */
    TEST_ASSERT_TRUE(app.rel);
    app_key(&app, KEY_MATH);                                      /* dBm: not of 0 V */
    TEST_ASSERT_FALSE(app.rel);
    sim_board_run(&app, 1500);
    READS("2.22");
    app_key(&app, KEY_F1);
    TEST_ASSERT_TRUE(app.rel);
    app_key(&app, KEY_MATH);                                      /* dB: the REL goes */
    TEST_ASSERT_FALSE(app.rel);
    app_key(&app, KEY_F1);
    TEST_ASSERT_TRUE(app.rel);
    app_key(&app, KEY_MATH);                                      /* off: and here */
    TEST_ASSERT_FALSE(app.rel);
    sim_board_run(&app, 1500);
    READS("1.0000");
    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);
    app_key(&app, KEY_F1);
    app_key(&app, KEY_V);                                         /* a function change, as ever */
    TEST_ASSERT_FALSE(app.rel);
}

/* ---- dual display (stock parity: ACV/ACI + frequency, manual p. 27) --------- */

static void test_dual_display(void)
{
    app_key(&app, KEY_V);                                     /* AC volts */
    w->acv = 0.23; w->freq = 50.0; w->duty = 50.0;
    sim_board_run(&app, 2000);

    app_key(&app, KEY_DUAL);                                  /* the choice of secondary */
    TEST_ASSERT_TRUE(app.dual_menu);
    sim_board_run(&app, 10);
    TEST_ASSERT_EQUAL_STRING("FREQ", app.view.key_value[0]);
    app_key(&app, KEY_F1);                                    /* pick frequency */
    TEST_ASSERT_TRUE(app.dual);
    sim_board_run(&app, 4000);
    READS("230.00");
    TEST_ASSERT_EQUAL_STRING("DUAL", app.view.status);
    TEST_ASSERT_EQUAL_STRING("50.000 Hz   500 mV   FREQ", app.view.sub);
    TEST_ASSERT_EQUAL_STRING("EXIT", app.view.key_label[4]);

    /* serial, in stock's dual-display format */
    double v1, v2;
    TEST_ASSERT_EQUAL_INT(2, sscanf(ask("MEAS?", 5), "%lE,%lE", &v1, &v2));
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 0.23, v1);
    TEST_ASSERT_DOUBLE_WITHIN(1e-3, 50.0, v2);
    TEST_ASSERT_DOUBLE_WITHIN(1e-3, 50.0, atof(ask("MEAS2?", 5)));
    TEST_ASSERT_EQUAL_STRING("FREQ", ask("FUNC2?", 5));        /* unquoted */
    TEST_ASSERT_EQUAL_STRING("500 mV", ask("RANGE2?", 5));
    TEST_ASSERT_EQUAL_STRING("230.00mVAC,50.000HZ", ask("MEAS:SHOW?", 5));
    TEST_ASSERT_EQUAL_STRING("50.000HZ", ask("MEAS2:SHOW?", 5));

    /* both keep updating while the front end alternates */
    w->acv = 0.31; w->freq = 60.0;
    sim_board_run(&app, 4000);
    READS("310.00");
    TEST_ASSERT_DOUBLE_WITHIN(1e-3, 60.0, app.sec_value);

    app_key(&app, KEY_DUAL);                                  /* swap */
    sim_board_run(&app, 300);
    READS("60.000");
    TEST_ASSERT_EQUAL_STRING("Hz", app.view.unit);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "310.00 mV AC"));
    app_key(&app, KEY_DUAL);                                  /* and back */
    sim_board_run(&app, 300);
    READS("310.00");

    app_key(&app, KEY_F5);                                    /* EXIT */
    TEST_ASSERT_FALSE(app.dual);
    TEST_ASSERT_EQUAL_STRING("NONe", ask("FUNC2?", 5));
    TEST_ASSERT_EQUAL_STRING("NONe", ask("MEAS2?", 5));
    TEST_ASSERT_EQUAL_STRING("3.100000E-01", ask("MEAS?", 5));
}

static void test_dual_display_rules(void)
{
    app_key(&app, KEY_DUAL);                                  /* DC volts: AC only (B23), no FREQ */
    TEST_ASSERT_TRUE(app.dual_menu);
    sim_board_run(&app, 10);
    TEST_ASSERT_EQUAL_STRING("", app.view.key_value[0]);
    TEST_ASSERT_EQUAL_STRING("AC", app.view.key_value[1]);
    app_key(&app, KEY_F5);                                    /* cancel */
    TEST_ASSERT_FALSE(app.dual);
    ask("FUNC2 FREQ", 5);
    TEST_ASSERT_FALSE(app.dual);
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 5));

    app_key(&app, KEY_V);                                     /* AC volts, dual on over SCPI */
    w->acv = 0.23; w->freq = 50.0;
    sim_board_run(&app, 1500);
    app_key(&app, KEY_MATH);                                  /* statistics on */
    ask("FUNC2 FREQ", 5);
    TEST_ASSERT_TRUE(app.dual);
    TEST_ASSERT_EQUAL_INT(MATH_OFF, app.math);                /* dual turned math off */

    app_key(&app, KEY_MATH);                                  /* and math turns dual off */
    TEST_ASSERT_FALSE(app.dual);
    TEST_ASSERT_EQUAL_INT(MATH_STATS, app.math);

    app_key(&app, KEY_MATH); app_key(&app, KEY_MATH);         /* dBm, dB (issue #28) */
    app_key(&app, KEY_MATH);                                  /* math off again */
    app_dual_on(&app);
    sim_board_run(&app, 1500);
    app_key(&app, KEY_F1);                                    /* REL: dual off, REL on */
    TEST_ASSERT_FALSE(app.dual);
    TEST_ASSERT_TRUE(app.rel);

    app_key(&app, KEY_F1);
    app_dual_on(&app);
    app_key(&app, KEY_I);                                     /* another function ends it */
    TEST_ASSERT_FALSE(app.dual);
    TEST_ASSERT_EQUAL_INT(MEAS_NFUNC, app.acq.fn2);           /* and the front end stops alternating */

    app_key(&app, KEY_V); app_key(&app, KEY_V);               /* back to AC volts */
    app_key(&app, KEY_DUAL);
    app_key(&app, KEY_F5);                                    /* cancel the choice */
    TEST_ASSERT_FALSE(app.dual_menu);
    TEST_ASSERT_FALSE(app.dual);
}

/* B23: the same input two ways: DC volts with the AC volts on a matching
 * range, and back; both readings keep updating; it follows the primary's
 * range; over SCPI too. */
static void test_dual_dc_and_ac_of_one_input(void)
{
    w->dcv = 3.3; w->acv = 0.12;
    sim_board_run(&app, 2000);
    app_key(&app, KEY_DUAL);
    app_key(&app, KEY_F2);                                    /* AC */
    TEST_ASSERT_TRUE(app.dual);
    TEST_ASSERT_EQUAL_INT(MEAS_ACV, app.dual_fn);
    sim_board_run(&app, 6000);
    READS("3.3000");
    TEST_ASSERT_DOUBLE_WITHIN(1e-3, 0.12, app.sec_value);
    TEST_ASSERT_EQUAL_INT(1, app.acq.range2);                 /* 5 V DC -> 5 V AC */
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "ACV"));
    TEST_ASSERT_EQUAL_STRING("AC", ask("FUNC2?", 5));
    double v1, v2;
    TEST_ASSERT_EQUAL_INT(2, sscanf(ask("MEAS?", 5), "%lE,%lE", &v1, &v2));
    TEST_ASSERT_DOUBLE_WITHIN(1e-3, 3.3, v1);
    TEST_ASSERT_DOUBLE_WITHIN(1e-3, 0.12, v2);

    w->dcv = 30.0;                                            /* the primary ranges up ... */
    sim_board_run(&app, 6000);
    READS("30.000");
    TEST_ASSERT_EQUAL_INT(2, app.acq.range2);                 /* ... and the AC follows: 50 V */

    app_key(&app, KEY_DUAL);                                  /* swap: AC as the main reading */
    sim_board_run(&app, 400);
    TEST_ASSERT_NOT_NULL(strstr(app.view.unit, "AC"));
    app_key(&app, KEY_F5);
    TEST_ASSERT_FALSE(app.dual);

    app_key(&app, KEY_V);                                     /* AC volts: FREQ or DC */
    ask("FUNC2 DC", 5);
    TEST_ASSERT_TRUE(app.dual);
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.dual_fn);
    ask("FUNC2 AC", 5);                                       /* AC of AC volts: refused */
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 5));
}

/* ---- #61: AC with DC on the input (the coupling capacitor's step) ---------- */

/* Run `ms`, counting the dual secondaries: how many, the longest gap
 * between two, and the largest magnitude. */
static int sec_watch(uint32_t ms, uint32_t *gap, double *worst)
{
    int n = 0;
    uint32_t last = 0;
    *gap = 0; *worst = 0.0;
    for (uint32_t t = 0; t < ms; t++) {
        sim_board_run(&app, 1);
        if (!app.sec_have) continue;
        app.sec_have = false;
        if (n++ && t - last > *gap) *gap = t - last;
        last = t;
        if (fabs(app.sec_value) > *worst) *worst = fabs(app.sec_value);
    }
    printf("  dual: %d secondaries in %lu ms, longest gap %lu ms, largest %g\n",
           n, (unsigned long)ms, (unsigned long)*gap, *worst);
    return n;
}

/* An AA cell, DC volts with DUAL -> AC: the meter's secondary read the
 * step, 1.33 V AC, at every update. Each secondary now waits it out: ~0,
 * every 2-3 s, and the primary still reads. */
static void test_dual_ac_of_a_dc_input_reads_zero(void)
{
    w->dcv = 1.36;
    sim_board_run(&app, 2000);
    TEST_ASSERT_TRUE(app_dual_on_fn(&app, MEAS_ACV));
    uint32_t gap; double worst;
    int n = sec_watch(15000, &gap, &worst);
    TEST_ASSERT_EQUAL_INT(1, app.acq.range2);                 /* 5 V AC */
    TEST_ASSERT_DOUBLE_WITHIN(5e-4, 0.0, worst);              /* a few counts of 0.1 mV */
    TEST_ASSERT_GREATER_OR_EQUAL_INT(4, n);                   /* 1.7 s of DC (5 readings), 1.4 s of AC */
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(3300, gap);
    READS("1.3600");
}

/* Without DC the secondary keeps its pace and reads the AC as before. */
static void test_dual_ac_without_dc_keeps_its_pace(void)
{
    w->acv = 0.12;
    sim_board_run(&app, 2000);
    TEST_ASSERT_TRUE(app_dual_on_fn(&app, MEAS_ACV));
    uint32_t gap; double worst;
    int n = sec_watch(15000, &gap, &worst);
    TEST_ASSERT_DOUBLE_WITHIN(1e-3, 0.12, app.sec_value);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(5, n);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(2700, gap);                /* 2.45 s before #61: one more RMS sum */
}

/* Count range changes over `ms`. */
static int range_changes(meas_fn_t fn, uint32_t ms)
{
    int r = app.range[fn], n = 0;
    for (uint32_t t = 0; t < ms; t++) {
        sim_board_run(&app, 1);
        if (app.range[fn] != r) { n++; r = app.range[fn]; }
    }
    return n;
}

/* AC volts, auto, an AA cell: the meter cycled 500 mV .. 750 V for good,
 * ranging on the step. It settles on the lowest range at 0 and stays. */
static void test_ac_autorange_with_a_dc_input_settles_low(void)
{
    w->dcv = 1.36;
    app_select(&app, MEAS_ACV);
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(0, range_changes(MEAS_ACV, 12000));
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_ACV]);
    TEST_ASSERT_FALSE(app.overload);
    TEST_ASSERT_DOUBLE_WITHIN(5e-5, 0.0, app.value);
}

/* Manual 500 mV -> 5 V and back with the AA: the step is never shown (the
 * meter showed overload, then 4.9 V, 1.09 V ...), 0 within ~1.5 s. */
static void test_ac_manual_range_change_with_a_dc_input(void)
{
    w->dcv = 1.36;
    app_select(&app, MEAS_ACV);
    sim_board_run(&app, 6000);
    for (int k = 0; k < 2; k++) {
        app_key(&app, k ? KEY_DOWN : KEY_UP);
        TEST_ASSERT_EQUAL_INT(1 - k, app.range[MEAS_ACV]);
        double worst = 0.0;
        for (int t = 0; t < 3000; t++) {
            sim_board_run(&app, 1);
            if (app.have && (app.overload || fabs(app.value) > worst)) worst = app.overload ? 1e9 : fabs(app.value);
        }
        TEST_ASSERT_DOUBLE_WITHIN(5e-4, 0.0, worst);
        TEST_ASSERT_DOUBLE_WITHIN(5e-5, 0.0, app.value);
    }
}

/* A real AC signal after a manual range change still reads at once: one
 * RMS sum later than before #61 (4 at 240 ms, the first 3 dropped). */
static void test_ac_range_change_without_dc_is_fast(void)
{
    w->acv = 0.3;
    app_select(&app, MEAS_ACV);
    sim_board_run(&app, 6000);
    app_key(&app, KEY_UP);                                     /* 500 mV -> 5 V */
    uint32_t t = 0;
    while (t < 3000 && !(app.have && fabs(app.value - 0.3) < 1e-3 && app.range[MEAS_ACV] == 1)) {
        sim_board_run(&app, 1);
        t++;
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(1200, t);
}

/* AC current with a DC current (the same coupling, #61): auto settles on
 * the lowest mA range at 0, and the dual's AC secondary reads 0. */
static void test_aci_with_a_dc_current(void)
{
    w->dci = 0.02;                                             /* 20 mA DC, the mA jack */
    app_select(&app, MEAS_ACI);
    sim_board_run(&app, 8000);
    TEST_ASSERT_EQUAL_INT(0, range_changes(MEAS_ACI, 12000));
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_ACI]);
    TEST_ASSERT_FALSE(app.overload);
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 0.0, app.value);

    app_select(&app, MEAS_DCI);
    sim_board_run(&app, 4000);
    TEST_ASSERT_TRUE(app_dual_on_fn(&app, MEAS_ACI));
    uint32_t gap; double worst;
    int n = sec_watch(15000, &gap, &worst);
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 0.0, worst);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(4, n);                   /* 1.7 s of DC (5 readings), 1.4 s of AC */
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(3300, gap);
}

/* B21: power on DC current. Volts alternate with the current one for
 * one, on their own range; watts big; energy and charge integrated. */
static void test_power_and_energy(void)
{
    app_key(&app, KEY_I);
    w->dci = 0.5; w->dcv = 12.0;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_DUAL);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_STRING("POWER", app.view.key_value[2]);
    app_key(&app, KEY_F3);
    TEST_ASSERT_TRUE(app.power);
    sim_board_run(&app, 15000);                               /* volts range down to 50 V ... */
    TEST_ASSERT_EQUAL_INT(3, app.pw_vrange);                  /* ... 12 V stays on 50 V */
    TEST_ASSERT_TRUE(app.pw_have);
    TEST_ASSERT_DOUBLE_WITHIN(0.03, 6.0, app.pw_w);           /* 0.5% */
    TEST_ASSERT_EQUAL_STRING("W", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("12.000 V   500.00 mA", app.view.sub);
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub, "mA"));
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub2, "Wh"));
    TEST_ASSERT_NOT_NULL(strstr(app.view.status, "POWER"));
    TEST_ASSERT_EQUAL_STRING("POW", ask("FUNC2?", 5));
    double p = 0;
    TEST_ASSERT_EQUAL_INT(1, sscanf(ask("MEAS:POW?", 5), "%lE", &p));
    TEST_ASSERT_DOUBLE_WITHIN(0.03, 6.0, p);

    /* An hour at 6 W: 6 Wh and 0.5 Ah, to 0.5%. */
    app_key(&app, KEY_F4);                                    /* CLEAR Wh */
    TEST_ASSERT_EQUAL_DOUBLE(0.0, app.pw_wh);
    sim_board_run(&app, 3600000);
    double t = app.pw_ms / 3600000.0;                         /* the time the integral covers */
    TEST_ASSERT_DOUBLE_WITHIN(0.002, 1.0, t);
    TEST_ASSERT_DOUBLE_WITHIN(0.03, 6.0, app.pw_wh);
    TEST_ASSERT_DOUBLE_WITHIN(0.0025, 0.5, app.pw_ah);
    double wh = 0;
    TEST_ASSERT_EQUAL_INT(1, sscanf(ask("MEAS:ENER?", 5), "%lE", &wh));
    TEST_ASSERT_DOUBLE_WITHIN(0.03, 6.0, wh);
    TEST_ASSERT_TRUE(strstr(app.view.sub2, "00:59:5") || strstr(app.view.sub2, "01:00:0"));   /* an hour */
    TEST_ASSERT_NOT_NULL(strstr(app.view.sub2, "Wh"));        /* 6.0000 Wh, 500.00 mAh */

    /* Current the other way (discharging, or the leads swapped): negative
     * watts, and the energy runs back down. */
    double before = app.pw_wh;
    w->dci = -0.5;
    sim_board_run(&app, 60000);
    TEST_ASSERT_TRUE(app.pw_w < -5.9);
    TEST_ASSERT_TRUE(app.pw_wh < before - 0.09);

    ask("CALC:ENER:CLE", 5);
    TEST_ASSERT_EQUAL_DOUBLE(0.0, app.pw_wh);
    TEST_ASSERT_EQUAL_DOUBLE(0.0, app.pw_ah);

    w->dcv = 3.7;                                             /* a cell: volts range down to 5 V */
    sim_board_run(&app, 15000);
    TEST_ASSERT_EQUAL_INT(2, app.pw_vrange);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, -1.85, app.pw_w);

    app_key(&app, KEY_F5);                                    /* EXIT */
    TEST_ASSERT_FALSE(app.power);
    TEST_ASSERT_FALSE(app.dual);
    ask("MEAS:POW?", 5);
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 5));
}

/* B21 on our meter (2026-11-16): PA8 is on for DC current 50 / 500 mA and
 * DC volts 50 / 500 mV; moving it opens the current path. The board pairs
 * only ranges where it stays, and acquisition must never configure a volts
 * read that moves it while current is the function, through ranging too. */
static const bool dci_pa8[6] = { 0, 0, 1, 1, 0, 0 }, dcv_pa8[6] = { 1, 1, 0, 0, 0, 0 };
static bool relay_rule(int ir, int vr)
{
    if (ir < 0 || ir > 5 || vr > 5) return false;
    return vr < 0 || dci_pa8[ir] == dcv_pa8[vr];
}
static int cur_pa8 = -1, relay_breaks;
static void (*real_configure)(meas_fn_t, int, afe_aux_t);
static void watch_configure(meas_fn_t fn, int range, afe_aux_t aux)
{
    if (fn == MEAS_DCI) cur_pa8 = dci_pa8[range];
    else if (fn == MEAS_DCV && cur_pa8 >= 0 && dcv_pa8[range] != cur_pa8) relay_breaks++;
    else if (fn != MEAS_DCV) cur_pa8 = -1;
    real_configure(fn, range, aux);
}

static void test_power_never_moves_the_current_relay(void)
{
    static app_t pa;
    static platform_t p;
    p = *sim_board_platform();
    real_configure = p.afe_configure;
    p.afe_configure = watch_configure;
    sim_board_set_vi_avail(relay_rule, false);
    app_init(&pa, &p);
    w->dci = 0.095; w->dcv = 5.0;                             /* the bench: 5 V into 52 ohms */
    app_key(&pa, KEY_I);
    sim_board_run(&pa, 3000);
    TEST_ASSERT_EQUAL_INT(3, pa.range[MEAS_DCI]);             /* 500 mA */
    TEST_ASSERT_TRUE(app_power_on(&pa));
    TEST_ASSERT_TRUE(pa.pw_vrange <= 1);                      /* 50 / 500 mV only */
    relay_breaks = 0;
    sim_board_run(&pa, 8000);
    TEST_ASSERT_EQUAL_INT(0, relay_breaks);
    TEST_ASSERT_TRUE(pa.sec_over);                            /* 5 V on 500 mV: over range, honestly */

    w->dci = 0.001;                                           /* down to 5 mA: 5 V pairs again */
    sim_board_run(&pa, 10000);
    TEST_ASSERT_EQUAL_INT(1, pa.range[MEAS_DCI]);
    TEST_ASSERT_TRUE(pa.pw_vrange >= 2);
    TEST_ASSERT_TRUE(pa.pw_have);
    TEST_ASSERT_DOUBLE_WITHIN(0.0001, 0.005, pa.pw_w);        /* 5 V x 1 mA */
    w->dci = 0.095;                                           /* and back up, through the hunt */
    sim_board_run(&pa, 10000);
    TEST_ASSERT_EQUAL_INT(3, pa.range[MEAS_DCI]);
    TEST_ASSERT_EQUAL_INT(0, relay_breaks);
    sim_board_set_vi_avail(NULL, false);
}

/* B21: a recording made in power mode holds the watts, and says so. */
static void test_power_is_recorded(void)
{
    app_key(&app, KEY_I);
    w->dci = 0.5; w->dcv = 12.0;
    sim_board_run(&app, 3000);
    TEST_ASSERT_TRUE(app_power_on(&app));
    sim_board_run(&app, 15000);
    TEST_ASSERT_TRUE(app.pw_have);
    ask("LOG:INT 1", 5);
    ask("LOG:STAR", 5);
    TEST_ASSERT_TRUE(app.log.active);
    TEST_ASSERT_FALSE(app.rec_fast);
    sim_board_run(&app, 5500);
    ask("LOG:STOP", 5);
    TEST_ASSERT_EQUAL_STRING("\"POW\"", ask("LOG:FUNC?", 5));
    TEST_ASSERT_TRUE(app.log.count >= 4);                     /* 1 s points; readings every ~0.5 s */
    float f = 0;
    TEST_ASSERT_TRUE(dlog_get(&app.log, app.log.count - 1, &f));
    TEST_ASSERT_FLOAT_WITHIN(0.03f, 6.0f, f);                 /* 12 V x 0.5 A */
    app_key(&app, KEY_RECORD);
    app_build_view(&app);
    TEST_ASSERT_EQUAL_STRING("W", app.view.unit);
    app_key(&app, KEY_RECORD);

}

/* The meter's V input upsets the current reading above ~2.15 V (on the A
 * jack ~1.09 mA/V): power mode subtracts the board's figure for the volts
 * it read, from the current shown and from the watts and totals. */
static double leak_10ma_at_12v(int irange, double volts)
{
    return irange >= 4 && volts > 11.0 ? 0.010 : 0.0;
}

static void test_power_subtracts_the_v_input_leak(void)
{
    static app_t pa;
    static platform_t p;
    p = *sim_board_platform();
    p.vi_leak = leak_10ma_at_12v;
    app_init(&pa, &p);
    w->dci = 0.510; w->dcv = 12.0; w->jack_a = 1;             /* 0.5 A true, 10 mA from the V input */
    app_key(&pa, KEY_I);
    pick_a_jack(&pa);                                         /* the A jack */
    sim_board_run(&pa, 3000);
    TEST_ASSERT_TRUE(app_power_on(&pa));
    sim_board_run(&pa, 15000);
    TEST_ASSERT_TRUE(pa.pw_have);
    TEST_ASSERT_DOUBLE_WITHIN(0.003, 6.0, pa.pw_w);           /* 12 V x 0.5 A, not 0.51 A */
    app_build_view(&pa);
    TEST_ASSERT_NOT_NULL(strstr(pa.view.sub, "0.500"));       /* the current shown: corrected too */
    w->jack_a = 0;
}

/* A board that can't alternate volts and current (the meter, until the
 * bench check): POWER isn't offered, and FUNC2 POW is refused. */
static void test_power_not_offered(void)
{
    sim_board_set_vi_avail(NULL, true);
    app_key(&app, KEY_I);
    sim_board_run(&app, 1000);
    app_key(&app, KEY_DUAL);
    sim_board_run(&app, 50);
    TEST_ASSERT_EQUAL_STRING("", app.view.key_value[2]);
    app_key(&app, KEY_F3);
    TEST_ASSERT_FALSE(app.power);
    ask("FUNC2 POW", 5);
    TEST_ASSERT_FALSE(app.power);
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 5));
    app_key(&app, KEY_V);                                     /* and not on DC volts */
    sim_board_set_vi_avail(NULL, false);
    ask("FUNC2 POW", 5);
    TEST_ASSERT_FALSE(app.power);
}

/* ---- current: two inputs ------------------------------------------------------ */

static void test_current_ranges_stay_on_one_jack(void)
{
    app_key(&app, KEY_I);                                     /* DC current, mA jack */
    TEST_ASSERT_TRUE(app.range[MEAS_DCI] < READOUT_CURRENT_A_FIRST);
    w->dci = 0.3;
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_INT(3, app.range[MEAS_DCI]);            /* 500 mA */
    READS("300.00");

    w->dci = 3.0;                                             /* too much for the mA input */
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_INT(3, app.range[MEAS_DCI]);            /* never jumps to the A jack */
    TEST_ASSERT_TRUE(app.overload);
    app_key(&app, KEY_UP);
    TEST_ASSERT_EQUAL_INT(3, app.range[MEAS_DCI]);            /* nor by hand */

    app_key(&app, KEY_F5);                                    /* MORE: the panel */
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_level);
    app_key(&app, KEY_F1);                                    /* INPUT: the modal */
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_pick);
    app_key(&app, KEY_F1);                                    /* the same key: it cycles to the A jack */
    app_key(&app, KEY_F5);                                    /* close the modal */
    app_key(&app, KEY_F5);                                    /* back to the measurement */
    TEST_ASSERT_EQUAL_UINT8(0, app.panel_level);
    TEST_ASSERT_EQUAL_INT(READOUT_CURRENT_A_FIRST, app.range[MEAS_DCI]);
    w->jack_a = 1;                                            /* and move the lead */
    sim_board_run(&app, 2000);
    READS("3.0000");
    sim_board_run(&app, 300);
    TEST_ASSERT_NOT_NULL(strstr(app.view.range, "5 A"));     /* the range says 5 A */
    w->dci = 0.2;                                             /* small current, A jack: */
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_INT(READOUT_CURRENT_A_FIRST, app.range[MEAS_DCI]);   /* stays on 5 A */
    app_key(&app, KEY_DOWN);
    TEST_ASSERT_EQUAL_INT(READOUT_CURRENT_A_FIRST, app.range[MEAS_DCI]);   /* as stock: DOWN stays */
    pick_jack(&app, 0);                                       /* back to the mA jack */
    TEST_ASSERT_EQUAL_INT(READOUT_CURRENT_A_FIRST - 1, app.range[MEAS_DCI]);
}

/* ---- recording -------------------------------------------------------------- */

static void test_record_timed_session_survives_reboot(void)
{
    w->dcv = 1.5;
    sim_board_run(&app, 1000);
    app_key(&app, KEY_RECORD);
    TEST_ASSERT_EQUAL_INT(SCREEN_RECORD, app.screen);
    app_key(&app, KEY_F3);                                     /* interval 1 s -> 2 s */
    app_key(&app, KEY_F1);                                     /* start */
    TEST_ASSERT_TRUE(app.log.active);
    sim_board_run(&app, 10100);
    TEST_ASSERT_UINT32_WITHIN(1, 6, app.log.count);            /* t = 0, 2, 4, 6, 8, 10 s */
    TEST_ASSERT_EQUAL_STRING("REC 6/10668", app.view.sub);
    TEST_ASSERT_EQUAL_STRING("2 s", app.view.key_value[2]);
    TEST_ASSERT_EQUAL_STRING("V DC", app.view.unit);
    TEST_ASSERT_TRUE(app.rec_trace.n > 0);
    float f;
    TEST_ASSERT_TRUE(dlog_get(&app.log, 3, &f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 1.5f, f);

    app_key(&app, KEY_F5);                                     /* leave: still recording */
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_STRING("REC", app.view.status);
    uint32_t n = app.log.count;
    reboot();                                                  /* power off mid-session */
    TEST_ASSERT_FALSE(app.log.active);
    TEST_ASSERT_EQUAL_UINT32(n, app.log.count);
    TEST_ASSERT_EQUAL_UINT8(MEAS_DCV, app.log.fn);
    TEST_ASSERT_EQUAL_UINT32(2000, app_rec_interval_ms[app.rec_int_idx]);   /* setting persisted too */
}

static void test_record_manual_points(void)
{
    w->dcv = 0.25;
    sim_board_run(&app, 1000);
    app_key(&app, KEY_RECORD);
    app_key(&app, KEY_F2);                                     /* manual */
    app_key(&app, KEY_F1);
    sim_board_run(&app, 5000);
    TEST_ASSERT_EQUAL_UINT32(0, app.log.count);                /* no timer */
    TEST_ASSERT_EQUAL_STRING("POINT", app.view.key_value[3]);
    for (int i = 0; i < 3; i++) app_key(&app, KEY_F4);
    TEST_ASSERT_EQUAL_UINT32(3, app.log.count);
    app_key(&app, KEY_F3);                                     /* interval fixed while recording */
    TEST_ASSERT_EQUAL_UINT32(1000, app_rec_interval_ms[app.rec_int_idx]);
}

static void test_record_stops_when_the_quantity_changes(void)
{
    sim_board_run(&app, 1000);
    TEST_ASSERT_EQUAL_INT(0, app_rec_start(&app));
    sim_board_run(&app, 2100);
    app_key(&app, KEY_I);                                      /* another function */
    TEST_ASSERT_FALSE(app.log.active);
    TEST_ASSERT_EQUAL_UINT8(MEAS_DCV, app.log.fn);             /* the data stays */

    app_key(&app, KEY_FREQ);
    w->freq = 50;
    sim_board_run(&app, 2000);
    app_rec_start(&app);
    sim_board_run(&app, 1100);
    TEST_ASSERT_TRUE(app.log.active);
    app_key(&app, KEY_FREQ);                                   /* now period: another unit */
    sim_board_run(&app, 2100);                                 /* the key restarts the gate */
    TEST_ASSERT_FALSE(app.log.active);
}

static void test_record_logs_overload_and_scpi_reads_it(void)
{
    ask("CONF:VOLT 0.5", 1500);                                /* manual 500 mV */
    ask("LOG:INT MAN", 5);
    TEST_ASSERT_EQUAL_STRING("0", ask("LOG:INT?", 5));
    w->dcv = 0.3;
    sim_board_run(&app, 1000);
    ask("LOG:STAR", 5);
    ask("LOG:TRIG", 5);
    w->dcv = 2.0;                                              /* over range */
    sim_board_run(&app, 1000);
    ask("LOG:TRIG", 5);
    ask("LOG:STOP", 5);
    TEST_ASSERT_EQUAL_STRING("2", ask("LOG:POIN?", 5));
    TEST_ASSERT_EQUAL_STRING("\"VOLT\"", ask("LOG:FUNC?", 5));
    const char *d = ask("LOG:DATA?", 5);
    double v0, v1;
    TEST_ASSERT_EQUAL_INT(2, sscanf(d, "%lE,%lE", &v0, &v1));
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 0.3, v0);
    TEST_ASSERT_EQUAL_DOUBLE(1E+9, v1);                        /* overload, as MEAS? */
    TEST_ASSERT_EQUAL_STRING("1.000000E+09", ask("LOG:DATA? 1,5", 5));
    TEST_ASSERT_EQUAL_STRING("", ask("LOG:DATA? 7", 5));
    TEST_ASSERT_EQUAL_STRING("0,\"No error\"", ask("SYST:ERR?", 5));
}

/* INT:RECord? in the shape stock V4.3.0 sends (docs/scpi.md). */
static void test_int_record_matches_stock_format(void)
{
    TEST_ASSERT_EQUAL_STRING("start:0,end", ask("int:record?", 5));
    ask("LOG:INT MAN", 5);
    w->dcv = 1.7859;
    sim_board_run(&app, 1500);
    ask("LOG:STAR", 5);
    ask("LOG:TRIG", 5);
    w->dcv = -0.0051;
    sim_board_run(&app, 1500);
    ask("LOG:TRIG", 5);
    w->dcv = 20.0;
    sim_board_run(&app, 1500);
    ask("LOG:TRIG", 5);
    TEST_ASSERT_EQUAL_STRING("start:3,DCV,1.7859,VDC,DCV,-5.100,mVDC,DCV,20.000,VDC,end",
                             ask("INT:RECord?", 5));
}

static void test_scpi_log_settings_and_errors(void)
{
    ask("LOG:INT 4", 5);                                       /* nearest offered: 5 s */
    TEST_ASSERT_EQUAL_STRING("5", ask("LOG:INT?", 5));
    TEST_ASSERT_EQUAL_STRING("10668", ask("LOG:CAP?", 5));
    TEST_ASSERT_EQUAL_STRING("\"NONE\"", ask("LOG:FUNC?", 5));
    ask("LOG:STAR", 5);
    TEST_ASSERT_EQUAL_STRING("1", ask("LOG:STAT?", 5));
    ask("LOG:INT 1", 5);                                       /* refused while recording */
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 5));
    ask("LOG:TRIG", 5);                                        /* timed mode: no manual points */
    TEST_ASSERT_EQUAL_STRING("-221,\"Settings conflict\"", ask("SYST:ERR?", 5));
    TEST_ASSERT_EQUAL_STRING("5", ask("LOG:INT?", 5));
}

static void test_record_without_storage(void)
{
    static platform_t bare;
    bare = *sim_board_platform();
    bare.log_flash = NULL;
    app_init(&app, &bare);
    TEST_ASSERT_EQUAL_INT(-1, app_rec_start(&app));
    app_key(&app, KEY_RECORD);
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_STRING("No log storage", app.view.sub);
    TEST_ASSERT_EQUAL_STRING("0", ask("LOG:CAP?", 5));
}

/* ---- power-off (B48): PA12, as stock V4.x ------------------------------------ */

static void auto_off_5_min(void)
{
    menu_goto(MI_AUTO_OFF);
    app_key(&app, KEY_RIGHT);                                     /* NEVER -> 5 min */
    app_key(&app, KEY_UTILITY);
}

static void test_power_settings_default_and_show(void)
{
    char b[24];
    menu_value(&app, MI_AUTO_OFF, b, sizeof b);   TEST_ASSERT_EQUAL_STRING("NEVER", b);
    menu_value(&app, MI_LOWBATT_OFF, b, sizeof b); TEST_ASSERT_EQUAL_STRING("ON", b);
    menu_value(&app, MI_POWER_OFF, b, sizeof b);  TEST_ASSERT_EQUAL_STRING(">", b);
    auto_off_5_min();
    menu_value(&app, MI_AUTO_OFF, b, sizeof b);   TEST_ASSERT_EQUAL_STRING("5 min", b);
    app.auto_off_idx = PWR_NAUTO - 1;
    menu_value(&app, MI_AUTO_OFF, b, sizeof b);   TEST_ASSERT_EQUAL_STRING("60 min", b);
    TEST_ASSERT_TRUE(menu_item_visible(&app, MI_AUTO_OFF));
}

static void test_auto_off_warns_then_switches_off_and_saves_first(void)
{
    auto_off_5_min();
    sim_board_run(&app, 269000);
    TEST_ASSERT_EQUAL_STRING("", app.view.notice);
    sim_board_run(&app, 2000);
    TEST_ASSERT_EQUAL_STRING("POWER OFF IN 29 s - ANY KEY KEEPS IT ON", app.view.notice);
    TEST_ASSERT_TRUE(sim_board_powered());
    sim_board_run(&app, 30000);
    TEST_ASSERT_FALSE(sim_board_powered());                       /* PA12 pulled up: off */
    TEST_ASSERT_TRUE(sim_board_power_req());
    reboot();                                                     /* the setting was saved before */
    TEST_ASSERT_EQUAL_UINT8(1, app.auto_off_idx);
    TEST_ASSERT_FALSE(sim_board_power_req());                     /* power-on: pull-down again */
}

static void test_a_key_in_the_warning_only_keeps_it_on(void)
{
    auto_off_5_min();
    sim_board_run(&app, 280000);
    TEST_ASSERT_NOT_EQUAL(0, app.view.notice[0]);
    sim_board_press(KEY_I);
    sim_board_run(&app, 300);
    TEST_ASSERT_EQUAL_INT(MEAS_DCV, app.fn);                      /* swallowed */
    TEST_ASSERT_EQUAL_STRING("", app.view.notice);
    sim_board_run(&app, 200000);
    TEST_ASSERT_TRUE(sim_board_powered());
}

static void test_a_command_keeps_it_on_and_a_recording_holds_it_off(void)
{
    auto_off_5_min();
    for (int i = 0; i < 8; i++) ask("*IDN?", 60000);              /* a program polling it */
    TEST_ASSERT_TRUE(sim_board_powered());
    ask("LOG:STAR", 5);
    sim_board_run(&app, 600000);
    TEST_ASSERT_TRUE(sim_board_powered());
    TEST_ASSERT_EQUAL_STRING("", app.view.notice);
}

static void test_dimmed_panel_wakes_for_the_warning(void)
{
    menu_goto(MI_DIM);
    app_key(&app, KEY_RIGHT);                                     /* dim after 1 min */
    auto_off_5_min();
    sim_board_run(&app, 200000);
    TEST_ASSERT_EQUAL_UINT8(APP_DIM_PCT, sim_board_backlight());
    sim_board_run(&app, 75000);
    TEST_ASSERT_EQUAL_UINT8(100, sim_board_backlight());
}

static void test_an_empty_cell_switches_off_a_flat_meter(void)
{
    sim_board_set_battery_mv(3100);
    sim_board_run(&app, 61000);
    TEST_ASSERT_EQUAL_STRING("BATTERY EMPTY - OFF IN 30 s", app.view.notice);
    sim_board_run(&app, 30000);
    TEST_ASSERT_FALSE(sim_board_powered());
}

static void test_no_cell_never_switches_off_for_the_battery(void)
{
    sim_board_set_battery_mv(150);                                /* PB0 with no cell behind it */
    sim_board_run(&app, 200000);
    TEST_ASSERT_TRUE(sim_board_powered());
    sim_board_set_battery_mv(3100);
    sim_board_set_model("XDM1041");                               /* a mains meter */
    sim_board_run(&app, 200000);
    TEST_ASSERT_TRUE(sim_board_powered());
}

/* An XDM1041 (or a board whose model can't be read) has no cell to protect:
 * its PB0 can read anything, so only a meter known to be an XDM1241 cuts. */
static void test_unknown_model_never_switches_off_for_the_battery(void)
{
    sim_board_set_model("");
    sim_board_set_battery_mv(3100);
    sim_board_run(&app, 200000);
    TEST_ASSERT_TRUE(sim_board_powered());
    TEST_ASSERT_EQUAL_STRING("", app.view.notice);
}

static void test_low_batt_row_only_on_an_xdm1241(void)
{
    TEST_ASSERT_TRUE(menu_item_visible(&app, MI_LOWBATT_OFF));
    sim_board_set_model("XDM1041");
    TEST_ASSERT_FALSE(menu_item_visible(&app, MI_LOWBATT_OFF));
    TEST_ASSERT_TRUE(menu_item_visible(&app, MI_AUTO_OFF));       /* opt-in, harmless */
    TEST_ASSERT_TRUE(menu_item_visible(&app, MI_POWER_OFF));
    sim_board_set_model("");
    TEST_ASSERT_FALSE(menu_item_visible(&app, MI_LOWBATT_OFF));
}

/* PA12 untouched unless a power-off is asked for: as 0.2.0, on any board. */
static void test_pa12_left_alone_until_asked(void)
{
    sim_board_set_model("XDM1041");
    app_init(&app, sim_board_platform());
    sim_board_run(&app, 100000);
    TEST_ASSERT_EQUAL_UINT(0, sim_board_power_calls());
}

static void test_power_off_from_the_menu_takes_two_presses(void)
{
    menu_goto(MI_POWER_OFF);
    app_key(&app, KEY_RIGHT);
    char b[24];
    menu_value(&app, MI_POWER_OFF, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Press > again", b);
    sim_board_run(&app, 100);
    TEST_ASSERT_TRUE(sim_board_powered());
    app_key(&app, KEY_RIGHT);
    sim_board_run(&app, 100);
    TEST_ASSERT_FALSE(sim_board_powered());
}

static void test_power_off_and_auto_off_over_scpi(void)
{
    ask("SYST:SETT auto_off,4", 5);
    TEST_ASSERT_EQUAL_UINT8(4, app.auto_off_idx);
    TEST_ASSERT_EQUAL_STRING("4,30 min", ask("SYST:SETT? auto_off", 5));
    ask("SYST:SETT low_batt_off,0", 5);
    TEST_ASSERT_FALSE(app.low_batt_off);
    ask("SYST:SETT power_off,1", 100);
    TEST_ASSERT_FALSE(sim_board_powered());
}

static void test_a_board_where_pa12_does_nothing_carries_on(void)
{
    sim_board_set_power_cut(false);
    ask("SYST:SETT power_off,1", 100);
    TEST_ASSERT_TRUE(sim_board_power_req());
    TEST_ASSERT_EQUAL_STRING("POWERING OFF", app.view.notice);
    sim_board_run(&app, 3200);
    TEST_ASSERT_FALSE(sim_board_power_req());                     /* let go */
    TEST_ASSERT_EQUAL_STRING("POWER-OFF DID NOT TAKE", app.view.notice);
    char b[24];
    menu_value(&app, MI_POWER_OFF, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("FAILED >", b);
    app_key(&app, KEY_I);                                         /* still a working meter */
    TEST_ASSERT_EQUAL_INT(MEAS_DCI, app.fn);
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_STRING("", app.view.notice);
    sim_board_set_battery_mv(3000);                               /* no automatic retries */
    sim_board_run(&app, 200000);
    TEST_ASSERT_FALSE(sim_board_power_req());
}

static void test_no_power_control_hides_the_rows(void)
{
    static platform_t bare;
    bare = *sim_board_platform();
    bare.power_off = NULL;
    app_init(&app, &bare);
    TEST_ASSERT_FALSE(menu_item_visible(&app, MI_AUTO_OFF));
    TEST_ASSERT_FALSE(menu_item_visible(&app, MI_LOWBATT_OFF));
    TEST_ASSERT_FALSE(menu_item_visible(&app, MI_POWER_OFF));
    sim_board_set_battery_mv(3000);
    sim_board_run(&app, 200000);
    TEST_ASSERT_EQUAL_STRING("", app.view.notice);
}

static void test_power_settings_persist_and_older_records_keep_defaults(void)
{
    app.auto_off_idx = 3;
    app.low_batt_off = false;
    uint8_t rec[SETTINGS_MAX_LEN];
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_TRUE(n >= 52);
    TEST_ASSERT_EQUAL_UINT8(3, rec[50]);
    TEST_ASSERT_EQUAL_UINT8(0, rec[51]);
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    settings_apply(&fresh, rec, 50, SETTINGS_VERSION);            /* a 0.2.1 record */
    TEST_ASSERT_EQUAL_UINT8(0, fresh.auto_off_idx);
    TEST_ASSERT_TRUE(fresh.low_batt_off);
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(3, fresh.auto_off_idx);
    TEST_ASSERT_FALSE(fresh.low_batt_off);
    rec[50] = PWR_NAUTO;                                          /* out of range: ignored */
    rec[51] = 7;
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(3, fresh.auto_off_idx);
    TEST_ASSERT_FALSE(fresh.low_batt_off);
}

/* ---- issue #71 (forum #358): AC below 1% of the range shows LOW ---------- */

/* A reading put straight into the app, for the exact floor. */
static void ac_view(meas_fn_t fn, int range, double si)
{
    app_select(&app, fn);
    app.autorange = false;
    app.range[fn] = range;
    app.have = true;
    app.overload = false;
    app.value = si;
    app_build_view(&app);
}

static void test_ac_below_floor_shows_low(void)
{
    double v;
    ac_view(MEAS_ACV, 0, 4.9e-3);                    /* 0.98% of 500 mV */
    READS("LOW");
    TEST_ASSERT_TRUE(app.view.low);
    TEST_ASSERT_EQUAL_STRING("mV AC", app.view.unit);
    TEST_ASSERT_EQUAL_INT(0, fb_text_missing("LOW", 4));   /* drawn at the unit size */
    TEST_ASSERT_TRUE(app_measurement(&app, &v));     /* SCPI, recording, SAVE: stock's 0 */
    TEST_ASSERT_EQUAL_DOUBLE(0.0, v);
    ac_view(MEAS_ACV, 0, 5.0e-3);                    /* 1.0%: the value */
    READS("5.00");
    TEST_ASSERT_FALSE(app.view.low);
    TEST_ASSERT_TRUE(app_measurement(&app, &v));
    TEST_ASSERT_EQUAL_DOUBLE(5.0e-3, v);

    ac_view(MEAS_ACV, 0, 4.9e-3);                    /* REL bypasses the floor, as before */
    app.rel = true;
    app.rel_value = 0.0;
    app_build_view(&app);
    READS("4.90");
    TEST_ASSERT_FALSE(app.view.low);
    app.rel = false;

    ac_view(MEAS_ACI, 0, 4.9e-6);                    /* AC current: 1% of 500 uA */
    READS("LOW");
    TEST_ASSERT_EQUAL_STRING("uA AC", app.view.unit);
    ac_view(MEAS_ACI, 0, 5.0e-6);
    READS("5.00");

    ac_view(MEAS_CAP, 0, 0.4e-9);                    /* capacitance keeps stock's 0 */
    TEST_ASSERT_FALSE(app.view.low);
    TEST_ASSERT_NULL(strstr(app.view.reading, "LOW"));
}

/* Dual display: LOW where the AC reading is, main or swapped below. */
static void test_ac_low_in_dual_display(void)
{
    ac_view(MEAS_ACV, 0, 1.0e-3);
    app.dual = true;
    app.dual_fn = MEAS_FREQ;
    app.sec_have = true;
    app.sec_value = 50.0;
    app_build_view(&app);
    READS("LOW");
    TEST_ASSERT_EQUAL_STRING("50.000 Hz   500 mV   FREQ", app.view.sub);
    app.dual_swapped = true;
    app_build_view(&app);
    READS("50.000");
    TEST_ASSERT_FALSE(app.view.low);
    TEST_ASSERT_EQUAL_STRING("LOW mV AC   500 mV   ACV", app.view.sub);
    app.dual = app.dual_swapped = app.sec_have = false;
}

/* On the simulated board, end to end; SCPI answers as stock did. */
static void test_ac_low_end_to_end_scpi_keeps_zero(void)
{
    ask("CONF:VOLT:AC", 5);
    w->acv = 0.004;
    sim_board_run(&app, 6000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_ACV]);
    READS("LOW");
    TEST_ASSERT_EQUAL_STRING("0.000000E+00", ask("MEAS?", 5));
    TEST_ASSERT_EQUAL_STRING("0.000000E+00", ask("MEAS1?", 5));
    TEST_ASSERT_EQUAL_STRING("000.00mVAC", ask("MEAS:SHOW?", 5));   /* the display as stock shows it */
    w->acv = 0.006;
    sim_board_run(&app, 3000);
    READS("6.00");
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 6e-3, atof(ask("MEAS?", 5)));
    TEST_ASSERT_EQUAL_STRING("006.00mVAC", ask("MEAS:SHOW?", 5));

    ask("CONF:CURR:AC", 5);
    w->acv = 0.0;
    w->aci = 4e-6;
    sim_board_run(&app, 8000);
    TEST_ASSERT_EQUAL_INT(0, app.range[MEAS_ACI]);
    READS("LOW");
    TEST_ASSERT_EQUAL_STRING("uA AC", app.view.unit);
    TEST_ASSERT_EQUAL_STRING("0.000000E+00", ask("MEAS?", 5));
    w->aci = 0.0;
}

/* STATS skips LOW readings: MIN and AVG are of readings that were shown. */
static void test_ac_low_skipped_by_stats(void)
{
    app_key(&app, KEY_V);
    TEST_ASSERT_EQUAL_INT(MEAS_ACV, app.fn);
    w->acv = 0.002;
    sim_board_run(&app, 6000);
    READS("LOW");
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_STATS, app.math);
    sim_board_run(&app, 3000);
    TEST_ASSERT_EQUAL_UINT32(0, app.st_n);
    TEST_ASSERT_EQUAL_STRING("", app.view.sub);
    w->acv = 0.1;
    sim_board_run(&app, 4000);
    TEST_ASSERT_TRUE(app.st_n > 0);
    TEST_ASSERT_TRUE(app.st_min >= 5e-3);            /* no zeros from the LOW readings */
}

/* ---- issue #70 (EEVblog #359, #361): SPEED VLO and ULO --------------------- */

static void set_speed(uint8_t code)
{
    app.rate = code;
    app_apply_prefs(&app);
}

/* Display ticks (window ends) in the next `ms`. */
static int ticks_in(uint32_t ms)
{
    int n = 0;
    uint32_t t = app.last_update;
    for (uint32_t i = 0; i < ms; i++) {
        sim_board_run(&app, 1);
        if (app.last_update != t) { n++; t = app.last_update; }
    }
    return n;
}

/* Run until the display takes its next tick (a window ends). */
static void run_to_next_tick(void)
{
    uint32_t t = app.last_update;
    for (int i = 0; i < 5000 && app.last_update == t; i++) sim_board_run(&app, 1);
}

/* Run until a reading is shown again after a restart (`have` set). */
static void run_to_reading(void)
{
    for (int i = 0; i < 5000 && !app.have; i++) sim_board_run(&app, 1);
}

static void test_slow_speeds_window_only_where_speed_applies(void)
{
    static const meas_fn_t slow[] = { MEAS_DCV, MEAS_DCI, MEAS_OHM2, MEAS_TEMP };
    static const meas_fn_t fast[] = { MEAS_CONT, MEAS_DIODE, MEAS_CAP, MEAS_FREQ };   /* AC: issue #77 */
    for (uint8_t sp = 0; sp < APP_NSPEED; sp++) {
        app.rate = sp;
        uint32_t want = sp == APP_SPEED_VLO ? 1000u : sp == APP_SPEED_ULO ? 2000u : 0u;
        for (size_t i = 0; i < sizeof slow / sizeof slow[0]; i++) {
            app.fn = slow[i];
            TEST_ASSERT_EQUAL_UINT32(want, app_window_ms(&app));
        }
        for (size_t i = 0; i < sizeof fast / sizeof fast[0]; i++) {
            app.fn = fast[i];
            TEST_ASSERT_EQUAL_UINT32(0, app_window_ms(&app));       /* their own pace */
        }
        TEST_ASSERT_EQUAL_INT(sp <= APP_SPEED_HIGH ? sp : APP_SPEED_LOW, app_ad1_rate(&app));
    }
    app.rate = APP_SPEED_ULO;
    app.fn = MEAS_DCI;
    app.power = true;                                               /* power keeps its V/I pairs */
    TEST_ASSERT_EQUAL_UINT32(0, app_window_ms(&app));
    app.power = false;
    app.fn = MEAS_DCV;
}

/* VLO and ULO convert at LOW's rate and show the mean of each window. */
static void test_vlo_and_ulo_show_each_windows_mean(void)
{
    w->dcv = 1.0;
    sim_board_run(&app, 2000);
    TEST_ASSERT_INT_WITHIN(2, 25, ticks_in(5000));                  /* LOW: the 200 ms tick */

    set_speed(APP_SPEED_VLO);
    sim_board_run(&app, 1500);
    uint32_t s0 = app.samples;
    TEST_ASSERT_INT_WITHIN(1, 5, ticks_in(5000));                   /* a reading a second */
    TEST_ASSERT_INT_WITHIN(3, 20, (int)(app.samples - s0));         /* at LOW's ~4 conversions a second */
    READS("1.0000");

    run_to_next_tick();                                             /* half a window at 1.0 V, */
    sim_board_run(&app, 500);
    w->dcv = 1.2;                                                   /* half at 1.2 V */
    run_to_next_tick();
    char msg[64];
    snprintf(msg, sizeof msg, "VLO shows %.4f", app.value);
    TEST_ASSERT_TRUE_MESSAGE(app.value > 1.03 && app.value < 1.17, msg);   /* their mean */
    run_to_next_tick();
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 1.2, app.value);

    set_speed(APP_SPEED_ULO);
    sim_board_run(&app, 2500);
    TEST_ASSERT_INT_WITHIN(1, 5, ticks_in(10000));                  /* one every two seconds */
    run_to_next_tick();
    sim_board_run(&app, 1000);
    w->dcv = 1.4;
    run_to_next_tick();
    snprintf(msg, sizeof msg, "ULO shows %.4f", app.value);
    TEST_ASSERT_TRUE_MESSAGE(app.value > 1.23 && app.value < 1.37, msg);

    /* STATS takes the shown readings: one a window */
    app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_STATS, app.math);
    sim_board_run(&app, 6100);
    TEST_ASSERT_INT_WITHIN(1, 3, (int)app.st_n);
}

/* A range change, function change, overload or REL starts a new window: the
 * first reading after one is not an average across it. */
static void test_slow_window_restarts(void)
{
    set_speed(APP_SPEED_VLO);
    w->dcv = 1.0;
    sim_board_run(&app, 3000);
    READS("1.0000");

    /* range */
    run_to_next_tick();
    sim_board_run(&app, 500);
    w->dcv = 1.2;
    app_key(&app, KEY_UP);                                          /* 50 V, manual */
    TEST_ASSERT_FALSE(app.have);
    run_to_reading();
    TEST_ASSERT_DOUBLE_WITHIN(2e-3, 1.2, app.value);

    /* function */
    w->ohm = 220.0;
    app_select(&app, MEAS_OHM2);
    run_to_reading();
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 220.0, app.value);

    /* overload on a manual range: shown within a conversion or two, and the
     * reading after it holds none of the overloaded conversions (5.6 V is
     * within 10% of 5.4 V, so the step rule would not have restarted it) */
    app_select(&app, MEAS_DCV);
    app.autorange = false;
    app.range[MEAS_DCV] = 2;                                        /* 5 V */
    w->dcv = 5.4;
    app_select(&app, MEAS_DCV);
    sim_board_run(&app, 3000);
    READS("5.4000");
    run_to_next_tick();
    sim_board_run(&app, 300);
    w->dcv = 5.6;
    uint32_t t = sim_board_millis();
    while (!app.overload && sim_board_millis() - t < 3000) sim_board_run(&app, 1);
    TEST_ASSERT_TRUE(app.overload);
    TEST_ASSERT_TRUE_MESSAGE(sim_board_millis() - t < 600, "overload waited for the window");
    sim_board_run(&app, 700);
    w->dcv = 5.4;
    t = sim_board_millis();
    while (app.overload && sim_board_millis() - t < 5000) sim_board_run(&app, 1);
    TEST_ASSERT_FALSE(app.overload);
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 5.4, app.value);

    /* REL */
    w->dcv = 1.0;
    sim_board_run(&app, 3000);
    run_to_next_tick();
    sim_board_run(&app, 500);
    app_key(&app, KEY_F1);                                          /* REL at 1.0 V */
    TEST_ASSERT_TRUE(app.rel);
    w->dcv = 1.2;
    run_to_next_tick();
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 0.2, app.value - app.rel_value);
    READS("0.2000");
}

/* Continuity, diode and the beeper keep their pace at every speed. */
static void test_slow_speeds_leave_continuity_and_diode_fast(void)
{
    for (uint8_t sp = APP_SPEED_VLO; sp <= APP_SPEED_ULO; sp++) {
        setUp();
        uint32_t worst = cont_worst_latency(sp);
        char msg[64];
        snprintf(msg, sizeof msg, "SPEED %d: beeper %u ms behind the leads", sp, (unsigned)worst);
        TEST_ASSERT_TRUE_MESSAGE(worst <= 25, msg);
        TEST_ASSERT_INT_WITHIN(2, 10, ticks_in(2000));              /* the 200 ms tick */
        app_key(&app, KEY_OHM);                                     /* diode */
        TEST_ASSERT_EQUAL_INT(MEAS_DIODE, app.fn);
        TEST_ASSERT_INT_WITHIN(2, 10, ticks_in(2000));
    }
}

static void test_f5_and_menu_step_through_five_speeds(void)
{
    /* The modal's list runs from HIGH down, and the key that opened it
     * cycles through it, round the ends. The speed in use is where the
     * list's cursor starts. */
    static const char *const cycle[] = { "VLO", "ULO", "HIGH", "MID", "LOW" };
    app_select(&app, MEAS_DCV);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_LOW, app.rate);
    app_key(&app, KEY_F5);                                        /* MORE */
    app_key(&app, KEY_F1);                                        /* SPEED: the modal */
    TEST_ASSERT_EQUAL_UINT8(1, app.panel_pick);
    for (int i = 0; i < 5; i++) {
        app_key(&app, KEY_F1);                                    /* the owner cycles */
        app_build_view(&app);
        TEST_ASSERT_EQUAL_STRING("SPEED", app.view.key_label[0]);
        TEST_ASSERT_EQUAL_STRING(cycle[i], app.view.key_value[0]);
    }
    for (int i = 0; i < 3; i++) app_key(&app, KEY_F1);            /* and round to HIGH */
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_HIGH, app.rate);
    app_key(&app, KEY_F5);                                        /* close the modal */
    app_key(&app, KEY_F5);                                        /* back out */

    char b[24];
    app_key(&app, KEY_UTILITY);
    menu_goto(MI_SPEED);
    app_key(&app, KEY_LEFT);                                        /* slower: HIGH -> MID */
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_MID, app.rate);
    menu_value(&app, MI_SPEED, b, sizeof b); TEST_ASSERT_EQUAL_STRING("MID", b);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_LOW, app.rate);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_VLO, app.rate);
    menu_value(&app, MI_SPEED, b, sizeof b); TEST_ASSERT_EQUAL_STRING("VLO", b);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_ULO, app.rate);
    menu_value(&app, MI_SPEED, b, sizeof b); TEST_ASSERT_EQUAL_STRING("ULO", b);
    app_key(&app, KEY_LEFT);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_ULO, app.rate);              /* it stays */
    for (int i = 0; i < 3; i++) app_key(&app, KEY_RIGHT);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_MID, app.rate);
    app_key(&app, KEY_UTILITY);
}

/* ---- issue #77 (EEVblog #365): SPEED in AC volts and AC current ------------ */

/* Every SPEED gives AC a window; HIGH keeps the 200 ms tick. The RMS sum
 * comes every ~240 ms, so MID is ~2 conversions, LOW ~3, VLO ~4, ULO ~8. */
static void test_ac_speed_windows(void)
{
    static const uint32_t want[APP_NSPEED] = { [APP_SPEED_LOW] = 750u, [APP_SPEED_MID] = 500u,
                                               [APP_SPEED_HIGH] = 0u, [APP_SPEED_VLO] = 1000u,
                                               [APP_SPEED_ULO] = 2000u };
    for (uint8_t sp = 0; sp < APP_NSPEED; sp++) {
        app.rate = sp;
        app.fn = MEAS_ACV;
        TEST_ASSERT_EQUAL_UINT32(want[sp], app_window_ms(&app));
        app.fn = MEAS_ACI;
        TEST_ASSERT_EQUAL_UINT32(want[sp], app_window_ms(&app));
        app.fn = MEAS_DCV;                                          /* DC: as issue #70 */
        TEST_ASSERT_EQUAL_UINT32(sp >= APP_SPEED_VLO ? want[sp] : 0u, app_window_ms(&app));
    }
}

/* Readings shown in `ms`, counted by STATS (one per reading shown). */
static int ac_shown_in(uint32_t ms)
{
    if (app.math != MATH_STATS) app_key(&app, KEY_MATH);
    TEST_ASSERT_EQUAL_INT(MATH_STATS, app.math);
    app.st_n = 0;
    sim_board_run(&app, ms);
    return (int)app.st_n;
}

/* Half a window at `a`, half at `b`: the reading shown is their mean. */
static double ac_split_window(double *in, double a, double b)
{
    *in = a;
    run_to_next_tick();
    run_to_next_tick();
    sim_board_run(&app, app_window_ms(&app) / 2u);
    *in = b;
    run_to_next_tick();
    return app.value;
}

static void ac_speeds_on(meas_fn_t fn, double *in, double x)
{
    static const int shown[APP_NSPEED] = { [APP_SPEED_LOW] = 8, [APP_SPEED_MID] = 12,
                                           [APP_SPEED_HIGH] = 25, [APP_SPEED_VLO] = 6,
                                           [APP_SPEED_ULO] = 3 };
    app_select(&app, fn);
    *in = x;
    for (uint8_t sp = 0; sp < APP_NSPEED; sp++) {
        set_speed(sp);
        sim_board_run(&app, 3000);                                  /* the coupling settles */
        int n = ac_shown_in(6000);
        char msg[64];
        snprintf(msg, sizeof msg, "fn %d SPEED %d: %d readings in 6 s", fn, sp, n);
        TEST_ASSERT_INT_WITHIN_MESSAGE(1, shown[sp], n, msg);
        TEST_ASSERT_DOUBLE_WITHIN(x * 1e-3, x, app.value);
        if (sp == APP_SPEED_HIGH) continue;                         /* one conversion a reading */
        double v = ac_split_window(in, x, 1.2 * x);
        snprintf(msg, sizeof msg, "fn %d SPEED %d shows %g", fn, sp, v);
        TEST_ASSERT_TRUE_MESSAGE(v > 1.03 * x && v < 1.17 * x, msg);   /* their mean */
        *in = x;
    }
}

static void test_ac_speed_shows_each_windows_mean(void)
{
    ac_speeds_on(MEAS_ACV, &w->acv, 1.0);
    w->acv = 0.0;
    ac_speeds_on(MEAS_ACI, &w->aci, 20e-3);
    w->aci = 0.0;
}

/* A range or function change, an overload or REL starts a new window. */
static void test_ac_window_restarts(void)
{
    set_speed(APP_SPEED_LOW);
    app_select(&app, MEAS_ACV);
    w->acv = 1.0;
    sim_board_run(&app, 4000);
    READS("1.0000");

    /* range */
    run_to_next_tick();
    sim_board_run(&app, 375);
    w->acv = 1.2;
    app_key(&app, KEY_UP);                                          /* 50 V, manual */
    TEST_ASSERT_FALSE(app.have);
    run_to_reading();
    TEST_ASSERT_DOUBLE_WITHIN(2e-3, 1.2, app.value);

    /* function */
    w->aci = 20e-3;
    app_select(&app, MEAS_ACI);
    run_to_reading();
    TEST_ASSERT_DOUBLE_WITHIN(2e-5, 20e-3, app.value);
    w->aci = 0.0;

    /* overload on a manual range: at once, and none of it in the next reading
     * (5.6 V is within 10% of 5.2 V: the step rule would not restart it) */
    app_select(&app, MEAS_ACV);
    app.autorange = false;
    app.range[MEAS_ACV] = 1;                                        /* 5 V */
    w->acv = 5.2;
    app_select(&app, MEAS_ACV);
    sim_board_run(&app, 4000);
    READS("5.2000");
    run_to_next_tick();
    sim_board_run(&app, 200);
    w->acv = 5.6;
    uint32_t t = sim_board_millis();
    while (!app.overload && sim_board_millis() - t < 3000) sim_board_run(&app, 1);
    TEST_ASSERT_TRUE(app.overload);
    TEST_ASSERT_TRUE_MESSAGE(sim_board_millis() - t < 400, "overload waited for the window");
    sim_board_run(&app, 700);
    w->acv = 5.2;
    t = sim_board_millis();
    while (app.overload && sim_board_millis() - t < 5000) sim_board_run(&app, 1);
    TEST_ASSERT_FALSE(app.overload);
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 5.2, app.value);

    /* REL */
    app.autorange = true;
    w->acv = 1.0;
    sim_board_run(&app, 4000);
    run_to_next_tick();
    sim_board_run(&app, 375);
    app_key(&app, KEY_F1);                                          /* REL at 1.0 V */
    TEST_ASSERT_TRUE(app.rel);
    w->acv = 1.2;
    run_to_next_tick();
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 0.2, app.value - app.rel_value);
    app_key(&app, KEY_F1);
    w->acv = 0.0;
}

/* AC LOW (issue #71) is decided on the reading shown: the window's mean. */
static void test_ac_low_on_the_windows_mean(void)
{
    set_speed(APP_SPEED_LOW);
    app_select(&app, MEAS_ACV);
    app.autorange = false;
    app.range[MEAS_ACV] = 0;                                        /* 500 mV: LOW under 5 mV */
    app_select(&app, MEAS_ACV);
    w->acv = 3e-3;
    sim_board_run(&app, 4000);
    READS("LOW");
    double v = ac_split_window(&w->acv, 3e-3, 12e-3);               /* 3 and 12 mV: 6-9 mV */
    TEST_ASSERT_TRUE(v > 5e-3 && v < 10e-3);
    app_build_view(&app);
    TEST_ASSERT_FALSE(app.view.low);
    v = ac_split_window(&w->acv, 0.0, 7e-3);                        /* 0 and 7 mV: under 5 mV */
    TEST_ASSERT_TRUE(v > 0.0 && v < 5e-3);
    app_build_view(&app);
    READS("LOW");
    w->acv = 0.0;
}

static void test_slow_speeds_persist_and_old_records_load(void)
{
    uint8_t rec[SETTINGS_MAX_LEN];
    app.rate = APP_SPEED_ULO;
    size_t n = settings_pack(&app, rec, sizeof rec);
    TEST_ASSERT_EQUAL_UINT8(4, rec[20]);                            /* byte 20: values appended */
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_ULO, fresh.rate);
    rec[20] = 3;
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_VLO, fresh.rate);
    for (uint8_t v = 0; v <= 2; v++) {                              /* a 0.2.2 record: LOW, MID, HIGH */
        rec[20] = v;
        settings_apply(&fresh, rec, 54, SETTINGS_VERSION);
        TEST_ASSERT_EQUAL_UINT8(v, fresh.rate);
    }
    rec[20] = APP_NSPEED;                                           /* unknown: ignored */
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(2, fresh.rate);

    /* through flash and a reboot: VLO comes back, the board at LOW's rate */
    ask("SYST:SETT speed,3", 5);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_VLO, app.rate);
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_VLO, app.rate);
    TEST_ASSERT_INT_WITHIN(2, 18, dcv_samples_in(5000));
}

/* HI-RES needs SPEED low: VLO and ULO convert at that rate, so it works there. */
static void test_hires_at_vlo_and_ulo(void)
{
    app.hires = true;
    w->dcv = 1.23456;
    for (uint8_t sp = APP_SPEED_VLO; sp <= APP_SPEED_ULO; sp++) {
        set_speed(sp);
        sim_board_run(&app, 5000);
        READS("1.23456");
        TEST_ASSERT_TRUE(app.view.hires);
    }
    set_speed(APP_SPEED_MID);
    sim_board_run(&app, 3000);
    READS("1.2346");                                                /* MID: as before */
}

/* SCPI: stock's RATE answers S at VLO and ULO; SYST:SETT reaches them. */
static void test_scpi_and_link_at_vlo_and_ulo(void)
{
    ask("SYST:SETT speed,3", 5);
    TEST_ASSERT_EQUAL_STRING("3,VLO", ask("SYST:SETT? speed", 5));
    TEST_ASSERT_EQUAL_STRING("S", ask("RATE?", 5));
    char st[256];
    link_state_text(&app, st, sizeof st);
    TEST_ASSERT_NOT_NULL(strstr(st, "rate=V;"));
    ask("SYST:SETT speed,4", 5);
    TEST_ASSERT_EQUAL_STRING("4,ULO", ask("SYST:SETT? speed", 5));
    TEST_ASSERT_EQUAL_STRING("S", ask("RATE?", 5));
    link_state_text(&app, st, sizeof st);
    TEST_ASSERT_NOT_NULL(strstr(st, "rate=U;"));
    ask("SYST:SETT speed,5", 5);
    TEST_ASSERT_EQUAL_STRING("-222,\"Data out of range\"", ask("SYST:ERR?", 5));
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_ULO, app.rate);
    char opt[96];
    setreg_options(&app, setreg_find("speed"), opt, sizeof opt);
    TEST_ASSERT_EQUAL_STRING("LOW/MID/HIGH/VLO/ULO", opt);
    ask("RATE M", 5);                                               /* stock's command still sets */
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_MID, app.rate);
    TEST_ASSERT_EQUAL_STRING("M", ask("RATE?", 5));
    ask("RATE S", 5);
    TEST_ASSERT_EQUAL_UINT8(APP_SPEED_LOW, app.rate);

    /* MEAS? is the shown reading: the window's mean, at the window's pace */
    set_speed(APP_SPEED_VLO);
    w->dcv = 2.0;
    sim_board_run(&app, 3000);
    run_to_next_tick();
    sim_board_run(&app, 500);
    w->dcv = 2.2;
    sim_board_run(&app, 200);
    TEST_ASSERT_DOUBLE_WITHIN(1e-4, 2.0, atof(ask("MEAS?", 5)));    /* mid-window: the last mean */
}

/* Recording at VLO / ULO takes the shown readings: an interval shorter than
 * the window records once a window, and the session says so. */
static void test_recording_at_slow_speeds(void)
{
    set_speed(APP_SPEED_VLO);
    w->dcv = 1.0;
    sim_board_run(&app, 2000);
    ask("LOG:INT 0.2", 5);
    ask("LOG:STAR", 5);
    TEST_ASSERT_TRUE(app.log.active);
    TEST_ASSERT_EQUAL_UINT32(1000, app.log.interval_ms);
    sim_board_run(&app, 5000);
    TEST_ASSERT_INT_WITHIN(1, 5, (int)app.log.count);
    ask("LOG:STOP", 5);
    ask("LOG:INT 2", 5);
    ask("LOG:STAR", 5);
    TEST_ASSERT_EQUAL_UINT32(2000, app.log.interval_ms);            /* longer than the window: as set */
    ask("LOG:STOP", 5);
    set_speed(APP_SPEED_ULO);
    ask("LOG:INT 1", 5);
    ask("LOG:STAR", 5);
    TEST_ASSERT_EQUAL_UINT32(2000, app.log.interval_ms);
    ask("LOG:STOP", 5);
}

/* Auto-hold counts readings in tolerance: at VLO and ULO it needs fewer of
 * them, so it still holds within seconds. The graph's span follows the pace. */
static void test_auto_hold_and_graph_span_at_slow_speeds(void)
{
    set_speed(APP_SPEED_VLO);
    app_key(&app, KEY_RUNSTOP);
    app_key(&app, KEY_RUNSTOP);                                     /* auto-hold */
    TEST_ASSERT_TRUE(app.autohold);
    w->dcv = 3.3;
    sim_board_run(&app, 4500);
    TEST_ASSERT_TRUE(app.ah_holding);
    set_speed(APP_SPEED_LOW);
    TEST_ASSERT_EQUAL_UINT32(51, app_span_seconds(&app, 0));
    set_speed(APP_SPEED_VLO);
    TEST_ASSERT_EQUAL_UINT32(256, app_span_seconds(&app, 0));
    set_speed(APP_SPEED_ULO);
    TEST_ASSERT_EQUAL_UINT32(512, app_span_seconds(&app, 0));
}

/* ---- issue #38 (EEVblog #390): the bar at every reading ------------------- */

/* At VLO the digits show each second's mean; the bar follows each
 * conversion (LOW's ~4 a second), not the window. */
static void test_bar_follows_each_sample_at_vlo(void)
{
    app.bargraph = 1;
    set_speed(APP_SPEED_VLO);
    w->dcv = 1.0;
    sim_board_run(&app, 3000);
    READS("1.0000");
    run_to_next_tick();
    w->dcv = 1.2;                                            /* within 10%: no restart */
    sim_board_run(&app, 600);
    READS("1.0000");                                         /* the digits wait for the window */
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 0.24f, app.view.bar_frac);   /* the bar does not */

    /* a ramp: count what changes */
    run_to_next_tick();
    char was[24];
    snprintf(was, sizeof was, "%s", app.view.reading);
    float fwas = app.view.bar_frac;
    int nread = 0, nbar = 0;
    uint32_t s0 = app.samples, bars0 = app.bars_sent, bands0 = app.bands_sent;
    for (int t = 0; t < 4000; t++) {
        w->dcv = 1.2 + t * 0.00005;                          /* 1.2 -> 1.4 V over 4 s */
        sim_board_run(&app, 1);
        if (strcmp(was, app.view.reading)) { nread++; snprintf(was, sizeof was, "%s", app.view.reading); }
        if (app.view.bar_frac != fwas) { nbar++; fwas = app.view.bar_frac; }
    }
    int ns = (int)(app.samples - s0);
    char m[96];
    snprintf(m, sizeof m, "samples %d, bar moves %d, readings %d", ns, nbar, nread);
    TEST_ASSERT_INT_WITHIN_MESSAGE(1, 4, nread, m);           /* one a second */
    TEST_ASSERT_TRUE_MESSAGE(nbar >= ns - 1 && ns >= 12, m);  /* one a conversion */
    TEST_ASSERT_TRUE_MESSAGE(app.bars_sent - bars0 >= (uint32_t)(nbar - nread - 1), m);
    TEST_ASSERT_TRUE_MESSAGE(app.bands_sent - bands0 < (uint32_t)(nread + 1) * 16u, m);   /* no full frame a sample */
    panel_matches_draw("bar drawn on its own");
}

/* At HIGH the conversions (~16 a second) outrun the 200 ms display tick:
 * the bar takes each one. */
static void test_bar_follows_each_sample_at_high(void)
{
    app.bargraph = 1;
    set_speed(APP_SPEED_HIGH);
    w->dcv = 1.0;
    sim_board_run(&app, 2000);
    float fwas = app.view.bar_frac;
    int nbar = 0;
    uint32_t s0 = app.samples, u0 = app.last_update;
    int ticks = 0;
    for (int t = 0; t < 2000; t++) {
        w->dcv = 1.0 + t * 0.0001;
        sim_board_run(&app, 1);
        if (app.view.bar_frac != fwas) { nbar++; fwas = app.view.bar_frac; }
        if (app.last_update != u0) { ticks++; u0 = app.last_update; }
    }
    int ns = (int)(app.samples - s0);
    char m[96];
    snprintf(m, sizeof m, "samples %d, bar moves %d, ticks %d", ns, nbar, ticks);
    TEST_ASSERT_TRUE_MESSAGE(ns > ticks + 5, m);
    TEST_ASSERT_TRUE_MESSAGE(nbar > ticks + 5, m);
    panel_matches_draw("bar at HIGH");
}

/* HOLD keeps the bar running while the digits hold. */
static void test_bar_runs_in_hold(void)
{
    app.bargraph = 1;
    set_speed(APP_SPEED_VLO);
    w->dcv = 2.0;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_RUNSTOP);                              /* Hold */
    TEST_ASSERT_TRUE(app.hold);
    sim_board_run(&app, 300);
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 0.4f, app.view.bar_frac);
    char r[24];
    snprintf(r, sizeof r, "%s", app.view.reading);
    w->dcv = 2.2;
    sim_board_run(&app, 3000);
    READS(r);
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 0.44f, app.view.bar_frac);
    app_key(&app, KEY_RUNSTOP);                              /* Auto-hold */
    app_key(&app, KEY_RUNSTOP);                              /* Run */
    TEST_ASSERT_FALSE(app.hold);
    sim_board_run(&app, 600);
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 0.44f, app.view.bar_frac);
}

/* The bar follows each sample on the range shown; an overloaded sample is
 * the full bar in the warning colour; REL subtracts as the digits do. */
static void test_bar_sample_over_and_rel(void)
{
    app.bargraph = 1;
    set_speed(APP_SPEED_VLO);
    app.autorange = false;
    app.range[MEAS_DCV] = 2;
    app_select(&app, MEAS_DCV);
    w->dcv = 1.0;
    sim_board_run(&app, 3000);
    app_key(&app, KEY_F1);                                   /* REL */
    run_to_next_tick();
    w->dcv = 1.5;
    sim_board_run(&app, 600);
    TEST_ASSERT_FLOAT_WITHIN(0.002f, 0.1f, app.view.bar_frac);    /* 0.5 V over REL's 1 V */
    TEST_ASSERT_EQUAL_INT(UI_BAR_SIGNED, app.view.bar_mode);
    app_key(&app, KEY_F1);                                   /* REL off */
    w->dcv = 6.0;                                             /* overload on the manual 5 V range */
    sim_board_run(&app, 600);
    TEST_ASSERT_TRUE(app.view.bar_frac > 1.0f);
}

/* Settings byte 29 holds 0 off, 1 on (full width), 2 centre; a record from
 * before (0/1) loads as it was. SYST:SETT bargraph takes 0..2. */
static void test_bar_setting_persists_and_scpi(void)
{
    uint8_t rec[SETTINGS_MAX_LEN];
    for (uint8_t v = 0; v <= 2; v++) {
        app.bargraph = v;
        size_t n = settings_pack(&app, rec, sizeof rec);
        TEST_ASSERT_EQUAL_UINT8(v, rec[29]);
        app_t fresh;
        app_init(&fresh, sim_board_platform());
        fresh.bargraph = (uint8_t)(2 - v);
        settings_apply(&fresh, rec, n, SETTINGS_VERSION);
        TEST_ASSERT_EQUAL_UINT8(v, fresh.bargraph);
    }
    app.bargraph = 1;
    size_t n = settings_pack(&app, rec, sizeof rec);
    app_t fresh;
    app_init(&fresh, sim_board_platform());
    settings_apply(&fresh, rec, 54, SETTINGS_VERSION);         /* a 0.2.3 record holding 1: ON */
    TEST_ASSERT_EQUAL_UINT8(1, fresh.bargraph);
    rec[29] = 3;                                               /* unknown: ignored */
    settings_apply(&fresh, rec, n, SETTINGS_VERSION);
    TEST_ASSERT_EQUAL_UINT8(1, fresh.bargraph);

    ask("SYST:SETT bargraph,2", 5);
    TEST_ASSERT_EQUAL_UINT8(2, app.bargraph);
    TEST_ASSERT_EQUAL_STRING("2,CENTRE", ask("SYST:SETT? bargraph", 5));
    ask("SYST:SETT bargraph,3", 5);
    TEST_ASSERT_EQUAL_STRING("-222,\"Data out of range\"", ask("SYST:ERR?", 5));
    TEST_ASSERT_EQUAL_UINT8(2, app.bargraph);
    ask("SYST:SETT bargraph,1", 5);
    TEST_ASSERT_EQUAL_STRING("1,ON", ask("SYST:SETT? bargraph", 5));
    const sr_def_t *d = setreg_find("bargraph");
    TEST_ASSERT_EQUAL_INT(SR_ENUM, d->type);
    char opt[48];
    setreg_options(&app, d, opt, sizeof opt);
    TEST_ASSERT_EQUAL_STRING("OFF/ON/CENTRE", opt);

    /* through flash and a reboot */
    ask("SYST:SETT bargraph,2", 5);
    sim_board_run(&app, 4000);
    reboot();
    TEST_ASSERT_EQUAL_UINT8(APP_BAR_CENTRE, app.bargraph);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_overload_limits_from_manual);
    RUN_TEST(test_value_resolution);
    RUN_TEST(test_value_matches_pow);
    RUN_TEST(test_units_and_labels);
    RUN_TEST(test_autorange_rules);
    RUN_TEST(test_autorange_ac_down_allows_the_low_floor);
    RUN_TEST(test_bus_model_round_trips_through_driver);
    RUN_TEST(test_band_render_matches_full_render);
    RUN_TEST(test_only_changed_bands_are_sent);
    RUN_TEST(test_digit_change_sends_only_its_cells);
    RUN_TEST(test_hires_digit_change_sends_only_its_cells);
    RUN_TEST(test_dcv_reading);
    RUN_TEST(test_dcv_autoranges_down_and_up);
    RUN_TEST(test_dcv_manual_range_overload);
    RUN_TEST(test_acv_and_dbm);
    RUN_TEST(test_current);
    RUN_TEST(test_resistance_continuity_diode);
    RUN_TEST(test_cold_junction_refresh_adapts);
    RUN_TEST(test_diode_threshold_setting);
    RUN_TEST(test_auto_hold);
    RUN_TEST(test_auto_hold_red_when_lifted_at_the_beep);
    RUN_TEST(test_auto_hold_waver_is_not_a_new_hold);
    RUN_TEST(test_auto_hold_capacitance);
    RUN_TEST(test_bar_graph);
    RUN_TEST(test_beep_tone_control);
    RUN_TEST(test_continuity_beeps_promptly_while_drawing);
    RUN_TEST(test_continuity_beeps_promptly_with_the_bar);
    RUN_TEST(test_reading_changes_without_tearing_through_digits);
    RUN_TEST(test_reading_column_is_drawn_within_one_blit);
    RUN_TEST(test_reading_strips_go_back_to_back);
    RUN_TEST(test_continuity_beeps_promptly_during_the_reading_strips);
    RUN_TEST(test_keys_are_scanned_while_the_reading_is_drawn);
    RUN_TEST(test_pt100_lead_correction);
    RUN_TEST(test_ten_amp_duty_warning);
    RUN_TEST(test_cold_junction_offset);
    RUN_TEST(test_ac_band_flag);
    RUN_TEST(test_pt1000);
    RUN_TEST(test_rolling_recording);
    RUN_TEST(test_browse_recording);
    RUN_TEST(test_histogram_view);
    RUN_TEST(test_user_calibration);
    RUN_TEST(test_user_calibration_over_old_log_data);
    RUN_TEST(test_board_range_limits);
    RUN_TEST(test_board_aci_low_ranges);
    RUN_TEST(test_board_function_limits);
    RUN_TEST(test_failed_pin_check_measures_nothing);
    RUN_TEST(test_no_reading_lost_to_the_intf_race);
    RUN_TEST(test_the_interrupt_line_fails_and_recovers);
    RUN_TEST(test_the_interrupt_line_is_trusted_within_seconds);
    RUN_TEST(test_a_change_does_not_poll_the_chip);
    RUN_TEST(test_a_slow_count_keeps_the_trust_in_the_line);
    RUN_TEST(test_the_interrupt_line_shows_the_functions_flag);
    RUN_TEST(test_speed_sets_the_conversion_rate);
    RUN_TEST(test_mini_views_under_the_reading);
    RUN_TEST(test_clock_calendar);
    RUN_TEST(test_calibration_page);
    RUN_TEST(test_fast_recording);
    RUN_TEST(test_fast_recording_on_the_record_screen);
    RUN_TEST(test_record_plot_drawn_in_pieces);
    RUN_TEST(test_continuity_keeps_the_short_queue);
    RUN_TEST(test_record_settings_greyed_while_recording);
    RUN_TEST(test_capacitance_is_counted_quietly);
    RUN_TEST(test_capacitance_with_a_stuck_interrupt_line);
    RUN_TEST(test_capacitance_with_a_lost_flag);
    RUN_TEST(test_capacitance_with_a_lost_flag_after_volts);
    RUN_TEST(test_capacitance_charge_slope);
    RUN_TEST(test_capacitance_charge_with_a_change_in_it);
    RUN_TEST(test_capacitance_exchanged_while_5mf_charges);
    RUN_TEST(test_capacitance_leaky_part_still_reads);
    RUN_TEST(test_capacitance_leaky_part_with_a_point_missing);
    RUN_TEST(test_capacitance_charges_that_bend_alike);
    RUN_TEST(test_capacitance_unsteady_part_still_reads);
    RUN_TEST(test_capacitance_short_shows_at_once);
    RUN_TEST(test_capacitance_large_part_is_not_delayed);
    RUN_TEST(test_capacitance_slightly_leaky_part_is_not_delayed);
    RUN_TEST(test_capacitance_small_change_in_a_charge);
    RUN_TEST(test_capacitance_bent_charge_is_forgotten);
    RUN_TEST(test_capacitance_charge_slope_on_both_clocks);
    RUN_TEST(test_capacitance_autorange_fast);
    RUN_TEST(test_capacitance_over_range_by_the_comparator);
    RUN_TEST(test_capacitance_no_looks_at_a_known_part);
    RUN_TEST(test_capacitance_exchanged_without_a_gap);
    RUN_TEST(test_capacitance_exchanged_on_the_same_range);
    RUN_TEST(test_capacitance_first_count_longer_than_the_counter);
    RUN_TEST(test_capacitance_limits_stay);
    RUN_TEST(test_capacitance_no_early_looks_with_longer_limits);
    RUN_TEST(test_capacitance_first_look_at_once);
    RUN_TEST(test_capacitance_no_look_after_a_count);
    RUN_TEST(test_capacitance_of_the_leads_is_no_part);
    RUN_TEST(test_capacitance_short_in_a_count_shows_nothing);
    RUN_TEST(test_capacitance_slower_oscillator_settles);
    RUN_TEST(test_capacitance_parts_in_a_row);
    RUN_TEST(test_capacitance_touched_shows_no_mixed_value);
    RUN_TEST(test_hold_freezes_ranging);
    RUN_TEST(test_hold_power_keeps_ranging);
    RUN_TEST(test_clock_and_recording_timestamps);
    RUN_TEST(test_hunt_overshoot_goes_back_up_one);
    RUN_TEST(test_autorange_guard_waits_after_an_overload);
    RUN_TEST(test_autorange_guard_needs_two_low_samples);
    RUN_TEST(test_autorange_guard_lets_go);
    RUN_TEST(test_autorange_guard_never_stalls);
    RUN_TEST(test_autorange_ac_no_hunt_at_0v6);
    RUN_TEST(test_autorange_guard_doubles_on_a_hunt);
    RUN_TEST(test_diag_range_query);
    RUN_TEST(test_ac_waits_for_rms);
    RUN_TEST(test_every_unit_renders_in_the_unit_font);
    RUN_TEST(test_capacitance_and_frequency);
    RUN_TEST(test_frequency_on_a_4m9_clock);
    RUN_TEST(test_temperature);
    RUN_TEST(test_rel_hold_stats);
    RUN_TEST(test_rel_difference_on_its_range);
    RUN_TEST(test_rel_difference_show_pads_as_displayed);
    RUN_TEST(test_reading_field_holds_eight_characters);
    RUN_TEST(test_rel_difference_keeps_the_input_format_while_it_fits);
    RUN_TEST(test_rel_difference_at_the_fit_limit_does_not_flip);
    RUN_TEST(test_stats_line_keeps_its_width);
    RUN_TEST(test_noise_is_averaged);
    RUN_TEST(test_sim_noise_is_normal);
    RUN_TEST(test_settings_survive_a_reboot);
    RUN_TEST(test_saves_are_debounced);
    RUN_TEST(test_power_cut_during_save_keeps_old_settings);
    RUN_TEST(test_fresh_board_boots_defaults);
    RUN_TEST(test_scpi_identity_and_errors);
    RUN_TEST(test_setreg_names_unique_and_cover_menu);
    RUN_TEST(test_setreg_set_backlight_persists);
    RUN_TEST(test_setreg_enum_cycle_theme);
    RUN_TEST(test_bench_theme_appended_and_persists);
    RUN_TEST(test_theme_list_append_only_studio_last);
    RUN_TEST(test_theme_phosphor_appended_and_kept);
    RUN_TEST(test_setreg_out_of_range_rejected);
    RUN_TEST(test_setreg_readonly_rejected);
    RUN_TEST(test_scpi_setting_list_parses);
    RUN_TEST(test_settings_len_47_and_old_46_record_defaults_wifi_on);
    RUN_TEST(test_settings_click_volume_round_trip);
    RUN_TEST(test_settings_old_record_keeps_click_default);
    RUN_TEST(test_menu_click_volume_steps);
    RUN_TEST(test_setreg_click_volume);
    RUN_TEST(test_f5_opens_more_and_the_speed_row_steps);
    RUN_TEST(test_f5_shortcut_in_frequency);
    RUN_TEST(test_f5_keeps_its_own_jobs);
    RUN_TEST(test_f5_shortcut_in_temperature);
    RUN_TEST(test_f5_beeper_and_theme);
    RUN_TEST(test_f5_is_more_and_the_saved_screen_saves);
    RUN_TEST(test_saved_mixed_units_in_one_list);
    RUN_TEST(test_saved_scpi);
    RUN_TEST(test_saved_temperature_and_frequency_save_too);
    RUN_TEST(test_saved_screen_keys);
    RUN_TEST(test_saved_overload_and_full);
    RUN_TEST(test_saved_without_storage);
    RUN_TEST(test_f5_off_does_nothing);
    RUN_TEST(test_settings_f5_round_trip_and_old_record);
    RUN_TEST(test_menu_and_setreg_f5_key);
    RUN_TEST(test_serial_show_menu);
    RUN_TEST(test_serial_show_setreg_and_record);
    RUN_TEST(test_digits_option);
    RUN_TEST(test_hires_extra_digit);
    RUN_TEST(test_hires_digit_drawn_dim);
    RUN_TEST(test_hires_setting);
    RUN_TEST(test_menu_hides_wifi_without_link);
    RUN_TEST(test_menu_shows_wifi_after_link);
    RUN_TEST(test_setreg_wifi_still_by_name);
    RUN_TEST(test_wifi_qr_bitmap_received);
    RUN_TEST(test_wifi_page_shows_setup_credentials);
    RUN_TEST(test_wifi_page_setup_key_increments_request);
    RUN_TEST(test_link_off_by_default_no_records);
    RUN_TEST(test_link_on_streams_R_with_increasing_seq);
    RUN_TEST(test_link_D_record_matches_view);
    RUN_TEST(test_link_D_record_says_low);
    RUN_TEST(test_link_S_record_on_function_change_and_on_menu_change);
    RUN_TEST(test_state_query_matches_S);
    RUN_TEST(test_key_injection_hold);
    RUN_TEST(test_link_wifi_stored);
    RUN_TEST(test_link_forces_115200_and_restores);
    RUN_TEST(test_link_suppresses_terminal_echo);
    RUN_TEST(test_link_state_repeats_as_keepalive);
    RUN_TEST(test_link_mark_closes_every_query);
    RUN_TEST(test_scpi_measure_formats);
    RUN_TEST(test_scpi_functions_and_func_query);
    RUN_TEST(test_scpi_rate_rel_stats_remote);
    RUN_TEST(test_scpi_dbm);
    RUN_TEST(test_scpi_matches_stock_v430);
    RUN_TEST(test_unchanged_frame_is_not_composed);
    RUN_TEST(test_panel_stays_current_through_every_screen);
    RUN_TEST(test_no_screen_uses_a_sixth_softkey);
    RUN_TEST(test_key_click);
    RUN_TEST(test_click_returns_to_the_continuity_tone);
    RUN_TEST(test_menu_edits_preferences);
    RUN_TEST(test_menu_function_key_closes_and_acts);
    RUN_TEST(test_menu_threshold_steps_and_snaps);
    RUN_TEST(test_menu_defaults_need_two_presses);
    RUN_TEST(test_menu_information_rows);
    RUN_TEST(test_battery_gauge_setting);
    RUN_TEST(test_baud_from_menu);
    RUN_TEST(test_backlight_dims_and_first_key_only_wakes);
    RUN_TEST(test_graph_softkeys);
    RUN_TEST(test_new_preferences_persist_and_old_records_load);
    RUN_TEST(test_current_ranges_stay_on_one_jack);
    RUN_TEST(test_dual_display);
    RUN_TEST(test_dual_display_rules);
    RUN_TEST(test_dual_dc_and_ac_of_one_input);
    RUN_TEST(test_dual_ac_of_a_dc_input_reads_zero);
    RUN_TEST(test_dual_ac_without_dc_keeps_its_pace);
    RUN_TEST(test_ac_autorange_with_a_dc_input_settles_low);
    RUN_TEST(test_ac_manual_range_change_with_a_dc_input);
    RUN_TEST(test_ac_range_change_without_dc_is_fast);
    RUN_TEST(test_aci_with_a_dc_current);
    RUN_TEST(test_power_and_energy);
    RUN_TEST(test_power_not_offered);
    RUN_TEST(test_power_never_moves_the_current_relay);
    RUN_TEST(test_power_is_recorded);
    RUN_TEST(test_power_subtracts_the_v_input_leak);
    RUN_TEST(test_record_timed_session_survives_reboot);
    RUN_TEST(test_record_manual_points);
    RUN_TEST(test_record_stops_when_the_quantity_changes);
    RUN_TEST(test_record_logs_overload_and_scpi_reads_it);
    RUN_TEST(test_scpi_log_settings_and_errors);
    RUN_TEST(test_record_without_storage);
    RUN_TEST(test_int_record_matches_stock_format);
    RUN_TEST(test_power_settings_default_and_show);
    RUN_TEST(test_auto_off_warns_then_switches_off_and_saves_first);
    RUN_TEST(test_a_key_in_the_warning_only_keeps_it_on);
    RUN_TEST(test_a_command_keeps_it_on_and_a_recording_holds_it_off);
    RUN_TEST(test_dimmed_panel_wakes_for_the_warning);
    RUN_TEST(test_an_empty_cell_switches_off_a_flat_meter);
    RUN_TEST(test_no_cell_never_switches_off_for_the_battery);
    RUN_TEST(test_unknown_model_never_switches_off_for_the_battery);
    RUN_TEST(test_low_batt_row_only_on_an_xdm1241);
    RUN_TEST(test_pa12_left_alone_until_asked);
    RUN_TEST(test_power_off_from_the_menu_takes_two_presses);
    RUN_TEST(test_power_off_and_auto_off_over_scpi);
    RUN_TEST(test_a_board_where_pa12_does_nothing_carries_on);
    RUN_TEST(test_no_power_control_hides_the_rows);
    RUN_TEST(test_power_settings_persist_and_older_records_keep_defaults);
    RUN_TEST(test_ac_below_floor_shows_low);
    RUN_TEST(test_ac_low_in_dual_display);
    RUN_TEST(test_ac_low_end_to_end_scpi_keeps_zero);
    RUN_TEST(test_ac_low_skipped_by_stats);
    RUN_TEST(test_slow_speeds_window_only_where_speed_applies);
    RUN_TEST(test_vlo_and_ulo_show_each_windows_mean);
    RUN_TEST(test_slow_window_restarts);
    RUN_TEST(test_slow_speeds_leave_continuity_and_diode_fast);
    RUN_TEST(test_f5_and_menu_step_through_five_speeds);
    RUN_TEST(test_slow_speeds_persist_and_old_records_load);
    RUN_TEST(test_ac_speed_windows);
    RUN_TEST(test_ac_speed_shows_each_windows_mean);
    RUN_TEST(test_ac_window_restarts);
    RUN_TEST(test_ac_low_on_the_windows_mean);
    RUN_TEST(test_hires_at_vlo_and_ulo);
    RUN_TEST(test_scpi_and_link_at_vlo_and_ulo);
    RUN_TEST(test_recording_at_slow_speeds);
    RUN_TEST(test_auto_hold_and_graph_span_at_slow_speeds);
    RUN_TEST(test_math_key_cycles_stats_dbm_db);
    RUN_TEST(test_dbm_and_db_in_the_big_digits);
    RUN_TEST(test_dbm_in_dc_volts);
    RUN_TEST(test_db_overload_and_no_reading);
    RUN_TEST(test_db_reference_from_the_menu);
    RUN_TEST(test_db_reference_persists_and_old_records_load);
    RUN_TEST(test_db_scpi_agrees_with_the_keys);
    RUN_TEST(test_db_saved_recorded_and_graphed);
    RUN_TEST(test_link_D_record_in_db);
    RUN_TEST(test_rel_in_dbm_reads_0db_then_6db);
    RUN_TEST(test_rel_in_db_leaves_the_db_reference);
    RUN_TEST(test_rel_in_db_over_scpi);
    RUN_TEST(test_math_change_clears_rel_across_db);
    RUN_TEST(test_bar_follows_each_sample_at_vlo);
    RUN_TEST(test_bar_follows_each_sample_at_high);
    RUN_TEST(test_bar_runs_in_hold);
    RUN_TEST(test_bar_sample_over_and_rel);
    RUN_TEST(test_bar_setting_persists_and_scpi);
    RUN_TEST(test_an_old_record_is_carried_over_at_boot);
    RUN_TEST(test_settings_function_slots_round_trip);
    return UNITY_END();
}
