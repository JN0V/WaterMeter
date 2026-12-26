/**
 * @file WaterMeterComponent.cpp
 * @brief Implementation of WaterMeterComponent — ISR globals, ISR function, and methods
 */

#include <Arduino.h>
#include <DomoticsCore/Logger.h>
#include <DomoticsCore/Storage.h>
#include <DomoticsCore/Core.h>
#include <time.h>
#include "WaterMeterComponent.h"
#include "WaterMeterLogic.h"

using namespace DomoticsCore;
using namespace DomoticsCore::Components;

// ============================================================================
// ISR globals — file-scope (static linkage), shared between ISR and component
// ============================================================================

static volatile uint64_t g_pulseCount = 0;
static volatile unsigned long g_lastPulseTime = 0;
static volatile bool g_newPulseDetected = false;
static volatile bool g_pulseIgnored = false;
static volatile unsigned long g_lastIgnoredTimeDiff = 0;
static volatile unsigned long g_bootTime = 0;
static volatile bool g_initializationComplete = false;
static volatile bool g_initJustCompleted = false;

// Config values used by ISR (set by component during begin())
static volatile uint8_t g_pulsePin = 34;
static volatile uint32_t g_pulseDebounceMs = 500;
static volatile uint32_t g_pulseHighStableMs = 250;
static volatile uint32_t g_pulseConfirmLowMs = 50;
static volatile uint32_t g_bootInitDelayMs = 3000;
static volatile unsigned long g_lastRisingTime = 0;

// Diagnostic counters for rejected pulses
static volatile uint32_t g_rejectedDebounce = 0;
static volatile uint32_t g_rejectedStability = 0;
static volatile uint32_t g_rejectedBoot = 0;
static volatile uint32_t g_rejectedConfirm = 0;
static volatile unsigned long g_lastStableHighDiff = 0;

// Histogram of stableHighDiff for timing analysis
// Buckets: [0-100ms], [100-200ms], [200-300ms], [300-500ms], [500-1000ms], [>1000ms]
static volatile uint32_t g_histAccepted[6] = {0, 0, 0, 0, 0, 0};
static volatile uint32_t g_histRejected[6] = {0, 0, 0, 0, 0, 0};

// Baseline counters since diagnostic reset/boot
static volatile uint64_t g_diagStartPulseCount = 0;
static volatile unsigned long g_diagStartMillis = 0;

// Per-pulse trace ring buffer
static constexpr uint16_t g_pulseTraceSize = WATER_METER_PULSE_TRACE_SIZE;
static volatile uint32_t g_pulseTraceMs[g_pulseTraceSize] = {0};
static volatile uint32_t g_pulseTraceHighMs[g_pulseTraceSize] = {0};
static volatile uint16_t g_pulseTraceHead = 0;
static volatile uint16_t g_pulseTraceLen = 0;

static volatile bool g_pendingPulse = false;
static volatile unsigned long g_pendingPulseTime = 0;
static volatile unsigned long g_pendingPulseHighMs = 0;

// Flow: times of the last two confirmed pulses, and how many were confirmed
// since boot (held at 2: computeFlowLitersPerMinute() only asks "two yet?").
// uint32_t, as the flow function subtracts them, across millis()' wrap.
static uint32_t g_flowPulsesSinceBoot = 0;
static uint32_t g_flowPreviousPulseMs = 0;
static uint32_t g_flowLastPulseMs = 0;

// getHistBucket(): bucket index from stableHighDiff, in WaterMeterLogic.h
// (pure logic, tested on a PC by `pio test -e native`).

// ============================================================================
// ISR — must be a global function for ESP32 IRAM placement
// ============================================================================

void IRAM_ATTR waterMeterPulseISR() {
    unsigned long currentTime = millis();
    int pinState = digitalRead(g_pulsePin);

    // Ignore pulses during initialization period (prevents boot false positives)
    if (!g_initializationComplete) {
        if (currentTime - g_bootTime < g_bootInitDelayMs) {
            g_rejectedBoot++;
            return;
        }
        g_initializationComplete = true;
        g_initJustCompleted = true;
        g_lastRisingTime = currentTime;
    }

    if (pinState == LOW) { // FALLING EDGE (Potential Pulse)
        unsigned long timeDiff = currentTime - g_lastPulseTime;
        unsigned long stableHighDiff = currentTime - g_lastRisingTime;

        if (!g_pendingPulse && timeDiff > g_pulseDebounceMs && stableHighDiff > g_pulseHighStableMs) {
            g_pendingPulse = true;
            g_pendingPulseTime = currentTime;
            g_pendingPulseHighMs = stableHighDiff;
            g_lastPulseTime = currentTime;
        } else {
            g_pulseIgnored = true;
            g_lastIgnoredTimeDiff = timeDiff;
            g_lastStableHighDiff = stableHighDiff;
            g_histRejected[getHistBucket(stableHighDiff)]++;

            if (timeDiff <= g_pulseDebounceMs) {
                g_rejectedDebounce++;
            } else {
                g_rejectedStability++;
            }
        }
    } else { // RISING EDGE (Magnet leaving)
        g_lastRisingTime = currentTime;
    }
}

