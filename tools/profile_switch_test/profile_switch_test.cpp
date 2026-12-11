// The live profile switch's mechanics (src\d3d11\mode_watch.cpp commitPosted), pinned in the build. Design: docs\design-unified-install-2026-10-12.md
// section 6.
//
// What this covers, and what it cannot. The rig loads a copy of build\d3d11.dll on WARP and drives its real Present hook with synthetic
// frames (tools\openxr_native_test\present_device.h), so every Present runs presentFrameBoundary and with it the watch's commit. It checks
// the switch's state (the profile, the settings file, Config's generation, the switch and teardown counts, the menu's configure flag, the
// Supersampling hold, the flat runtime's live flag) and the log lines the switch writes, through the test-only exports
// edvr_selftest_profile_*. It does NOT cover the flat runtime or the VR UI layers under real draws: those key on Elite's own shaders, so
// on WARP they never engage. The pipelines' own teardown under real draws is covered by a flight with the VRAM watch.
//
// Cases: a launch in VR; flips to flat and back, two frames each; a re-post of VR that stays; 50 flat/vr cycles with the private bytes
// after cycles 5 and 50; the settings file falling back to edup.ini; then the log's switch lines, in order. The control is a second
// process (--control) with the teardown skipped, flipping vr -> flat: the rig passes only when that process's teardown and menu checks
// fail, which is what shows the rig can see a skipped teardown.
//
// Usage: profile_switch_test.exe <path to d3d11.dll>. Exit 0 when every case passes, 1 when one does not.
#include <windows.h>
#include <psapi.h>
#include <d3d11.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <process.h>
#include <string>
#include <vector>

#include "../../src/common/elite_graphics_folder.h"
#include "../openxr_native_test/present_device.h"

namespace {

// RuntimeProfile (src\common\install_scope.h: LegacyVr 0, Vr 1, Flat 2, Invalid 3, Passthrough 4).
constexpr uint32_t kVr = 1;
constexpr uint32_t kFlat = 2;
constexpr unsigned kCycles = 50;
constexpr unsigned long long kPrivateToleranceBytes = 8ull * 1024 * 1024;

// The slots edvr_selftest_profile_state fills, in order.
enum Slot : unsigned { kProfile, kFlatFile, kGeneration, kSwitches, kConfigured, kHold, kFlatLive, kTeardowns, kSlots };

using PostFn = void (*)(unsigned int);
using StateFn = unsigned int (*)(uint32_t*, unsigned int);
using SkipFn = void (*)(unsigned int);

int g_checks = 0;
int g_bad = 0;
bool g_control = false;  // the second process: a failing check is the detection the rig wants, not a failure of this run

void report(bool ok, const std::string& text) {
    ++g_checks;
    if (ok) {
        std::printf("  PASS  %s\n", text.c_str());
        return;
    }
    ++g_bad;
    std::printf("  %s  %s\n", g_control ? "detected" : "FAIL", text.c_str());
}

struct Snapshot {
    uint32_t v[kSlots] = {};
    bool ok = false;
    uint32_t operator[](Slot s) const { return v[s]; }
};

std::string describe(const Snapshot& s) {
    if (!s.ok) return "(state export failed)";
    char buf[320];
    std::snprintf(buf, sizeof(buf),
                  "profile %u, file %s, generation %u, switches %u, teardowns %u, menu configured %u, hold %u, flat live %u",
                  s[kProfile], s[kFlatFile] ? "edup-flat.ini" : "edup.ini", s[kGeneration], s[kSwitches], s[kTeardowns],
                  s[kConfigured], s[kHold], s[kFlatLive]);
    return buf;
}

struct Proxy {
    HMODULE module = nullptr;
    PostFn post = nullptr;
    StateFn stateFn = nullptr;
    SkipFn skipFn = nullptr;

    bool load(const std::wstring& dll) {
        module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) return false;
        post = reinterpret_cast<PostFn>(GetProcAddress(module, "edvr_selftest_profile_post"));
        stateFn = reinterpret_cast<StateFn>(GetProcAddress(module, "edvr_selftest_profile_state"));
        skipFn = reinterpret_cast<SkipFn>(GetProcAddress(module, "edvr_selftest_profile_skip_teardown"));
        return post && stateFn && skipFn;
    }
    Snapshot read() const {
        Snapshot s;
        s.ok = stateFn && stateFn(s.v, static_cast<unsigned>(kSlots)) == static_cast<unsigned>(kSlots);
        return s;
    }
};

std::wstring exeDirectory() {
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    std::wstring path(buf, n);
    const size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? path : path.substr(0, slash);
}

bool writeFile(const std::wstring& path, const std::string& text) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr) && wrote == text.size();
    CloseHandle(f);
    return ok;
}

