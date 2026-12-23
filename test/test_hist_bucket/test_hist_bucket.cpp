// Host test of the histogram buckets `water_diag` prints.
// Run: pio test -e native
//
// One suite = one folder test/test_<name>/ holding one .cpp with its own
// main(). A .cpp put straight in test/ is compiled into every suite.
#include <unity.h>
#include "WaterMeterLogic.h"

void setUp() {}
void tearDown() {}

// Buckets: [0-100], [100-200], [200-300], [300-500], [500-1000], [>1000] ms.
static void test_each_bucket_starts_at_its_lower_bound() {
    TEST_ASSERT_EQUAL_UINT8(0, getHistBucket(0));
    TEST_ASSERT_EQUAL_UINT8(1, getHistBucket(100));
    TEST_ASSERT_EQUAL_UINT8(2, getHistBucket(200));
    TEST_ASSERT_EQUAL_UINT8(3, getHistBucket(300));
    TEST_ASSERT_EQUAL_UINT8(4, getHistBucket(500));
    TEST_ASSERT_EQUAL_UINT8(5, getHistBucket(1000));
}

static void test_each_bucket_ends_one_ms_before_the_next() {
    TEST_ASSERT_EQUAL_UINT8(0, getHistBucket(99));
    TEST_ASSERT_EQUAL_UINT8(1, getHistBucket(199));
    TEST_ASSERT_EQUAL_UINT8(2, getHistBucket(299));
    TEST_ASSERT_EQUAL_UINT8(3, getHistBucket(499));
    TEST_ASSERT_EQUAL_UINT8(4, getHistBucket(999));
}

// The default stability threshold is 250 ms (pulseHighStableMs in
// WaterMeterConfig.h): a pulse accepted just above it is in 200-300.
static void test_a_pulse_just_past_the_default_threshold_is_in_200_300() {
    TEST_ASSERT_EQUAL_UINT8(2, getHistBucket(251));
}

static void test_a_very_long_high_time_stays_in_the_last_bucket() {
    TEST_ASSERT_EQUAL_UINT8(5, getHistBucket(4294967295UL));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_each_bucket_starts_at_its_lower_bound);
    RUN_TEST(test_each_bucket_ends_one_ms_before_the_next);
    RUN_TEST(test_a_pulse_just_past_the_default_threshold_is_in_200_300);
    RUN_TEST(test_a_very_long_high_time_stays_in_the_last_bucket);
    return UNITY_END();
}
