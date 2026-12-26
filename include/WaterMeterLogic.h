#pragma once

/**
 * @file WaterMeterLogic.h
 * @brief Pure logic of the water meter: no Arduino, no DomoticsCore.
 *
 * What is here builds on a PC too, so `pio test -e native` can test it
 * without a board. Keep hardware calls (millis, digitalRead, storage) out.
 */

#include <stdint.h>

// Bucket of the stableHighDiff histogram shown by `water_diag`.
// Buckets: [0-100ms], [100-200ms], [200-300ms], [300-500ms], [500-1000ms], [>1000ms]
static inline uint8_t getHistBucket(unsigned long ms) {
    if (ms < 100) return 0;
    if (ms < 200) return 1;
    if (ms < 300) return 2;
    if (ms < 500) return 3;
    if (ms < 1000) return 4;
    return 5;
}

// A clock whose year is before this is not set yet: this firmware did not
// exist before 2020, so an earlier year can only be a clock that restarted
// at 1970 and has not been synced by NTP.
static const int COUNTER_CLOCK_MIN_YEAR = 2020;

// Which counters restart, and whether the clock's date is to be recorded
// as the date the counters are counted for.
struct CounterResets {
    bool daily;   // the daily counter restarts at 0
    bool yearly;  // the yearly counter restarts at 0
    bool record;  // the clock's date becomes the counters' date
};

/**
 * Decide which counters restart.
 *
 * @param savedYear  full year the counters were counted for (2026), or -1
 *                   when no date was saved
 * @param savedDay   day of that year, from 0 (as tm_yday), or -1
 * @param clockYear  the clock's full year (tm_year + 1900)
 * @param clockDay   the clock's day of the year, from 0 (tm_yday)
 *
 * A clock before COUNTER_CLOCK_MIN_YEAR is not set: nothing restarts and
 * nothing is recorded. With no saved date, nothing restarts and the clock's
 * date is recorded. Otherwise a change of year restarts both counters, a
 * change of day the daily one only, and a change records the new date.
 */
static inline CounterResets decideCounterResets(int savedYear, int savedDay,
                                                int clockYear, int clockDay) {
    CounterResets r = {false, false, false};
    if (clockYear < COUNTER_CLOCK_MIN_YEAR) {
        return r;
    }
    if (savedYear < 0 || savedDay < 0) {
        r.record = true;
        return r;
    }
    if (clockYear != savedYear) {
        r.daily = true;
        r.yearly = true;
        r.record = true;
    } else if (clockDay != savedDay) {
        r.daily = true;
        r.record = true;
    }
    return r;
}

// Beyond this age of the last pulse the flow reads 0: at 1 litre per pulse
// it is 0.1 L/min, and under it the next pulse is too far away to tell a
// trickle from no flow.
static const uint32_t FLOW_STOPPED_AFTER_MS = 600000UL;

/**
 * Flow in litres per minute, from the last two counted pulses.
 *
 * @param litersPerPulse   litres the meter turns per pulse
 * @param pulsesSinceStart pulses counted since the start (boot)
 * @param previousPulseMs  time of the pulse before the last (millis)
 * @param lastPulseMs      time of the last counted pulse (millis)
 * @param nowMs            time now (millis)
 *
 * litres per pulse x 60 000 / the longer of (last - previous) and
 * (now - last): while no pulse comes, the flow can only be lower than the
 * time already waited allows. 0 under two pulses since the start, or when
 * the last pulse is more than FLOW_STOPPED_AFTER_MS old.
 *
 * The times are uint32_t and subtracted as such, so the millisecond
 * counter's return to 0 (every 49 days) changes nothing. Not unsigned
 * long: it is 64 bits on the PC that runs the tests and 32 on the board.
 */
static inline float computeFlowLitersPerMinute(float litersPerPulse,
                                               uint32_t pulsesSinceStart,
                                               uint32_t previousPulseMs,
                                               uint32_t lastPulseMs,
                                               uint32_t nowMs) {
    if (pulsesSinceStart < 2) {
        return 0.0f;
    }
    const uint32_t sinceLast = static_cast<uint32_t>(nowMs - lastPulseMs);
    if (sinceLast > FLOW_STOPPED_AFTER_MS) {
        return 0.0f;
    }
    const uint32_t between = static_cast<uint32_t>(lastPulseMs - previousPulseMs);
    const uint32_t interval = between > sinceLast ? between : sinceLast;
    if (interval == 0) {
        return 0.0f;
    }
    return litersPerPulse * 60000.0f / static_cast<float>(interval);
}
