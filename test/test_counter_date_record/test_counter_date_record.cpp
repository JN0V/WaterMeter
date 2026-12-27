// Host test of when decideCounterResets() records the clock's date as the
// date the counters are counted for (the `record` half of its answer,
// which the acceptance suite test_counter_resets does not check).
// Run: pio test -e native
#include <unity.h>
#include "WaterMeterLogic.h"

void setUp() {}
void tearDown() {}

// A clock not set yet (before 2020) records no date, whatever is saved.
static void test_unset_clock_records_no_date() {
    TEST_ASSERT_FALSE(decideCounterResets(2026, 359, 1970, 0).record);
    TEST_ASSERT_FALSE(decideCounterResets(2026, 359, 2019, 364).record);
    TEST_ASSERT_FALSE(decideCounterResets(-1, -1, 1970, 0).record);
}

// No saved date: the first set clock's date is recorded, nothing restarts.
static void test_first_set_clock_records_date() {
    CounterResets r = decideCounterResets(-1, -1, 2026, 359);
    TEST_ASSERT_TRUE(r.record);
    TEST_ASSERT_FALSE(r.daily);
    TEST_ASSERT_FALSE(r.yearly);
}

// Same date: nothing to record. A reset records the new date.
static void test_reset_records_date_same_date_does_not() {
    TEST_ASSERT_FALSE(decideCounterResets(2026, 359, 2026, 359).record);
    TEST_ASSERT_TRUE(decideCounterResets(2026, 359, 2026, 360).record);
    TEST_ASSERT_TRUE(decideCounterResets(2026, 364, 2027, 0).record);
}

// 2020 itself is a set clock.
static void test_year_2020_is_a_set_clock() {
    CounterResets r = decideCounterResets(2020, 0, 2020, 1);
    TEST_ASSERT_TRUE(r.record);
    TEST_ASSERT_TRUE(r.daily);
    TEST_ASSERT_FALSE(r.yearly);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_unset_clock_records_no_date);
    RUN_TEST(test_first_set_clock_records_date);
    RUN_TEST(test_reset_records_date_same_date_does_not);
    RUN_TEST(test_year_2020_is_a_set_clock);
    return UNITY_END();
}
