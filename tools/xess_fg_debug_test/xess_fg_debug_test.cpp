// The XeSS-FG debug view (advanced.xess_fg_debug_view, docs\xess-fg-artifacts-2026-11-28.md).
// The pure logic of src\d3d11\xess_fg_debug_view.h -- the values, the three debug features each turns on, what a Present sends across a context
// made again, a fallback and off, and the log line -- and a scan of its backend, host, feeder and hook wiring. No D3D12 and no SDK here: the
// SDK calls are exercised in a flight. --self-test exits nonzero when any check fails. Run from the repository root, as build.bat's rigs are.
#include "../../src/d3d11/xess_fg_debug_view.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

using namespace edvr::fgdebug;

namespace {
unsigned g_checks = 0;
int g_failures = 0;
const size_t npos = std::string::npos;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

bool anyCall(const Step& s) { return s.send; }
bool sends(const Step& s, uint32_t a, uint32_t b, uint32_t c) {
    return s.send && s.enable[0] == a && s.enable[1] == b && s.enable[2] == c;
}

void testParse() {
    View v = View::Tag;
    check(parseView("off", &v) && v == View::Off, "off parses");
    check(parseView("tag", &v) && v == View::Tag, "tag parses");
    check(parseView("generated_only", &v) && v == View::GeneratedOnly, "generated_only parses");
    check(parseView("generated_only_black", &v) && v == View::GeneratedOnlyBlack, "generated_only_black parses");
    check(parseView("  Generated_Only_BLACK\t", &v) && v == View::GeneratedOnlyBlack, "case and surrounding spaces are ignored");
    check(parseView("tag\r\n", &v) && v == View::Tag, "a trailing line end is ignored");
    check(parseView("\r\ntag", &v) && v == View::Tag, "a leading line end is ignored");
    v = View::Tag;
    check(parseView("", &v) && v == View::Off, "empty is off, and known");
    v = View::Tag;
    check(parseView(nullptr, &v) && v == View::Off, "null is off, and known");
    for (const char* bad : {"on", "1", "generated", "generated_onl", "generated_only_blackx", "tagx", "ta", "off tag"}) {
        v = View::Tag;
        const bool known = parseView(bad, &v);
        check(!known && v == View::Off, (std::string("unknown text is off and not known: ") + bad).c_str());
    }
    for (int i = 0; i < kViewCount; ++i) {
        const View want = static_cast<View>(i);
        View got = View::Off;
        check(parseView(viewName(want), &got) && got == want, (std::string("the name round-trips: ") + viewName(want)).c_str());
        check(viewSays(want)[0] != '\0', "every view says what the screen shows");
    }
}

void testFeatures() {
    check(kFeatureShowOnlyInterpolation == 0 && kFeatureTagInterpolatedFrames == 1 && kFeaturePresentFailedInterpolation == 2 && kFeatureCount == 3,
          "the feature numbers are the SDK's (xefg_swapchain_debug.h, SDK 3.0.2)");
    struct Row {
        View v;
        uint32_t show, tag, black;
    };
    for (const Row& r : {Row{View::Off, 0, 0, 0}, Row{View::Tag, 0, 1, 0}, Row{View::GeneratedOnly, 1, 0, 0}, Row{View::GeneratedOnlyBlack, 1, 0, 1}}) {
        const Features f = featuresFor(r.v);
        check(f.enable[kFeatureShowOnlyInterpolation] == r.show && f.enable[kFeatureTagInterpolatedFrames] == r.tag &&
                  f.enable[kFeaturePresentFailedInterpolation] == r.black,
              (std::string("the features of ") + viewName(r.v)).c_str());
    }
    check(std::strcmp(featureName(0), "show-only-interpolation") == 0 && std::strcmp(featureName(1), "tag-interpolated-frames") == 0 &&
              std::strcmp(featureName(2), "present-failed-interpolation") == 0 && std::strcmp(featureName(3), "unknown") == 0,
          "the feature names");
}

void testBlocked() {
    check(blockedWhy(Blocked::None)[0] == '\0' && blockedShort(Blocked::None)[0] == '\0', "no refusal says nothing");
    for (Blocked b : {Blocked::NoSdk, Blocked::NoBridge, Blocked::Released, Blocked::Stopped, Blocked::NoExport}) {
        check(blockedWhy(b)[0] != '\0' && blockedShort(b)[0] != '\0', "every refusal has a log reason and a panel reason");
        check(std::strlen(blockedShort(b)) <= 80, "a panel reason is at most 80 characters (the hint adds its own words)");
    }
}

void testUnused() {
    // A session that never touches the key: one line at the first Present, no call, nothing after.
    Tracker t;
    Step s = step(t, View::Off, true, 7, Blocked::None);
    check(!anyCall(s) && s.log, "off on a new context: no call (its features start disabled), one line");
    unsigned lines = 0, calls = 0;
    for (int i = 0; i < 1000; ++i) {
        s = step(t, View::Off, true, 7, Blocked::None);
        if (s.log) ++lines;
        if (anyCall(s)) ++calls;
    }
    check(lines == 0 && calls == 0, "1000 Presents later: no line, no call");
    Tracker u;
    s = step(u, View::Off, true, 0, Blocked::NoBridge);
    check(!anyCall(s) && s.log && s.blocked == Blocked::NoBridge, "off without a bridge: one line");
    s = step(u, View::Off, true, 0, Blocked::Released);
    check(!s.log, "off: a change of refusal says nothing (off does nothing either way)");
}

void testChanges() {
    Tracker t;
    step(t, View::Off, true, 7, Blocked::None);
    Step s = step(t, View::Tag, true, 7, Blocked::None);
    check(sends(s, 0, 1, 0) && s.log && !s.reapplied, "tag: all three features sent, only the tag on, one line");
    s = step(t, View::Tag, true, 7, Blocked::None);
    check(!anyCall(s) && !s.log, "tag again: nothing");
    s = step(t, View::GeneratedOnly, true, 7, Blocked::None);
    check(sends(s, 1, 0, 0) && s.log, "generated_only: the tag goes off, show-only goes on");
    s = step(t, View::GeneratedOnlyBlack, true, 7, Blocked::None);
    check(sends(s, 1, 0, 1) && s.log, "generated_only_black: show-only and black on a failed interpolation");
    s = step(t, View::Off, true, 7, Blocked::None);
    check(sends(s, 0, 0, 0) && s.log, "off: all three features disabled again");
    s = step(t, View::Off, true, 7, Blocked::None);
    check(!anyCall(s) && !s.log, "off again: nothing");
}

void testRecreate() {
    Tracker t;
    step(t, View::Tag, true, 7, Blocked::None);
    Step s = step(t, View::Tag, true, 8, Blocked::None);
    check(sends(s, 0, 1, 0) && s.log && s.reapplied, "a new context carries the view: all three sent again, said as re-applied");
    s = step(t, View::Tag, true, 8, Blocked::None);
    check(!anyCall(s) && !s.log, "and then nothing");
    step(t, View::Off, true, 8, Blocked::None);
    s = step(t, View::Off, true, 9, Blocked::None);
    check(!anyCall(s) && !s.log, "a new context under off: no call, no line");
    // Control: the re-apply above is the context change's doing. A tracker that already holds the new context sends nothing.
    Tracker c;
    step(c, View::Tag, true, 7, Blocked::None);
    c.context = 8;
    s = step(c, View::Tag, true, 8, Blocked::None);
    check(!anyCall(s), "control: with the context change hidden, nothing is sent (the re-apply check can fail)");
}

void testFallback() {
    Tracker t;
    step(t, View::GeneratedOnly, true, 7, Blocked::None);
    Step s = step(t, View::GeneratedOnly, true, 0, Blocked::Stopped);
    check(!anyCall(s) && s.log && s.blocked == Blocked::Stopped, "a fallback: no call, one line with its refusal");
    s = step(t, View::GeneratedOnly, true, 0, Blocked::Stopped);
    check(!anyCall(s) && !s.log, "then nothing");
    s = step(t, View::Off, true, 0, Blocked::Stopped);
    check(!anyCall(s) && s.log, "off after the fallback: one line, no call (the context is gone)");
    s = step(t, View::Tag, true, 0, Blocked::Stopped);
    check(!anyCall(s) && s.log && s.blocked == Blocked::Stopped, "tag after the fallback: one line naming the refusal");
    s = step(t, View::Tag, true, 9, Blocked::None);
    check(sends(s, 0, 1, 0) && s.log, "a context made after it is told the view");
    Tracker r;
    step(r, View::Tag, true, 7, Blocked::None);
    s = step(r, View::Tag, true, 0, Blocked::Released);
    check(!anyCall(s) && s.log && s.blocked == Blocked::Released, "the bridge let go of the window: one line");
    Tracker e;
    s = step(e, View::Tag, true, 7, Blocked::NoExport);
    check(!anyCall(s) && s.log && s.blocked == Blocked::NoExport, "a library without the export: no call, one line");
    s = step(e, View::Tag, true, 7, Blocked::NoExport);
    check(!anyCall(s) && !s.log, "then nothing");
    Tracker z;
    s = step(z, View::Tag, true, 0, Blocked::None);
    check(!anyCall(s) && s.blocked == Blocked::NoBridge, "no context and no reason given: refused as no bridge, never called");
}

void testUnknown() {
    Tracker t;
    step(t, View::Off, true, 7, Blocked::None);
    Step s = step(t, View::Off, false, 7, Blocked::None);
    check(!anyCall(s) && s.log && !s.known, "an unknown value (read as off): one line");
    s = step(t, View::Off, false, 7, Blocked::None);
    check(!s.log, "then nothing");
    s = step(t, View::Off, true, 7, Blocked::None);
    check(s.log, "back to a known value: one line");
}

void testLine() {
    const char* answers[kFeatureCount] = {"ok", "ok", "invalid-argument"};
    char line[1200];
    Tracker t;
    Step s = step(t, View::Tag, true, 7, Blocked::None);
    size_t n = formatLine(line, sizeof(line), s, "tag", answers);
    check(std::strstr(line, "xess-fg: debug view tag (advanced.xess_fg_debug_view): show-only-interpolation=0 (ok), "
                            "tag-interpolated-frames=1 (ok), present-failed-interpolation=0 (invalid-argument); ") == line,
          "a call line names the value, the key, and each feature's enable value and SDK answer");
    check(std::strstr(line, viewSays(View::Tag)) != nullptr && n == std::strlen(line), "and what the screen shows; the length returned is the line's");
    s = step(t, View::Tag, true, 8, Blocked::None);
    formatLine(line, sizeof(line), s, "tag", answers);
    check(std::strstr(line, "xess-fg: debug view tag re-applied to a new XeSS-FG context (advanced.xess_fg_debug_view): ") == line,
          "a re-apply says so");
    s = step(t, View::Tag, true, 0, Blocked::Stopped);
    formatLine(line, sizeof(line), s, "tag", nullptr);
    check(std::strstr(line, "xess-fg: debug view tag (advanced.xess_fg_debug_view) does nothing: ") == line &&
              std::strstr(line, blockedWhy(Blocked::Stopped)) != nullptr,
          "a refusal line names the reason");
    Tracker u;
    s = step(u, View::Off, false, 0, Blocked::NoBridge);
    formatLine(line, sizeof(line), s, "bogus", nullptr);
    check(std::strstr(line, "xess-fg: debug view off (advanced.xess_fg_debug_view) (\"bogus\" is not off, tag, generated_only or "
                            "generated_only_black; read as off): ") == line,
          "an unknown value is named and read as off");
    check(std::strstr(line, "does nothing") == nullptr, "off is never said to do nothing");
    // The longest line there can be: every call, re-applied, an unknown 60-character text, the longest result name for each feature.
    Step longest;
    longest.send = true;
    for (int f = 0; f < kFeatureCount; ++f) longest.enable[f] = 1u;
    longest.reapplied = true;
    longest.known = false;
    longest.view = View::GeneratedOnlyBlack;
    const char* worst[kFeatureCount] = {"latency-reduction-unsupported", "latency-reduction-unsupported", "latency-reduction-unsupported"};
    const std::string raw(60, 'x');
    n = formatLine(line, sizeof(line), longest, raw.c_str(), worst);
    check(n > 0 && n < 600 && n == std::strlen(line), "the longest line is under 600 characters (the log's line holds 1200)");
    check(std::strstr(line, std::string(48, 'x').c_str()) != nullptr && std::strstr(line, std::string(49, 'x').c_str()) == nullptr,
          "an unknown text is cut to 48 characters");
    char small[16];
    n = formatLine(small, sizeof(small), longest, raw.c_str(), worst);
    check(n == 15 && small[15] == '\0' && std::strlen(small) == 15, "a short buffer is filled and terminated, and the length says so");
    check(formatLine(small, 0, longest, raw.c_str(), worst) == 0, "a zero-length buffer writes nothing");
}

std::string readWhole(const char* path) {
    std::ifstream f(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string out;
    out.reserve(text.size());
    for (char c : text)
        if (c != '\r') out.push_back(c);
    return out;
}

size_t countOf(const std::string& t, const char* needle) {
    size_t n = 0;
    for (size_t at = t.find(needle); at != npos; at = t.find(needle, at + 1)) ++n;
    return n;
}

// The bridged Present runs the debug step before its first route out: the test present and the fallen-back present.
bool presentStepsFirst(const std::string& t) {
    const size_t fn = t.find("HRESULT xessFgPresent(IDXGISwapChain* hidden, UINT syncInterval, UINT flags) {\n    Bridge* b = g_bridge;");
    if (fn == npos) return false;
    const size_t stepAt = t.find("\n    b->host.BeforePresent(b->routes.Failed() || b->routes.FellBack());", fn);
    const size_t testAt = t.find("\n    if (route == FgPresentRoute::Test)", fn);
    const size_t fellAt = t.find("\n    if (route == FgPresentRoute::Plain) return plainPresentCounted(*b, hidden, syncInterval, flags);", fn);
    return stepAt != npos && testAt != npos && fellAt != npos && stepAt < testAt && stepAt < fellAt;
}

void testWiring() {
    const std::string fg = readWhole("src/d3d11/xess_fg.cpp");
    const std::string feeder = readWhole("src/d3d11/fg_d3d11_feeder.cpp");
    const std::string host = readWhole("src/d3d11/fg_host.cpp");
    const std::string hook = readWhole("src/d3d11/device_hook.cpp");
    check(!fg.empty() && !feeder.empty() && !host.empty() && !hook.empty(), "wiring: backend, feeder, host and hook are readable (run from the repository root)");
    check(fg.find("#include \"xess_fg_debug_view.h\"") != npos && fg.find("#include <xess_fg/xefg_swapchain_debug.h>") != npos,
          "wiring: xess_fg.cpp includes this header and the SDK's debug header");
    const size_t required = fg.find("\"libxess_fg.dll lacks a required export\"");
    const size_t optional = fg.find("loadProc(fgModule, \"xefgSwapChainEnableDebugFeature\", f.enableDebug);");
    check(required != npos && optional != npos && required < optional,
          "wiring: the debug export is optional, resolved after the required exports' refusal and not among them");
    check(countOf(fg, "cfg.getString(\"advanced.xess_fg_debug_view\", \"off\")") == 1, "wiring: xess_fg.cpp reads the key, once, as text");
    check(countOf(fg, "void xessFgDebugViewUnbridged() {") == 2 && countOf(fg, "const char* xessFgDebugViewUnavailable() {") == 2,
          "wiring: the builds with and without the XeSS SDK both define the two public calls");
    check(fg.find("void xessFgDebugViewUnbridged() {\n    if (fgD3d11HasFeeder()) return;") != npos,
          "wiring: the unbridged call steps aside while a bridge exists (its own Present applies the view)");
    check(presentStepsFirst(feeder) &&
          host.find("state_->backend->BeforePresent(stopped);") != npos &&
          fg.find("void BeforePresent(bool stopped) override { debugViewStep(this, stopped); }") != npos,
          "wiring: xessFgPresent runs the backend debug step before the test present and the fallen-back present");
    std::string moved = feeder;
    const size_t at = moved.find("\n    b->host.BeforePresent(b->routes.Failed() || b->routes.FellBack());");
    if (at != npos) moved.erase(at, std::strlen("\n    b->host.BeforePresent(b->routes.Failed() || b->routes.FellBack());"));
    check(at != npos && !presentStepsFirst(moved), "wiring: control: a Present without the step is caught");
    const size_t call = hook.find("if (flatProfileNow && !xessFgOwns(self)) xessFgDebugViewUnbridged();");
    const size_t present = hook.find("const HRESULT hr = xessFgOwns(self) ? xessFgPresent(self, presentSync, flags)");
    check(call != npos && present != npos && call < present,
          "wiring: device_hook.cpp runs the unbridged view before its Present, flat profile only");
}
}  // namespace

int main(int argc, char** argv) {
    bool selfTest = false;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--self-test") == 0) selfTest = true;
    if (!selfTest) {
        std::printf("usage: xess_fg_debug_test --self-test\n");
        return 2;
    }
    testParse();
    testFeatures();
    testBlocked();
    testUnused();
    testChanges();
    testRecreate();
    testFallback();
    testUnknown();
    testLine();
    testWiring();
    std::printf("xess_fg_debug_test: %u checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
