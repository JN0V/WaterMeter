// Host test of src/WaterMeterComponent.cpp itself through a power cut: the
// component runs in a DomoticsCore Core, with the Storage component on
// DomoticsCore's RAM storage kept through a restart (as flash is), a clock
// the test sets, and an NTP component that is up.
// Run: pio test -e native
//
// The decision of which counters restart has its own tests
// (test_counter_resets); these hold the component that applies it: that it
// reads the saved date at start, writes it beside the counters, and gives
// the decision the full year (tm_year + 1900).
//
// A power cut: the storage stops keeping what is written (nothing is saved
// once the power is gone), then the Core and its components are dropped.
// At the restart the clock is not set yet (1970, until NTP syncs it), as on
// the board: the component must neither date nor wipe the counters on it.
#include <unity.h>
#include <stdlib.h>
#include <time.h>
#include <memory>
#include <DomoticsCore/Core.h>
#include <DomoticsCore/Storage.h>
#include "WaterMeterComponent.h"

using namespace DomoticsCore;
using namespace DomoticsCore::Components;

// ---------------------------------------------------------------------------
// The clock the test sets: the component reads time(nullptr), and this
// definition is the one linked in place of the C library's.
// 0 is a clock not set yet (1 January 1970).
// ---------------------------------------------------------------------------
static time_t g_clock = 0;

extern "C" time_t time(time_t* out) {
    if (out) *out = g_clock;
    return g_clock;
}

// UTC, so day numbers do not depend on the machine's time zone.
static const time_t DEC_26_2026_NOON = 1798286400;  // day 359 of 2026
static const time_t DEC_26_2026_1PM = DEC_26_2026_NOON + 3600;
static const time_t DEC_27_2026_8AM = 1798358400;   // day 360 of 2026
static const time_t JAN_1_2027_8AM = 1798790400;    // day 0 of 2027

// ---------------------------------------------------------------------------
// The NTP component, as the water meter sees it: present and active.
// ---------------------------------------------------------------------------
class FakeNtp : public IComponent {
public:
    FakeNtp() { metadata.name = "NTP"; }
    ComponentStatus begin() override {
        setActive(true);
        return ComponentStatus::Success;
    }
    void loop() override {}
    ComponentStatus shutdown() override {
        setActive(false);
        return ComponentStatus::Success;
    }
};

// ---------------------------------------------------------------------------
// One power-on of the meter.
// ---------------------------------------------------------------------------
struct Meter {
    std::unique_ptr<Core> core;
    WaterMeterComponent* water = nullptr;
    StorageComponent* storage = nullptr;
};

static WaterMeterConfig testConfig() {
    WaterMeterConfig cfg;
    cfg.bootInitDelayMs = 0;
    cfg.enableLed = false;
    return cfg;
}

static void powerOn(Meter& m) {
    HAL::RAMOnlyStorage::persistAcrossInstancesForTest = true;
    m.core.reset(new Core());
    auto storage = std::unique_ptr<StorageComponent>(new StorageComponent());
    auto water = std::unique_ptr<WaterMeterComponent>(new WaterMeterComponent(testConfig()));
    m.storage = storage.get();
    m.water = water.get();
    m.core->addComponent(std::move(storage));
    m.core->addComponent(std::unique_ptr<FakeNtp>(new FakeNtp()));
    m.core->addComponent(std::move(water));
    TEST_ASSERT_TRUE_MESSAGE(m.core->begin(), "the Core did not start");
}

static void runLoops(Meter& m, int n) {
    for (int i = 0; i < n; i++) {
        m.core->loop();
    }
}

static void powerCut(Meter& m) {
    // From here nothing written reaches the storage kept through the restart.
    HAL::RAMOnlyStorage::persistAcrossInstancesForTest = false;
    m.core.reset();
    m.water = nullptr;
    m.storage = nullptr;
}

