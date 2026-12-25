/* lib/scpi: the parser on its own, with a recording handler table. */
#include <unity.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scpi.h"

static scpi_t s;
static char out[256];
static char last_cmd[32];
static scpi_call_t last;
static char args[SCPI_MAX_ARGS][32];

static void wr(void *ctx, const char *t, size_t n)
{
    (void)ctx;
    strncat(out, t, n);
}

static void rec(scpi_t *sc, const scpi_call_t *c, const char *name)
{
    (void)sc;
    snprintf(last_cmd, sizeof last_cmd, "%s", name);
    last = *c;
    for (int i = 0; i < c->argc; i++) {
        snprintf(args[i], sizeof args[i], "%s", c->argv[i]);
        last.argv[i] = args[i];
    }
}
#define H(n) static void h_##n(scpi_t *sc, const scpi_call_t *c) { rec(sc, c, #n); }
H(idn) H(vdc) H(vac) H(meas) H(rate)

static const scpi_cmd_t cmds[] = {
    { "*IDN", h_idn },
    { "CONFigure:VOLTage[:DC]", h_vdc },
    { "CONFigure:VOLTage:AC", h_vac },
    { "MEASure[:SHOW]", h_meas },
    { "RATE", h_rate },
};

void setUp(void)
{
    scpi_init(&s, cmds, 5, NULL, wr);
    out[0] = 0;
    last_cmd[0] = 0;
    memset(&last, 0, sizeof last);
}
void tearDown(void) {}

static void run(const char *line)
{
    last_cmd[0] = 0;
    scpi_input(&s, line, strlen(line));
}

static void test_short_and_long_forms(void)
{
    const char *forms[] = { "CONF:VOLT\n", "configure:voltage\n", "Conf:Volt:DC\n",
                            ":CONFIGURE:VOLTAGE:DC\n" };
    for (size_t i = 0; i < 4; i++) { run(forms[i]); TEST_ASSERT_EQUAL_STRING("vdc", last_cmd); }
    run("CONF:VOLT:AC\n");
    TEST_ASSERT_EQUAL_STRING("vac", last_cmd);
    run("CONFI:VOLT\n");                       /* neither short nor long */
    TEST_ASSERT_EQUAL_STRING("", last_cmd);
    TEST_ASSERT_EQUAL_INT(SCPI_E_HEADER, scpi_error_pop(&s));
}

static void test_query_suffix_and_params(void)
{
    run("MEAS2?\n");
    TEST_ASSERT_EQUAL_STRING("meas", last_cmd);
    TEST_ASSERT_TRUE(last.query);
    TEST_ASSERT_EQUAL_INT(2, last.suffix);
    run("MEAS?\n");
    TEST_ASSERT_EQUAL_INT(-1, last.suffix);
    run("CONF:VOLT 5, \"AUTO\" \r\n");
    TEST_ASSERT_FALSE(last.query);
    TEST_ASSERT_EQUAL_INT(2, last.argc);
    TEST_ASSERT_EQUAL_STRING("5", last.argv[0]);
    TEST_ASSERT_EQUAL_STRING("AUTO", last.argv[1]);
    run("*idn?\n");
    TEST_ASSERT_EQUAL_STRING("idn", last_cmd);
}

static void test_semicolons_and_partial_lines(void)
{
    run("RATE F;CONF:VOLT:AC");
    TEST_ASSERT_EQUAL_STRING("", last_cmd);    /* nothing until the newline */
    run("\n");
    TEST_ASSERT_EQUAL_STRING("vac", last_cmd);
}

/* B45: terminal mode: CR ends a line, typing is echoed, backspace edits. */
static void test_terminal_mode(void)
{
    s.terminal = true;
    out[0] = 0;
    run("RATE X\bF\r");
    TEST_ASSERT_EQUAL_STRING("rate", last_cmd);
    TEST_ASSERT_EQUAL_STRING("F", last.argv[0]);
    TEST_ASSERT_EQUAL_STRING("RATE X\b \bF\r\n", out);
    last_cmd[0] = 0;
    run("\n");                                     /* the LF of a CRLF: nothing */
    TEST_ASSERT_EQUAL_STRING("", last_cmd);
    s.terminal = false;
}

static void test_overlong_line_is_an_error(void)
{
    char big[SCPI_LINE_MAX + 20];
    memset(big, 'A', sizeof big - 2);
    big[sizeof big - 2] = '\n';
    big[sizeof big - 1] = 0;
    run(big);
    TEST_ASSERT_EQUAL_INT(SCPI_E_COMMAND, scpi_error_pop(&s));
    run("RATE S\n");                           /* and recovers */
    TEST_ASSERT_EQUAL_STRING("rate", last_cmd);
}

static void test_error_queue_and_helpers(void)
{
    TEST_ASSERT_EQUAL_INT(0, scpi_error_pop(&s));
    for (int i = 0; i < SCPI_ERRQ + 3; i++) scpi_error(&s, SCPI_E_PARAM);
    for (int i = 0; i < SCPI_ERRQ - 1; i++) TEST_ASSERT_EQUAL_INT(SCPI_E_PARAM, scpi_error_pop(&s));
    TEST_ASSERT_EQUAL_INT(-350, scpi_error_pop(&s));       /* overflow marker */
    bool b;
    TEST_ASSERT_TRUE(scpi_parse_bool("on", &b) && b);
    TEST_ASSERT_TRUE(scpi_parse_bool("0", &b) && !b);
    TEST_ASSERT_FALSE(scpi_parse_bool("maybe", &b));
    double v;
    TEST_ASSERT_TRUE(scpi_parse_number("500E-3", &v));
    TEST_ASSERT_EQUAL_DOUBLE(0.5, v);
    TEST_ASSERT_FALSE(scpi_parse_number("5V", &v));
    scpi_reply(&s, "hello");
    TEST_ASSERT_EQUAL_STRING("hello\r\n", out);        /* stock's line ending */
}

