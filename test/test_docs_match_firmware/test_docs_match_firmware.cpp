// Host test of the docs against the firmware they describe: someone building
// the meter checks it against docs/TESTING_GUIDE.md, docs/README.md and
// docs/ARCHITECTURE.md step by step, so what those pages say the firmware
// prints, its version and its console commands must be what it does.
// Run: pio test -e native
//
// The boot is src/WaterMeterComponent.cpp itself, run in a DomoticsCore Core
// with the Storage component on DomoticsCore's RAM storage, as
// test_power_cut does; its log is what DomoticsCore's logger hands to the
// callbacks registered through LoggerCallbacks (as the remote console
// receives it).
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

// The six commands main.cpp registers on the console.
static const char* const FIRMWARE_COMMANDS[] = {
    "water", "reset_daily", "reset_yearly",
    "water_diag", "water_trace", "water_diag_reset",
};

// ---------------------------------------------------------------------------
// The log, as LoggerCallbacks hands it: each call gives its text arguments
// (the tag, then the message); kept as "[tag] message" while g_capturing.
// ---------------------------------------------------------------------------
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
static void collectText(std::vector<std::string>&, const T&, long) {}  // the level, or any non-text

static void keepLog() {
    if (g_callbackAdded) return;
    LoggerCallbacks::addCallback([](auto... args) {
        if (!g_capturing) return;
        std::vector<std::string> texts;
        (collectText(texts, args, 0), ...);
        if (texts.empty()) return;
        std::string msg = texts.back();
        while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
        std::string line = texts.size() >= 2 ? "[" + texts.front() + "] " + msg : msg;
        std::istringstream in(line);
        std::string l;
        while (std::getline(in, l)) g_log.push_back(l);
    });
    g_callbackAdded = true;
}

// ---------------------------------------------------------------------------
// A file of the project, by its path from the project's root: the root is
// found from this file's own path, else the working directory pio runs the
// test in.
// ---------------------------------------------------------------------------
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

// The lines of a page under the heading line starting with `heading`, up to
// the next heading of the same or a higher level ("## " or "# ").
static std::string section(const std::string& page, const std::string& heading) {
    std::istringstream in(page);
    std::string line, out;
    bool inside = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (inside && (line.rfind("## ", 0) == 0 || line.rfind("# ", 0) == 0)) break;
        if (inside) out += line + "\n";
        if (!inside && line.rfind(heading, 0) == 0) inside = true;
    }
    return out;
}

// `tok` stands in `text` as a whole word: `water` is not found in
// `water_diag`, `2.1.1` not in `2.1.10` (a version may follow a `v`).
static bool hasToken(const std::string& text, const std::string& tok) {
    auto word = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    const bool isVersion = !tok.empty() && tok[0] >= '0' && tok[0] <= '9';
    for (size_t pos = text.find(tok); pos != std::string::npos; pos = text.find(tok, pos + 1)) {
        if (pos > 0) {
            const char b = text[pos - 1];
            const bool vPrefix = isVersion && (b == 'v' || b == 'V');
            if ((word(b) && !vPrefix) || b == '.') continue;
        }
        const size_t end = pos + tok.size();
        if (end < text.size()) {
            const char a = text[end];
            if (word(a)) continue;
            if (a == '.' && end + 1 < text.size() && text[end + 1] >= '0' && text[end + 1] <= '9') continue;
        }
        return true;
    }
    return false;
}

void setUp() {
    HAL::RAMOnlyStorage::forgetPersistedForTest();
}

void tearDown() {
    g_capturing = false;
    HAL::RAMOnlyStorage::persistAcrossInstancesForTest = false;
    HAL::RAMOnlyStorage::forgetPersistedForTest();
}

