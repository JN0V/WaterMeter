// Host test of the flow's edges and of its stop, as the board keeps its
// pulses: FlowPulses, flowPulseCounted(), flowForgetIfStopped() and
// flowOf() in WaterMeterLogic.h, with the loop's clock run forward.
// Run: pio test -e native
#include <unity.h>
#include <stdint.h>
#include <stdio.h>
#include "WaterMeterLogic.h"

void setUp() {}
void tearDown() {}

// The board holds the count at 2: the only count it passes once flowing.
static void test_exactly_two_pulses_read_8_litres_per_minute() {
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 8.0f,
        computeFlowLitersPerMinute(1.0f, 2, 10000, 17500, 19500));
}

// The 10 minutes held from below: at exactly 600 000 ms the flow still
// reads 0.1 L/min; just over, 0.
static void test_flow_at_600000_ms_reads_0_1() {
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.1f,
        computeFlowLitersPerMinute(1.0f, 2, 10000, 17500, 17500 + 600000));
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.0f,
        computeFlowLitersPerMinute(1.0f, 2, 10000, 17500, 17500 + 600001));
}

// The pulses are kept as the board keeps them, and read 8.0 L/min.
static void test_kept_pulses_read_8_litres_per_minute() {
    FlowPulses p = {0, 0, 0};
    flowPulseCounted(p, 10000);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.0f, flowOf(p, 1.0f, 12000));
    flowPulseCounted(p, 17500);
    flowForgetIfStopped(p, 19500);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 8.0f, flowOf(p, 1.0f, 19500));
    flowForgetIfStopped(p, 17500 + 600000);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.1f, flowOf(p, 1.0f, 17500 + 600000));
}

// Two pulses, then no water and no restart: once 0, the flow stays 0 past
// the millisecond counter's return to the last pulse's value (49.7 days),
// twice. The loop is run every 10 s, as the flow is published.
static void test_stopped_flow_stays_0_across_the_clock_wrap() {
    FlowPulses p = {0, 0, 0};
    const uint32_t last = 17500;
    flowPulseCounted(p, 10000);
    flowPulseCounted(p, last);
    const uint64_t end = (uint64_t)last + 2ull * 4294967296ull + 1200000ull;
    for (uint64_t t = last; t <= end; t += 10000) {
        const uint32_t now = (uint32_t)t;
        flowForgetIfStopped(p, now);
        const float f = flowOf(p, 1.0f, now);
        if (t - last > 600000) {
            if (f != 0.0f) {
                char msg[96];
                snprintf(msg, sizeof msg, "flow %.2f L/min at %llu ms after the last pulse",
                         (double)f, (unsigned long long)(t - last));
                TEST_FAIL_MESSAGE(msg);
            }
        }
    }
    // Exactly where the counter comes back to the last pulse + 2 s.
    const uint32_t back = (uint32_t)(last + 2000u);  // 2^32 ms later, same value
    flowForgetIfStopped(p, back);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.0f, flowOf(p, 1.0f, back));
}

// After such a stop the flow reads 0 until two new pulses have come.
static void test_after_a_stop_two_new_pulses_are_needed() {
    FlowPulses p = {0, 0, 0};
    flowPulseCounted(p, 10000);
    flowPulseCounted(p, 17500);
    flowForgetIfStopped(p, 17500 + 600001);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.0f, flowOf(p, 1.0f, 17500 + 600001));
    // One new pulse: still 0, though 5 s after it the old one would give 0.1.
    const uint32_t first = 17500 + 700000;
    flowPulseCounted(p, first);
    flowForgetIfStopped(p, first + 5000);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.0f, flowOf(p, 1.0f, first + 5000));
    // A second: 7 500 ms after the first, 8.0 L/min.
    flowPulseCounted(p, first + 7500);
    flowForgetIfStopped(p, first + 9500);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 8.0f, flowOf(p, 1.0f, first + 9500));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_exactly_two_pulses_read_8_litres_per_minute);
    RUN_TEST(test_flow_at_600000_ms_reads_0_1);
    RUN_TEST(test_kept_pulses_read_8_litres_per_minute);
    RUN_TEST(test_stopped_flow_stays_0_across_the_clock_wrap);
    RUN_TEST(test_after_a_stop_two_new_pulses_are_needed);
    return UNITY_END();
}
