#pragma once
// The AA-off draw path (vscreen.cpp's draw thunks and binding hooks, 2026-10-13). Pure decisions, so the rig
// (tools/aa_off_test) runs the same functions the thunks call.
//
// With VR's temporal anti-aliasing off, every consumer of the engine-record velocity shadows stands down (engine
// velocity is closed, PROVEN in engine_velocity.h's gate), and the draw thunks still ran a verdict scope, an
// engine velocity check and the shadow records for every draw. The fast path skips those, and only for a draw that
// is unclaimed by any fix: the verdict is kNone AND the subscriber gate (draw_gate.h, the forty-term list of every
// feature that acts on a draw) is closed. A gate that is open means some feature may act, so the full path runs.
//
// Readers of the two shadows the bind hooks record (binding_shadow.h), checked 2026-10-13 by grep over src\:
//   VsSrv33  -- engine_velocity.h:159; engine_velocity.cpp:1272, 1385, 2913. Engine velocity only.
//   Blend    -- engine_velocity.h:159; engine_velocity.cpp:935, 1867, 1875, 1890, 1923, 2912. Engine velocity only.
//   VsCb1    -- engine velocity (as above) AND flat_runtime.cpp:5151, 5159 and flat_temporal.cpp:1052, 1061, 1088.
//               Another reader exists, so VsCb1 is recorded whatever the AA mode.
// bindingAudit (vscreen.cpp) reads the VS shadow only; ui_layer.cpp reads PsSrv0..1; the PS-set self-marking
// note (engineVelocityNoteSelfMarkingPs) is the draw-path census's counter, so it stays on the PS hook.
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace edvr {

// The loads the draw thunks take. All relaxed; none is a lock or a call beyond the atomics themselves.
struct DrawPathInputs {
    bool aaOff;               // VR's fix.temporal_aa reads off (vscreen's config refresh)
    bool gateWanted;          // draw_gate.h: some subscriber may act on a draw this frame
    bool engineVelocityLive;  // engine-record velocity is open (engineVelocityLiveNow)
    bool vrWorld;             // the VR world route is armed (g_vrWorldWants)
    bool claimed;             // the verdict is not kNone: a fix claims this draw
};

// F201: is the draw claimed? A fix claims it by a verdict (not kNone), and native on foot's marker fix claims it when the draw tee has DECIDED this very draw and is waiting to bind its
// patched b0 at the game's issue (nativeOnFootMarkerFixPending): the bind sits in forwardWithVerdict, which the fast path skips. Asked only while the AA is off, so with the AA on the
// claim, and the whole decision, is what it was.
inline bool drawClaimed(bool verdictClaims, bool markerFixPending) { return verdictClaims || markerFixPending; }

// F201: does forwardWithVerdict bind the marker fix's patched b0 for this draw? The bind was inside the UI layer's bracket (the game's own issue and the layer's second issues), so a
// draw the layer did not take never got it: with the temporal path off (Anti-aliasing off) the layer is not live, no marker draw was ever layered, and every decision of the marker lock,
// the weapon readout pin and the labels went unbound. With no layer there is no second issue: the bind covers the game's own single issue. With the temporal path on the answer is
// `layered`, as before, bit for bit.
inline bool markerFixBindWanted(bool layered, bool temporalPathRuns) { return layered || !temporalPathRuns; }

// True when the draw takes the fast path: no verdict scopes, no engine velocity call, the game's draw issued directly.
inline bool drawFastPathTaken(const DrawPathInputs& in) {
    return !in.claimed && in.aaOff && !in.gateWanted && !in.engineVelocityLive && !in.vrWorld;
}

// True when the VsSrv33 and Blend bind records are skipped. Their only reader is engine velocity, which is closed
// while the AA is off; an open engine velocity (a diagnostic) keeps them recorded.
inline bool bindShadowsSkipped(bool aaOff, bool engineVelocityLive) {
    return aaOff && !engineVelocityLive;
}

// 1024-slot Fibonacci-hashed direct-mapped memo for hookedMap (matches ShaderMemo's
// 1024-slot sizing and hash so frames mapping hundreds of buffers do not thrash a 64-slot table).
constexpr size_t kMapMemoSlots = 1024;

inline size_t mapMemoIndex(const void* res) noexcept {
    static_assert(kMapMemoSlots == 1024, "the shift below takes 10 bits");
    return static_cast<size_t>(
        (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(res)) * 0x9E3779B97F4A7C15ull) >> 54);
}