// A scratch root holding the DLL's own copy and the three settings files the rig is about: the install descriptor (two readers must
// agree on scope), edup.ini and edup-flat.ini, each with one harmless key of its own. Its logs go under it.
bool prepare(const std::wstring& root, const std::wstring& dll, const std::string& scope = "both") {
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW((root + L"\\logs").c_str(), nullptr);
    return CopyFileW(dll.c_str(), (root + L"\\d3d11.dll").c_str(), FALSE) &&
           writeFile(root + L"\\edup_profile.ini", "[install]\r\nschema = 2\r\nscope = " + scope + "\r\n") &&
           writeFile(root + L"\\edup.ini", "[hotkey]\r\nmenu = F9\r\n") &&
           writeFile(root + L"\\edup-flat.ini", "[hotkey]\r\nmenu = F10\r\n");
}

// The log lines this run writes: every edvr_gfx_*.log in the rig's log directory, read whole.
std::string readLogs(const std::wstring& dir) {
    std::string out;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((dir + L"\\edvr_gfx_*.log").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return out;
    do {
        HANDLE f = CreateFileW((dir + L"\\" + fd.cFileName).c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) continue;
        char buf[4096];
        DWORD got = 0;
        while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got) out.append(buf, got);
        CloseHandle(f);
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return out;
}

size_t countOf(const std::string& text, const char* needle) {
    size_t n = 0;
    const size_t len = std::strlen(needle);
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + len)) ++n;
    return n;
}

// The switch lines in order, each as the text after "profile switch: " up to " (": "vr -> flat", "flat -> vr", "none, stays vr".
std::vector<std::string> switchTokens(const std::string& text) {
    static const char kPrefix[] = "profile switch: ";
    std::vector<std::string> tokens;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(start, end - start);
        start = end + 1;
        const size_t at = line.find(kPrefix);
        if (at == std::string::npos) continue;
        std::string token = line.substr(at + sizeof(kPrefix) - 1);
        const size_t paren = token.find(" (");
        if (paren != std::string::npos) token.resize(paren);
        while (!token.empty() && (token.back() == '\r' || token.back() == ' ')) token.pop_back();
        tokens.push_back(token);
    }
    return tokens;
}

template <class F>
bool waitFor(F again, unsigned ms) {
    const ULONGLONG until = GetTickCount64() + ms;
    while (!again()) {
        if (GetTickCount64() >= until) return false;
        Sleep(20);
    }
    return true;
}

unsigned long long privateBytes() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    return pmc.PrivateUsage;
}

// Two presents, the commit at the first one's boundary. framesOk is false when a Present failed.
Snapshot flipTo(const Proxy& p, edvr::openxr::PresentDevice& d, bool vr, bool& framesOk) {
    p.post(vr ? 1u : 0u);
    framesOk = SUCCEEDED(d.present(0)) && SUCCEEDED(d.present(0));
    return p.read();
}

// A real switch: the profile and file are the expected ones, one switch and one teardown more than before, the generation moved, and the
// flat runtime still idle (it never engages on WARP).
bool realSwitch(const Snapshot& before, const Snapshot& after, uint32_t wantProfile, uint32_t wantFile) {
    return before.ok && after.ok && after[kProfile] == wantProfile && after[kFlatFile] == wantFile &&
           after[kSwitches] == before[kSwitches] + 1 && after[kTeardowns] == before[kTeardowns] + 1 &&
           after[kGeneration] != before[kGeneration] && after[kFlatLive] == 0;
}

bool launchState(const Snapshot& s) {
    return s.ok && s[kProfile] == kVr && s[kFlatFile] == 0 && s[kSwitches] == 0 && s[kTeardowns] == 0 && s[kFlatLive] == 0;
}

// The summary. It says what the pass covers: the switch's mechanics on WARP, not the flat runtime or the VR UI layers, which never engage here.
int finish() {
    if (g_bad == 0) {
        std::printf("profile switch test ok: %d assertion(s); the switch's mechanics on WARP only (the flat runtime and VR UI layers do not "
                    "engage here; their teardown under real draws needs a flight with the VRAM watch); the control's skipped teardown is detected\n",
                    g_checks);
        return 0;
    }
    std::printf("PROFILE SWITCH TEST FAILED (%d of %d)\n", g_bad, g_checks);
    return 1;
}

