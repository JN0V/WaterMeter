// Host test of what docs/TESTING_GUIDE.md says to expect after the 3 s of
// boot protection ("### 2. Power-On Sequence", step 6), against
// src/WaterMeterComponent.cpp itself: the "Pulse detection enabled" line
// comes only with the first signal change after the 3 s, not on its own.
// Run: pio test -e native
//
// The component runs in a DomoticsCore Core with the Storage component on
// DomoticsCore's RAM storage, on a clock the test sets; its log is kept
// through LoggerCallbacks. A signal change is the interrupt the board would
// raise: waterMeterPulseISR() called by the test.
#include <unity.h>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include <DomoticsCore/Logger.h>
#include <DomoticsCore/Core.h>
#include <DomoticsCore/Storage.h>
#include "WaterMeterComponent.h"

using namespace DomoticsCore;
using namespace DomoticsCore::Components;

void waterMeterPulseISR();  // src/WaterMeterComponent.cpp

static bool g_capturing = false;
static bool g_callbackAdded = false;
static std::vector<std::string> g_log;

static void collectText(std::vector<std::string>& out, const char* s, int) { out.push_back(s ? s : ""); }
static void collectText(std::vector<std::string>& out, char* s, int) { out.push_back(s ? s : ""); }
static void collectText(std::vector<std::string>& out, const std::string& s, int) { out.push_back(s); }
template <typename T>
static auto collectText(std::vector<std::string>& out, const T& s, int) -> decltype(s.c_str(), void()) {
    out.push_back(s.c_str());
}
template <typename T>
static void collectText(std::vector<std::string>&, const T&, long) {}

static void keepLog() {
    if (g_callbackAdded) return;
    LoggerCallbacks::addCallback([](auto... args) {
        if (!g_capturing) return;
        std::vector<std::string> texts;
        (collectText(texts, args, 0), ...);
        if (!texts.empty()) g_log.push_back(texts.back());
    });
    g_callbackAdded = true;
}

static bool logHas(const std::string& text) {
    for (const std::string& l : g_log)
        if (l.find(text) != std::string::npos) return true;
    return false;
}

static std::string readProjectFile(const std::string& path) {
    std::string root = __FILE__;
    for (int i = 0; i < 3; i++) {
        const size_t slash = root.find_last_of('/');
        root = (slash == std::string::npos) ? std::string(".") : root.substr(0, slash);
    }
    const std::string candidates[] = {root + "/" + path, path};
    for (const std::string& c : candidates) {
        std::ifstream in(c.c_str(), std::ios::binary);
        if (in) {
            std::stringstream ss;
            ss << in.rdbuf();
            return ss.str();
        }
    }
    std::string msg = "cannot read " + path;
    TEST_FAIL_MESSAGE(msg.c_str());
    return "";
}

void setUp() {
    HAL::RAMOnlyStorage::forgetPersistedForTest();
}

void tearDown() {
    g_capturing = false;
    HAL::Platform::resetMillisForTest();
    HAL::RAMOnlyStorage::forgetPersistedForTest();
}

static const char* const ENABLED = "Pulse detection enabled after";

// The firmware: no line past the 3 s while the signal stays still; the line
// with the first signal change after them.
void test_enabled_line_comes_with_first_signal_change_after_3_s() {
    keepLog();
    g_log.clear();
    HAL::Platform::setMillisForTest(10000);
    std::unique_ptr<Core> core(new Core());
    core->addComponent(std::unique_ptr<StorageComponent>(new StorageComponent()));
    core->addComponent(std::unique_ptr<WaterMeterComponent>(new WaterMeterComponent(WaterMeterConfig())));
    g_capturing = true;
    TEST_ASSERT_TRUE_MESSAGE(core->begin(), "the Core did not start");

    // 5 s with no water running: well past the 3 s.
    for (int i = 0; i < 50; i++) {
        HAL::Platform::advanceMillisForTest(100);
        core->loop();
    }
    TEST_ASSERT_FALSE_MESSAGE(logHas(ENABLED), "the enabled line came with no signal change");

    // The first signal change.
    waterMeterPulseISR();
    core->loop();
    g_capturing = false;
    TEST_ASSERT_TRUE_MESSAGE(logHas(ENABLED), "no enabled line after the first signal change");
}

// The testing guide: what to expect after 3 s says the line comes with the
// first signal change after them, not at 3 s on its own.
void test_guide_says_enabled_line_comes_with_first_signal_change() {
    const std::string guide = readProjectFile("docs/TESTING_GUIDE.md");
    const size_t sec = guide.find("### 2. Power-On Sequence");
    TEST_ASSERT_TRUE_MESSAGE(sec != std::string::npos, "testing guide: no '### 2. Power-On Sequence'");
    const size_t at = guide.find("**Expected after 3s:**", sec);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "testing guide: no 'Expected after 3s' step");
    const size_t eol = guide.find('\n', at);
    const std::string step = guide.substr(at, eol == std::string::npos ? std::string::npos : eol - at);
    std::string msg = "the step does not name the enabled line: " + step;
    TEST_ASSERT_TRUE_MESSAGE(step.find(ENABLED) != std::string::npos, msg.c_str());
    msg = "the step does not say the line comes with the first signal change: " + step;
    TEST_ASSERT_TRUE_MESSAGE(step.find("first signal change after the 3 s") != std::string::npos, msg.c_str());
    msg = "the step still gives the line as coming at 3000 ms: " + step;
    TEST_ASSERT_TRUE_MESSAGE(step.find("enabled after 3000 ms`") == std::string::npos, msg.c_str());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_enabled_line_comes_with_first_signal_change_after_3_s);
    RUN_TEST(test_guide_says_enabled_line_comes_with_first_signal_change);
    return UNITY_END();
}
