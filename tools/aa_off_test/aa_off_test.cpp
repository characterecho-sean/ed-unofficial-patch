// aa_off_test -- the AA-off draw path and the cheap instruments it rides on (2026-10-13).
//
//   Cut B: draw_fast_path.h's decisions, the same functions vscreen.cpp's draw thunks and bind hooks call. A model
//          of a run of draws (a claimed draw, a gate-open draw, an unclaimed one) counts the verdict scopes, the
//          engine velocity calls and the shadow records the thunks would make. The model is a transcription of the
//          thunk's branches; the real thunks cannot run without a device, so the rig pins the decisions they take.
//   Cut C: map_wait.h's call counts (exact) and sampled ticks (scaled at take), and map_wait_sample.h's sampler.
//   Cut D: gpu_frame_timing.h's gpuFrameCommandIfLive, with a counting stub for the out-of-line gpuFrameCommand:
//          with the instrument off, no call is made; on, every call is made.
//   Cut E: classifier_memo.h (built 2026-10-27, the ui_depth eye-draw memo): a call hits only when something is stored, both halves
//          of its key equal the stored key and the stored exit is a plain decline; a moved generation or epoch is a miss.
//   Cut F: vs_may_want.h (build 2, #152): the byte stored beside the bound vertex shader's hash. A clear bit means the subscriber's own
//          pure predicate rejects every pixel shader for that vertex shader; hash 0 and the shipped shaders are "may want".
//   Cut H: draw_call_flags.h (build 6, item 3, #184): a draw's own flags and the pure "which second issues for these flags and this verdict" function vscreen.cpp's
//          forwardWithVerdict calls: a skipped or blocked draw issues nothing, a layered draw issues neither coverage nor hologram, the planet coverage needs only the owner,
//          and the pending clear is for the draw that set a pending flag alone.
//
// Exit codes: 0 pass, 1 a check failed, 2 usage. --dry-run touches nothing.
#include "../../src/common/gpu_disjoint_clock.h"
#include "../../src/d3d11/classifier_memo.h"
#include "../../src/d3d11/draw_call_flags.h"
#include "../../src/d3d11/draw_fast_path.h"
#include "../../src/d3d11/frame_span_tile.h"
#include "../../src/d3d11/gpu_frame_timing.h"
#include "../../src/d3d11/map_wait.h"
#include "../../src/d3d11/vs_may_want.h"

// The frame span holds at most kFrameSpanSlots pairs of two timestamps each (gpu_census.cpp); every one must fit the
// clock's per-record lease budget (kLeases, 512), or a pair would be refused rather than held.
static_assert(edvr::kFrameSpanSlots * 2u <= edvr::DisjointClock::kLeases,
              "the frame span's timestamps fit the disjoint clock's lease budget");

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <cmath>
#include <cstdint>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace edvr {

// The stub of gpu_frame_timing.cpp's out-of-line call, counting what the thunks would have made.
static unsigned g_gpuCommandCalls = 0;
void gpuFrameCommand(ID3D11DeviceContext*) noexcept { ++g_gpuCommandCalls; }

namespace detail {
thread_local bool g_gpuFrameInternal = false;
std::atomic<bool> g_gpuFrameCommandLive{false};
std::atomic<bool> g_frameWorkArmed{false};
}  // namespace detail

// The stub of gpu_census.cpp's first-command hook (2026-10-14), counting the calls the armed branch makes.
static unsigned g_frameWorkCalls = 0;
void frameWorkFirstCommand(ID3D11DeviceContext*) noexcept { ++g_frameWorkCalls; }

}  // namespace edvr

namespace {

int g_failed = 0, g_checks = 0;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}

// Cut B: the fast-path decision over all 32 input combinations.
void testFastPathTable() {
    unsigned taken = 0, mismatch = 0;
    for (unsigned bits = 0; bits < 32; ++bits) {
        const edvr::DrawPathInputs in{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, (bits & 16) != 0};
        const bool expect = !in.claimed && in.aaOff && !in.gateWanted && !in.engineVelocityLive && !in.vrWorld;
        const bool got = edvr::drawFastPathTaken(in);
        taken += got;
        mismatch += got != expect;
    }
    check(mismatch == 0, "fast path: the decision matches its rule for all 32 input combinations");
    check(taken == 1, "fast path: exactly one combination takes it (AA off, no claim, no gate, no engine velocity, no world route)");
    // Each non-AA-off or claimed or gate-open or EV-live or world-route draw is kept on the full path.
    const edvr::DrawPathInputs base{true, false, false, false, false};
    check(edvr::drawFastPathTaken(base), "fast path: the unclaimed AA-off draw is taken");
    edvr::DrawPathInputs c = base; c.claimed = true;
    check(!edvr::drawFastPathTaken(c), "fast path: a fix-claimed draw keeps the full path");
    c = base; c.gateWanted = true;
    check(!edvr::drawFastPathTaken(c), "fast path: an open subscriber gate keeps the full path");
    c = base; c.engineVelocityLive = true;
    check(!edvr::drawFastPathTaken(c), "fast path: live engine velocity (a diagnostic) keeps the full path");
    c = base; c.vrWorld = true;
    check(!edvr::drawFastPathTaken(c), "fast path: the VR world route keeps the full path");
    c = base; c.aaOff = false;
    check(!edvr::drawFastPathTaken(c), "fast path: AA on never takes it (behaviour with AA on is unchanged)");
}

// F201: the marker fix's bind. forwardWithVerdict binds the patched b0 for a draw the UI layer took (the layer's bracket) and, with the temporal path off, for the game's own single issue:
// markerFixBindWanted over all four (layered, temporal path) combinations, and the fast path's claim for a decided draw.
void testMarkerFixBind() {
    check(edvr::markerFixBindWanted(true, true), "marker bind: layered with a temporal mode on: bound (as before)");
    check(!edvr::markerFixBindWanted(false, true), "marker bind: not layered with a temporal mode on (the layer stood down, or no family): not bound, as before (the DLSS path is unchanged)");
    check(edvr::markerFixBindWanted(true, false), "marker bind: layered with the temporal mode off cannot happen, and would be bound");
    check(edvr::markerFixBindWanted(false, false), "marker bind: not layered with the temporal mode off (Anti-aliasing off, no layer): bound, on the game's own issue (F201)");
    // with a temporal mode on the answer is `layered`, bit for bit
    bool same = true;
    for (int l = 0; l < 2; ++l) same = same && edvr::markerFixBindWanted(l != 0, true) == (l != 0);
    check(same, "marker bind: with a temporal mode on the predicate is `layered` exactly");
    // the fast path: a decided draw is claimed while the AA is off; a draw nothing decided still is not; with the AA on nothing changes (the path is never taken there)
    check(!edvr::drawClaimed(false, false) && edvr::drawClaimed(true, false) && edvr::drawClaimed(false, true) && edvr::drawClaimed(true, true), "claim: a verdict or a pending marker decision claims the draw");
    const auto fast = [](bool aaOff, bool verdictClaims, bool pending) {
        // drawPathFast: the pending flag is asked only while the AA is off
        return edvr::drawFastPathTaken(edvr::DrawPathInputs{aaOff, false, false, false, edvr::drawClaimed(verdictClaims, aaOff && pending)});
    };
    check(fast(true, false, false), "claim: AA off, nothing decided: the fast path is taken, as before");
    check(!fast(true, false, true), "claim: AA off, a marker decision pending: the full path, where the bind is (F201)");
    check(!fast(true, true, false) && !fast(true, true, true), "claim: AA off, a verdict claims it: the full path, as before");
    check(!fast(false, false, false) && !fast(false, false, true) && !fast(false, true, true), "claim: AA on never takes the fast path, pending or not (unchanged)");
}