int runControl(const std::wstring& root) {
    g_control = true;
    SetEnvironmentVariableW(L"EDUP_LOG_DIR", (root + L"\\logs").c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR_FOR", nullptr);
    Proxy p;
    if (!p.load(root + L"\\d3d11.dll")) {
        std::printf("  FAIL  control: the proxy copy does not load with its test exports\n");
        return 2;
    }
    p.skipFn(1);  // the control: every commit skips its teardown
    edvr::openxr::PresentDevice d;
    if (FAILED(d.initialize(p.module, D3D_DRIVER_TYPE_WARP, 64, 64))) {
        std::printf("  FAIL  control: no WARP device through the proxy\n");
        return 2;
    }
    const Snapshot launch = p.read();
    report(launchState(launch), "control launch: profile Vr, file edup.ini, switches 0 -- " + describe(launch));

    bool framesOk = false;
    const Snapshot after = flipTo(p, d, false, framesOk);
    const std::wstring logs = root + L"\\logs";
    const bool logged = waitFor([&] { return countOf(readLogs(logs), "profile switch: vr -> flat") > 0; }, 10000);
    if (!framesOk || !logged || !after.ok || after[kProfile] != kFlat || after[kSwitches] != 1) {
        std::printf("  FAIL  control: the switch itself did not commit -- %s\n", describe(after).c_str());
        return 2;
    }
    report(after[kTeardowns] == 1, "control flip to flat: the switch ran its teardown -- " + describe(after));
    const std::string text = readLogs(logs);
    report(countOf(text, "menu: flat graphics panel configured") == 1,
           "control flip to flat: the menu's flat configure line is written once");
    return g_bad > 0 ? 1 : 2;
}

int runReplayQueryIntegration(const std::wstring& root, bool withGameQueries) {
    SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR", (root + L"\\logs").c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR_FOR", nullptr);
    const std::wstring logs = root + L"\\logs";
    {
        Proxy p;
        edvr::openxr::PresentDevice d;
        if (!p.load(root + L"\\d3d11.dll") || FAILED(d.initialize(p.module, D3D_DRIVER_TYPE_WARP, 64, 64))) {
            report(false, "replay-query integration fixture creates a WARP device through d3d11.dll");
            return 1;
        }
        report(p.read()[kProfile] == kVr, "replay-query integration fixture starts in VR profile (scope=both)");
        // Exercise ED-UP's own GpuTimer spans via edvrSharpen on a real texture.
        typedef void* (*SharpenFn)(void*, int, const float*, float);
        auto sharpen = reinterpret_cast<SharpenFn>(GetProcAddress(p.module, "edvrSharpen"));
        report(sharpen != nullptr, "d3d11.dll exports edvrSharpen");
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 64; td.Height = 48; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        if (sharpen && SUCCEEDED(d.device()->CreateTexture2D(&td, nullptr, tex.GetAddressOf())) && tex) {
            for (int i = 0; i < 4; ++i) sharpen(tex.Get(), 0, nullptr, 0.3f);
            d.context()->Flush();
        }
        if (withGameQueries) {
            // Issue 10 Begin/End pairs on each of 4 real WARP queries (40 begins, 40 ends -> 80 lookups: 4 misses, 76 hits).
            D3D11_QUERY_DESC dj{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            D3D11_QUERY_DESC oc{D3D11_QUERY_OCCLUSION, 0};
            Microsoft::WRL::ComPtr<ID3D11Query> q[4];
            bool ok = true;
            ok = ok && SUCCEEDED(d.device()->CreateQuery(&dj, q[0].GetAddressOf()));
            ok = ok && SUCCEEDED(d.device()->CreateQuery(&dj, q[1].GetAddressOf()));
            ok = ok && SUCCEEDED(d.device()->CreateQuery(&oc, q[2].GetAddressOf()));
            ok = ok && SUCCEEDED(d.device()->CreateQuery(&oc, q[3].GetAddressOf()));
            report(ok, "created 4 WARP queries for replayQueryKind cache integration");
            if (ok) {
                for (int r = 0; r < 10; ++r) {
                    for (int i = 0; i < 4; ++i) {
                        d.context()->Begin(q[i].Get());
                        d.context()->End(q[i].Get());
                    }
                }
                d.context()->Flush();
            }
        }
        // Trigger a real VR -> flat profile switch so mode_watch logs the replay-query cache summary.
        p.post(0);
        const std::string needle = "flat replay query cache (profile-switch):";
        std::string line;
        const bool logged = SUCCEEDED(d.present(0)) && waitFor([&] {
            const std::string text = readLogs(logs);
            const size_t pos = text.find(needle);
            if (pos == std::string::npos) return false;
            const size_t end = text.find('\n', pos);
            if (end == std::string::npos) return false;
            line = text.substr(pos, end - pos);
            return true;
        }, 2000);
        report(logged && !line.empty(), "profile switch logged flat replay query cache summary");
        if (!withGameQueries) {
            report(line.find("observed 0 begin, 0 end") != std::string::npos,
                   "ED-UP own GpuTimer spans bypass hookedBegin/End (observed 0 begin, 0 end) -- " + line);
        } else {
            report(line.find("observed 40 begin, 40 end") != std::string::npos &&
                       line.find("cache hits 76 (95.0%), misses 4, evictions 0, watchers 4") != std::string::npos,
                   "game queries hit replayQueryKind 4-way cache (40b/40e, 76 hits, 4 misses, 0 evict, 4 watchers) -- " + line);
        }
        tex.Reset();
    }
    return g_bad ? 1 : 0;
}

int runWakePulseOffsets(const std::wstring& root) {
    // Regression check for wakePulseSkips -> ringStartCapture draw offsets with no probe armed:
    // fix.loading_dim = stock leaves loaderPanelWants() false, and quad_probe / quad_skip are unarmed,
    // so State::qsStartIndex and State::qsBaseVertex stay 0. The ring geometry lives only at
    // (startIndex = 60, baseVertex = 100); reading stale (0, 0) lands on (0, 0) vertices and fails ringDecide.
    SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR", (root + L"\\logs").c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR_FOR", nullptr);
    const std::wstring logs = root + L"\\logs";
    {
        Proxy p;
        edvr::openxr::PresentDevice d;
        if (!p.load(root + L"\\d3d11.dll") || FAILED(d.initialize(p.module, D3D_DRIVER_TYPE_WARP, 64, 64))) {
            report(false, "wake-pulse offsets fixture creates a WARP device through d3d11.dll");
            return 1;
        }
        report(p.read()[kProfile] == kVr, "wake-pulse offsets fixture starts in VR profile");

        // Present once so vScreenFrameBoundary latches drawGateWanted() for fix.wake_pulse = off.
        report(SUCCEEDED(d.present(0)), "wake-pulse offsets initial Present latches draw gate");

        // Offscreen panel surface matching wake_pulse's 1.2224:1 aspect (1002x820, aspect 1.22195).
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1002; td.Height = 820; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> panelTex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> panelRtv;
        bool ok = SUCCEEDED(d.device()->CreateTexture2D(&td, nullptr, panelTex.GetAddressOf())) &&
                  SUCCEEDED(d.device()->CreateRenderTargetView(panelTex.Get(), nullptr, panelRtv.GetAddressOf()));

        // VB: slots [0..199] sit at (0, 0) (r = 0, rejected by ringDecide); slots [200..391] form a
        // thin circle at r = 0.475 in the panel's 65529-unit space (accepted by ringDecide).
        constexpr uint32_t kStartIndex = 60;
        constexpr int32_t  kBaseVertex = 100;
        constexpr uint32_t kRingCount  = 192;  // 32 quads (>= 24), not in built-in {1728, 576}
        struct Pos2 { float x, y; };
        std::vector<Pos2> verts(200 + kRingCount, Pos2{0.0f, 0.0f});
        constexpr float kRadius = 0.475f * 65529.0f;
        for (uint32_t i = 0; i < kRingCount; ++i) {
            const float a = static_cast<float>(i) * (6.2831853f / static_cast<float>(kRingCount));
            verts[200 + i] = Pos2{kRadius * std::cos(a), kRadius * std::sin(a)};
        }
        // IB: [0..59] index 0 (fails even with baseVertex = 100); [60..251] index 100..291 (fails if
        // baseVertex = 0, lands on VB [200..391] only when both startIndex = 60 and baseVertex = 100).
        std::vector<uint16_t> indices(kStartIndex + kRingCount, 0u);
        for (uint32_t i = 0; i < kRingCount; ++i) {
            indices[kStartIndex + i] = static_cast<uint16_t>(100 + i);
        }

        Microsoft::WRL::ComPtr<ID3D11Buffer> vb, ib;
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(Pos2));
        vbd.Usage = D3D11_USAGE_DEFAULT;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vinit{verts.data(), 0, 0};
        D3D11_BUFFER_DESC ibd{};
        ibd.ByteWidth = static_cast<UINT>(indices.size() * sizeof(uint16_t));
        ibd.Usage = D3D11_USAGE_DEFAULT;
        ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA iinit{indices.data(), 0, 0};
        ok = ok &&
             SUCCEEDED(d.device()->CreateBuffer(&vbd, &vinit, vb.GetAddressOf())) &&
             SUCCEEDED(d.device()->CreateBuffer(&ibd, &iinit, ib.GetAddressOf()));
        report(ok, "wake-pulse offsets fixture built 1002x820 panel RTV, IB, and VB");

        if (ok) {
            ID3D11RenderTargetView* rtv = panelRtv.Get();
            ID3D11ShaderResourceView* nullSrvs[4] = {};
            ID3D11Buffer* vbPtr = vb.Get();
            const UINT stride = sizeof(Pos2);
            const UINT vbOff = 0;
            d.context()->OMSetRenderTargets(1, &rtv, nullptr);
            d.context()->PSSetShaderResources(0, 4, nullSrvs);
            d.context()->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            d.context()->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
            d.context()->IASetVertexBuffers(0, 1, &vbPtr, &stride, &vbOff);

            // Frame 1: one small non-candidate draw establishes the panel (g_panelFrames = 1) so
            // frame 2's ring draw is intermittent (1 of 2 frames = 50% <= 80%) and starts a capture.
            d.context()->DrawIndexedInstanced(6, 1, 0, 0, 0);
            bool presented = SUCCEEDED(d.present(0));
            // Frame 2: the ring draw with non-zero startIndex and baseVertex triggers ringStartCapture.
            d.context()->OMSetRenderTargets(1, &rtv, nullptr);
            d.context()->PSSetShaderResources(0, 4, nullSrvs);
            d.context()->DrawIndexedInstanced(kRingCount, 1, kStartIndex, kBaseVertex, 0);
            presented = presented && SUCCEEDED(d.present(0));
            // Let the staged readback settle (kRingSettle = 4 frames) and decode in wakePulseReport.
            for (int f = 0; f < 6 && presented; ++f) {
                presented = SUCCEEDED(d.present(0));
            }
            // Frame 9: a second draw of the adopted count is skipped and reported.
            d.context()->OMSetRenderTargets(1, &rtv, nullptr);
            d.context()->PSSetShaderResources(0, 4, nullSrvs);
            d.context()->DrawIndexedInstanced(kRingCount, 1, kStartIndex, kBaseVertex, 0);
            presented = presented && SUCCEEDED(d.present(0));
            report(presented, "wake-pulse offsets Presents ran cleanly through capture settle and drop");

            const std::string adoptedNeedle =
                "wake pulse: the marker on this 1002x820 panel is the 192-index draw -- all 32 of its quads sit on one circle";
            const std::string droppedNeedle = "wake pulse: 1 flash draw(s) dropped so far.";
            std::string text;
            const bool sawAdopted = waitFor([&] {
                text = readLogs(logs);
                return text.find(adoptedNeedle) != std::string::npos &&
                       text.find(droppedNeedle) != std::string::npos;
            }, 2000);
            report(sawAdopted, "wakePulseSkips forwards current startIndex/baseVertex to ringStartCapture with no probe armed (adopted 192-index ring and dropped next draw)");
            report(text.find("not a ring") == std::string::npos,
                   "wakePulseSkips did not decode stale (0, 0) offsets as a non-ring");

            ID3D11RenderTargetView* nullRtv = nullptr;
            d.context()->OMSetRenderTargets(1, &nullRtv, nullptr);
            d.context()->Flush();
        }
    }
    return g_bad ? 1 : 0;
}
int runBias(const std::wstring& root, bool vrOnly) {
    SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR", (root + L"\\logs").c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR_FOR", nullptr);
    Proxy p;
    edvr::openxr::PresentDevice d;
    if (!p.load(root + L"\\d3d11.dll") || FAILED(d.initialize(p.module, D3D_DRIVER_TYPE_WARP, 64, 64))) {
        report(false, "texture bias fixture creates a device through the proxy");
        return 1;
    }
    const std::wstring logs = root + L"\\logs";
    if (vrOnly) {
        p.post(0);
        std::string line;
        const bool logged = SUCCEEDED(d.present(0)) && waitFor([&] {
            const std::string text = readLogs(logs);
            const size_t start = text.find("profile switch: vr -> passthrough");
            if (start == std::string::npos) return false;
            const size_t end = text.find('\n', start);
            if (end == std::string::npos) return false;
            line = text.substr(start, end - start);
            return true;
        }, 2000);
        report(logged && line.find("advanced.texture_lod_bias=") == std::string::npos,
               "switch to passthrough has no restart-only texture bias change -- " + line);
        return g_bad ? 1 : 0;
    }
    report(p.read()[kProfile] == kFlat, "texture bias fixture starts flat");
    D3D11_SAMPLER_DESC desc{};
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    desc.MaxAnisotropy = 1;
    desc.MaxLOD = D3D11_FLOAT32_MAX;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
    const HRESULT hr = d.device()->CreateSamplerState(&desc, sampler.GetAddressOf());
    D3D11_SAMPLER_DESC actual{};
    if (sampler) sampler->GetDesc(&actual);
    report(SUCCEEDED(hr) && sampler && std::fabs(actual.MipLODBias - (-0.4150375f)) < 0.00001f,
           "flat High at SSAA 0.75 creates a sampler with bias -0.4150375; got " + std::to_string(actual.MipLODBias));

    // Deny file sharing between the post and Present, so a graphics read
    // during the frame-boundary commit would fall back to zero.
    p.post(1);
    const std::wstring custom = edvr::eliteGraphicsFolderUnder(root) + L"\\Custom.4.4.fxcfg";
    const HANDLE blocked = CreateFileW(custom.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    report(blocked != INVALID_HANDLE_VALUE, "Custom is unavailable to readers during the VR commit");
    const bool vr = SUCCEEDED(d.present(0)) && p.read()[kProfile] == kVr;
    if (blocked != INVALID_HANDLE_VALUE) CloseHandle(blocked);
    report(vr && waitFor([&] {
        return countOf(readLogs(logs), "advanced.texture_lod_bias=auto(-0.42) (new: auto(-1.00))") == 1;
    }, 2000), "switch to VR keeps the launch bias and reports HMD Quality 0.5 as the restart bias");

    const std::wstring high = root + L"\\OptionDefaults\\High.fxcfg";
    report(writeFile(high, "<SSAAMultiplier>0.625</SSAAMultiplier>"), "the active stock preset now uses SSAA 0.625");
    bool framesOk = false;
    const Snapshot flat = flipTo(p, d, false, framesOk);
    report(framesOk && flat[kProfile] == kFlat && waitFor([&] {
        return countOf(readLogs(logs), "advanced.texture_lod_bias=auto(-0.42) (new: auto(-0.68))") == 1;
    }, 2000), "switch back to flat reports the active stock preset's changed SSAA");
    return g_bad ? 1 : 0;
}