// One slot: the address it describes, and that resource's ByteWidth and StructureByteStride (both 0 for a texture).
//
// THE ADDRESS IS NOT AN IDENTITY. The game destroys a buffer and creates another at the same address, and a memo that
// trusts the address keeps the destroyed buffer's size (a 337337 flight: the on-foot marker composite's instance stream
// re-created four times at one address, 557,056 to 655,360 bytes, and every Map reported 21,400). So every create that
// can hand back a mappable resource forgets its address (mapMemoForget, from device_hook.cpp's create hooks), and the
// next Map of that address asks the resource again.
//
// Threads. Map reaches the memo on the owner's immediate context only (hookedMap passes any other context through
// before it, by context identity), and the game drives that context from one thread at a time, the rule every field of
// vscreen's State already rests on. So byteWidth and stride have one writer and one reader and stay plain. A create
// runs on any thread and touches res alone, as an atomic. Relaxed is enough: a Map of the new resource is ordered after
// its create by the game's own hand-off of the pointer, and coherence then gives that Map the forget's store or a later
// one. A Map cannot race a create of its own address, since the resource it maps is alive. The relaxed loads and stores
// here are plain moves on x64; the compare-exchange in mapMemoForget is a locked cmpxchg that runs only on an address
// match.
struct MapMemoEntry {
    std::atomic<void*> res{nullptr};
    uint32_t byteWidth = 0;
    uint32_t stride = 0;
};

// hookedMap's lookup, Map thread only. A miss asks describe(res, &byteWidth, &stride) (vscreen.cpp's mapBufferDesc,
// which leaves both 0 for a texture) and publishes the address after the sizes, so a forget racing the fill can only
// turn it into a later miss. A null resource gets an empty entry, never the slot: a forgotten slot holds null with the
// forgotten resource's sizes still in it.
template <class Describe>
inline const MapMemoEntry& mapMemoLookup(MapMemoEntry* table, void* res, Describe&& describe) {
    if (!res) {
        static const MapMemoEntry kEmpty{};
        return kEmpty;
    }
    MapMemoEntry& e = table[mapMemoIndex(res)];
    if (e.res.load(std::memory_order_relaxed) != res) {
        e.byteWidth = 0;
        e.stride = 0;
        describe(res, &e.byteWidth, &e.stride);
        e.res.store(res, std::memory_order_relaxed);
    }
    return e;
}

// A resource was just created at res: forget whatever its slot remembers for that address. Any thread. The slot is
// cleared only while it still holds res (compare-exchange), so a Map that has meanwhile filled the slot for another
// address that shares it keeps its entry. One relaxed load when the slot holds anything else, which is nearly always.
inline void mapMemoForget(MapMemoEntry* table, const void* res) {
    if (!res) return;
    MapMemoEntry& e = table[mapMemoIndex(res)];
    void* expected = const_cast<void*>(res);
    if (e.res.load(std::memory_order_relaxed) != expected) return;
    e.res.compare_exchange_strong(expected, nullptr, std::memory_order_relaxed, std::memory_order_relaxed);
}

// Pure decision for the VR DrawIndexedInstanced world-mesh bypass when the draw gate is open
// (e.g. DLSS / temporal AA ON). Every term is evaluated in vscreen.cpp's tryWorldMeshBypassX and
// mirrored by aa_off_test so the bypass contract has one owner.
struct WorldBypassInputs {
    bool ownerCtx;             // self == s->ownerCtx
    bool gateWanted;           // drawGateWanted() (AA-off closed gate already uses the AA-off path)
    bool rtv0EyeValid;         // s->rtv0EyeGen == rtvGen && s->rtv0Eye
    uint32_t indexCount;       // perInstance index count
    uint32_t instances;        // instance count
    bool panelSizeCheckActive; // panelCurveWants() || s->distanceEnabled (srv0IsPanelSized checks count <= 64)
    bool vsBypassAllowed;      // vsMayBypassWorld(bindingVsMayWant())
    bool depthProbeReady;      // !depthProbeWanted() || (depthProbeCanFastDraw(dsv0) && !depthProbeEyeDrawNeedsNote(dsv0))
    bool uiDepthCleanHit;      // !uiDepthWantsDraws() || uiDepthEyeDrawMemoHitClean(bindingEyeKeyGeneration())
    bool uiLayerHdrSafe;       // !uiLayerIssueBlocked() && !uiLayerSeedDiagnostics() && !uiLayerCrispPending() && (!uiLayerLive() || targetKind == 1)
    bool uiLayerOtherQuiet;    // !uiLayerWatching() || !uiLayerNoteOtherMayAct(count, rtvGen, dsvGen)
    bool rigidDrawSettled;     // !temporalPassRigidDrawMayWant(0) || !glitchFrameIsSceneDraw(vs) || (dsv0 && dsv0 == rigidDoneDsv)
    bool noActiveProbeOrFix;   // no active probe/census/skip/audit/clock/scrim/starGlow/turret/map/glass/sunglare-nomination/onFoot-fix
};

inline bool worldBypassTaken(const WorldBypassInputs& in) {
    if (!in.ownerCtx || !in.gateWanted || !in.rtv0EyeValid) return false;
    if (in.indexCount <= 6u || in.instances == 0u) return false;
    if (in.panelSizeCheckActive && in.indexCount <= 64u) return false;
    if (!in.vsBypassAllowed) return false;
    if (!in.depthProbeReady || !in.uiDepthCleanHit) return false;
    if (!in.uiLayerHdrSafe || !in.uiLayerOtherQuiet) return false;
    if (!in.rigidDrawSettled || !in.noActiveProbeOrFix) return false;
    return true;
}

}  // namespace edvr