// F201: the wiring, by a scan of the sources (this rig runs from the repository root, as build.bat does): vscreen.cpp's bind uses the predicate and keeps the Begin and End calls, nothing
// returns between them, drawPathFast claims a decided draw, and every write of native on foot's pending decision mirrors the flag the fast path reads.
static std::string slurpFile(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
// Is `line` (compared with its indentation and line end trimmed) one of text's lines between from and to? A line that is
// commented out does not match.
static bool codeLineBetween(const std::string& text, size_t from, size_t to, const std::string& line) {
    if (from == std::string::npos || to == std::string::npos || from >= to) return false;
    for (size_t at = from; at < to;) {
        size_t eol = text.find('\n', at);
        if (eol == std::string::npos || eol > to) eol = to;
        std::string code = text.substr(at, eol - at);
        const size_t first = code.find_first_not_of(" \t");
        const size_t last = code.find_last_not_of(" \t\r");
        code = first == std::string::npos ? std::string() : code.substr(first, last - first + 1);
        if (code == line) return true;
        at = eol + 1;
    }
    return false;
}
static size_t countOf(const std::string& text, const std::string& needle) {
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) ++n;
    return n;
}
void testMarkerFixWiring() {
    const std::string v = slurpFile("src/d3d11/vscreen.cpp"), n = slurpFile("src/d3d11/native_on_foot.cpp");
    check(!v.empty() && !n.empty(), "marker bind wiring: vscreen.cpp and native_on_foot.cpp open (run from the repository root)");
    const std::string line = "const bool markerFixed = markerFixBindWanted(layered, temporalPassWantsFssChrome()) && owner && nativeOnFootMarkerFixLive() && nativeOnFootMarkerFixBegin(self);";
    check(countOf(v, line) == 1 && countOf(v, "nativeOnFootMarkerFixBegin(self)") == 1 && countOf(v, "layered && owner && nativeOnFootMarkerFixLive()") == 0,
          "marker bind wiring: the bind asks markerFixBindWanted(layered, the temporal path), once, and the old layered-only expression is gone");
    check(countOf(v, "if (markerFixed) nativeOnFootMarkerFixEnd(self);") == 1, "marker bind wiring: End is called once, on markerFixed");
    const size_t begin = v.find(line), end = v.find("if (markerFixed) nativeOnFootMarkerFixEnd(self);");
    bool noReturn = begin != std::string::npos && end != std::string::npos && begin < end;
    for (size_t at = begin; noReturn && at < end;) {
        const size_t eol = v.find('\n', at);
        std::string code = v.substr(at, (eol == std::string::npos ? end : eol) - at);
        const size_t comment = code.find("//");
        if (comment != std::string::npos) code.erase(comment);
        for (size_t r = code.find("return"); r != std::string::npos; r = code.find("return", r + 1)) {
            const bool wordStart = r == 0 || !(std::isalnum(static_cast<unsigned char>(code[r - 1])) || code[r - 1] == '_');
            const bool wordEnd = r + 6 >= code.size() || !(std::isalnum(static_cast<unsigned char>(code[r + 6])) || code[r + 6] == '_');
            if (wordStart && wordEnd) noReturn = false;
        }
        if (eol == std::string::npos) break;
        at = eol + 1;
    }
    check(noReturn, "marker bind wiring: no return between the bind and its End, so End is reached on every path where Begin bound");
    check(countOf(v, "drawClaimed(v != DrawVerdict::kNone, aaOff && nativeOnFootMarkerFixPending())") == 1,
          "marker bind wiring: drawPathFast claims a decided draw, asking the flag only while the AA is off");
    check(countOf(n, "g_fix.pending = true;") == 2 && countOf(n, "g_nativeOnFootMarkerFixPending.store(true, std::memory_order_relaxed);") == 2 &&
              countOf(n, "g_fix.pending = false;") == 2 && countOf(n, "g_nativeOnFootMarkerFixPending.store(false, std::memory_order_relaxed);") == 3,
          "marker bind wiring: every write of the pending decision mirrors the flag the fast path reads (two sets, two clears, and the shutdown's)");
}

// The marker probe's Map tee reads a watched buffer's description from the buffer, never from hookedMap's MapMemo: the memo keys it by address and
// keeps it, so a buffer the game re-creates at a freed address would arrive with the old buffer's size (on 337337 the marker composite's instance
// stream, 557,056 bytes, arrived as 21,400). Red before 8df99496: the tee took bufferDescKnown/bufferBytes/bufferStride from the memo.
void testMarkerProbeMapDesc() {
    const std::string v = slurpFile("src/d3d11/vscreen.cpp"), n = slurpFile("src/d3d11/native_on_foot.cpp"), h = slurpFile("src/d3d11/native_on_foot.h");
    check(!v.empty() && !n.empty() && !h.empty(), "probe map desc: vscreen.cpp, native_on_foot.cpp and native_on_foot.h open (run from the repository root)");
    check(countOf(h, "void nativeOnFootMarkerProbeMap(ID3D11Resource* resource, void* data, int mapType);") == 1 &&
              countOf(v, "nativeOnFootMarkerProbeMap(res, mapped->pData, static_cast<int>(type));") == 1 && countOf(v, "knownBuf") == 0,
          "probe map desc: the tee takes the resource, its data and the map type only; hookedMap passes no memoised description");
    const std::string sig = "void nativeOnFootMarkerProbeMap(ID3D11Resource* res, void* data, int mapType) {";
    const size_t at = n.find(sig), lambda = at == std::string::npos ? at : n.find("auto ensureDesc = [&] {", at), body = lambda == std::string::npos ? lambda : n.find("\n    };", lambda);
    const std::string head = lambda == std::string::npos ? std::string() : n.substr(at, lambda - at);
    const std::string desc = body == std::string::npos ? std::string() : n.substr(lambda, body - lambda);
    check(countOf(n, sig) == 1 && countOf(head, "bool descQueried = false;") == 1 && countOf(head, "byteWidth = 0;") == 1 && countOf(head, "stride = 0;") == 1,
          "probe map desc: the tee starts with no description, so every watched branch asks for one");
    check(countOf(desc, "res->GetType(&dim);") == 1 && countOf(desc, "->GetDesc(&d);") == 1 && countOf(desc, "byteWidth = d.ByteWidth;") == 1 &&
              countOf(desc, "stride = d.StructureByteStride;") == 1,
          "probe map desc: ensureDesc reads GetType and GetDesc from the resource itself");
}

// Cut B: the bind records. Only AA off with engine velocity closed skips VsSrv33 and Blend.
void testBindShadows() {
    check(edvr::bindShadowsSkipped(true, false), "bind shadows: skipped with AA off and engine velocity closed");
    check(!edvr::bindShadowsSkipped(true, true), "bind shadows: recorded while engine velocity is live");
    check(!edvr::bindShadowsSkipped(false, false), "bind shadows: recorded with AA on");
    check(!edvr::bindShadowsSkipped(false, true), "bind shadows: recorded with AA on and engine velocity live");
}

// Cut B: a model of the thunks over a run of draws. The model is the branch structure of hookedDraw / hookedDrawIndexed
// / hookedDrawInstanced: the verdict decides the scope; the fast path decides the scope and engine velocity; an
// unclaimed owner draw calls engine velocity on the full path only.
struct DrawTally {
    unsigned scopes = 0;          // forwardWithVerdict scopes entered
    unsigned engineVelocity = 0;  // engineVelocityBeforeDraw calls
    unsigned fastDraws = 0;       // draws issued directly (fast path)
    unsigned realDraws = 0;       // game draws issued, either way
};

DrawTally runDraws(bool aaOff, bool gateWanted, unsigned draws, unsigned claimEvery) {
    DrawTally t;
    for (unsigned i = 0; i < draws; ++i) {
        const bool claimed = claimEvery && (i % claimEvery) == 0;
        const edvr::DrawPathInputs in{aaOff, gateWanted, false, false, claimed};
        const bool fast = edvr::drawFastPathTaken(in);
        if (!fast && !claimed) ++t.engineVelocity;   // the full path's engineVelocityBeforeDraw on an unclaimed owner draw
        if (fast) {
            ++t.fastDraws;
        } else {
            ++t.scopes;
        }
        ++t.realDraws;
    }
    return t;
}

void testThunkModel() {
    // AA off, gate closed, no claims: every draw is fast, no scope, no engine velocity call.
    DrawTally a = runDraws(true, false, 1000, 0);
    check(a.fastDraws == 1000 && a.scopes == 0 && a.engineVelocity == 0 && a.realDraws == 1000,
          "thunk model: AA off, no subscriber, no claims: all 1000 draws skip the scope and engine velocity");
    // AA off, every 10th draw claimed: the claimed draws keep the full path, the rest are fast.
    DrawTally b = runDraws(true, false, 1000, 10);
    check(b.scopes == 100 && b.fastDraws == 900, "thunk model: every claimed draw (100 of 1000) keeps the full path");
    check(b.engineVelocity == 0, "thunk model: no unclaimed draw calls engine velocity while AA is off");
    // AA off with an open gate (a subscriber on): nothing is fast, every draw keeps the full path.
    DrawTally c = runDraws(true, true, 1000, 0);
    check(c.fastDraws == 0 && c.scopes == 1000, "thunk model: an open subscriber gate keeps every draw on the full path");
    // AA on: nothing is fast, whatever the gate and the claims.
    DrawTally d = runDraws(false, false, 1000, 10);
    check(d.fastDraws == 0 && d.scopes == 1000 && d.engineVelocity == 900,
          "thunk model: AA on keeps the full path (unclaimed draws still call engine velocity, as before)");
}