// ============================================================================
// WaterMeterComponent implementation
// ============================================================================

WaterMeterComponent::WaterMeterComponent(const WaterMeterConfig& cfg)
    : config(cfg),
      saveTimer(cfg.saveIntervalMs),
      publishTimer(cfg.publishIntervalMs),
      ledTimer(cfg.ledFlashMs) {
    metadata.name = "WaterMeter";
    metadata.version = WATER_METER_VERSION;
    metadata.author = "JNOV";
    metadata.description = "Water meter pulse counter with DomoticsCore integration";
}

std::vector<Dependency> WaterMeterComponent::getDependencies() const {
    return {
        {"Storage", false},
        {"NTP", false}
    };
}

ComponentStatus WaterMeterComponent::begin() {
    if (!config.enabled) {
        DLOG_I(LOG_WATER, "WaterMeter disabled in configuration");
        setActive(false);
        return ComponentStatus::Success;
    }

    DLOG_I(LOG_WATER, "Initializing water meter (pin=%d, led=%d, L/pulse=%.1f)...",
           config.pulseInputPin, config.statusLedPin, config.litersPerPulse);

    // Update global ISR config values
    g_pulsePin = config.pulseInputPin;
    g_pulseDebounceMs = config.pulseDebounceMs;
    g_pulseHighStableMs = config.pulseHighStableMs;
    g_pulseConfirmLowMs = config.pulseConfirmLowMs;
    g_bootInitDelayMs = config.bootInitDelayMs;

    // GPIO setup
    pinMode(config.pulseInputPin, INPUT);
    pinMode(config.statusLedPin, OUTPUT);
    digitalWrite(config.statusLedPin, LOW);

    // Record boot time for initialization delay
    g_bootTime = millis();
    g_initializationComplete = false;

    // Read initial GPIO state (for diagnostics)
    int initialState = digitalRead(config.pulseInputPin);
    DLOG_I(LOG_WATER, "Initial GPIO state: %s (magnet %s sensor)",
           initialState ? "HIGH" : "LOW",
           initialState ? "NOT under" : "UNDER");

    // Let GPIO stabilize
    delay(100);

    // Attach interrupt (CHANGE to detect both edges for stability check)
    attachInterrupt(digitalPinToInterrupt(config.pulseInputPin), waterMeterPulseISR, CHANGE);
    DLOG_I(LOG_WATER, "Interrupt attached to GPIO %d (CHANGE mode for stability check)", config.pulseInputPin);
    DLOG_W(LOG_WATER, "Pulse detection disabled for %lu ms (boot protection)", config.bootInitDelayMs);

    setActive(true);

    // Load from storage if available
    loadFromStorage();

    g_diagStartPulseCount = g_pulseCount;
    g_diagStartMillis = millis();
    for (int i = 0; i < 6; i++) {
        g_histAccepted[i] = 0;
        g_histRejected[i] = 0;
    }
    g_rejectedDebounce = 0;
    g_rejectedStability = 0;
    g_rejectedBoot = 0;
    g_rejectedConfirm = 0;
    g_pulseTraceHead = 0;
    g_pulseTraceLen = 0;
    g_pendingPulse = false;

    DLOG_I(LOG_WATER, "Water meter ready: %llu pulses (%.3f m3)",
           g_pulseCount, g_pulseCount * config.litersPerPulse / 1000.0);
    return ComponentStatus::Success;
}

