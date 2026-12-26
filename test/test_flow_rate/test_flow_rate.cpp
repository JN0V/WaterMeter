// Host test of the flow in litres per minute, worked out from the litres
// per pulse, the pulses counted since the start, the times of the last
// two counted pulses and the time now (milliseconds, uint32_t).
// Run: pio test -e native
//
// The figure comes from computeFlowLitersPerMinute() in WaterMeterLogic.h:
//   litres per pulse x 60 000 / the longer of (last - previous) and
//   (now - last); 0 under two pulses, or when the last pulse is more
//   than 600 000 ms old.
// Until the header declares it, this suite still builds: the helper
// below returns -1 ("no figure"), so every test fails on its own check
// of the flow.
#include <unity.h>
#include <stdint.h>
#include <type_traits>
#include "WaterMeterLogic.h"

void setUp() {}
void tearDown() {}

template <typename...> struct MakeVoid { typedef void type; };

template <typename T, typename = void>
struct HasFlow : std::false_type {};

template <typename T>
struct HasFlow<T, typename MakeVoid<decltype(
    computeFlowLitersPerMinute(1.0f, T(0), T(0), T(0), T(0)))>::type>
    : std::true_type {};

template <typename T>
static float flowWith(std::true_type, float lpp, T pulses, T previous, T last, T now) {
    return static_cast<float>(computeFlowLitersPerMinute(lpp, pulses, previous, last, now));
}

template <typename T>
static float flowWith(std::false_type, float, T, T, T, T) {
    return -1.0f;
}

// The flow for litres per pulse, pulses counted since the start, and the
// times of the pulse before the last, the last pulse, and now.
static float flow(float litersPerPulse, uint32_t pulses,
                  uint32_t previousPulseMs, uint32_t lastPulseMs, uint32_t nowMs) {
    return flowWith<uint32_t>(HasFlow<uint32_t>(), litersPerPulse, pulses,
                              previousPulseMs, lastPulseMs, nowMs);
}

// Steady flow.
// Given 1 litre per pulse and the last two pulses 7 500 ms apart
// When the last pulse came 2 000 ms ago
// Then the flow reads 8.0 L/min.
// Clauses: 1 L/pulse -> lpp 1; 7 500 ms apart -> previous 10 000, last
// 17 500; 2 000 ms ago -> now 19 500; the interval between pulses wins
// (longer than 2 000) -> 8.0, not 30.0; value -> 8.0 within 0.01.
// Cheapest cheat: "use now - last" (gives 30.0, caught).
static void test_steady_flow_reads_8_litres_per_minute() {
    float r = flow(1.0f, 5, 10000, 17500, 19500);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.01f, 8.0f, r, "flow, L/min (-1: no flow function)");
}

// Slowing down.
// Given the same two pulses (1 L/pulse, 7 500 ms apart)
// When the last pulse came 30 000 ms ago
// Then the flow reads 2.0 L/min.
// Clauses: the wait since the last pulse wins when longer -> 2.0, not 8.0.
// Cheapest cheat: "use last - previous only" (gives 8.0, caught).
static void test_slowing_down_reads_2_litres_per_minute() {
    float r = flow(1.0f, 5, 10000, 17500, 47500);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.01f, 2.0f, r, "flow, L/min (-1: no flow function)");
}

// Stopped.
// Given the same two pulses
// When the last pulse came more than 600 000 ms ago
// Then the flow reads 0.
// Clauses: just over the bound (600 001 ms, where the formula would give
// about 0.1) -> 0; well over it (1 000 000 ms) -> 0.
// Cheapest cheat: "formula only" (gives about 0.1 and 0.06, caught).
static void test_stopped_reads_0() {
    float r = flow(1.0f, 5, 10000, 17500, 17500 + 600001);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, 0.0f, r, "600 001 ms after the last pulse (-1: no flow function)");
    r = flow(1.0f, 5, 10000, 17500, 17500 + 1000000);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, 0.0f, r, "1 000 000 ms after the last pulse (-1: no flow function)");
}

// Just started.
// Given a single pulse counted since the start
// When the flow is read
// Then it reads 0.
// Clauses: one pulse -> pulses 1, with times that would otherwise give a
// flow (previous 0, last 1 000, now 3 000: the formula gives 30.0) -> 0.
// Cheapest cheat: "formula only" (gives 30.0, caught).
static void test_just_started_reads_0() {
    float r = flow(1.0f, 1, 0, 1000, 3000);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, 0.0f, r, "flow after one pulse (-1: no flow function)");
}

// Another meter.
// Given 10 litres per pulse and the last two pulses 60 000 ms apart
// When the last pulse came 1 000 ms ago
// Then the flow reads 10.0 L/min.
// Clauses: litres per pulse used -> 10.0, not 1.0; interval 60 000 wins.
// Cheapest cheat: "assume 1 L/pulse" (gives 1.0, caught).
static void test_another_meter_reads_10_litres_per_minute() {
    float r = flow(10.0f, 5, 100000, 160000, 161000);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.01f, 10.0f, r, "flow, L/min (-1: no flow function)");
}

// Clock wrap.
// Given two pulses 7 500 ms apart on either side of the millisecond
// counter's return to 0 (previous 5 000 ms before the wrap, last 2 500
// ms after it)
// When the flow is read 2 000 ms later
// Then it reads 8.0 L/min.
// Clauses: subtraction as uint32_t -> 7 500, so 8.0; a signed or 64-bit
// subtraction gives a huge or negative interval and not 8.0.
// Cheapest cheat: "subtract as 64-bit" (gives 30.0 or 0, caught).
static void test_clock_wrap_reads_8_litres_per_minute() {
    uint32_t previous = static_cast<uint32_t>(0xFFFFFFFFu - 5000u + 1u);  // 5 000 ms before 0
    float r = flow(1.0f, 5, previous, 2500, 4500);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.01f, 8.0f, r, "flow across the wrap, L/min (-1: no flow function)");
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_steady_flow_reads_8_litres_per_minute);
    RUN_TEST(test_slowing_down_reads_2_litres_per_minute);
    RUN_TEST(test_stopped_reads_0);
    RUN_TEST(test_just_started_reads_0);
    RUN_TEST(test_another_meter_reads_10_litres_per_minute);
    RUN_TEST(test_clock_wrap_reads_8_litres_per_minute);
    return UNITY_END();
}