// Cut B: the bind-side model across an AA toggle (on, then off, then on). Recorded binds only when the records are
// wanted; the frame boundary invalidates skipped slots once they are wanted again.
void testBindToggle() {
    unsigned recorded = 0, skipped = 0;
    bool skippedFlag = false;
    // The sequence is AA on, on, off, off, off, on, on: aaOff is the negation.
    const bool aaOffSequence[] = {false, false, true, true, true, false, false};
    for (bool aaOff : aaOffSequence) {
        for (unsigned bind = 0; bind < 10; ++bind) {
            if (edvr::bindShadowsSkipped(aaOff, false)) {
                ++skipped;
                skippedFlag = true;
            } else {
                ++recorded;
            }
        }
        // The frame boundary: skipped slots are invalidated once the records are wanted again.
        if (skippedFlag && !edvr::bindShadowsSkipped(aaOff, false)) skippedFlag = false;
    }
    check(recorded == 40 && skipped == 30, "bind toggle: 40 binds recorded, 30 skipped across on-on-off-off-off-on-on");
    check(!skippedFlag, "bind toggle: back on, the skipped flag is cleared by the frame boundary");
}

// Cut C: the sampler and the scaling.
void testSampler() {
    uint32_t seq = 0;
    unsigned sampled = 0;
    unsigned firstAt = 0;
    for (unsigned i = 1; i <= 1600; ++i) {
        if (edvr::mapWaitSampleNext(seq)) {
            if (!sampled) firstAt = i;
            ++sampled;
        }
    }
    check(sampled == 100, "sampler: 1 in 16 -- 100 of 1600 calls are sampled");
    check(firstAt == 16, "sampler: the first sampled call is the 16th");
    check(edvr::mapWaitScaleSampled(3) == 48, "sampler: a sampled total scales by 16");
    check(edvr::mapWaitScaleSampled(0) == 0, "sampler: an empty total scales to zero");
}

// Cut C: the Map totals through the real map_wait.cpp: calls exact, ticks scaled by the rate at take.
void testMapTotals() {
    edvr::mapWaitTake();   // zero the totals
    for (int i = 0; i < 1600; ++i) edvr::mapWaitCall(D3D11_MAP_WRITE_DISCARD);
    for (int i = 0; i < 100; ++i) edvr::mapWaitCall(D3D11_MAP_READ);
    edvr::mapWaitNote(D3D11_MAP_READ, 1000);     // one sampled read of 1000 ticks
    edvr::mapWaitNote(D3D11_MAP_WRITE, 500);     // one sampled write of 500 ticks
    const edvr::MapWaitTotals t = edvr::mapWaitTake();
    check(t.writeCalls == 1600 && t.readCalls == 100, "map totals: call counts are exact (1600 writes, 100 reads)");
    check(t.readTicks == 16000 && t.writeTicks == 8000, "map totals: the sampled ticks are scaled by 16 at take");
    check(t.longestTicks == 1000, "map totals: the longest call is a measured one, not scaled");
    const edvr::MapWaitTotals again = edvr::mapWaitTake();
    check(again.readCalls == 0 && again.writeCalls == 0 && again.readTicks == 0,
          "map totals: taking zeroes the window");
}

// Cut D: the inline guard. With the instrument off, the thunks make no call; on, every call is made.
void testGpuGuard() {
    using namespace edvr;
    // The work span's arm (2026-10-14): one more relaxed load in the same gate. Armed, every command reaches the first-command
    // hook; disarmed, none does, and the frame's first command is the one that begins the span.
    detail::g_frameWorkArmed.store(false, std::memory_order_relaxed);
    g_frameWorkCalls = 0;
    for (int i = 0; i < 100; ++i) gpuFrameCommandIfLive(nullptr);
    check(g_frameWorkCalls == 0, "work span: disarmed, no command reaches the first-command hook");
    detail::g_frameWorkArmed.store(true, std::memory_order_relaxed);
    for (int i = 0; i < 100; ++i) gpuFrameCommandIfLive(nullptr);
    check(g_frameWorkCalls == 100, "work span: armed, every command reaches the first-command hook");
    detail::g_frameWorkArmed.store(false, std::memory_order_relaxed);
    detail::g_gpuFrameCommandLive.store(false, std::memory_order_relaxed);
    g_gpuCommandCalls = 0;
    for (int i = 0; i < 1000; ++i) gpuFrameCommandIfLive(nullptr);
    check(g_gpuCommandCalls == 0, "gpu guard: with app_gpu_timing off, 1000 thunk calls make no gpuFrameCommand call");
    detail::g_gpuFrameCommandLive.store(true, std::memory_order_relaxed);
    g_gpuCommandCalls = 0;
    for (int i = 0; i < 1000; ++i) gpuFrameCommandIfLive(nullptr);
    check(g_gpuCommandCalls == 1000, "gpu guard: with app_gpu_timing on, every thunk call is made");
    detail::g_gpuFrameInternal = true;   // inside EDVR's own GPU timing call: never re-entered
    g_gpuCommandCalls = 0;
    gpuFrameCommandIfLive(nullptr);
    check(g_gpuCommandCalls == 0, "gpu guard: the reentrancy flag suppresses the call");
    detail::g_gpuFrameInternal = false;
    detail::g_gpuFrameCommandLive.store(false, std::memory_order_relaxed);
}

// The overlay's GPU TIME tile (2026-10-14): the application mean when it has samples; with the application clock off, the
// frame span when a pair has completed; "--" with its reason before either.
void testGpuTimeTile() {
    char v[16], sub[160];
    bool shown = edvr::gpuTimeTileText(true, 12.34, false, 0.0, "reason", v, sizeof(v), sub, sizeof(sub));
    check(shown && std::strcmp(v, "12.3") == 0 && std::strstr(sub, "application render") != nullptr,
          "tile: with app_gpu_timing on and samples, the application mean is shown");
    // Application clock off (no app samples) and one frame span completed: a number, labelled as the span.
    shown = edvr::gpuTimeTileText(false, 0.0, true, 4.26, "reason", v, sizeof(v), sub, sizeof(sub));
    check(shown && std::strcmp(v, "4.3") == 0, "tile: app clock off with a completed frame span shows that number");
    check(std::strstr(sub, "frame GPU work span (first command to last; includes GPU idle inside the frame)") != nullptr,
          "tile: the work span carries the required label (first command to last; includes GPU idle inside the frame)");
    // Nothing completed yet: "--" with the reason, never a number.
    shown = edvr::gpuTimeTileText(false, 0.0, false, 0.0, "frame GPU span: no sample yet", v, sizeof(v), sub, sizeof(sub));
    check(!shown && std::strcmp(v, "--") == 0 && std::strcmp(sub, "frame GPU span: no sample yet") == 0,
          "tile: '--' appears only when no sample has completed yet, with its reason");
    // A tiny buffer truncates, never overruns.
    char tiny[2];
    edvr::gpuTimeTileText(false, 0.0, true, 123.4, "", tiny, sizeof(tiny), sub, sizeof(sub));
    check(std::strlen(tiny) < sizeof(tiny), "tile: a short value buffer is truncated, not overrun");
}

// The work span against the frame period (2026-10-14), in a simulated slack frame: 90 Hz, the GPU idle until the game's first command,
// then busy briefly, then idle until the next boundary. The work span is first command to door end; the boundary-to-boundary figure
// is the frame period. The arithmetic only (frameWorkSpanMs); the GPU's own timestamps are not simulated here.
void testFrameWorkSlack() {
    const double period = 1000.0 / 90.0;   // 11.11 ms at 90 Hz
    // One slack frame: the first command at 6.0 ms into the frame, the door end at 8.5 ms. The span is the work, not the period.
    const double slack = edvr::frameWorkSpanMs(6.0, 8.5);
    check(slack > 0.0 && slack < period, "work span: a slack frame's span is less than the frame period (11.1 ms at 90 Hz)");
    check(std::fabs(slack - 2.5) < 1e-9, "work span: the span is the door end minus the first command");
    // A sequence of slack frames: every span stays under the period, and the boundary-to-boundary figure would be the period each time.
    bool allUnder = true;
    for (int i = 0; i < 100; ++i) {
        const double first = 4.0 + (i % 5) * 0.5;      // the GPU starts the frame's work between 4.0 and 6.0 ms
        const double end = first + 2.0 + (i % 3) * 0.7; // and works for 2.0 to 3.4 ms
        const double span = edvr::frameWorkSpanMs(first, end);
        allUnder = allUnder && span > 0.0 && span < period;
    }
    check(allUnder, "work span: every frame of a 100-frame slack run is under the frame period");
    check(edvr::frameWorkSpanMs(8.0, 7.0) == 0.0, "work span: an out-of-order pair clamps to zero, not a negative frame");
}