void WaterMeterComponent::loop() {
    // Log initialization completion (outside ISR)
    if (g_initJustCompleted) {
        DLOG_I(LOG_SENSOR, "Pulse detection enabled after %lu ms (boot protection complete)",
               millis() - g_bootTime);
        g_initJustCompleted = false;
    }

    // Confirm candidate pulse (filters glitches)
    if (g_pendingPulse) {
        const unsigned long now = millis();
        if (now - g_pendingPulseTime >= g_pulseConfirmLowMs) {
            const int pinState = digitalRead(config.pulseInputPin);
            if (pinState == LOW) {
                const unsigned long stableHigh = g_pendingPulseHighMs;
                g_pulseCount++;
                g_newPulseDetected = true;

                g_flowPreviousPulseMs = g_flowLastPulseMs;
                g_flowLastPulseMs = (uint32_t)g_pendingPulseTime;
                if (g_flowPulsesSinceBoot < 2) {
                    g_flowPulsesSinceBoot++;
                }

                g_histAccepted[getHistBucket(stableHigh)]++;

                const uint16_t idx = g_pulseTraceHead;
                g_pulseTraceMs[idx] = (uint32_t)(g_pendingPulseTime - g_diagStartMillis);
                g_pulseTraceHighMs[idx] = (uint32_t)stableHigh;
                g_pulseTraceHead = (uint16_t)((idx + 1) % g_pulseTraceSize);
                if (g_pulseTraceLen < g_pulseTraceSize) {
                    g_pulseTraceLen++;
                }
            } else {
                g_rejectedConfirm++;
            }
            g_pendingPulse = false;
        }
    }

    // Handle new pulse from ISR
    if (g_newPulseDetected) {
        dailyLiters += static_cast<uint64_t>(config.litersPerPulse);
        yearlyLiters += static_cast<uint64_t>(config.litersPerPulse);

        DLOG_I(LOG_SENSOR, "PULSE: count=%llu, daily=%lluL, yearly=%lluL",
               g_pulseCount, dailyLiters, yearlyLiters);

        // LED feedback - non-blocking
        if (config.enableLed) {
            digitalWrite(config.statusLedPin, HIGH);
            ledTimer.reset();
        }

        g_newPulseDetected = false;
    }

    // Turn off LED after timer
    if (config.enableLed && digitalRead(config.statusLedPin) == HIGH && ledTimer.isReady()) {
        digitalWrite(config.statusLedPin, LOW);
    }

    // Log ignored pulses with detailed reason
    if (g_pulseIgnored) {
        if (g_lastIgnoredTimeDiff <= g_pulseDebounceMs) {
            DLOG_W(LOG_SENSOR, "Pulse REJECTED (debounce): timeDiff=%lu ms < %lu ms",
                   g_lastIgnoredTimeDiff, g_pulseDebounceMs);
        } else {
            DLOG_W(LOG_SENSOR, "Pulse REJECTED (stability): stableHigh=%lu ms < %lu ms (timeDiff=%lu ms OK)",
                   g_lastStableHighDiff, g_pulseHighStableMs, g_lastIgnoredTimeDiff);
        }
        g_pulseIgnored = false;
    }

    // Check for daily/yearly reset (requires NTP)
    checkTimeBasedResets();

    // Auto-save with non-blocking timer
    if (saveTimer.isReady()) {
        saveToStorage();
    }

    // Publish data with non-blocking timer
    if (publishTimer.isReady()) {
        publishData();
    }
}

ComponentStatus WaterMeterComponent::shutdown() {
    if (config.enabled) {
        detachInterrupt(digitalPinToInterrupt(config.pulseInputPin));
    }
    saveToStorage();
    setActive(false);
    DLOG_I(LOG_WATER, "Water meter shutdown");
    return ComponentStatus::Success;
}

WaterMeterData WaterMeterComponent::getData() const {
    WaterMeterData data;
    data.pulseCount = g_pulseCount;
    data.dailyLiters = dailyLiters;
    data.yearlyLiters = yearlyLiters;
    data.totalLiters = static_cast<uint64_t>(g_pulseCount * config.litersPerPulse);
    data.totalM3 = (g_pulseCount * config.litersPerPulse) / 1000.0;
    data.dailyM3 = dailyLiters / 1000.0;
    data.yearlyM3 = yearlyLiters / 1000.0;
    data.flowLitersPerMinute = computeFlowLitersPerMinute(
        config.litersPerPulse, g_flowPulsesSinceBoot,
        g_flowPreviousPulseMs, g_flowLastPulseMs, (uint32_t)millis());
    return data;
}