int runMain(const std::wstring& dllArg) {
    wchar_t full[MAX_PATH * 4]{};
    GetFullPathNameW(dllArg.c_str(), static_cast<DWORD>(sizeof(full) / sizeof(full[0])), full, nullptr);
    const std::wstring dll = full;
    const std::wstring base = exeDirectory() + L"\\profile_switch_test_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                              std::to_wstring(GetTickCount64());
    const std::wstring mainRoot = base + L"\\main";
    const std::wstring controlRoot = base + L"\\control";
    CreateDirectoryW(base.c_str(), nullptr);
    if (!prepare(mainRoot, dll) || !prepare(controlRoot, dll)) {
        std::printf("  FAIL  could not prepare the scratch directories under %S\n", base.c_str());
        return 1;
    }
    // The proxy's log goes to this run's own directory, whatever the runner set: EDUP_LOG_DIR moves it for every exe (the journal rig does the same).
    SetEnvironmentVariableW(L"EDUP_LOG_DIR", (mainRoot + L"\\logs").c_str());
    SetEnvironmentVariableW(L"EDUP_LOG_DIR_FOR", nullptr);
    std::printf("profile switch test -- the live switch's mechanics on WARP; the flat runtime and VR UI layers do not engage here\n");

    Proxy p;
    const bool loaded = p.load(mainRoot + L"\\d3d11.dll");
    report(loaded, "the real proxy loads with its profile test exports");
    if (!loaded) return finish();

    std::vector<std::string> expected;  // the switch lines the log must carry, in order
    {
        edvr::openxr::PresentDevice d;
        const HRESULT hr = d.initialize(p.module, D3D_DRIVER_TYPE_WARP, 64, 64);
        report(SUCCEEDED(hr) && d.swapchain() != nullptr, "a WARP device and swap chain through the real proxy");
        if (FAILED(hr)) return finish();

        Snapshot s = p.read();
        report(launchState(s), "launch: profile Vr, file edup.ini, switches 0 -- " + describe(s));

        bool framesOk = false;
        Snapshot before = s;
        s = flipTo(p, d, false, framesOk);
        report(framesOk && realSwitch(before, s, kFlat, 1) && s[kConfigured] == 1 && s[kHold] == 0,
               "flip to flat, two frames: a real switch, the menu configured, Supersampling hold not held -- " + describe(s));
        expected.push_back("vr -> flat");

        before = s;
        s = flipTo(p, d, true, framesOk);
        report(framesOk && realSwitch(before, s, kVr, 0), "flip to vr, two frames: a real switch back to edup.ini -- " + describe(s));
        expected.push_back("flat -> vr");

        before = s;
        s = flipTo(p, d, true, framesOk);
        report(framesOk && s.ok && s[kProfile] == kVr && s[kSwitches] == before[kSwitches] &&
                   s[kTeardowns] == before[kTeardowns] && s[kGeneration] == before[kGeneration],
               "flip to vr again: stays (no switch, no teardown, no reparse) -- " + describe(s));
        expected.push_back("none, stays vr");

        bool cyclesOk = true;
        std::string firstBad;
        unsigned long long bytesAt5 = 0;
        for (unsigned i = 1; i <= kCycles; ++i) {
            before = s;
            s = flipTo(p, d, false, framesOk);
            if (!(framesOk && realSwitch(before, s, kFlat, 1)) && cyclesOk) {
                cyclesOk = false;
                firstBad = "cycle " + std::to_string(i) + " to flat: " + describe(s);
            }
            expected.push_back("vr -> flat");
            before = s;
            s = flipTo(p, d, true, framesOk);
            if (!(framesOk && realSwitch(before, s, kVr, 0)) && cyclesOk) {
                cyclesOk = false;
                firstBad = "cycle " + std::to_string(i) + " to vr: " + describe(s);
            }
            expected.push_back("flat -> vr");
            if (i == 5) bytesAt5 = privateBytes();
        }
        const unsigned long long bytesAt50 = privateBytes();
        report(cyclesOk && s[kSwitches] == 2 + 2 * kCycles && s[kTeardowns] == s[kSwitches],
               std::to_string(kCycles) + " flat/vr cycles: every flip a real switch, switches " + std::to_string(2 + 2 * kCycles) +
                   " (want " + std::to_string(2 + 2 * kCycles) + "), no crash" + (cyclesOk ? "" : "; first bad: " + firstBad));
        const unsigned long long delta = bytesAt50 > bytesAt5 ? bytesAt50 - bytesAt5 : bytesAt5 - bytesAt50;
        char bytesText[256];
        std::snprintf(bytesText, sizeof(bytesText),
                      "private bytes after cycle 5: %llu, after cycle 50: %llu (delta %llu, want within %llu)", bytesAt5, bytesAt50,
                      delta, kPrivateToleranceBytes);
        report(delta <= kPrivateToleranceBytes, bytesText);

        DeleteFileW((mainRoot + L"\\edup-flat.ini").c_str());
        before = s;
        s = flipTo(p, d, false, framesOk);
        report(framesOk && realSwitch(before, s, kFlat, 0),
               "edup-flat.ini deleted, flip to flat: the settings file falls back to edup.ini -- " + describe(s));
        expected.push_back("vr -> flat");
    }

    // The last switch can reach disk before its menu configure line. Wait for both before checking the exact counts and order.
    const std::wstring logs = mainRoot + L"\\logs";
    constexpr char kFlatConfigureLine[] = "menu: flat graphics panel configured";
    size_t flips = 0;
    for (const std::string& t : expected) flips += t == "vr -> flat";
    std::string text;
    waitFor([&] {
        text = readLogs(logs);
        return switchTokens(text).size() >= expected.size() && countOf(text, kFlatConfigureLine) >= flips;
    }, 20000);
    const std::vector<std::string> got = switchTokens(text);
    std::string diff;
    if (got != expected) {
        size_t at = 0;
        while (at < got.size() && at < expected.size() && got[at] == expected[at]) ++at;
        diff = "; first difference at line " + std::to_string(at + 1) + ": got '" + (at < got.size() ? got[at] : "(none)") +
               "', want '" + (at < expected.size() ? expected[at] : "(none)") + "'";
    }
    report(got == expected, "the log's switch lines are the expected sequence, in order (" + std::to_string(got.size()) + " lines, want " +
                                std::to_string(expected.size()) + diff + ")");
    const size_t configured = countOf(text, kFlatConfigureLine);
    report(configured == flips, "the menu's flat configure line once per flip to flat (" + std::to_string(configured) + ", want " +
                                    std::to_string(flips) + ")");
    report(countOf(text, "monitor: FREEZE") == 0, "no monitor: FREEZE line in the log");

    // The control: this run's module cannot have its teardown skipped, so a second process does it, with its own log and its own copy.
    wchar_t self[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(sizeof(self) / sizeof(self[0])));
    const intptr_t rc = _wspawnl(_P_WAIT, self, self, L"--control", controlRoot.c_str(), nullptr);
    report(rc == 1, "control: with the teardown skipped, flip to flat is detected (its teardown and menu checks fail; exit " +
                        std::to_string(static_cast<long long>(rc)) + ", want 1)");

    // Run a copy of the exe so OptionDefaults sits beside it in scratch,
    // exactly where the DLL would find it next to Elite.
    const std::wstring biasRoot = base + L"\\bias";
    const std::wstring biasExe = biasRoot + L"\\profile_switch_test.exe";
    const std::wstring graphics = edvr::eliteGraphicsFolderUnder(biasRoot);
    std::error_code ec;
    const bool biasReady = prepare(biasRoot, dll) &&
        std::filesystem::create_directories(graphics, ec) &&
        CreateDirectoryW((biasRoot + L"\\OptionDefaults").c_str(), nullptr) &&
        CopyFileW(self, biasExe.c_str(), TRUE) &&
        writeFile(biasRoot + L"\\edup.ini", "[advanced]\r\ntexture_lod_bias = auto\r\n") &&
        writeFile(biasRoot + L"\\edup-flat.ini", "[advanced]\r\ntexture_lod_bias = auto\r\n") &&
        writeFile(graphics + L"\\Settings.xml", "<PresetName>High</PresetName><StereoscopicMode>0</StereoscopicMode>") &&
        writeFile(graphics + L"\\Custom.4.4.fxcfg",
                  "<HMDRenderTargetMultiplier>0.5</HMDRenderTargetMultiplier><SSAAMultiplier>0.25</SSAAMultiplier>") &&
        writeFile(biasRoot + L"\\OptionDefaults\\High.fxcfg", "<SSAAMultiplier>0.75</SSAAMultiplier>");
    report(biasReady, "texture bias fixture has stock High, a stale Custom file and both ED-UP profiles");
    if (biasReady) {
        const intptr_t biasRc = _wspawnl(_P_WAIT, biasExe.c_str(), biasExe.c_str(), L"--texture-bias", biasRoot.c_str(), nullptr);
        report(biasRc == 0, "texture bias fixture passes at startup and through both live profile switches (exit " +
                            std::to_string(static_cast<long long>(biasRc)) + ")");
    }

    const std::wstring vrOnlyRoot = base + L"\\bias-vr-only";
    const std::wstring vrOnlyGraphics = edvr::eliteGraphicsFolderUnder(vrOnlyRoot);
    const bool vrOnlyReady = prepare(vrOnlyRoot, dll, "vr") &&
        std::filesystem::create_directories(vrOnlyGraphics, ec) &&
        writeFile(vrOnlyRoot + L"\\edup.ini", "[advanced]\r\ntexture_lod_bias = auto\r\n") &&
        writeFile(vrOnlyGraphics + L"\\Settings.xml", "<StereoscopicMode>2</StereoscopicMode>") &&
        writeFile(vrOnlyGraphics + L"\\Custom.4.4.fxcfg", "<HMDRenderTargetMultiplier>0.5</HMDRenderTargetMultiplier>");
    report(vrOnlyReady, "passthrough texture bias fixture has VR-only scope and HMD Quality 0.5");
    if (vrOnlyReady) {
        const intptr_t vrOnlyRc = _wspawnl(_P_WAIT, self, self, L"--texture-bias-vr-only", vrOnlyRoot.c_str(), nullptr);
        report(vrOnlyRc == 0, "texture bias fixture passes on switch to passthrough (exit " +
                              std::to_string(static_cast<long long>(vrOnlyRc)) + ")");
    }

    // Issue #285 integration checks against real build\d3d11.dll on WARP in Both-scope VR mode:
    // (1) ED-UP's own GpuTimer spans bypass flatRuntimeReplayQueryBegin/End (0 observed);
    // (2) game Begin/End calls exercise replayQueryKind's 4-way cache (4 misses, 76 hits, 0 evictions, 4 watchers).
    for (int mode = 0; mode < 2; ++mode) {
        const std::wstring rqRoot = base + (mode == 0 ? L"\\rq-bypass" : L"\\rq-cache");
        const std::wstring rqGfx = edvr::eliteGraphicsFolderUnder(rqRoot);
        const bool rqReady = prepare(rqRoot, dll, "both") &&
            std::filesystem::create_directories(rqGfx, ec) &&
            writeFile(rqRoot + L"\\edup.ini", "[fix]\r\nrender_sharpness = 0.30\r\n") &&
            writeFile(rqGfx + L"\\Settings.xml", "<StereoscopicMode>3</StereoscopicMode>");
        report(rqReady, mode == 0 ? "replay-query bypass fixture staged (scope=both, VR)" : "replay-query cache fixture staged (scope=both, VR)");
        if (rqReady) {
            const wchar_t* flag = mode == 0 ? L"--replay-query-bypass" : L"--replay-query-cache";
            const intptr_t rqRc = _wspawnl(_P_WAIT, self, self, flag, rqRoot.c_str(), nullptr);
            report(rqRc == 0, std::string(mode == 0 ? "ED-UP own-timer bypass integration passes" : "replayQueryKind cache integration passes") +
                                  " (exit " + std::to_string(static_cast<long long>(rqRc)) + ")");
        }
    }

    // wakePulseSkips -> ringStartCapture draw-offset regression check on real build\d3d11.dll (WARP):
    // with loading_dim = stock and no probes armed, qsStartIndex/qsBaseVertex stay 0; the ring draw at
    // (startIndex = 60, baseVertex = 100) is adopted only when beginPanelOverride forwards args.start/args.base.
    {
        const std::wstring wpRoot = base + L"\\wake-pulse-offsets";
        const std::wstring wpGfx = edvr::eliteGraphicsFolderUnder(wpRoot);
        const bool wpReady = prepare(wpRoot, dll, "both") &&
            std::filesystem::create_directories(wpGfx, ec) &&
            writeFile(wpRoot + L"\\edup.ini", "[fix]\r\nloading_dim = stock\r\nwake_pulse = off\r\n") &&
            writeFile(wpGfx + L"\\Settings.xml", "<StereoscopicMode>3</StereoscopicMode>");
        report(wpReady, "wake-pulse offsets fixture staged (VR, loading_dim=stock, no probes)");
        if (wpReady) {
            const intptr_t wpRc = _wspawnl(_P_WAIT, self, self, L"--wake-pulse-offsets", wpRoot.c_str(), nullptr);
            report(wpRc == 0, "wake-pulse offsets integration passes (exit " +
                              std::to_string(static_cast<long long>(wpRc)) + ")");
        }
    }
    return finish();
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    // Unbuffered: a run that dies takes its buffered lines with it.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 3 && std::wcscmp(argv[1], L"--control") == 0) return runControl(argv[2]);
    if (argc == 3 && std::wcscmp(argv[1], L"--texture-bias") == 0) return runBias(argv[2], false);
    if (argc == 3 && std::wcscmp(argv[1], L"--texture-bias-vr-only") == 0) return runBias(argv[2], true);
    if (argc == 3 && std::wcscmp(argv[1], L"--replay-query-bypass") == 0) return runReplayQueryIntegration(argv[2], false);
    if (argc == 3 && std::wcscmp(argv[1], L"--replay-query-cache") == 0) return runReplayQueryIntegration(argv[2], true);
    if (argc == 3 && std::wcscmp(argv[1], L"--wake-pulse-offsets") == 0) return runWakePulseOffsets(argv[2]);
    if (argc < 2 || !argv[1] || !*argv[1]) {
        std::printf("usage: profile_switch_test.exe <path to d3d11.dll>\n");
        return 2;
    }
    return runMain(argv[1]);
}