// The in-headset fps overlay's line (2026-10-14): it chose its GPU figure on its own and only the tile learned the work span, so a flight with
// the application clock off read "gpu -- ms". Now both call chooseGpuTime; this runs the choice and the line the overlay prints.
void testOverlayLine() {
    char line[120];
    using edvr::GpuTimeSource;
    // Clock off, a span in the series: a number, from the work span.
    edvr::GpuTimeChoice c = edvr::chooseGpuTime(false, false, true, 4.26, true, 3.0);
    check(c.source == GpuTimeSource::WorkSpan && std::fabs(c.ms - 4.26) < 1e-9, "overlay: clock off with the series holding spans picks the work span mean");
    edvr::overlayLineText(line, sizeof(line), 89.6, c, "cpu", true, 2.34);
    check(std::strcmp(line, "90 fps   gpu 4.3 ms   cpu 2.3 ms") == 0, "overlay: clock off with a span prints a number in the line");
    // Clock off, the series aged out but a pair completed: the last pair.
    c = edvr::chooseGpuTime(false, false, false, 0.0, true, 5.04);
    check(c.source == GpuTimeSource::WorkSpan && std::fabs(c.ms - 5.04) < 1e-9, "overlay: clock off, series empty, a completed pair: the last pair");
    // Clock off, no span anywhere: "--", never a number.
    c = edvr::chooseGpuTime(false, false, false, 0.0, false, 0.0);
    edvr::overlayLineText(line, sizeof(line), 90.0, c, "cpu", false, 0.0);
    check(c.source == GpuTimeSource::None && std::strcmp(line, "90 fps   gpu -- ms   cpu -- ms") == 0,
          "overlay: clock off with no span prints '--'");
    // Clock on keeps today's behaviour: the application mean when ready and sampled, else '--' (the work span is never read).
    c = edvr::chooseGpuTime(true, true, true, 12.34, true, 4.0);
    check(c.source == GpuTimeSource::ApplicationRender && std::fabs(c.ms - 12.34) < 1e-9, "overlay: clock on and ready shows the application render mean");
    c = edvr::chooseGpuTime(true, false, true, 12.34, true, 4.0);
    check(c.source == GpuTimeSource::None, "overlay: clock on but the snapshot not ready is '--', not the span");
    c = edvr::chooseGpuTime(true, true, false, 0.0, true, 4.0);
    check(c.source == GpuTimeSource::None, "overlay: clock on with no application samples is '--', not the span");
    edvr::overlayLineText(line, sizeof(line), 72.0, edvr::chooseGpuTime(true, true, true, 9.96, false, 0.0), "cpu (pre-submit)", true, 6.0);
    check(std::strcmp(line, "72 fps   gpu 10.0 ms   cpu (pre-submit) 6.0 ms") == 0, "overlay: clock on prints the application mean and the stand-in label");
    // A short buffer truncates, never overruns.
    char tiny[8];
    edvr::overlayLineText(tiny, sizeof(tiny), 90.0, c, "cpu", true, 1.0);
    check(std::strlen(tiny) < sizeof(tiny), "overlay: a short line buffer is truncated, not overrun");
    // The census field the log parser reads (tools\edup_log.py --gpu-work-span): its exact text.
    char field[160];
    edvr::formatFrameWorkSpanField(field, sizeof(field), 0, 0, 0, 0.0);
    check(std::strcmp(field, "frame work span: completed 0, skipped 0, invalid 0, last - ms") == 0, "census field: nothing completed prints 'last -'");
    edvr::formatFrameWorkSpanField(field, sizeof(field), 5400, 3, 2, 4.2567);
    check(std::strcmp(field, "frame work span: completed 5400, skipped 3, invalid 2, last 4.257 ms") == 0, "census field: counts and the last pair in ms");
}

// ---- Cut E: classifier_memo.h -------------------------------------------------------------------------------------------------------

// A hit needs something stored, both halves of the key equal AND the stored exit to be a plain decline; every other call is a miss.
void testMemoHit() {
    using namespace edvr::classifiermemo;
    Memo m;
    const Key k{5, 7};
    check(!hit(m, k), "memo: nothing stored is a miss");
    check(!hit(m, Key{0, 0}), "memo: nothing stored is a miss even for the zero key");
    store(m, k, Exit::kPlainDecline);
    check(hit(m, k), "memo: both halves equal after a plain decline is a hit");
    check(!hit(m, Key{6, 7}), "memo: a moved generation is a miss");
    check(!hit(m, Key{5, 8}), "memo: a moved epoch is a miss");
    check(!hit(m, Key{6, 8}), "memo: both moved is a miss");
    check(!hit(m, Key{4, 7}) && !hit(m, Key{5, 6}), "memo: a key that moved backwards is a miss as well, never a hit");
    check(!hit(m, Key{0, 0}), "memo: the zero key does not match a stored one");
    // The stored exit decides what an equal key means.
    store(m, k, Exit::kOther);
    check(!hit(m, k), "memo: an equal key after an exit that was not a plain decline is a miss");
    check(!hit(m, Key{6, 7}) && !hit(m, Key{5, 8}), "memo: a moved key after a non-plain exit is a miss as well");
    store(m, k, Exit::kPlainDecline);
    check(hit(m, k), "memo: storing the plain decline again restores the hit");
    store(m, Key{9, 9}, Exit::kPlainDecline);
    check(!hit(m, k) && hit(m, Key{9, 9}), "memo: a later store replaces the earlier key");
    invalidate(m);
    check(!hit(m, Key{9, 9}) && !m.stored, "memo: invalidate forgets the answer, so the same key misses");
    // Both classifiers keep a memo of their own: storing in one leaves the other alone.
    Memo eye, holo;
    store(eye, k, Exit::kPlainDecline);
    check(!hit(holo, k) && hit(eye, k), "memo: two memos are independent");
    // Over a grid of keys against one stored key, exactly the stored key after a plain decline hits.
    unsigned hits = 0;
    for (uint32_t g = 3; g < 8; ++g) {
        for (uint32_t e = 3; e < 8; ++e) {
            for (int plain = 0; plain < 2; ++plain) {
                Memo c;
                store(c, Key{5, 5}, plain ? Exit::kPlainDecline : Exit::kOther);
                if (hit(c, Key{g, e})) ++hits;
            }
        }
    }
    check(hits == 1, "memo: over a grid of keys and exits exactly one cell is a hit");
}

// A model of a run of draws through the memo, as uiDepthOnEyeDraw drives it: key, hit test, and on a miss the full run's exit stored.
void testMemoRun() {
    using namespace edvr::classifiermemo;
    Memo m;
    unsigned fullRuns = 0;
    const auto call = [&](Key now, Exit exitIfRun) {
        if (hit(m, now)) return true;
        ++fullRuns;
        store(m, now, exitIfRun);
        return false;
    };
    const Key a{10, 3}, b{11, 3}, c{11, 4};
    check(!call(a, Exit::kPlainDecline), "run: the first call finds nothing stored and runs in full");
    check(call(a, Exit::kPlainDecline) && call(a, Exit::kPlainDecline), "run: the repeats hit");
    check(!call(b, Exit::kOther), "run: a draw whose bindings moved runs in full, and its exit is not a plain decline");
    check(!call(b, Exit::kOther), "run: its repeat finds the key but not a plain decline, so it runs in full again");
    check(!call(a, Exit::kPlainDecline), "run: back to the plain draw, the generation has moved");
    check(call(a, Exit::kPlainDecline), "run: ...and it hits again");
    check(!call(c, Exit::kPlainDecline), "run: a bump of both runs in full");
    check(!call(Key{11, 5}, Exit::kPlainDecline), "run: an epoch move alone runs in full");
    check(fullRuns == 6, "run: of nine calls three hit and six ran in full");
}

void usage() {
    std::puts("usage: aa_off_test --self-test | --dry-run");
}

}  // namespace

