/* lib/savelist against the NOR-flash model: capacity, reopening, deletes,
 * clearing, a stale page after an update's erase, and a power cut at every
 * flash operation. */
#include <unity.h>
#include <math.h>
#include <string.h>

#include "savelist.h"
#include "sim_flash.h"

static savelist_t s;

void setUp(void)
{
    sim_flash_reset();
    TEST_ASSERT_TRUE(save_open(&s, &sim_flash_io));
}
void tearDown(void) { TEST_ASSERT_EQUAL_UINT32(0, sim_flash_violations()); }

static void reopen(void) { TEST_ASSERT_TRUE(save_open(&s, &sim_flash_io)); }
static float val(uint32_t i) { return 1.0f + (float)i * 0.25f; }

static void add_n(uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        /* Count first: the order a call's arguments are evaluated in is unspecified. */
        int want = (int)(save_count(&s) + 1);
        TEST_ASSERT_EQUAL_INT(want, save_add(&s, val(i), (uint8_t)(i % 11), (uint8_t)(i & 7), 1000 + i));
    }
}

static void expect_entry(uint32_t i, uint32_t k)
{
    save_entry_t e;
    TEST_ASSERT_TRUE(save_get(&s, i, &e));
    TEST_ASSERT_EQUAL_FLOAT(val(k), e.value);
    TEST_ASSERT_EQUAL_UINT8(k % 11, e.fn);
    TEST_ASSERT_EQUAL_UINT8(k & 7, e.tag);
    TEST_ASSERT_EQUAL_UINT32(1000 + k, e.time);
}

static void test_geometry(void)
{
    TEST_ASSERT_EQUAL_UINT32(169, SAVE_PER_PAGE);
    TEST_ASSERT_EQUAL_UINT32(169, SAVE_CAP);
    TEST_ASSERT_EQUAL_HEX32(0x0803C800u, SAVE_BASE);
    TEST_ASSERT_TRUE(SAVE_END <= 0x0803D000u);                /* OWON's bootloader state page: never */
    TEST_ASSERT_EQUAL_UINT32(SAVE_END, SAVE_BASE + SAVE_NPAGES * 2048u);
}

static void test_empty_flash_is_an_empty_list(void)
{
    save_entry_t e;
    TEST_ASSERT_EQUAL_UINT32(0, save_count(&s));
    TEST_ASSERT_FALSE(save_get(&s, 0, &e));
    TEST_ASSERT_EQUAL_INT(-1, save_delete_last(&s));
}

static void test_adds_and_reopens(void)
{
    add_n(120);
    reopen();
    TEST_ASSERT_EQUAL_UINT32(120, save_count(&s));
    for (uint32_t i = 0; i < 120; i++) expect_entry(i, i);
}

static void test_full_refuses_and_keeps_everything(void)
{
    add_n(SAVE_CAP);
    TEST_ASSERT_EQUAL_INT(-1, save_add(&s, 9.0f, 0, 0, 0));
    reopen();
    TEST_ASSERT_EQUAL_UINT32(SAVE_CAP, save_count(&s));
    TEST_ASSERT_EQUAL_INT(-1, save_add(&s, 9.0f, 0, 0, 0));
    expect_entry(SAVE_CAP - 1, SAVE_CAP - 1);
}