// Boot sample
// Given the component's boot run on a PC (default configuration, an empty
//   storage: 0 pulses),
// When its log is compared with the testing guide's sample (the block under
//   "### 2. Power-On Sequence", "Watch serial console"),
// Then each line of the sample was printed, but for the magnet's line
//   ("Initial GPIO state"), left out of this check.
// Clauses:
//   - the component's own boot: WaterMeterComponent::begin() in a Core,
//     default WaterMeterConfig (pin 34, LED 32, 3000 ms), empty storage;
//   - its log as the logger gives it out, through LoggerCallbacks;
//   - each sample line, not some: every line is looked for, the missing
//     ones listed in the failure;
//   - printed as the sample writes it: a log line carrying the same [TAG],
//     then only spaces, then the sample's whole message up to the line's
//     end (ANSI colours stripped); a cut-down message does not match;
//   - the magnet's line only is left out.
// Cheapest wrong change: deleting the sample's lines; the sample must hold
// the boot's lines (at least one besides the magnet's).
void test_boot_sample_lines_are_printed() {
    const std::string guide = readProjectFile("docs/TESTING_GUIDE.md");
    const size_t sec = guide.find("### 2. Power-On Sequence");
    TEST_ASSERT_TRUE_MESSAGE(sec != std::string::npos, "testing guide: no '### 2. Power-On Sequence'");
    const size_t fenceOpen = guide.find("```", sec);
    TEST_ASSERT_TRUE_MESSAGE(fenceOpen != std::string::npos, "testing guide: no boot sample block");
    const size_t bodyStart = guide.find('\n', fenceOpen) + 1;
    const size_t fenceClose = guide.find("```", bodyStart);
    TEST_ASSERT_TRUE_MESSAGE(fenceClose != std::string::npos, "testing guide: boot sample block not closed");
    const size_t bodyEnd = guide.rfind('\n', fenceClose);

    struct SampleLine { std::string text, tag, msg; };
    std::vector<SampleLine> sample;
    {
        std::istringstream in(guide.substr(bodyStart, bodyEnd - bodyStart));
        std::string line;
        while (std::getline(in, line)) {
            const size_t b = line.find_first_not_of(" \t\r");
            if (b == std::string::npos) continue;
            const size_t e = line.find_last_not_of(" \t\r");
            const std::string t = line.substr(b, e - b + 1);
            if (t.find("Initial GPIO state") != std::string::npos) continue;  // the magnet's line
            SampleLine s;
            s.text = t;
            const size_t rb = t.find(']');
            if (t[0] == '[' && rb != std::string::npos) {
                s.tag = t.substr(0, rb + 1);
                const size_t m = t.find_first_not_of(' ', rb + 1);
                s.msg = (m == std::string::npos) ? "" : t.substr(m);
            } else {
                s.msg = t;
            }
            sample.push_back(s);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(!sample.empty(), "testing guide: the boot sample holds no line but the magnet's");

    // The boot, its log kept through LoggerCallbacks.
    keepLog();
    g_log.clear();
    g_capturing = true;
    bool started = false;
    {
        std::unique_ptr<Core> core(new Core());
        core->addComponent(std::unique_ptr<StorageComponent>(new StorageComponent()));
        core->addComponent(std::unique_ptr<WaterMeterComponent>(new WaterMeterComponent(WaterMeterConfig())));
        started = core->begin();
        g_capturing = false;
    }
    g_capturing = false;
    TEST_ASSERT_TRUE_MESSAGE(started, "the Core did not start");

    std::string log;
    std::vector<std::string> logLines;
    for (const std::string& line : g_log) {
        std::string clean;
        for (size_t i = 0; i < line.size(); i++) {
            if (line[i] == '\x1b' && i + 1 < line.size() && line[i + 1] == '[') {
                i += 2;
                while (i < line.size() && !((line[i] >= 'A' && line[i] <= 'Z') || (line[i] >= 'a' && line[i] <= 'z'))) i++;
                continue;
            }
            clean += line[i];
        }
        const size_t e = clean.find_last_not_of(" \t\r");
        logLines.push_back(e == std::string::npos ? "" : clean.substr(0, e + 1));
        log += logLines.back() + "\n";
    }

    std::string missing;
    for (const SampleLine& s : sample) {
        bool found = false;
        for (const std::string& l : logLines) {
            if (s.msg.empty() || l.size() < s.msg.size()) continue;
            if (l.compare(l.size() - s.msg.size(), s.msg.size(), s.msg) != 0) continue;
            // What comes before the message: only spaces may separate it from the tag.
            std::string before = l.substr(0, l.size() - s.msg.size());
            const size_t lastNonSpace = before.find_last_not_of(' ');
            before = (lastNonSpace == std::string::npos) ? std::string() : before.substr(0, lastNonSpace + 1);
            if (!s.tag.empty()) {
                if (before.size() < s.tag.size()) continue;
                if (before.compare(before.size() - s.tag.size(), s.tag.size(), s.tag) != 0) continue;
            } else {
                // A sample line with no tag: the message is the whole line, or follows a
                // bracketed prefix of the logger.
                if (!before.empty() && before.back() != ']') continue;
            }
            found = true;
            break;
        }
        if (!found) missing += "\n  " + s.text;
    }
    std::string msg = "boot sample lines never printed:" + missing + "\nboot log:\n" + log;
    TEST_ASSERT_TRUE_MESSAGE(missing.empty(), msg.c_str());
}

// Versions
// Given the docs' front page (docs/README.md),
// When I read "Version" (its "## Version" section),
// Then it gives the firmware's version and the DomoticsCore version the
//   build asks for.
// Clauses:
//   - the firmware's version: WATER_METER_VERSION, as a whole version (not
//     a longer one starting with it), in that section;
//   - the DomoticsCore version the build asks for: the version of
//     jn0v/DomoticsCore in platformio.ini's lib_deps, on a line of that
//     section naming DomoticsCore;
//   - in the Version section, not anywhere on the page.
// Cheapest wrong change: one of the two versions only; each is asserted.
void test_version_gives_firmware_and_domoticscore_versions() {
    const std::string readme = readProjectFile("docs/README.md");
    const std::string version = section(readme, "## Version");
    TEST_ASSERT_TRUE_MESSAGE(!version.empty(), "docs/README.md: no '## Version' section");

    std::string msg = std::string("Version section does not give the firmware's version ") +
                      WATER_METER_VERSION + ":\n" + version;
    TEST_ASSERT_TRUE_MESSAGE(hasToken(version, WATER_METER_VERSION), msg.c_str());

    const std::string ini = readProjectFile("platformio.ini");
    const std::string dep = "jn0v/DomoticsCore@";
    const size_t at = ini.find(dep);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "platformio.ini: no jn0v/DomoticsCore@ in lib_deps");
    size_t v = at + dep.size();
    while (v < ini.size() && (ini[v] == '^' || ini[v] == '~' || ini[v] == '=' || ini[v] == '>' || ini[v] == '<')) v++;
    size_t ve = v;
    while (ve < ini.size() && ((ini[ve] >= '0' && ini[ve] <= '9') || ini[ve] == '.')) ve++;
    const std::string dcVersion = ini.substr(v, ve - v);
    TEST_ASSERT_TRUE_MESSAGE(!dcVersion.empty(), "platformio.ini: no DomoticsCore version");

    bool dcFound = false;
    std::istringstream in(version);
    std::string line;
    while (std::getline(in, line)) {
        if (line.find("DomoticsCore") != std::string::npos && hasToken(line, dcVersion)) dcFound = true;
    }
    msg = "Version section does not give the DomoticsCore version the build asks for (" +
          dcVersion + "):\n" + version;
    TEST_ASSERT_TRUE_MESSAGE(dcFound, msg.c_str());
}

// Memory
// Given the docs' front page (docs/README.md),
// When I look for the current build's memory,
// Then no figure of a v1.1.4 build is given as current.
// Decided in the issue: the old figures go, no new ones are needed; a page
// with no memory figure at all, or with new ones, passes.
// Clauses:
//   - the v1.1.4 build's RAM figures (14.8%, 48,408 bytes) are gone;
//   - its flash figures (73.0%, 1,435,553 bytes) are gone;
//   - no build is given as a DomoticsCore v1.1.4 one.
// Cheapest wrong change: dropping one figure and keeping another (the
// byte counts gone, a share kept); each is asserted.
void test_memory_gives_no_v1_1_4_figure() {
    const std::string readme = readProjectFile("docs/README.md");
    TEST_ASSERT_TRUE_MESSAGE(readme.find("14.8%") == std::string::npos,
                             "docs/README.md still gives the v1.1.4 build's RAM (14.8%)");
    TEST_ASSERT_TRUE_MESSAGE(readme.find("48,408") == std::string::npos,
                             "docs/README.md still gives the v1.1.4 build's RAM (48,408 bytes)");
    TEST_ASSERT_TRUE_MESSAGE(readme.find("1,435,553") == std::string::npos,
                             "docs/README.md still gives the v1.1.4 build's flash (1,435,553 bytes)");
    TEST_ASSERT_TRUE_MESSAGE(readme.find("73.0%") == std::string::npos,
                             "docs/README.md still gives the v1.1.4 build's flash (73.0%)");
    TEST_ASSERT_TRUE_MESSAGE(readme.find("DomoticsCore v1.1.4") == std::string::npos,
                             "docs/README.md still gives a DomoticsCore v1.1.4 build as current");
}

// Commands
// Given the architecture page (docs/ARCHITECTURE.md),
// When I read "Console Commands" and the list of features,
// Then the six commands of the firmware are there.
// Clauses:
//   - all six: water, reset_daily, reset_yearly, water_diag, water_trace,
//     water_diag_reset, each as a whole word (`water` is not found in
//     `water_diag`);
//   - in the "## Console Commands" section;
//   - and in the features list's Console Commands item ("## Implemented
//     Features", up to its next numbered item);
//   - the missing ones listed in the failure, per place.
// Cheapest wrong change: the commands in one place only; both are read.
void test_console_commands_list_the_six_commands() {
    const std::string arch = readProjectFile("docs/ARCHITECTURE.md");
    const std::string commands = section(arch, "## Console Commands");
    TEST_ASSERT_TRUE_MESSAGE(!commands.empty(), "docs/ARCHITECTURE.md: no '## Console Commands' section");

    const std::string features = section(arch, "## Implemented Features");
    TEST_ASSERT_TRUE_MESSAGE(!features.empty(), "docs/ARCHITECTURE.md: no '## Implemented Features' section");
    std::string item;
    {
        std::istringstream in(features);
        std::string line;
        bool inside = false;
        while (std::getline(in, line)) {
            const size_t b = line.find_first_not_of(" \t");
            const bool numbered = b != std::string::npos && line[b] >= '0' && line[b] <= '9' &&
                                  line.find('.', b) != std::string::npos &&
                                  line.find_first_not_of("0123456789", b) == line.find('.', b);
            if (inside && numbered) break;
            if (!inside && line.find("Console Commands") != std::string::npos) inside = true;
            if (inside) item += line + "\n";
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(!item.empty(), "docs/ARCHITECTURE.md: no Console Commands item in the features");

    std::string missingSection, missingItem;
    for (const char* c : FIRMWARE_COMMANDS) {
        if (!hasToken(commands, c)) missingSection += std::string(" ") + c;
        if (!hasToken(item, c)) missingItem += std::string(" ") + c;
    }
    std::string msg = "Console Commands section lacks:" + missingSection + "\n" + commands;
    TEST_ASSERT_TRUE_MESSAGE(missingSection.empty(), msg.c_str());
    msg = "features list's Console Commands item lacks:" + missingItem + "\n" + item;
    TEST_ASSERT_TRUE_MESSAGE(missingItem.empty(), msg.c_str());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_boot_sample_lines_are_printed);
    RUN_TEST(test_version_gives_firmware_and_domoticscore_versions);
    RUN_TEST(test_memory_gives_no_v1_1_4_figure);
    RUN_TEST(test_console_commands_list_the_six_commands);
    return UNITY_END();
}