// Cut F: the may-want byte against the subscribers' own predicates.
void testVsMayWant() {
    using namespace edvr;
    check(vsMayWantByte(0) == kVsMayWantAll, "may want: hash 0 (a shader EDVR never hashed) wants every subscriber");
    // The shipped shaders: each subscriber's vertex shader keeps its own bit set.
    for (const ScreenMotionPair& p : kScreenMotionUiPairs) {
        check((vsMayWantByte(p.vs) & kVsMayScreenUi) != 0, "may want: each screen motion UI vertex shader keeps its bit");
        check(screenMotionUiPair(p.vs, p.ps), "may want: the pair table answers its own rows");
    }
    check((vsMayWantByte(kScreenMotionRecognizePair.vs) & kVsMayScreenRecognize) != 0, "may want: the recognised screen's vertex shader keeps its bit");
    for (uint64_t vs : kWeaponMotionFamilyVs) check((vsMayWantByte(vs) & kVsMayWeaponMotion) != 0, "may want: each weapon motion vertex shader keeps its bit");
    check((vsMayWantByte(kUiVsPanel) & kVsMayUiFamily) != 0 && (vsMayWantByte(kUiVsLoader) & kVsMayUiFamily) != 0,
          "may want: the panel and loader vertex shaders always run the family check (its probe records them)");
    check((vsMayWantByte(kUiVsScopeMark) & kVsMayUiFamily) != 0, "may want: the scope mark's vertex shader always runs the family check (runtime arming)");
    check((vsMayWantByte(kUiVsOnFootHudA) & kVsMayUiFamily) != 0 && (vsMayWantByte(kUiVsOnFootHudB) & kVsMayUiFamily) != 0,
          "may want: the on-foot HUD's vertex shaders always run the family check (runtime on-foot state)");
    // Random shaders: a clear bit implies the subscriber's predicate rejects the vertex shader whatever the pixel shader.
    uint64_t x = 0x9E3779B97F4A7C15ull;
    auto next = [&] { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return x; };
    unsigned clear[4] = {0, 0, 0, 0}, wrong = 0;
    for (unsigned i = 0; i < 20000; ++i) {
        const uint64_t vs = next(), ps = next();
        const uint8_t m = vsMayWantByte(vs);
        if (!(m & kVsMayScreenUi)) { ++clear[0]; wrong += screenMotionUiPair(vs, ps); }
        if (!(m & kVsMayScreenRecognize)) { ++clear[1]; wrong += screenMotionRecognizePair(vs, ps); }
        if (!(m & kVsMayWeaponMotion)) { ++clear[2]; wrong += weaponMotionFamilyHash(vs); }
        if (!(m & kVsMayUiFamily)) ++clear[3];
    }
    check(wrong == 0, "may want: a clear bit never hides a vertex shader the subscriber's predicate accepts (random shaders)");
    check(clear[0] == 20000 && clear[1] == 20000 && clear[2] == 20000 && clear[3] == 20000, "may want: an unknown shader clears every bit");
    // One-token mutants of the shipped shaders: the bit is a function of the vertex shader alone, so a neighbour must not inherit it.
    unsigned inherited = 0;
    for (const ScreenMotionPair& p : kScreenMotionUiPairs)
        for (int bit = 0; bit < 64; ++bit) inherited += ((vsMayWantByte(p.vs ^ (1ull << bit)) & kVsMayScreenUi) != 0) != screenMotionUiPairVs(p.vs ^ (1ull << bit));
    check(inherited == 0, "may want: the bit tracks the predicate exactly (mutants of the screen motion shaders)");
    // The skip helpers read one bit each.
    check(!vsMaySkip(kVsMayWantAll, kVsMayScreenUi) && vsMaySkip(0, kVsMayScreenUi),
          "may want: a bit set never skips, a bit clear always does");
}

// Cut H: a draw's own flags (draw_call_flags.h).
void testDrawCallFlags() {
    using namespace edvr;
    DrawCallFlags none;
    check(!none.uiDepth && !none.holoDepth && !none.composite && !none.planetPending && !none.worldScreenPending, "flags: a fresh DrawCallFlags is all false (what every early return of beginPanelOverride leaves)");
    check(!drawCallOwnsPending(none), "flags: a draw that set no pending flag owns none (a foreign-context draw never clears the module's)");
    DrawCallFlags planet; planet.planetPending = true;
    DrawCallFlags screen; screen.worldScreenPending = true;
    DrawCallFlags depth; depth.uiDepth = true; depth.holoDepth = true; depth.composite = true;
    check(drawCallOwnsPending(planet) && drawCallOwnsPending(screen) && !drawCallOwnsPending(depth), "flags: only a planet or world-screen pending flag makes a draw the owner of the pending clear");
    DrawCallFlags all; all.uiDepth = all.holoDepth = all.composite = all.planetPending = all.worldScreenPending = true;
    // An ordinary owner draw with every flag set: every second issue is asked for.
    DrawReissues r = drawReissuesFor(all, true, false);
    check(r.uiDepthCoverage && r.hologram && r.planet && r.worldScreen, "reissues: an owner draw, not layered, issues the coverage, the hologram passes, the planet and the world screen");
    // Layered: the take is not in the eye's colour, so the coverage, the hologram passes and the world screen are skipped; the planet coverage has no layered test.
    r = drawReissuesFor(all, true, true);
    check(!r.uiDepthCoverage && !r.hologram && r.planet && !r.worldScreen, "reissues: a layered draw skips the coverage, the hologram passes and the world screen, and keeps the planet's (as before)");
    // A foreign-context draw: its flags are false, so nothing is issued on that context (#184's first stale consumer).
    r = drawReissuesFor(none, false, false);
    check(!r.uiDepthCoverage && !r.hologram && !r.planet && !r.worldScreen, "reissues: a draw with no flags of its own issues nothing (a foreign context never takes another draw's)");
    // The planet and the world screen need the owner.
    r = drawReissuesFor(all, false, false);
    check(r.uiDepthCoverage && r.hologram && !r.planet && !r.worldScreen, "reissues: the planet and world-screen coverage need the owner context");
    // Every combination of the five flags, the owner and layered: a second issue never appears without its own flag.
    unsigned wrong = 0;
    for (unsigned bits = 0; bits < 128; ++bits) {
        DrawCallFlags f;
        f.uiDepth = bits & 1; f.holoDepth = bits & 2; f.composite = bits & 4; f.planetPending = bits & 8; f.worldScreenPending = bits & 16;
        const bool owner = bits & 32, layered = bits & 64;
        const DrawReissues x = drawReissuesFor(f, owner, layered);
        wrong += (x.uiDepthCoverage && !f.uiDepth) + (x.hologram && !f.holoDepth) + (x.planet && !(f.planetPending && owner)) + (x.worldScreen && !(f.worldScreenPending && owner && !layered));
        wrong += (f.uiDepth && !layered && !x.uiDepthCoverage) + (f.holoDepth && !layered && !x.hologram) + (f.planetPending && owner && !x.planet);
    }
    check(wrong == 0, "reissues: over all 128 flag, owner and layered combinations a second issue is made exactly when its own flag and its conditions hold");
}

void testMapMemo() {
    using namespace edvr;
    // 1024-slot Fibonacci MapMemo hash: range check and low collision on stride-64 heap pointers.
    check(kMapMemoSlots == 1024u, "mapMemo: sized to 1024 slots");
    bool seen[kMapMemoSlots] = {};
    unsigned distinct64 = 0, distinct256 = 0;
    bool inRange = true;
    for (uintptr_t i = 0; i < 256; ++i) {
        const void* ptr = reinterpret_cast<const void*>(uintptr_t(0x10000000u) + i * 64u);
        const size_t idx = mapMemoIndex(ptr);
        if (idx >= kMapMemoSlots) { inRange = false; continue; }
        if (!seen[idx]) {
            seen[idx] = true;
            ++distinct256;
            if (i < 64) ++distinct64;
        }
    }
    check(inRange, "mapMemo: mapMemoIndex always lands within [0, 1024)");
    check(distinct64 == 64u && distinct256 >= 200u, "mapMemo: Fibonacci hash spreads stride-64 addresses without 64-slot wrap thrash");
}

