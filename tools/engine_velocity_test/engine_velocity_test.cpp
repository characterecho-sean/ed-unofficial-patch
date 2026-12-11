// engine_velocity_test: the build gate for engine-record velocity
// (part of fix.temporal_aa, phase 1; docs/kinematic-motion-injection-2026-09-19.md,
// 2026-09-23 "Phase 1 built").
//
//   --self-test   every check below, on WARP; writes nothing
//   --dry-run     the same run (the rig never writes a file), for the gate's
//                 --dry-run convention
//   --corpus DIR  also the REAL pool-family shaders from an edup_logs dump
//                 (DIR\shaders\*.dxbc): each pair derives, patches, reflects
//                 and creates on WARP, and draws SV_Target0..3 and depth
//                 bit-identically to the stock pair (corpus_identity.h). Local
//                 only: the game's shaders are not in the repository.
//   --verbose     also print the log lines the linked engine_velocity.cpp wrote
//   --bench       opt-in micro-benchmark of the job-thread merge/clear/copier
//                 observers (primary_copy_observer_tests.h); runs nothing else
//
// What it covers: the DXBC patcher end to end and the slot target's blend
// states (shader_tests.h), the emit bracket's history rules against a fake
// engine laid out as build 337337 (emit_tests.h), the compose's arithmetic
// from the shipped HLSL text (math_tests.h), the production `mv` entry with
// engine inputs bound -- joined exact, masked with no history, corrupt/stale/
// cleared declined (consumer_tests.h), the on-foot path through the
// production screen shader -- a record carried to its previous source UV and
// through the panel, the declined kinds on the camera term, the counts and
// the motion_source encoding (panel_tests.h) -- engine_velocity.cpp's draw
// half linked in and driven through the flight's and the review's cases and
// the on-foot source's slot target, plus the temporal pass's compute-state
// save (lifecycle_tests.h), and the primary-pool cache's lifetime -- game
// buffers held only while the feature is live, released on stand-down, a full
// cache logged once, a mid-session activation nominating the pool from its
// binding (pin_tests.h), and the pool copier's observer running on job threads
// without the engine mutex (copier_tests.h). build.bat links
// src\d3d11\engine_velocity.cpp with EDVR_ENGINE_VELOCITY_RIG and the binding
// shadow external; lifecycle_tests.h supplies the stubs. remember_cap_tests.h runs last: the remember
// tables' cap, and the one line a full table writes per kind.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
#include "allocation_counter.h"

#include "shader_tests.h"
#include "overlay_depth_gpu_tests.h"
#include "emit_tests.h"
#include "math_tests.h"
#include "consumer_tests.h"
#include "capture_tests.h"
#include "primary_copy_tests.h"
#include "primary_copy_observer_tests.h"
#include "claim_check_tests.h"
#include "panel_tests.h"
#include "corpus_identity.h"
#include "actual_vs_link_test.h"
#include "lifecycle_tests.h"
#include "flat_lazy_tests.h"
#include "flat_discovery_lazy_tests.h"
#include "flat_domain_tests.h"
#include "source_free_tests.h"
#include "pin_tests.h"
#include "copier_tests.h"
#include "unkeyed_tests.h"
#include "profile_switch_tests.h"
#include "remember_cap_tests.h"
#include "../../src/common/runtime_profile.h"
#include "../../src/d3d11/engine_velocity_families.h"   // kSelfMarking
#include "../../third_party/dxbc_hash/DxilHash.cpp"

using Microsoft::WRL::ComPtr;

// The linked draw half uses the same internal binding guard as production;
// the rig does not link the flat readback module that normally defines it.
namespace edvr { thread_local bool g_flatComputeInternal = false; }

