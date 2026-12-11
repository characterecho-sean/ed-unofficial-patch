// The rig for the flat game's native resolution (src\common\native_resolution.h): the decision for each profile and
// awareness, the mapping of Windows' awareness values, and source wiring pins for DllMain install/uninstall symmetry
// and early-DPI decoupling from full ED-UP start-up. The VR profile must never be changed.
//
//   native_resolution_test.exe --self-test [repo-root]
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "native_resolution.h"

using namespace edvr::nativeres;

namespace {
unsigned g_checks = 0, g_failures = 0;

void check(bool ok, const char* label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", label);
    }
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void decideCases() {
    const Awareness all[] = {Awareness::Unknown, Awareness::Unaware, Awareness::System, Awareness::PerMonitor};
    for (Awareness a : all) {
        check(decide(false, a) == Action::NotFlat, "not the flat profile: nothing, whatever the awareness");
    }
    check(decide(true, Awareness::System) == Action::AlreadyAware, "flat, system-aware: already aware");
    check(decide(true, Awareness::PerMonitor) == Action::AlreadyAware, "flat, per-monitor: already aware");
    check(decide(true, Awareness::Unaware) == Action::Set, "flat, unaware: set");
    check(decide(true, Awareness::Unknown) == Action::Set, "flat, unknown: set (the setter reports itself)");
}

void mappingCases() {
    check(awarenessFrom(0) == Awareness::Unaware, "0 is unaware");
    check(awarenessFrom(1) == Awareness::System, "1 is system");
    check(awarenessFrom(2) == Awareness::PerMonitor, "2 is per-monitor");
    check(awarenessFrom(-1) == Awareness::Unknown && awarenessFrom(3) == Awareness::Unknown, "-1 and 3 are unknown");
}

void sourceCases(const std::string& root) {
    const std::string proxy = readFile(root + "/src/d3d11/d3d11_proxy.cpp");
    const std::string impl = readFile(root + "/src/d3d11/native_resolution.cpp");
    const std::string observer = readFile(root + "/src/d3d11/vr_display_observer.cpp");
    check(!proxy.empty() && !impl.empty() && !observer.empty(),
          "wiring: d3d11_proxy.cpp, native_resolution.cpp and vr_display_observer.cpp are readable");
    if (proxy.empty() || impl.empty() || observer.empty()) return;

    const size_t attachAt = proxy.find("case DLL_PROCESS_ATTACH:");
    const size_t detachAt = proxy.find("case DLL_PROCESS_DETACH:");
    const size_t initAt = proxy.find("BOOL CALLBACK initOnceCallback(");
    const std::string attachBody =
        attachAt != std::string::npos && detachAt != std::string::npos && detachAt > attachAt
            ? proxy.substr(attachAt, detachAt - attachAt) : "";
    const std::string detachBody = detachAt != std::string::npos ? proxy.substr(detachAt, 600) : "";
    const std::string initBody = initAt != std::string::npos ? proxy.substr(initAt, 2000) : "";

    check(attachBody.find("edvr::nativeResolutionInstallEarly(") != std::string::npos,
          "wiring: DllMain DLL_PROCESS_ATTACH installs native-resolution hooks");
    check(detachBody.find("edvr::nativeResolutionUninstallEarly();") != std::string::npos,
          "wiring: DllMain DLL_PROCESS_DETACH uninstalls native-resolution hooks");
    check(initBody.find("edvr::nativeResolutionStartup();") != std::string::npos,
          "wiring: initOnceCallback calls nativeResolutionStartup()");
    check(observer.find("nativeResolutionNoteWindow(") != std::string::npos,
          "wiring: vr_display_observer.cpp logs the first frame's game window awareness");

    check(impl.find("if (!processIsGame()) return;") != std::string::npos,
          "wiring: nativeResolutionInstallEarly gates IAT patching on processIsGame()");
    check(impl.find("edvrGraphicsEnsureInitialised") == std::string::npos,
          "wiring: early user32 hooks do not pull full edvrGraphicsEnsureInitialised() start-up earlier");
    check(impl.find("InitOnceExecuteOnce(&g_dpiOnce, dpiOnceCallback") != std::string::npos &&
              impl.find("g_dpiDone.store(true, std::memory_order_release);") != std::string::npos,
          "wiring: early DPI check synchronises through one InitOnceExecuteOnce and publishes g_dpiDone");
    const size_t uninstallAt = impl.find("void nativeResolutionUninstallEarly()");
    const std::string uninstallBody = uninstallAt != std::string::npos ? impl.substr(uninstallAt, 600) : "";
    check(uninstallBody.find("&g_patchMetrics") != std::string::npos &&
              uninstallBody.find("&g_patchMonitorInfo") != std::string::npos &&
              uninstallBody.find("&g_patchEnumMonitors") != std::string::npos &&
              uninstallBody.find("&g_patchEnumSettings") != std::string::npos &&
              uninstallBody.find("&g_patchEnumDevices") != std::string::npos &&
              uninstallBody.find("&g_patchCreateWindow") != std::string::npos,
          "wiring: nativeResolutionUninstallEarly uninstalls all 6 IAT patches");
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "--self-test") != 0) {
        std::printf("usage: native_resolution_test.exe --self-test [repo-root]\n");
        return 2;
    }
    decideCases();
    mappingCases();
    if (argc >= 3 && argv[2][0] != '\0') {
        sourceCases(argv[2]);
    }
    std::printf("[native_resolution_test] %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