// The memo's address is not an identity (draw_fast_path.h, MapMemoEntry): a buffer destroyed and re-created at the same address
// must be described afresh at its next Map. The 337337 flight's numbers: a slot memoised at 21,400 bytes, the instance stream
// re-created there at 655,360. mapMemoLookup is the function hookedMap calls; mapMemoForget is what the create hooks call.
void testMapMemoForget() {
    using namespace edvr;
    static MapMemoEntry table[kMapMemoSlots];
    uint32_t describedBytes = 21400u, describedStride = 0u;
    int describes = 0;
    const auto describe = [&](void*, uint32_t* bytes, uint32_t* stride) { ++describes; *bytes = describedBytes; *stride = describedStride; };
    void* const a = reinterpret_cast<void*>(uintptr_t(0x2A7F0040u));
    const MapMemoEntry& first = mapMemoLookup(table, a, describe);
    check(describes == 1 && first.byteWidth == 21400u, "mapMemo forget: a first Map of an address asks the resource");
    describedBytes = 999u;
    const MapMemoEntry& hit = mapMemoLookup(table, a, describe);
    check(describes == 1 && hit.byteWidth == 21400u, "mapMemo forget: a second Map of the same live resource is a hit (no COM call)");
    // the game destroys that buffer and creates the instance stream at the same address
    describedBytes = 655360u; describedStride = 64u;
    mapMemoForget(table, a);
    const MapMemoEntry& fresh = mapMemoLookup(table, a, describe);
    check(describes == 2 && fresh.byteWidth == 655360u && fresh.stride == 64u,
          "mapMemo forget: a create at a memoised address makes the next Map re-read the new buffer's ByteWidth and stride (was the destroyed buffer's 21,400)");
    // a create at another address sharing the slot leaves the slot's own entry alone
    void* b = nullptr;
    for (uintptr_t i = 1; i < (1u << 20) && !b; ++i) {
        void* const candidate = reinterpret_cast<void*>(uintptr_t(0x2A7F0040u) + i * 64u);
        if (mapMemoIndex(candidate) == mapMemoIndex(a)) b = candidate;
    }
    check(b != nullptr, "mapMemo forget: found an address sharing the slot");
    mapMemoForget(table, b);
    mapMemoForget(table, nullptr);
    const MapMemoEntry& kept = mapMemoLookup(table, a, describe);
    check(describes == 2 && kept.byteWidth == 655360u, "mapMemo forget: a create at another address in the slot, or a null create, keeps the slot's entry");
    // a texture (describe leaves both 0) re-created as a buffer at its address
    void* const t = reinterpret_cast<void*>(uintptr_t(0x3B000080u));
    describedBytes = 0u; describedStride = 0u;
    mapMemoLookup(table, t, [&](void*, uint32_t*, uint32_t*) { ++describes; });
    mapMemoForget(table, t);
    describedBytes = 5360u;
    const MapMemoEntry& asBuffer = mapMemoLookup(table, t, describe);
    check(describes == 4 && asBuffer.byteWidth == 5360u, "mapMemo forget: a buffer created where a texture was memoised is a buffer at its next Map");
    // and the reverse: a texture created where a buffer was memoised (a holds 655,360 and stride 64). mapBufferDesc leaves
    // both outputs untouched for a texture, so the lookup must clear them itself before it asks.
    mapMemoForget(table, a);
    const MapMemoEntry& asTexture = mapMemoLookup(table, a, [&](void*, uint32_t*, uint32_t*) { ++describes; });
    check(describes == 5 && asTexture.byteWidth == 0u && asTexture.stride == 0u,
          "mapMemo forget: a texture created where a buffer was memoised clears both byteWidth and stride");
    // a null resource never reads a slot: a forgotten slot holds null with the forgotten resource's sizes still in it
    void* z = nullptr;
    for (uintptr_t i = 1; i < (1u << 24) && !z; ++i) {
        void* const candidate = reinterpret_cast<void*>(i * 64u);
        if (mapMemoIndex(candidate) == mapMemoIndex(nullptr)) z = candidate;
    }
    check(z != nullptr, "mapMemo forget: found an address sharing the null pointer's slot");
    describedBytes = 4096u; describedStride = 16u;
    mapMemoLookup(table, z, describe);
    mapMemoForget(table, z);
    const int before = describes;
    const MapMemoEntry& none = mapMemoLookup(table, nullptr, describe);
    check(describes == before && none.byteWidth == 0u && none.stride == 0u,
          "mapMemo forget: a null lookup returns an empty entry, not the forgotten resource's sizes in the null pointer's slot");
}

// The same pair across threads ("a read interleaved with a write"): two creator threads each re-create their own address, the
// two sharing one slot, while the Map thread fills the slot. Per round each creator changes its resource's size, forgets the
// address and publishes the round (release), as the game hands a new pointer on; the Map thread looks each address up once
// its round is published (acquire). The rounds alternate which address the Map thread asks first, so the slot always holds an
// address its creator is about to re-create: without the forget that lookup is a stale hit. The other creator's forget runs
// meanwhile against the same slot, so a forget clearing an entry it does not own would show too (as a miss, counted).
void testMapMemoForgetThreads() {
    using namespace edvr;
    static MapMemoEntry table[kMapMemoSlots];
    struct Creator {
        void* addr = nullptr;
        uint32_t base = 0;
        std::atomic<uint32_t> size{0};
        std::atomic<uint32_t> published{0};
    };
    Creator c[2];
    c[0].addr = reinterpret_cast<void*>(uintptr_t(0x4C000040u));
    for (uintptr_t i = 1; i < (1u << 20) && !c[1].addr; ++i) {
        void* const candidate = reinterpret_cast<void*>(uintptr_t(0x4C000040u) + i * 64u);
        if (mapMemoIndex(candidate) == mapMemoIndex(c[0].addr)) c[1].addr = candidate;
    }
    check(c[1].addr != nullptr, "mapMemo threads: found two addresses sharing one slot");
    if (!c[1].addr) return;
    c[0].base = 100000u;
    c[1].base = 900000u;
    constexpr uint32_t kRounds = 4000;
    std::atomic<uint32_t> consumed{0};
    std::atomic<bool> abandon{false};
    const auto creator = [&](Creator& me) {
        for (uint32_t r = 1; r <= kRounds; ++r) {
            while (consumed.load(std::memory_order_acquire) < r - 1) {
                if (abandon.load(std::memory_order_relaxed)) return;
                std::this_thread::yield();
            }
            me.size.store(me.base + r, std::memory_order_relaxed);   // the game's new resource at the same address
            mapMemoForget(table, me.addr);
            me.published.store(r, std::memory_order_release);
        }
    };
    std::thread t0(creator, std::ref(c[0])), t1(creator, std::ref(c[1]));
    uint32_t stale = 0, describes = 0, lookups = 0;
    const auto describe = [&](void* res, uint32_t* bytes, uint32_t*) {
        ++describes;
        *bytes = (res == c[0].addr ? c[0] : c[1]).size.load(std::memory_order_relaxed);
    };
    const auto started = std::chrono::steady_clock::now();
    bool timedOut = false;
    for (uint32_t r = 1; r <= kRounds && !timedOut; ++r) {
        for (int k = 0; k < 2 && !timedOut; ++k) {
            Creator& who = c[(r + k) & 1];   // round 1 asks c[1] then c[0]; each round starts with the address the slot holds
            while (who.published.load(std::memory_order_acquire) < r) {
                if (std::chrono::steady_clock::now() - started > std::chrono::seconds(20)) { timedOut = true; break; }
                std::this_thread::yield();
            }
            if (timedOut) break;
            ++lookups;
            if (mapMemoLookup(table, who.addr, describe).byteWidth != who.base + r) ++stale;
        }
        consumed.store(r, std::memory_order_release);
    }
    if (timedOut) abandon.store(true, std::memory_order_relaxed);
    t0.join();
    t1.join();
    check(!timedOut && lookups == 2 * kRounds, "mapMemo threads: every round ran (no hang)");
    check(stale == 0, "mapMemo threads: no lookup across 4000 rounds of re-creates on two colliding addresses read a destroyed resource's size");
    check(describes == lookups, "mapMemo threads: every lookup after a re-create asked the resource (the slot never kept a re-created address)");
}

// The forget's wiring, by a scan of the sources: every create hook that can hand back a mappable resource (CreateBuffer,
// CreateTexture1D, CreateTexture3D through hookedDevCreate; CreateTexture2D through its own hook) forgets the address, and
// hookedMap reads the memo through mapMemoLookup over the one static table vScreenMapMemoForget clears.
void testMapMemoForgetWiring() {
    const std::string d = slurpFile("src/d3d11/device_hook.cpp"), v = slurpFile("src/d3d11/vscreen.cpp");
    check(!d.empty() && !v.empty(), "mapMemo wiring: device_hook.cpp and vscreen.cpp open (run from the repository root)");
    const std::string forget = "if (SUCCEEDED(hr) && out && *out) vScreenMapMemoForget(*out);";
    check(countOf(d, forget) == 2, "mapMemo wiring: two create hooks forget the new resource's address");
    // Each forget is a code line (not commented out) inside its own hook, after the real create and before the hook's
    // `if (self == g_state->device)`: it runs for every device's creates, not only ours.
    const size_t dev = d.find("HRESULT STDMETHODCALLTYPE hookedDevCreate(");
    const size_t devCall = dev == std::string::npos ? dev : d.find("const HRESULT hr = g_state->realDevCreate[Slot](", dev);
    const size_t devOurs = devCall == std::string::npos ? devCall : d.find("if (self == g_state->device)", devCall);
    check(codeLineBetween(d, devCall, devOurs, "if constexpr (Slot == kDevCreateBuffer || Slot == kDevCreateTexture1D || Slot == kDevCreateTexture3D) {") &&
              codeLineBetween(d, devCall, devOurs, forget),
          "mapMemo wiring: hookedDevCreate forgets a new buffer's, 1D and 3D texture's address, for every device, before its own-device branch");
    const size_t tex = d.find("HRESULT STDMETHODCALLTYPE hookedCreateTexture2D(");
    const size_t texCall = tex == std::string::npos ? tex : d.find("const HRESULT hr = createTexture2DForwarded(", tex);
    const size_t texOurs = texCall == std::string::npos ? texCall : d.find("if (self == g_state->device)", texCall);
    check(codeLineBetween(d, texCall, texOurs, forget),
          "mapMemo wiring: hookedCreateTexture2D forgets a new 2D texture's address, for every device, before its own-device branch");
    check(countOf(v, "mapMemoLookup(g_mapMemo, res,") == 1 &&
              countOf(v, "void vScreenMapMemoForget(const void* res) { mapMemoForget(g_mapMemo, res); }") == 1 &&
              countOf(v, "MapMemoEntry g_mapMemo[kMapMemoSlots];") == 1,
          "mapMemo wiring: hookedMap looks up, and vScreenMapMemoForget clears, the one static table");
}