namespace {
unsigned g_checks = 0;
void check(bool value, const char* why) {
    ++g_checks;
    if (!value) {
        std::fprintf(stderr, "FAIL: %s\n", why);
        std::exit(1);
    }
}

std::vector<BYTE> readFile(const std::wstring& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto size = file.tellg();
    if (size <= 0 || size > 1024 * 1024) return {};
    std::vector<BYTE> bytes(static_cast<size_t>(size));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    return file ? bytes : std::vector<BYTE>{};
}

// The real families, from a dump: every measured (VS, PS) pair. Each derives,
// patches, reflects and creates, and then (corpus_identity.h) draws stock and
// patched over the same inputs: SV_Target0..3 and depth must match byte for
// byte -- the substitution must not change the game's own G-buffer.
struct Pair { const wchar_t* vs; const wchar_t* ps; bool vsPatch; };
// A candidate's first failure, kept whole (its text can come from a local).
std::string g_softWhy;
void softCheck(bool value, const char* why) {
    if (!value && g_softWhy.empty()) g_softWhy = why && *why ? why : "(no reason given)";
}
// --partial: the dump under test may lack some of the required pairs (each
// install's edup_logs\shaders holds what that install drew, and the pairs below
// were measured across several). Strict stays the default: without the flag a
// missing file fails the run. With it, an absent pair is listed and skipped, and
// every pair the dump does hold must still pass whole -- so a candidate can be
// tried on the dump that has it without a full corpus on this machine.
bool g_partial = false;
bool g_hardware = false;   // --hardware: the corpus run on the GPU's device, a diagnostic
unsigned g_absent = 0;
bool g_lastAbsent = false;
// One real pair through the whole harness, `ok` deciding what a failure does:
// `check` for a keyed pair (the run fails), softCheck for a candidate (the
// first failure is kept and printed). Each result is taken before its check,
// so a reason written by the call is the one printed.
bool onePair(ID3D11Device* device, ID3D11DeviceContext* context, const std::wstring& root, const Pair& p,
             void (*ok)(bool, const char*)) {
    const auto vs = readFile(root + L"\\shaders\\" + p.vs + L".dxbc");
    const auto ps = readFile(root + L"\\shaders\\" + p.ps + L".dxbc");
    g_lastAbsent = false;
    if (g_partial && (vs.empty() || ps.empty())) {
        ++g_absent; g_lastAbsent = true;
        std::printf("  corpus: %ls + %ls: absent from this dump (--partial), skipped\n", p.vs, p.ps);
        return false;
    }
    ok(!vs.empty() && !ps.empty(), "real corpus pair present");
    if (vs.empty() || ps.empty()) return false;
    edvr::EngineVelocityInputs in;
    std::string why;
    const bool derived = edvr::engineVelocityDeriveInputs(vs.data(), vs.size(), in, why);
    ok(derived, why.c_str());
    if (!derived) return false;
    ok(in.slotFromVsPatch == p.vsPatch, "real family: VS patch needed exactly for the UV-only family");
    std::vector<BYTE> pvs = vs, pps;
    if (in.slotFromVsPatch) {
        const bool vsPatched = edvr::engineVelocityPatchVs(vs.data(), vs.size(), in, pvs, why);
        ok(vsPatched, why.c_str());
        if (!vsPatched) return false;
    }
    const bool psPatched = edvr::engineVelocityPatchPs(ps.data(), ps.size(), in, pps, why);
    ok(psPatched, why.c_str());
    if (!psPatched) return false;
    ComPtr<ID3D11VertexShader> v;
    ComPtr<ID3D11PixelShader> f;
    const bool vsMade = SUCCEEDED(device->CreateVertexShader(pvs.data(), pvs.size(), nullptr, &v));
    const bool psMade = SUCCEEDED(device->CreatePixelShader(pps.data(), pps.size(), nullptr, &f));
    ok(vsMade, "real patched VS created on WARP");
    ok(psMade, "real patched PS created on WARP");
    if (!vsMade || !psMade) return false;
    if (std::wcscmp(p.vs, L"vs_4B621C3D293A069C") == 0 &&
        std::wcscmp(p.ps, L"ps_2CB80C50F6800E89") == 0) {
        std::vector<BYTE> guarded;
        const bool patched = edvr::engineVelocityPatchPs(ps.data(), ps.size(), in, guarded, why, true);
        ok(patched, why.c_str());
        if (!patched) return false;
        ComPtr<ID3D11PixelShader> guardObject;
        const bool created = SUCCEEDED(device->CreatePixelShader(guarded.data(), guarded.size(), nullptr, &guardObject));
        ok(created, "real DB3E guarded overlay shader created on WARP");
        if (!created) return false;
    }
    ComPtr<ID3D11ShaderReflection> reflect;
    const bool reflects = SUCCEEDED(D3DReflect(pps.data(), pps.size(), IID_PPV_ARGS(&reflect)));
    ok(reflects, "real patched PS reflects");
    if (!reflects) return false;
    std::printf("  corpus: %ls + %ls: slot v%u.%c, SV_Position v%u%s -- patched, reflected, created\n", p.vs, p.ps,
                in.identityRegister, "xyzw"[in.identityComponent & 3], in.positionRegister,
                in.slotFromVsPatch ? ", VS exports EDVRPOOLSLOT" : "");
    char name[80];
    std::snprintf(name, sizeof(name), "%ls + %ls", p.vs, p.ps);
    const corpus_identity::Result r = corpus_identity::compare(device, context, ps, pps, in, ok, name);
    ok(r.driven, "real corpus pair driven for the o0..o3 identity check (not skipped)");
    if (std::wcscmp(p.ps, L"ps_4C0B48DA485FD229") == 0)
        ok(r.covered > 0 && r.uncoveredChecked > 0 && r.uncoveredBad == 0,
           "station alpha pair: the real corpus drives survivors and discard, with discarded MRT6 untouched");
    const bool actual = std::wcscmp(p.vs, L"vs_01BC4D64051EFDEF") != 0 ||
                        std::wcscmp(p.ps, L"ps_5DB94CE9F5F9596F") != 0 ||
                        actual_vs_link_test::run(device, context, vs, ps, pps, ok);
    return r.driven && actual;
}
void corpus(ID3D11Device* device, ID3D11DeviceContext* context, const std::wstring& root) {
    const Pair pairs[] = {
        // Captured flat edge shell: its front-face input occupies VS position's
        // numeric register. Exercise the actual VS linkage and both windings.
        {L"vs_01BC4D64051EFDEF", L"ps_5DB94CE9F5F9596F", false},
        // Epic flat cockpit shell: exactly this pair, with the same G-buffer
        // and depth outputs and an additional record slot at MRT6.
        {L"vs_1393C4A69E90B3F7", L"ps_0082491602416C98", false},
        {L"vs_2778CA603B194DB9", L"ps_BDF925F20369FAA1", false}, {L"vs_2778CA603B194DB9", L"ps_43A738A9467F9CB6", false},
        {L"vs_2778CA603B194DB9", L"ps_4237767EC21C819F", false}, {L"vs_28D1B2FD91879AA8", L"ps_4375B72964F386CD", true},
        // 054658: current joined station records drawn by previously stock PSs.
        {L"vs_2778CA603B194DB9", L"ps_03D864AE0E759465", false},
        {L"vs_2778CA603B194DB9", L"ps_AC7319C2ADC03F66", false},
        {L"vs_01BC4D64051EFDEF", L"ps_4C0B48DA485FD229", false},
        {L"vs_4B621C3D293A069C", L"ps_2CB80C50F6800E89", false}, {L"vs_01BC4D64051EFDEF", L"ps_3505920C4AF897A7", false},
        {L"vs_B2652AC486875E77", L"ps_BE4D858CA791CEC9", false}, {L"vs_A89938EF767C26BE", L"ps_4C6ECE5D2FCDA820", false},
        // EDHM's build of CF534B32 (issue #230); its t120 strip takes the rig's 1D dummy.
        {L"vs_B2652AC486875E77", L"ps_19F93A94D2792964", false},
        {L"vs_A89938EF767C26BE", L"ps_A67821C901672FE2", false},   // the 15:46 session's stock station draws
        {L"vs_FABC4C3582ECC7D8", L"ps_4351BB298DD54DB0", false},
        // Eye run 055427 (2026-09-26, parked close to a coriolis port): the
        // family's stock pixel shader at close range -- part of the hull sat
        // on the camera term while it drew.
        {L"vs_FABC4C3582ECC7D8", L"ps_3EC912B4E2509CC2", false},
        // The station (eye run 143416): the two stock station pairs keyed.
        {L"vs_01BC4D64051EFDEF", L"ps_8777A914179151A3", false}, {L"vs_FABC4C3582ECC7D8", L"ps_46B412B3CF0A542B", false},
        // Flight 6 (153446, the shader dump armed at a station): the station's
        // biggest pool shader and its only pixel shader; vs_889A with both of
        // its pixel shaders (ps_B46E at the station, ps_EBA9 elsewhere).
        {L"vs_6879A569958A0AB7", L"ps_CE275087FB9FAA53", false},
        {L"vs_E2DA11C67C3A1DE1", L"ps_867C016BF07CFF5F", false}, {L"vs_E2DA11C67C3A1DE1", L"ps_47AB9706D0F817FA", false},
        // Eye run 055427 (2026-09-26, parked close to a coriolis port): the
        // station's close-range stock pixel shaders -- the hull's pixel path
        // while the keyed pairs of the same families draw nothing. Dumped by
        // the 2026-09-27 shader-dump flight, harnessed, keyed.
        {L"vs_6879A569958A0AB7", L"ps_51EE1F922FD220B0", false},
        {L"vs_E2DA11C67C3A1DE1", L"ps_D058BF44A4CAFD22", false},
        // Epic 20260929, the Krait's main-menu F10 capture: the hull plating's stock
        // pixel shader, drawn unkeyed until now (a flat-only companion, flatPs). Its
        // 5 draws left 22.5% of the frame's slots stale. Passes whole on WARP: patched,
        // reflected, created, o0..o3 and depth bit-identical to the stock pair.
        {L"vs_A89938EF767C26BE", L"ps_61A9C0A713B726A2", false},
        // F10, 2026-10-08 (Frontier 13:39, a walking settlement NPC): its rigid and skinned shading pairs, keyed for VR.
        // Each passes whole: patched, reflected, created, o0..o3 and depth bit-identical, MRT6 = 2 slot + 1.
        {L"vs_67AE6A496923EFE7", L"ps_A63F538442BEB4F0", false}, {L"vs_B959D660CFF69FDF", L"ps_634A942BBE49F2BD", false},
        {L"vs_9431170286419DBA", L"ps_249A9F129BD0A4E9", false}, {L"vs_3A1F9455F5460BC6", L"ps_BDEC75BB5FD84820", false},
        // 2026-11-01 (Frontier 15:43, an NPC's hair): the hair's forward pass, keyed for VR with the second skin.
        {L"vs_2046C2F60892FFB1", L"ps_4757660E153ACDE9", false},
        // 2026-11-20 (Epic concourse): the flat hair pixel shader. Same vertex shader, flatPs.
        {L"vs_2046C2F60892FFB1", L"ps_159BB11A8C0FBC9B", false},
        // 2026-11-05 (Frontier 12:48, Holo-Me): the commander's suit and helmet, keyed for VR with the second skin.
        {L"vs_BE0937494FCBFB31", L"ps_6F6C07795D7C8ACC", false},
        // 2026-11-05 (Frontier 14:37, a bartender): an NPC's eyes, keyed for VR with the second skin.
        {L"vs_DB14AF2F2F33D220", L"ps_98B178C1002F5CBC", false},
        // 2026-12-05 (Pioneer Supplies, the shop preview): the eyes' flat pixel shader. Same vertex shader, flatPs.
        {L"vs_DB14AF2F2F33D220", L"ps_04E1EB5F97868490", false},
        // 2026-11-08 (Frontier 11:03, on foot beside the SRV at a planet): the family's stock G-buffer material that
        // refused the view for want of a source, drawn with the HDR world camera's bytes. Keyed in both profiles.
        {L"vs_01BC4D64051EFDEF", L"ps_416EFA7992C6D7CA", false},
        // 2026-11-20 (Epic bar): the family's alpha-cutout material, the station's plants. A candidate since flight 6.
        {L"vs_01BC4D64051EFDEF", L"ps_57FE400BE913432B", false},
        // 2026-11-20 (Epic bar): the light strips under the bar, a family of their own.
        {L"vs_A0857BBD1D4191AA", L"ps_B96F0248A2C17B85", false},
    };
    for (const auto& p : pairs) onePair(device, context, root, p, &check);
    // Candidates: pairs seen drawing stock that are not keyed. Each is tried
    // and its first failure printed, never failing the run -- a pair joins the
    // keyed list above (and kFamilies) only once it passes here whole.
    // Flight 6 (153446): another DE54 stock pixel shader. It is not keyed
    // while its live owner/coverage is assessed.
    const Pair candidates[] = {
        // 2026-11-08: a flat user's spell of no-supported-motion-source-pair began on this pair (an untrusted nominee at
        // frame 3986). It passes whole on WARP, but no trace has named it as the refusing draw and its camera has not been
        // compared with the HDR's, so it is not keyed: a pair with another camera would turn treated frames into refusals.
        {L"vs_01BC4D64051EFDEF", L"ps_E364F5637AB0261C", false},
        // Historical double-patch candidate: BA58 is EDVR's generated 4375
        // substitution, proven by production-patcher hashes in 162120.
        {L"vs_28D1B2FD91879AA8", L"ps_BA58469C3D6120A7", true},
        // Left for later (2026-09-29, the Krait's main-menu hangar): the flat census
        // names it when it draws; 7311054A takes an SV_Position input.
        {L"vs_4B621C3D293A069C", L"ps_7311054AB3AAE1DC", false},
    };
    for (const auto& p : candidates) {
        g_softWhy.clear();
        const bool passed = onePair(device, context, root, p, &softCheck) && g_softWhy.empty();
        if (g_lastAbsent) continue;   // onePair already said it was absent
        std::printf("  candidate: %ls + %ls: %s%s\n", p.vs, p.ps, passed ? "PASSES the harness" : "not keyable -- ",
                    passed ? "" : g_softWhy.c_str());
    }
    // Historical kSelfMarking compatibility pairs are EDVR-generated
    // substitutions, not native game producers (162120 hash proof). Preserve
    // their checks: a second patch is refused and the already-patched shader
    // writes the exact marker. S4 still drives the compatibility branch.
    std::vector<BYTE> vs4361;
    for (const auto& p : edvr::engine_velocity_family::kSelfMarking) {
        wchar_t wvs[24], wps[24];
        std::swprintf(wvs, 24, L"vs_%016llX", static_cast<unsigned long long>(p.vs));
        std::swprintf(wps, 24, L"ps_%016llX", static_cast<unsigned long long>(p.ps));
        const auto vsb = readFile(root + L"\\shaders\\" + wvs + L".dxbc");
        const auto psb = readFile(root + L"\\shaders\\" + wps + L".dxbc");
        if (g_partial && (vsb.empty() || psb.empty())) {
            ++g_absent;
            std::printf("  corpus: %ls + %ls: self-marking pair absent from this dump (--partial), skipped\n", wvs, wps);
            continue;
        }
        check(!vsb.empty() && !psb.empty(), "self-marking pair's dxbc present");
        if (vsb.empty() || psb.empty()) continue;
        if (p.vs == 0x6879A569958A0AB7ull) vs4361 = vsb;
        edvr::EngineVelocityInputs in;
        std::string why;
        check(edvr::engineVelocityDeriveInputs(vsb.data(), vsb.size(), in, why), why.c_str());
        std::vector<BYTE> patched;
        const bool refused = !edvr::engineVelocityPatchPs(psb.data(), psb.size(), in, patched, why) &&
                             why.find("target 6") != std::string::npos;
        check(refused, "self-marking pair: the patcher refuses it -- its target 6 is occupied by design");
        char name[96];
        std::snprintf(name, sizeof(name), "%ls + %ls", wvs, wps);
        const corpus_identity::Result r = corpus_identity::selfMarked(device, context, psb, in, &check, name);
        check(r.driven, "self-marking pair driven, not skipped");
        check(r.slotChecked > 0 && r.slotBad == 0,
              "self-marking compatibility: the already-patched shader writes exact slot/depth at MRT6");
    }
    if (!vs4361.empty()) lifecycle_tests::selfMarkingCase({device, context, &check}, vs4361);
}} // namespace