// First power-on, 26 December 2026 at noon: the counters are dated, then
// counted to 120 L today, 5000 L this year, 9000 pulses.
static void firstDayWithWater(Meter& m) {
    g_clock = DEC_26_2026_NOON;
    powerOn(m);
    runLoops(m, 3);
    m.water->overridePulseCount(9000);
    m.water->overrideYearlyLiters(5000);
    m.water->overrideDailyLiters(120);
}

// Restart after the cut: a few loops on a clock not set yet, then NTP
// gives it `now`.
static void restartAt(Meter& m, time_t now) {
    g_clock = 0;
    powerOn(m);
    runLoops(m, 5);
    g_clock = now;
    runLoops(m, 3);
}

void setUp() {
    setenv("TZ", "UTC0", 1);
    tzset();
    HAL::RAMOnlyStorage::forgetPersistedForTest();
    g_clock = 0;
}

void tearDown() {
    HAL::RAMOnlyStorage::persistAcrossInstancesForTest = false;
    HAL::RAMOnlyStorage::forgetPersistedForTest();
}

// The component writes the date the counters are counted for beside them,
// the year in full.
void test_counters_date_is_saved_with_full_year() {
    Meter m;
    firstDayWithWater(m);

    TEST_ASSERT_EQUAL_INT32_MESSAGE(2026, m.storage->getInt("counter_year", -1),
                                    "saved year (counter_year)");
    TEST_ASSERT_EQUAL_INT32_MESSAGE(359, m.storage->getInt("counter_day", -1),
                                    "saved day of the year (counter_day)");
    powerCut(m);
}

// A power cut the same day keeps the counters.
void test_power_cut_same_day_keeps_counters() {
    Meter m;
    firstDayWithWater(m);
    powerCut(m);

    restartAt(m, DEC_26_2026_1PM);

    const WaterMeterData d = m.water->getData();
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(120, d.dailyLiters, "daily litres after the cut");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(5000, d.yearlyLiters, "yearly litres after the cut");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(9000, d.pulseCount, "pulses after the cut");
    TEST_ASSERT_EQUAL_INT32(2026, m.storage->getInt("counter_year", -1));
    TEST_ASSERT_EQUAL_INT32(359, m.storage->getInt("counter_day", -1));
    powerCut(m);
}

// A power cut over midnight restarts the daily counter, from the saved
// date, and keeps the yearly counter and the pulses.
void test_power_cut_over_midnight_restarts_daily_only() {
    Meter m;
    firstDayWithWater(m);
    powerCut(m);

    restartAt(m, DEC_27_2026_8AM);

    const WaterMeterData d = m.water->getData();
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(0, d.dailyLiters, "daily litres the next day");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(5000, d.yearlyLiters, "yearly litres the next day");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(9000, d.pulseCount, "pulses the next day");
    TEST_ASSERT_EQUAL_INT32(2026, m.storage->getInt("counter_year", -1));
    TEST_ASSERT_EQUAL_INT32(360, m.storage->getInt("counter_day", -1));
    powerCut(m);
}

// A power cut over the new year restarts both counters and keeps the pulses.
void test_power_cut_over_new_year_restarts_both() {
    Meter m;
    firstDayWithWater(m);
    powerCut(m);

    restartAt(m, JAN_1_2027_8AM);

    const WaterMeterData d = m.water->getData();
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(0, d.dailyLiters, "daily litres on 1 January");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(0, d.yearlyLiters, "yearly litres on 1 January");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(9000, d.pulseCount, "pulses on 1 January");
    TEST_ASSERT_EQUAL_INT32(2027, m.storage->getInt("counter_year", -1));
    TEST_ASSERT_EQUAL_INT32(0, m.storage->getInt("counter_day", -1));
    powerCut(m);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_counters_date_is_saved_with_full_year);
    RUN_TEST(test_power_cut_same_day_keeps_counters);
    RUN_TEST(test_power_cut_over_midnight_restarts_daily_only);
    RUN_TEST(test_power_cut_over_new_year_restarts_both);
    return UNITY_END();
}