namespace {

std::string readTextFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string extractFunctionBody(const std::string& text, const char* signature) {
    const size_t at = text.find(signature);
    if (at == std::string::npos) return {};
    const size_t open = text.find('{', at);
    if (open == std::string::npos) return {};
    int depth = 0;
    for (size_t i = open; i < text.size(); ++i) {
        if (text[i] == '{') ++depth;
        else if (text[i] == '}' && --depth == 0) return text.substr(open, i - open + 1);
    }
    return {};
}

// Extracts 64-bit hex literals (0x + 16 hex digits) from a line or snippet.
std::vector<uint64_t> extractHex64(const std::string& line) {
    std::vector<uint64_t> out;
    for (size_t i = 0; i + 18 <= line.size(); ++i) {
        if (line[i] == '0' && (line[i + 1] == 'x' || line[i + 1] == 'X')) {
            bool ok = true;
            for (size_t j = 0; j < 16; ++j) {
                if (!std::isxdigit(static_cast<unsigned char>(line[i + 2 + j]))) { ok = false; break; }
            }
            if (ok && (i + 18 == line.size() || !std::isxdigit(static_cast<unsigned char>(line[i + 18])))) {
                out.push_back(std::strtoull(line.c_str() + i + 2, nullptr, 16));
                i += 17;
            }
        }
    }
    return out;
}

// Finds any unregistered 64-bit hex literal appearing on a bindingShaderHash(BindSlot::Vs) line.
std::vector<uint64_t> findUnregisteredInlineVsLiterals(const std::string& text) {
    std::vector<uint64_t> bad;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        const std::string line = nl == std::string::npos ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        if (line.find("bindingShaderHash(BindSlot::Vs)") == std::string::npos) continue;
        // Skip comments before the call.
        const size_t cpos = line.find("//");
        const size_t bpos = line.find("bindingShaderHash(BindSlot::Vs)");
        if (cpos != std::string::npos && cpos < bpos) continue;
        // Restrict scan to the comparison clause attached to BindSlot::Vs (stop before BindSlot::Ps / && / || / ;).
        size_t stop = line.size();
        for (const char* sep : {"BindSlot::Ps", "&&", "||", ";"}) {
            const size_t sp = line.find(sep, bpos);
            if (sp != std::string::npos && sp < stop) stop = sp;
        }
        for (uint64_t h : extractHex64(line.substr(bpos, stop - bpos))) {
            if (edvr::vsMayBypassWorld(edvr::vsDrawFlagsByte(h))) bad.push_back(h);
        }
    }
    return bad;
}

}  // namespace