int wmain(int argc, wchar_t** argv) {
    bool selfTest = false;
    bool bench = false;
    bool claimOnly = false;   // --claim-check: only claim_check_tests, for mutants.py (the first failing check names the case)
    std::wstring corpusRoot;
    std::wstring realLinkRoot;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--self-test" || a == L"--dry-run") selfTest = true;
        else if (a == L"--bench") bench = true;
        else if (a == L"--claim-check") claimOnly = true;
        else if (a == L"--verbose") lifecycle_tests::g_verbose = true;
        else if (a == L"--corpus" && i + 1 < argc) corpusRoot = argv[++i];
        else if (a == L"--partial") g_partial = true;
        else if (a == L"--real-link" && i + 1 < argc) realLinkRoot = argv[++i];
        // Diagnostic, never the gate: the GPU's own device in place of WARP, for a pair WARP itself faults on
        // (EDHM's ps_CAD1F585 and its 1D strip at t120, 2026-11-16). The comparison stays stock against patched on one device.
        else if (a == L"--hardware") g_hardware = true;
        else {
            std::fprintf(stderr, "usage: engine_velocity_test --self-test | --dry-run [--corpus <edup_logs dir> [--partial]] [--real-link <edup_logs dir>] [--hardware]\n");
            return 2;
        }
    }
    if (!bench && !claimOnly && !selfTest && corpusRoot.empty() && realLinkRoot.empty()) {
        std::fprintf(stderr, "usage: engine_velocity_test --self-test | --dry-run [--corpus <edup_logs dir> [--partial]] [--real-link <edup_logs dir>]\n");
        return 2;
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    if (bench) {
        // Opt-in micro-benchmark of the job-thread observers (primary_copy_observer_tests.h); never part of the gate.
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context);
        primary_copy_observer_tests::bench::run(device.Get());
        return 0;
    }
    if (claimOnly) {
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context);
        claim_check_tests::run(device.Get(), &check);
        std::printf("engine_velocity_test: claim check: %u checks passed.\n", g_checks);
        return 0;
    }
    check(SUCCEEDED(D3D11CreateDevice(nullptr, g_hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &device, &level, &context)),
          g_hardware ? "D3D11CreateDevice HARDWARE (--hardware, diagnostic)" : "D3D11CreateDevice WARP");
    check(level >= D3D_FEATURE_LEVEL_11_0, "feature level 11");
    constexpr uint64_t shellVs = 0x1393C4A69E90B3F7ull;
    constexpr uint64_t shellPs = 0x0082491602416C98ull;
    constexpr uint64_t edgeVs = 0x01BC4D64051EFDEFull;
    constexpr uint64_t edgePs = 0x5DB94CE9F5F9596Full;
    edvr::g_runtimeProfile = edvr::RuntimeProfile::Vr;
    check(!edvr::engineVelocityPoolFamilyPair(edgeVs, edgePs) &&
          edvr::engineVelocityPoolFamilyPair(edgeVs, 0x3505920C4AF897A7ull),
          "front-face pair stays excluded from VR while existing DE54 pair remains eligible");
    check(!edvr::engineVelocityPoolFamilyVs(shellVs) &&
          !edvr::engineVelocityPoolFamilyPair(shellVs, shellPs), "cockpit shell is excluded from VR motion producer");
    edvr::g_runtimeProfile = edvr::RuntimeProfile::Flat;
    check(edvr::engineVelocityPoolFamilyPair(edgeVs, edgePs) &&
          !edvr::engineVelocityPoolFamilyPair(edgeVs, 0xE364F5637AB0261Cull),
          "flat admits only the draw-qualified front-face pair");
    check(edvr::engineVelocityPoolFamilyVs(shellVs) &&
          edvr::engineVelocityPoolFamilyPair(shellVs, shellPs), "exact cockpit shell pair is eligible in flat");
    check(!edvr::engineVelocityPoolFamilyPair(shellVs, 0xBDF925F20369FAA1ull),
          "cockpit shell does not admit another pixel shader");
    edvr::g_runtimeProfile = edvr::RuntimeProfile::LegacyVr;
    check(!edvr::engineVelocityPoolFamilyPair(edgeVs, edgePs),
          "legacy VR also excludes the flat-only front-face pair");
    constexpr uint64_t stationVs = 0x2778CA603B194DB9ull;
    constexpr uint64_t stationPs = 0x03D864AE0E759465ull;
    constexpr uint64_t detailPs = 0xAC7319C2ADC03F66ull;
    constexpr uint64_t alphaPs = 0x4C0B48DA485FD229ull;
    for (const auto profile : {edvr::RuntimeProfile::Vr, edvr::RuntimeProfile::LegacyVr, edvr::RuntimeProfile::Flat}) {
        edvr::g_runtimeProfile = profile;
        check(edvr::engineVelocityPoolFamilyPair(stationVs, stationPs) &&
              edvr::engineVelocityPoolFamilyPair(stationVs, detailPs) &&
              edvr::engineVelocityPoolFamilyPair(edgeVs, alphaPs),
              "Coriolis: the three exact qualified station pairs are eligible in each runtime profile");
        // 2026-11-20: three shaders the census showed on the station's vertex shader write EDVR's o6 marker. They are its
        // generated substitutes, never game materials, and stay unkeyed (keyed by mistake that day, then removed).
        check(!edvr::engineVelocityPoolFamilyPair(stationVs, 0xE06E61AEC72FF659ull) &&
              !edvr::engineVelocityPoolFamilyPair(stationVs, 0xDCCCEDD6AEDE0D14ull) &&
              !edvr::engineVelocityPoolFamilyPair(stationVs, 0xAD6196D0F32902A5ull),
              "Coriolis: EDVR's generated station substitutes are not keyed as game variants");
        check(edvr::engineVelocityPoolFamilyPair(0x01BC4D64051EFDEFull, 0x57FE400BE913432Bull) &&
              edvr::engineVelocityPoolFamilyPair(0xA0857BBD1D4191AAull, 0xB96F0248A2C17B85ull) &&
              !edvr::engineVelocityPoolFamilyPair(0xA0857BBD1D4191AAull, stationPs),
              "Epic bar: the plants' cutout pair and the light strips' pair are eligible in each runtime profile, the strips' alone");
        check(!edvr::engineVelocityPoolFamilyPair(stationVs, alphaPs) &&
              !edvr::engineVelocityPoolFamilyPair(edgeVs, stationPs) &&
              !edvr::engineVelocityPoolFamilyPair(edgeVs, detailPs),
              "Coriolis: a qualified pixel shader stays excluded from the other family");
        check(!edvr::engineVelocityPoolFamilyPair(stationVs, 0x123456789abcdef0ull) &&
              !edvr::engineVelocityPoolFamilyPair(0x123456789abcdef0ull, stationPs) &&
              !edvr::engineVelocityPoolFamilyPair(0xFABC4C3582ECC7D8ull, 0x06D24ACAB0DC11B3ull),
              "Coriolis: unknown pairs and the camera-following unrelated rig remain unkeyed");
    }
    // The Krait hull pair (2026-09-29): keyed for flat through the family's flat-only
    // companion slot, never for VR. Its sibling stays keyed everywhere, and the pixel
    // shaders left for later (BBE58E40's 7311054A) and a third 66DE2CAD pixel shader
    // stay unkeyed in every profile; EDHM's CAD1F585 is keyed in every profile (#230).
    constexpr uint64_t hullVs = 0xA89938EF767C26BEull, hullPs = 0x61A9C0A713B726A2ull;
    constexpr uint64_t hullSiblingPs = 0x4C6ECE5D2FCDA820ull;
    for (const auto profile : {edvr::RuntimeProfile::Vr, edvr::RuntimeProfile::LegacyVr}) {
        edvr::g_runtimeProfile = profile;
        check(!edvr::engineVelocityPoolFamilyPair(hullVs, hullPs) &&
              edvr::engineVelocityPoolFamilyPair(hullVs, hullSiblingPs),
              "VR: the hull pair stays unkeyed while its keyed sibling is untouched");
    }
    for (const auto profile : {edvr::RuntimeProfile::Vr, edvr::RuntimeProfile::LegacyVr, edvr::RuntimeProfile::Flat}) {
        edvr::g_runtimeProfile = profile;
        check(edvr::engineVelocityPoolFamilyPair(0xB2652AC486875E77ull, 0x19F93A94D2792964ull),
              "EDHM's CAD1F585 is keyed in every profile");
        check(!edvr::engineVelocityPoolFamilyPair(0x4B621C3D293A069Cull, 0x7311054AB3AAE1DCull) &&
              !edvr::engineVelocityPoolFamilyPair(hullVs, 0x818212B5F404C002ull),
              "the pixel shaders left for later stay unkeyed in every profile");
    }
    edvr::g_runtimeProfile = edvr::RuntimeProfile::Flat;
    check(edvr::engineVelocityPoolFamilyPair(hullVs, hullPs) &&
          edvr::engineVelocityPoolFamilyPair(hullVs, hullSiblingPs),
          "flat keys the hull pair beside its sibling");
    // The NPC pairs. All are keyed on flat too, motion-only (the body, face, hair and suit since the Epic concourse 2026-11-20; 8B58
    // and the eyes since 2026-12-05). The flat pixel shaders of the hair (159B, not 4757) and the eyes (04E1, not
    // 98B1) are the families' flatPs. Each pixel shader belongs to its own vertex shader only.
    struct NpcPair { uint64_t vs, ps; };
    constexpr NpcPair npcPairs[] = {
        {0x67AE6A496923EFE7ull, 0xA63F538442BEB4F0ull}, {0xB959D660CFF69FDFull, 0x634A942BBE49F2BDull},
        {0x9431170286419DBAull, 0x249A9F129BD0A4E9ull}, {0x3A1F9455F5460BC6ull, 0xBDEC75BB5FD84820ull},
        {0x2046C2F60892FFB1ull, 0x4757660E153ACDE9ull},   // 2026-11-01: the NPC hair's forward pass
        {0xBE0937494FCBFB31ull, 0x6F6C07795D7C8ACCull},   // 2026-11-05: the commander's suit and helmet
        {0xDB14AF2F2F33D220ull, 0x98B178C1002F5CBCull},   // 2026-11-05: an NPC's eyes
    };
    constexpr NpcPair flatNpcPairs[] = {
        {0x67AE6A496923EFE7ull, 0xA63F538442BEB4F0ull}, {0xB959D660CFF69FDFull, 0x634A942BBE49F2BDull},
        {0x9431170286419DBAull, 0x249A9F129BD0A4E9ull}, {0x3A1F9455F5460BC6ull, 0xBDEC75BB5FD84820ull},
        {0x2046C2F60892FFB1ull, 0x4757660E153ACDE9ull},
        {0xBE0937494FCBFB31ull, 0x6F6C07795D7C8ACCull},
        {0xDB14AF2F2F33D220ull, 0x98B178C1002F5CBCull},
    };
    constexpr NpcPair flatOnlyNpcPairs[] = {
        {0x2046C2F60892FFB1ull, 0x159BB11A8C0FBC9Bull},   // the hair (Epic concourse 2026-11-20)
        {0xDB14AF2F2F33D220ull, 0x04E1EB5F97868490ull},   // the eyes (2026-12-05, the shop preview)
    };
    static_assert(edvr::engine_velocity_family::kFamilyCount <= edvr::engine_velocity_detail::kMaxFamilies,
                  "every keyed family has its own substituted-draw counter");
    for (const auto profile : {edvr::RuntimeProfile::Vr, edvr::RuntimeProfile::LegacyVr}) {
        edvr::g_runtimeProfile = profile;
        for (const auto& a : npcPairs) {
            check(edvr::engineVelocityPoolFamilyVs(a.vs) && edvr::engineVelocityPoolFamilyPair(a.vs, a.ps),
                  "F10: each NPC pair is keyed in VR");
            for (const auto& b : npcPairs)
                if (&a != &b) check(!edvr::engineVelocityPoolFamilyPair(a.vs, b.ps),
                                    "F10: an NPC pixel shader stays keyed to its own vertex shader only");
            check(!edvr::engineVelocityPoolFamilyPair(a.vs, 0x123456789abcdef0ull), "F10: an unknown pixel shader stays unkeyed");
        }
    }
    edvr::g_runtimeProfile = edvr::RuntimeProfile::Flat;
    for (const auto& a : flatNpcPairs) {
        const int family = edvr::engine_velocity_family::familyOfVs(a.vs);
        check(edvr::engineVelocityPoolFamilyVs(a.vs) && edvr::engineVelocityPoolFamilyPair(a.vs, a.ps) &&
              edvr::engine_velocity_family::keyedPs(family, a.ps, true) &&
              !edvr::engine_velocity_family::supportedPair(a.vs, a.ps) &&
              !edvr::engine_velocity_family::flatSceneSource(family),
              "flat: the NPC families are keyed for motion and are not scene sources");
    }
    for (const auto& a : flatOnlyNpcPairs) {
        const int family = edvr::engine_velocity_family::familyOfVs(a.vs);
        check(edvr::engineVelocityPoolFamilyPair(a.vs, a.ps) && edvr::engine_velocity_family::keyedPs(family, a.ps, true) &&
              !edvr::engine_velocity_family::supportedPair(a.vs, a.ps),
              "flat: the hair's and the eyes' flat pixel shaders are keyed for motion and are not scene sources");
        check(!edvr::engine_velocity_family::skinPair(a.vs, a.ps), "flat: unproven hair and eye pixel shaders withhold E export until corpus-qualified");
    }
    check(edvr::engine_velocity_family::skinPair(0xFABC4C3582ECC7D8ull, 0x3EC912B4E2509CC2ull),
          "skin export: the corpus-qualified 61AE+4504 pair keeps its E export");
    edvr::g_runtimeProfile = edvr::RuntimeProfile::Vr;
    for (const auto& a : flatOnlyNpcPairs) {
        check(!edvr::engineVelocityPoolFamilyPair(a.vs, a.ps),
              "VR: the hair's and the eyes' flat pixel shaders stay unkeyed");
    }
    edvr::g_runtimeProfile = edvr::RuntimeProfile::LegacyVr;
    shader_tests::run({device.Get(), context.Get(), &check});
    overlay_depth_gpu_tests::run(device.Get(), context.Get(), &check);
    emit_tests::run({&check});
    math_tests::run({device.Get(), context.Get(), &check});
    consumer_tests::run({device.Get(), context.Get(), &check});
    for (const auto& primary : emit_tests::g_joinedPrimary)
        consumer_tests::run({device.Get(), context.Get(), &check},primary.data(),101);
    capture_tests::run(device.Get(),context.Get(),&check);
    primary_copy_tests::run(device.Get(),context.Get(),&check);
    primary_copy_observer_tests::run(device.Get(),&check);
    claim_check_tests::run(device.Get(),&check);
    panel_tests::run({device.Get(), context.Get(), &check});
    lifecycle_tests::run({device.Get(), context.Get(), &check});
    flat_lazy_tests::run({device.Get(), context.Get(), &check});
    discovery_lazy_tests::run({device.Get(), context.Get(), &check});
    flat_domain_tests::run({device.Get(), context.Get(), &check});
    source_free_tests::run({device.Get(), context.Get(), &check});
    pin_tests::run({device.Get(), context.Get(), &check});
    copier_tests::run({device.Get(), context.Get(), &check});
    unkeyed_tests::run({&check});
    profile_switch_tests::run({device.Get(), context.Get(), &check});
    if (!realLinkRoot.empty()) {
        const Pair edge{L"vs_01BC4D64051EFDEF", L"ps_5DB94CE9F5F9596F", false};
        check(onePair(device.Get(), context.Get(), realLinkRoot, edge, &check),
              "captured DE54/PS91 real VS link and G-buffer equivalence");
    }
    if (!corpusRoot.empty()) corpus(device.Get(), context.Get(), corpusRoot);
    // Last: it fills both remember tables to their cap for the rest of the process.
    remember_cap_tests::run({device.Get(), context.Get(), &check});
    std::printf("engine_velocity_test: %u checks passed%s%s%s.\n", g_checks,
                corpusRoot.empty() ? "" : (g_absent ? " including the real shader corpus (PARTIAL: some pairs absent from the dump)"
                                                    : " including the real shader corpus"),
                realLinkRoot.empty() ? "" : " including the captured real VS link",
                g_absent ? (" [" + std::to_string(g_absent) + " absent]").c_str() : "");
    return 0;
}