/* Link (B42): Wi-Fi names may hold commas and quotes; SYST:LINK:WIFI has
 * seven arguments and runs past 128 characters. */
static void test_quoted_params_keep_commas_and_escapes(void)
{
    run("RATE \"a,b\",\"say \"\"hi\"\"\",3,4,5,6,7\n");
    TEST_ASSERT_EQUAL_STRING("rate", last_cmd);
    TEST_ASSERT_EQUAL_INT(7, last.argc);
    TEST_ASSERT_EQUAL_STRING("a,b", last.argv[0]);
    TEST_ASSERT_EQUAL_STRING("say \"hi\"", last.argv[1]);
    TEST_ASSERT_EQUAL_STRING("7", last.argv[6]);
}

static void test_line_of_200_chars_is_accepted(void)
{
    char line[220];
    int n = snprintf(line, sizeof line, "RATE \"");
    while (n < 200) line[n++] = 'x';
    snprintf(line + n, sizeof line - (size_t)n, "\"\n");
    run(line);
    TEST_ASSERT_EQUAL_STRING("rate", last_cmd);
    TEST_ASSERT_EQUAL_INT(1, last.argc);
    TEST_ASSERT_EQUAL_INT(0, scpi_error_pop(&s));          /* not "too long" */
}

/* The parser replaces strtod() in the image (4 KB of newlib). It must agree
 * with strtod() on what it accepts and on the value it returns. */
static void test_parse_number_agrees_with_strtod(void)
{
    static const char *args[] = {
        "0", "1", "-1", "+1", "2.5", "-2.5", "0.001", "500E-3", "5e3", "5E+3",
        "1.5e-3", "-1.5E+3", "1000", "123456789", "0.000001", "3.14159265",
        " 2.5 ", "\t-0.5", "1e0", "1e-0", "6.02214076e23", "0.1", "0.2", "0.3",
        "12.3456789", "99999.99999", "1e-300", "1e300",
        /* 20 digits and more: Python prints 1.0/300 like this */
        "0.0033333333333333335", "0.0006666666666666666", "2.50000000000000000000",
        "0.000000000000000000005", "12345678901234567890123", "12345678901234567890.5e-3",
    };
    double v;
    for (unsigned i = 0; i < sizeof args / sizeof args[0]; i++) {
        char *end;
        double want = strtod(args[i], &end);
        TEST_ASSERT_TRUE(scpi_parse_number(args[i], &v));
        /* The table of powers of ten rounds differently: a part in 10^12 is
         * plenty for an argument (the meter's ranges are far coarser, and a
         * lost digit would show up at 10^-6). */
        double rel = want != 0.0 ? (v - want) / want : (v - want);
        if (rel < 0) rel = -rel;
        TEST_ASSERT_TRUE(rel < 1e-12);
    }

    /* What strtod() takes and this must not: a trailing unit, two numbers,
     * an exponent with no digits, a lone sign. */
    static const char *bad[] = { "5V", "2 5", "1e", "1e+", "-", "+", ".", "1.2.3", "abc", "" };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_FALSE(scpi_parse_number(bad[i], &v));
    }

    /* INF and NAN, as SCPI writes them. */
    TEST_ASSERT_TRUE(scpi_parse_number("INF", &v) && v > 1e300);
    TEST_ASSERT_TRUE(scpi_parse_number("-inf", &v) && v < -1e300);
    TEST_ASSERT_TRUE(scpi_parse_number("nan", &v) && v != v);
    TEST_ASSERT_FALSE(scpi_parse_number("info", &v));

    /* A spread of random arguments, against strtod(). */
    unsigned seed = 12345;
    for (int i = 0; i < 2000; i++) {
        seed = seed * 1103515245u + 12345u;
        unsigned r = seed >> 8;
        char b[40];
        int n = snprintf(b, sizeof b, "%s%u.%u%s%d",
                         (r & 1) ? "-" : "", (r >> 1) % 100000u, (r >> 7) % 1000000u,
                         (r & 4) ? "E" : "e", (int)((r >> 11) % 21) - 10);
        char *end;
        double want = strtod(b, &end);
        TEST_ASSERT_TRUE(scpi_parse_number(b, &v));
        double rel = want != 0.0 ? (v - want) / want : (v - want);
        if (rel < 0) rel = -rel;
        TEST_ASSERT_TRUE(rel < 1e-12);
        (void)n;
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_short_and_long_forms);
    RUN_TEST(test_query_suffix_and_params);
    RUN_TEST(test_semicolons_and_partial_lines);
    RUN_TEST(test_terminal_mode);
    RUN_TEST(test_overlong_line_is_an_error);
    RUN_TEST(test_error_queue_and_helpers);
    RUN_TEST(test_parse_number_agrees_with_strtod);
    RUN_TEST(test_quoted_params_keep_commas_and_escapes);
    RUN_TEST(test_line_of_200_chars_is_accepted);
    return UNITY_END();
}