WaterMeterComponent::DiagnosticData WaterMeterComponent::getDiagnostics() const {
    DiagnosticData diag;
    diag.rejectedDebounce = g_rejectedDebounce;
    diag.rejectedStability = g_rejectedStability;
    diag.rejectedBoot = g_rejectedBoot;
    diag.rejectedConfirm = g_rejectedConfirm;
    diag.totalRejected = g_rejectedDebounce + g_rejectedStability + g_rejectedBoot + g_rejectedConfirm;

    uint32_t acceptedSinceReset = 0;
    for (int i = 0; i < 6; i++) {
        acceptedSinceReset += g_histAccepted[i];
    }
    diag.acceptedPulses = acceptedSinceReset;
    diag.totalPulseCount = g_pulseCount;

    uint64_t totalEvents = (uint64_t)diag.acceptedPulses + diag.totalRejected;
    diag.rejectionRate = (totalEvents > 0) ?
        (100.0f * diag.totalRejected / totalEvents) : 0.0f;

    for (int i = 0; i < 6; i++) {
        diag.histAccepted[i] = g_histAccepted[i];
        diag.histRejected[i] = g_histRejected[i];
    }

    const unsigned long now = millis();
    diag.diagUptimeSeconds = (uint32_t)((now - g_diagStartMillis) / 1000UL);
    diag.pulseTraceLen = g_pulseTraceLen;

    return diag;
}

void WaterMeterComponent::resetDiagnostics() {
    g_diagStartPulseCount = g_pulseCount;
    g_diagStartMillis = millis();
    g_rejectedDebounce = 0;
    g_rejectedStability = 0;
    g_rejectedBoot = 0;
    g_rejectedConfirm = 0;
    for (int i = 0; i < 6; i++) {
        g_histAccepted[i] = 0;
        g_histRejected[i] = 0;
    }
    g_pulseTraceHead = 0;
    g_pulseTraceLen = 0;
    DLOG_I(LOG_WATER, "Diagnostic counters and histograms reset");
}

size_t WaterMeterComponent::copyRecentPulseTrace(PulseTraceEntry* out, size_t maxEntries) const {
    if (!out || maxEntries == 0) return 0;

    noInterrupts();
    const uint16_t len = g_pulseTraceLen;
    const uint16_t head = g_pulseTraceHead;
    interrupts();

    const uint16_t toCopy = (uint16_t)((maxEntries < len) ? maxEntries : len);
    if (toCopy == 0) return 0;

    for (uint16_t i = 0; i < toCopy; i++) {
        const uint16_t pos = (uint16_t)((head + g_pulseTraceSize - toCopy + i) % g_pulseTraceSize);
        noInterrupts();
        out[i].ms = g_pulseTraceMs[pos];
        out[i].highMs = g_pulseTraceHighMs[pos];
        interrupts();
    }
    return toCopy;
}

WaterMeterConfig WaterMeterComponent::getConfig() const {
    return config;
}

void WaterMeterComponent::setConfig(const WaterMeterConfig& cfg) {
    bool hardwareChanged = (cfg.pulseInputPin != config.pulseInputPin) ||
                           (cfg.statusLedPin != config.statusLedPin);
    bool enabledChanged = (cfg.enabled != config.enabled);
    bool timersChanged = (cfg.saveIntervalMs != config.saveIntervalMs) ||
                        (cfg.publishIntervalMs != config.publishIntervalMs) ||
                        (cfg.ledFlashMs != config.ledFlashMs);

    DLOG_I(LOG_WATER, "Updating config: enabled=%d, pin=%d, led=%d, L/pulse=%.1f, highStable=%dms",
           cfg.enabled, cfg.pulseInputPin, cfg.statusLedPin, cfg.litersPerPulse, cfg.pulseHighStableMs);

    config = cfg;

    // Update ISR globals
    g_pulseDebounceMs = config.pulseDebounceMs;
    g_pulseHighStableMs = config.pulseHighStableMs;
    g_pulseConfirmLowMs = config.pulseConfirmLowMs;
    g_bootInitDelayMs = config.bootInitDelayMs;

    if (timersChanged) {
        saveTimer = Utils::NonBlockingDelay(config.saveIntervalMs);
        publishTimer = Utils::NonBlockingDelay(config.publishIntervalMs);
        ledTimer = Utils::NonBlockingDelay(config.ledFlashMs);
        DLOG_I(LOG_WATER, "Timers updated: save=%lums, publish=%lums",
               config.saveIntervalMs, config.publishIntervalMs);
    }

    if (hardwareChanged || enabledChanged) {
        DLOG_W(LOG_WATER, "Hardware config changed - restart required");
        shutdown();
        begin();
    }
}

void WaterMeterComponent::resetDaily() {
    dailyLiters = 0;
    saveToStorage();
    DLOG_I(LOG_WATER, "Daily counter reset");
}