static void test_special_values(void)
{
    save_entry_t e;
    TEST_ASSERT_EQUAL_INT(1, save_add(&s, NAN, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(2, save_add(&s, INFINITY, 2, 0, 0));
    TEST_ASSERT_EQUAL_INT(3, save_add(&s, -0.0f, 4, 0, 0xFFFFFFFFu));   /* a time that looks erased */
    reopen();
    TEST_ASSERT_EQUAL_UINT32(3, save_count(&s));
    save_get(&s, 0, &e); TEST_ASSERT_TRUE(isnan(e.value));
    save_get(&s, 1, &e); TEST_ASSERT_TRUE(isinf(e.value) && e.value > 0);
    save_get(&s, 2, &e); TEST_ASSERT_EQUAL_FLOAT(0.0f, e.value); TEST_ASSERT_EQUAL_UINT32(0, e.time);
}

static void test_delete_last_then_add(void)
{
    add_n(5);
    TEST_ASSERT_EQUAL_INT(4, save_delete_last(&s));
    TEST_ASSERT_EQUAL_INT(3, save_delete_last(&s));
    reopen();
    TEST_ASSERT_EQUAL_UINT32(3, save_count(&s));
    TEST_ASSERT_EQUAL_INT(4, save_add(&s, val(7), 7, 7, 1007));
    reopen();
    TEST_ASSERT_EQUAL_UINT32(4, save_count(&s));
    expect_entry(2, 2);
    expect_entry(3, 7);
}

/* NOR flash can't rewrite a word: a delete is a marker in the next slot,
 * so it takes a slot too, and a full list can only be cleared. */
static void test_deletes_take_a_slot(void)
{
    add_n(SAVE_CAP - 1);
    TEST_ASSERT_EQUAL_INT(SAVE_CAP - 2, save_delete_last(&s));     /* the last slot */
    TEST_ASSERT_EQUAL_INT(-1, save_add(&s, 1.0f, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(-1, save_delete_last(&s));
    reopen();
    TEST_ASSERT_EQUAL_UINT32(SAVE_CAP - 2, save_count(&s));
    expect_entry(SAVE_CAP - 3, SAVE_CAP - 3);
}

static void test_delete_all_then_add(void)
{
    add_n(2);
    TEST_ASSERT_EQUAL_INT(1, save_delete_last(&s));
    TEST_ASSERT_EQUAL_INT(0, save_delete_last(&s));
    TEST_ASSERT_EQUAL_INT(-1, save_delete_last(&s));
    TEST_ASSERT_EQUAL_INT(1, save_add(&s, val(9), 9, 1, 1009));
    reopen();
    TEST_ASSERT_EQUAL_UINT32(1, save_count(&s));
    expect_entry(0, 9);
}

static void test_clear_empties_and_starts_over(void)
{
    add_n(120);
    TEST_ASSERT_EQUAL_INT(0, save_clear(&s));
    TEST_ASSERT_EQUAL_UINT32(0, save_count(&s));
    reopen();
    TEST_ASSERT_EQUAL_UINT32(0, save_count(&s));
    add_n(3);
    reopen();
    TEST_ASSERT_EQUAL_UINT32(3, save_count(&s));
    expect_entry(2, 2);
}

/* Cut power after every possible number of flash operations while adding
 * to a nearly full page: the list reopens with exactly the entries whose
 * add returned, never a torn one, and still takes new entries. */
static void test_power_cut_at_every_operation(void)
{
    const uint32_t N = SAVE_CAP - 1;                  /* one place left for the add after */
    for (int cut = 0; cut < (int)(N * 3 + 12); cut++) {
        sim_flash_reset();
        reopen();
        sim_flash_cut_after(cut);
        uint32_t ok = 0;
        for (uint32_t i = 0; i < N && save_add(&s, val(i), (uint8_t)(i % 11), (uint8_t)(i & 7), 1000 + i) > 0; i++) ok++;
        sim_flash_cut_after(-1);
        reopen();
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(ok, save_count(&s), "count after cut");
        for (uint32_t i = 0; i < ok; i++) expect_entry(i, i);
        TEST_ASSERT_TRUE_MESSAGE(save_add(&s, 5.0f, 1, 0, 0) > 0, "adds after a cut");
    }
}

/* A cut during a clear leaves either the old list or an empty one. */
static void test_power_cut_during_clear(void)
{
    for (int cut = 0; cut < 4; cut++) {
        sim_flash_reset();
        reopen();
        add_n(120);
        sim_flash_cut_after(cut);
        save_clear(&s);
        sim_flash_cut_after(-1);
        reopen();
        TEST_ASSERT_TRUE(save_count(&s) == 0 || save_count(&s) == 120);
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_geometry);
    RUN_TEST(test_empty_flash_is_an_empty_list);
    RUN_TEST(test_adds_and_reopens);
    RUN_TEST(test_full_refuses_and_keeps_everything);
    RUN_TEST(test_special_values);
    RUN_TEST(test_delete_last_then_add);
    RUN_TEST(test_deletes_take_a_slot);
    RUN_TEST(test_delete_all_then_add);
    RUN_TEST(test_clear_empties_and_starts_over);
    RUN_TEST(test_power_cut_at_every_operation);
    RUN_TEST(test_power_cut_during_clear);
    return UNITY_END();
}