void testWorldBypassAndRegistryScan() {
    using namespace edvr;
    // Hash 0 (unhashed / null VS) must set every bit and block bypass.
    check(vsDrawFlagsByte(0) == kVsMayWantAllWithBypass, "world bypass: hash 0 sets all bits including kVsMayBlocksWorldBypass");
    check(!vsMayBypassWorld(vsDrawFlagsByte(0)), "world bypass: hash 0 blocks world bypass");
    check(kVsMayWantAll == 0x1Fu && kVsMayBlocksWorldBypass == 0x20u, "world bypass: kVsMayWantAll stays 0x1F and bypass block bit is 0x20");

    // Every exported VS constant from the owning feature headers blocks world bypass.
    std::vector<uint64_t> ownedVs;
    for (uint64_t h : detail::kBillboardVs) ownedVs.push_back(h);
    ownedVs.push_back(kNightVisionVs);
    ownedVs.push_back(kRemlokOnFootVisorVs);
    ownedVs.push_back(kOptimizedStationSunVs);
    ownedVs.push_back(nofoot::f157::kCoatPackVs);
    ownedVs.push_back(kIntroCompositeVsHash);
    ownedVs.push_back(kFssPanelColorVs);
    ownedVs.push_back(kFssPanelPrepassVs);
    ownedVs.push_back(kCelestialPatchVs);
    ownedVs.push_back(kPlanetSurfaceVs);
    ownedVs.push_back(kSolarSurfaceVs);
    ownedVs.push_back(kWorldScreenVs);
    ownedVs.push_back(kUiDepthSmokeVs);
    ownedVs.push_back(kUiDepthRingVs);
    ownedVs.push_back(kUiDepthNullPsMeshVs);
    ownedVs.push_back(kUiDepthGuiVectorVs);
    ownedVs.push_back(kUiDepthGuiTextVs);
    ownedVs.push_back(kUiDepthGuiIconsVs);
    for (const auto& fam : srv_turret::kFamilies) ownedVs.push_back(fam.vs);
    ownedVs.push_back(srv_turret::kGunnerSheetVs);
    ownedVs.push_back(srv_turret::kGunnerSheetAltVs);
    ownedVs.push_back(srv_turret::kGunnerCardsVs);
    ownedVs.push_back(srv_turret::kSchematicTerrainVs);
    ownedVs.push_back(srv_turret::kRadarIconVs);
    ownedVs.push_back(mapui::kVsPanelA);
    ownedVs.push_back(mapui::kVsPanelC);
    ownedVs.push_back(concourse::kPaneFamilyVs);
    ownedVs.push_back(kFlatStarPreVs);
    ownedVs.push_back(kFlatStarSurfaceVs);
    ownedVs.push_back(kFlatStarInstancedVs);
    ownedVs.push_back(kFlatStarQuadAVs);
    ownedVs.push_back(kFlatStarQuadBVs);
    ownedVs.push_back(kFlatStarRingVs);
    ownedVs.push_back(kFlatStarArcsVs);
    ownedVs.push_back(kFlatStarJetSourceVs);
    ownedVs.push_back(kFlatStarJetAddVs);
    ownedVs.push_back(kFlatStarFlareVs);
    ownedVs.push_back(kUiVsPanel);
    ownedVs.push_back(kUiVsLoader);
    ownedVs.push_back(kUiVsScopeMark);
    ownedVs.push_back(kUiVsOnFootHudA);
    ownedVs.push_back(kUiVsOnFootHudB);
    ownedVs.push_back(kHoloPanel);
    ownedVs.push_back(kHoloWorldMarkers[0]);
    ownedVs.push_back(kHoloFamiliesBuiltIn[0]);
    ownedVs.push_back(kScreenMotionRecognizePair.vs);
    ownedVs.push_back(kScreenMotionUiPairs[0].vs);

    unsigned blockedMisses = 0;
    for (uint64_t vs : ownedVs) {
        if (vsMayBypassWorld(vsDrawFlagsByte(vs))) ++blockedMisses;
    }
    check(blockedMisses == 0, "world bypass: every feature-exported VS constant blocks world bypass");

    // Known world-mesh VS (including offscreen-only weapon-motion shared VS 0xB2652AC486875E77) allow bypass.
    const uint64_t allowedVs[] = {
        0x2778CA603B194DB9ull, 0x28D1B2FD91879AA8ull, 0x01BC4D64051EFDEFull,
        0xB2652AC486875E77ull, 0xFABC4C3582ECC7D8ull,
    };
    unsigned allowedMisses = 0;
    for (uint64_t vs : allowedVs) {
        if (!vsMayBypassWorld(vsDrawFlagsByte(vs))) ++allowedMisses;
    }
    check(allowedMisses == 0, "world bypass: main world-mesh VS allow eye-pass bypass (offscreen weapon-motion bit does not block eye bypass)");

    // Static scan 1: vsBlocksWorldBypassExtra in vs_may_want.h must contain ZERO raw hex literals (single-owner rule).
    const std::string vsMayText = readTextFile("src/d3d11/vs_may_want.h");
    const std::string extraBody = extractFunctionBody(vsMayText, "inline bool vsBlocksWorldBypassExtra");
    check(!extraBody.empty(), "world bypass scan: found vsBlocksWorldBypassExtra in src/d3d11/vs_may_want.h");
    check(extraBody.find("0x") == std::string::npos && extraBody.find("0X") == std::string::npos,
          "world bypass scan: vsBlocksWorldBypassExtra contains zero duplicated hex literals");

    // Static scan 2: every file in src/d3d11 reading bindingShaderHash(BindSlot::Vs) must be audited,
    // and every runtime-gated or bypass-executed file's token must exist in tryWorldMeshBypassX.
    const std::string vscreenText = readTextFile("src/d3d11/vscreen.cpp");
    const std::string bypassBody = extractFunctionBody(vscreenText, "tryWorldMeshBypassX(");
    check(!bypassBody.empty(), "world bypass scan: found tryWorldMeshBypassX in src/d3d11/vscreen.cpp");

    struct VsReaderAudit {
        const char* file;
        const char* bypassPin;  // nullptr if covered by VS registry or non-VR/non-DrawIndexedInstanced path
    };
    // Complete audit of every file in src/d3d11 that reads bindingShaderHash(BindSlot::Vs).
    // Adding a new VS matcher file anywhere in src/d3d11 without registering it fails this scan.
    const VsReaderAudit kAudit[] = {
        // Registered by feature-owned VS exports in vsDrawFlagsByte:
        {"fss_panel.cpp", nullptr},
        {"intro_curve.cpp", nullptr},
        {"intro_curve.h", nullptr},
        {"night_vision.cpp", nullptr},
        {"optimized_station.cpp", nullptr},
        {"particle_fix.cpp", nullptr},
        {"remlok_fix.cpp", nullptr},
        {"remlok_fix.h", nullptr},
        {"screen_motion.cpp", nullptr},
        {"srv_turret.cpp", nullptr},
        {"ui_depth.cpp", nullptr},
        {"ui_layer.cpp", nullptr},
        {"vr_star_glow.cpp", "vrStarGlowWanted()"},
        {"vscreen.cpp", nullptr},
        // Executed directly inside tryWorldMeshBypassX:
        {"concourse_pane.cpp", "ConcoursePaneScope"},
        {"depth_probe.cpp", "depthProbeNoteDrawFast"},
        {"engine_velocity.cpp", "engineVelocityBeforeDraw"},
        // Runtime-gated off in tryWorldMeshBypassX or non-VR / non-DrawIndexedInstanced:
        {"blend_probe.cpp", "drawCensusArmed()"},
        {"cockpit_glass_probe.cpp", "cockpitGlassProbeLive()"},
        {"flat_runtime.cpp", nullptr},        // flat profile only
        {"flat_temporal.cpp", "flatTemporalCapturing()"},
        {"fss_reveal.cpp", nullptr},          // DrawInstanced / Draw only (no DrawIndexedInstanced)
        {"gpu_pass_profile.cpp", "drawCensusArmed()"},
        {"native_on_foot.cpp", "nativeOnFootSpawnLive()"},
        {"object_probe.cpp", "objectProbeEyeDrawNeedsCall"},
        {"vr_camera_census.cpp", nullptr},    // matches kScreenMotionRecognizePair.vs (0x354FFA688F456FB6, registered)
        {"vr_world_route.cpp", "g_vrWorldWants"},
    };
    auto isAudited = [&](const std::string& fname) {
        for (const auto& a : kAudit) {
            if (fname == a.file) return true;
        }
        return false;
    };
    // Control check: an unregistered new VS matcher file is rejected by the audit lookup.
    check(!isAudited("new_unregistered_vs_fix.cpp"),
          "world bypass scan (control): unregistered VS matcher file is rejected");

    unsigned missingPins = 0;
    for (const auto& a : kAudit) {
        if (a.bypassPin && bypassBody.find(a.bypassPin) == std::string::npos) {
            std::printf("FAIL: bypass pin missing in tryWorldMeshBypassX for %s: %s\n", a.file, a.bypassPin);
            ++missingPins;
        }
    }
    check(missingPins == 0, "world bypass scan: every bypass-executed and runtime-gated VS reader is pinned in tryWorldMeshBypassX");

    unsigned unregisteredFiles = 0;
    unsigned unregisteredInlineHashes = 0;
    unsigned scannedFiles = 0;
    for (const auto& entry : std::filesystem::directory_iterator("src/d3d11")) {
        if (!entry.is_regular_file()) continue;
        const std::string ext = entry.path().extension().string();
        if (ext != ".h" && ext != ".cpp") continue;
        const std::string fname = entry.path().filename().string();
        const std::string content = readTextFile(entry.path());
        if (content.find("bindingShaderHash(BindSlot::Vs)") == std::string::npos) continue;
        ++scannedFiles;
        if (!isAudited(fname)) {
            std::printf("FAIL: unregistered bindingShaderHash(BindSlot::Vs) reader in src/d3d11/%s\n", fname.c_str());
            ++unregisteredFiles;
        }
        for (uint64_t h : findUnregisteredInlineVsLiterals(content)) {
            std::printf("FAIL: unregistered inline VS literal 0x%016llX in src/d3d11/%s\n",
                        static_cast<unsigned long long>(h), fname.c_str());
            ++unregisteredInlineHashes;
        }
    }
    check(scannedFiles >= 20, "world bypass scan: walked live src/d3d11 VS reader files");
    check(unregisteredFiles == 0, "world bypass scan: every src/d3d11 VS reader file is registered or audited");
    check(unregisteredInlineHashes == 0, "world bypass scan: every inline bindingShaderHash(BindSlot::Vs) hex literal blocks bypass");

    // Control check: a synthetic unregistered inline VS literal is caught, while a PS literal on the same line is ignored.
    const auto mutantBad = findUnregisteredInlineVsLiterals(
        "if (bindingShaderHash(BindSlot::Vs) == 0x1122334455667788ull || bindingShaderHash(BindSlot::Ps) == 0xCFE84157BC76E921ull) return true;\n");
    check(mutantBad.size() == 1 && mutantBad[0] == 0x1122334455667788ull,
          "world bypass scan (control): synthetic unregistered inline VS matcher is caught without false-flagging PS");

    // Pure WorldBypassInputs contract: every guard bit blocks bypass when flipped.
    const WorldBypassInputs base{
        true, true, true, 120u, 1u, false, true, true, true, true, true, true, true
    };
    check(worldBypassTaken(base), "world bypass: steady eligible world draw takes bypass");
    auto checkBlocks = [&](auto mutate, const char* msg) {
        WorldBypassInputs x = base;
        mutate(x);
        check(!worldBypassTaken(x), msg);
    };
    checkBlocks([](WorldBypassInputs& x) { x.ownerCtx = false; }, "world bypass: foreign context declines");
    checkBlocks([](WorldBypassInputs& x) { x.gateWanted = false; }, "world bypass: closed gate declines (uses AA-off path)");
    checkBlocks([](WorldBypassInputs& x) { x.rtv0EyeValid = false; }, "world bypass: non-eye or stale RTV0 declines");
    checkBlocks([](WorldBypassInputs& x) { x.indexCount = 0; }, "world bypass: zero index count declines");
    checkBlocks([](WorldBypassInputs& x) { x.indexCount = 6; }, "world bypass: count <= 6 quad declines");
    checkBlocks([](WorldBypassInputs& x) { x.instances = 0; }, "world bypass: zero instances declines");
    checkBlocks([](WorldBypassInputs& x) { x.panelSizeCheckActive = true; x.indexCount = 64; }, "world bypass: count <= 64 declines when panel curve or distance is active");
    {
        WorldBypassInputs x = base;
        x.panelSizeCheckActive = true;
        x.indexCount = 65;
        check(worldBypassTaken(x), "world bypass: count > 64 still takes bypass when panel curve or distance is active");
    }
    checkBlocks([](WorldBypassInputs& x) { x.vsBypassAllowed = false; }, "world bypass: fix/UI VS declines");
    checkBlocks([](WorldBypassInputs& x) { x.depthProbeReady = false; }, "world bypass: uncached depthProbe DSV declines");
    checkBlocks([](WorldBypassInputs& x) { x.uiDepthCleanHit = false; }, "world bypass: uiDepth memo miss declines");
    checkBlocks([](WorldBypassInputs& x) { x.uiLayerHdrSafe = false; }, "world bypass: kind-2 target / blocked UI layer declines");
    checkBlocks([](WorldBypassInputs& x) { x.uiLayerOtherQuiet = false; }, "world bypass: active after-UI watch on unverified target declines");
    checkBlocks([](WorldBypassInputs& x) { x.rigidDrawSettled = false; }, "world bypass: unsettled rigid scene draw declines");
    checkBlocks([](WorldBypassInputs& x) { x.noActiveProbeOrFix = false; }, "world bypass: active probe or fix declines");
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--dry-run") == 0) {
        std::puts("aa_off_test: dry run, nothing written");
        return 0;
    }
    if (argc != 2 || std::strcmp(argv[1], "--self-test") != 0) {
        usage();
        return 2;
    }
    testFastPathTable();
    testMarkerFixBind();
    testMarkerFixWiring();
    testMarkerProbeMapDesc();
    testBindShadows();
    testThunkModel();
    testBindToggle();
    testSampler();
    testMapTotals();
    testGpuGuard();
    testGpuTimeTile();
    testFrameWorkSlack();
    testOverlayLine();
    testMemoHit();
    testMemoRun();
    testVsMayWant();
    testDrawCallFlags();
    testMapMemo();
    testMapMemoForget();
    testMapMemoForgetThreads();
    testMapMemoForgetWiring();
    testWorldBypassAndRegistryScan();
    std::printf("aa_off_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