void WaterMeterComponent::resetYearly() {
    yearlyLiters = 0;
    saveToStorage();
    DLOG_I(LOG_WATER, "Yearly counter reset");
}

void WaterMeterComponent::overridePulseCount(uint64_t newCount) {
    g_pulseCount = newCount;
    saveToStorage();
    DLOG_I(LOG_WATER, "Pulse count overridden to %llu (%.3f m3)",
           g_pulseCount, g_pulseCount * config.litersPerPulse / 1000.0);
}

void WaterMeterComponent::overrideDailyLiters(uint64_t newValue) {
    dailyLiters = newValue;
    saveToStorage();
    DLOG_I(LOG_WATER, "Daily liters overridden to %llu L (%.3f m3)",
           dailyLiters, dailyLiters / 1000.0);
}

void WaterMeterComponent::overrideYearlyLiters(uint64_t newValue) {
    yearlyLiters = newValue;
    saveToStorage();
    DLOG_I(LOG_WATER, "Yearly liters overridden to %llu L (%.3f m3)",
           yearlyLiters, yearlyLiters / 1000.0);
}

void WaterMeterComponent::loadFromStorage() {
    auto* storage = getCore()->getComponent<StorageComponent>("Storage");
    if (!storage) {
        DLOG_W(LOG_WATER, "Storage not available, using defaults");
        return;
    }

    g_pulseCount = storage->getULong64("pulse_count", 0);
    dailyLiters = storage->getULong64("daily_liters", 0);
    yearlyLiters = storage->getULong64("yearly_liters", 0);
    lastYear = storage->getInt("counter_year", -1);
    lastDay = storage->getInt("counter_day", -1);

    DLOG_I(LOG_WATER, "Loaded from storage: %llu pulses, %lluL daily, %lluL yearly (counted for year %d day %d)",
           g_pulseCount, dailyLiters, yearlyLiters, lastYear, lastDay);
}

void WaterMeterComponent::saveToStorage() {
    auto* storage = getCore()->getComponent<StorageComponent>("Storage");
    if (!storage) {
        DLOG_W(LOG_WATER, "Storage not available, skipping save");
        return;
    }

    storage->putULong64("pulse_count", g_pulseCount);
    storage->putULong64("daily_liters", dailyLiters);
    storage->putULong64("yearly_liters", yearlyLiters);
    storage->putInt("counter_year", lastYear);
    storage->putInt("counter_day", lastDay);

    DLOG_D(LOG_WATER, "Saved: %llu pulses, %lluL daily, %lluL yearly",
           g_pulseCount, dailyLiters, yearlyLiters);
}

void WaterMeterComponent::checkTimeBasedResets() {
    auto* ntp = getCore()->getComponent("NTP");
    if (!ntp || !ntp->isActive()) {
        return;
    }

    time_t now = time(nullptr);
    struct tm timeinfo;
    if (!localtime_r(&now, &timeinfo)) {
        return;
    }

    const int currentDay = timeinfo.tm_yday;
    const int currentYear = timeinfo.tm_year + 1900;

    // decideCounterResets() in WaterMeterLogic.h (tested on a PC): a clock
    // not set yet (before 2020) resets nothing and records nothing.
    const CounterResets r = decideCounterResets(lastYear, lastDay, currentYear, currentDay);
    if (!r.record) {
        return;
    }

    const int savedYear = lastYear;
    const int savedDay = lastDay;
    lastYear = currentYear;
    lastDay = currentDay;

    if (r.daily) {
        DLOG_I(LOG_WATER, "Daily reset triggered (year %d day %d -> year %d day %d)",
               savedYear, savedDay, currentYear, currentDay);
        dailyLiters = 0;
        DLOG_I(LOG_WATER, "Daily counter reset");
    }
    if (r.yearly) {
        DLOG_I(LOG_WATER, "Yearly reset triggered (year %d -> %d)", savedYear, currentYear);
        yearlyLiters = 0;
        DLOG_I(LOG_WATER, "Yearly counter reset");
    }
    if (!r.daily && !r.yearly) {
        DLOG_I(LOG_WATER, "Counters dated year %d day %d", currentYear, currentDay);
    }

    // Save the counters with their new date at once, so a cut right after
    // does not bring back the old date.
    saveToStorage();
}

void WaterMeterComponent::publishData() {
    WaterMeterData data = getData();
    emit("watermeter.data", data, false);

    DLOG_D(LOG_WATER, "Total: %.3f m3, Daily: %llu L, Yearly: %.3f m3",
           data.totalM3, data.dailyLiters, data.yearlyM3);
}
