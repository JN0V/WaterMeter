// Host test of the decision of which counters restart (daily, yearly),
// from the date the counters were counted for and the clock's date.
// Run: pio test -e native
//
// Dates are given as a full year (2026) and a day of the year counted
// from 0, as struct tm's tm_yday: 26 December 2026 is day 359,
// 27 December 360, 31 December 364, 1 January 0.
// A saved date that is absent is year -1, day -1 (what getInt returns
// for the missing keys counter_year / counter_day).
//
// The decision is reached through decideCounterResets() in
// WaterMeterLogic.h. Until the header declares it, this suite still
// builds: the helper below reports each counter as -1 ("no decision"),
// so every test fails on its own check of which counters restart.
#include <unity.h>
#include <type_traits>
#include "WaterMeterLogic.h"

void setUp() {}
void tearDown() {}

static const int DEC_26 = 359;
static const int DEC_27 = 360;
static const int DEC_31 = 364;
static const int JAN_1 = 0;

// What the decision says for each counter: 1 restarts, 0 keeps its
// value, -1 the header gives no decision.
struct Outcome {
    int daily;
    int yearly;
};

template <typename...> struct MakeVoid { typedef void type; };

template <typename T, typename = void>
struct HasDecision : std::false_type {};

template <typename T>
struct HasDecision<T, typename MakeVoid<decltype(
    decideCounterResets(T(0), T(0), T(0), T(0)))>::type>
    : std::true_type {};

template <typename T>
static Outcome decideWith(std::true_type, T sy, T sd, T cy, T cd) {
    auto r = decideCounterResets(sy, sd, cy, cd);
    Outcome o = {r.daily ? 1 : 0, r.yearly ? 1 : 0};
    return o;
}

template <typename T>
static Outcome decideWith(std::false_type, T, T, T, T) {
    Outcome o = {-1, -1};
    return o;
}

static Outcome decide(int savedYear, int savedDay, int clockYear, int clockDay) {
    return decideWith<int>(HasDecision<int>(), savedYear, savedDay, clockYear, clockDay);
}

// Power cut, same day.
// Given counters counted for 26 December 2026 (saved date 2026, day 359)
// When the meter restarts and its clock is set to 26 December 2026
// Then both counters keep their value: neither daily nor yearly restarts.
// Clauses: daily kept -> daily == 0; yearly kept -> yearly == 0;
// the saved date is the one of the counters -> passed as saved date.
// Cheapest cheat: "never reset anything" (caught by Midnight / New year).
static void test_power_cut_same_day_keeps_both_counters() {
    Outcome r = decide(2026, DEC_26, 2026, DEC_26);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.daily, "daily counter must keep its value (-1: no decision)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.yearly, "yearly counter must keep its value (-1: no decision)");
}

// Clock not set yet.
// Given counters counted for 26 December 2026
// When the meter has restarted and its clock still reads a year before
// 2020 (1970 day 0, how an ESP32 clock starts; and 2019, last day)
// Then no counter is reset.
// Clauses: daily not reset, yearly not reset, for any year before 2020
// -> both 0 for 1970 and 2019.
// Cheapest cheat: "never reset" (caught by Midnight / New year).
static void test_clock_not_set_yet_resets_no_counter() {
    Outcome r = decide(2026, DEC_26, 1970, 0);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.daily, "1970 clock: daily must not reset (-1: no decision)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.yearly, "1970 clock: yearly must not reset (-1: no decision)");

    r = decide(2026, DEC_26, 2019, 364);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.daily, "2019 clock: daily must not reset (-1: no decision)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.yearly, "2019 clock: yearly must not reset (-1: no decision)");
}

// Midnight.
// Given counters counted for 26 December 2026
// When the clock passes to 27 December 2026
// Then the daily counter restarts at 0 and the yearly one keeps its value.
// Clauses: daily restarts -> daily == 1; yearly kept -> yearly == 0.
// Cheapest cheat: "reset both on any change" (caught by yearly == 0).
static void test_midnight_restarts_daily_only() {
    Outcome r = decide(2026, DEC_26, 2026, DEC_27);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, r.daily, "daily counter must restart (-1: no decision)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.yearly, "yearly counter must keep its value (-1: no decision)");
}

// New year.
// Given counters counted for 31 December 2026
// When the clock passes to 1 January 2027
// Then both counters restart at 0.
// Clauses: daily restarts -> daily == 1; yearly restarts -> yearly == 1.
// Cheapest cheat: "reset daily on day change only" (caught by yearly).
static void test_new_year_restarts_both_counters() {
    Outcome r = decide(2026, DEC_31, 2027, JAN_1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, r.daily, "daily counter must restart (-1: no decision)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, r.yearly, "yearly counter must restart (-1: no decision)");
}

// Off over midnight.
// Given counters counted for 26 December 2026 and a meter without power
// until 27 December (the saved date is all that survives the cut)
// When its clock is set, to 27 December 2026
// Then the daily counter restarts at 0 and the yearly one keeps its value.
// Clauses: daily restarts -> daily == 1; yearly kept -> yearly == 0.
// The decision gets only the saved date, not a date seen in memory before.
static void test_off_over_midnight_restarts_daily_only() {
    Outcome r = decide(2026, DEC_26, 2026, DEC_27);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, r.daily, "daily counter must restart (-1: no decision)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.yearly, "yearly counter must keep its value (-1: no decision)");
}

// First start after the update.
// Given counters saved by today's firmware, with no date beside them
// (saved year -1, day -1)
// When the clock is first set (26 December 2026)
// Then no counter is reset.
// Clauses: daily not reset, yearly not reset -> both 0.
// Cheapest cheat: "absent date counts as a different date" (caught here).
static void test_first_start_after_update_resets_no_counter() {
    Outcome r = decide(-1, -1, 2026, DEC_26);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.daily, "daily counter must keep its value (-1: no decision)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.yearly, "yearly counter must keep its value (-1: no decision)");
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_power_cut_same_day_keeps_both_counters);
    RUN_TEST(test_clock_not_set_yet_resets_no_counter);
    RUN_TEST(test_midnight_restarts_daily_only);
    RUN_TEST(test_new_year_restarts_both_counters);
    RUN_TEST(test_off_over_midnight_restarts_daily_only);
    RUN_TEST(test_first_start_after_update_resets_no_counter);
    return UNITY_END();
}
