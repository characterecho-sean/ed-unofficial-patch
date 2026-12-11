#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace edvr {
// Shared idle limit for flat depth-keyed slots (foreground candidates and flat marker planes),
// matching the on-foot source's idle release threshold (kSourceIdleFrames = 120).
constexpr uint64_t kFlatDepthSlotIdleFrames = 120;
// Untouched frames required before a non-matching size triggers size-mismatch eviction,
// preventing transient skips from churning secondary depths while releasing old supersampling
// buffers within a fraction of a second.
constexpr uint64_t kFlatDepthSlotSizeMismatchGraceFrames = 4;

enum class FlatDepthEvictReason : uint8_t {
    None = 0,
    Idle,
    SizeMismatch
};

// Whether a retained depth-keyed slot (untouched in `currentFrame`) should be evicted to release VRAM:
//   - Idle: untouched for more than `idleFrames` frames (matching kSourceIdleFrames).
//   - SizeMismatch: untouched for more than `sizeMismatchGraceFrames` frames and the active scene
//     depth has a known size that differs from the slot's stored dimensions (e.g. after a
//     supersampling scale change), unless the slot matches the current swapchain output extent
//     (`outputW x outputH`, which native-size passes at SS != 1.0x may touch intermittently and
//     instead age out through the idle cap).
inline FlatDepthEvictReason flatDepthSlotEvictReason(
    uint64_t currentFrame, uint64_t lastFrame, uint32_t slotW, uint32_t slotH,
    uint32_t activeW, uint32_t activeH,
    uint32_t outputW = 0, uint32_t outputH = 0,
    uint64_t idleFrames = kFlatDepthSlotIdleFrames,
    uint64_t sizeMismatchGraceFrames = kFlatDepthSlotSizeMismatchGraceFrames) noexcept {
    if (lastFrame == currentFrame) return FlatDepthEvictReason::None;
    const uint64_t age = currentFrame > lastFrame ? currentFrame - lastFrame : 0u;
    if (idleFrames > 0 && age > idleFrames)
        return FlatDepthEvictReason::Idle;
    if (age > sizeMismatchGraceFrames &&
        activeW > 0 && activeH > 0 && slotW > 0 && slotH > 0 &&
        (slotW != activeW || slotH != activeH)) {
        if (outputW > 0 && outputH > 0 && slotW == outputW && slotH == outputH)
            return FlatDepthEvictReason::None;
        return FlatDepthEvictReason::SizeMismatch;
    }
    return FlatDepthEvictReason::None;
}

// A frame may touch several native-sized depth resources before the scene is
// known. Keep their evidence separate and select only by the H resource.
// Slots retain the preceding frame's resource for motion-history continuity,
// and evict untouched entries on supersampling size changes or past the idle limit.
template<std::size_t Capacity=4> class FlatDomainDepthRoute {
public:
    struct Observation {int slot=-1;bool created=false;};
    struct Evicted {
        std::size_t slot = 0;
        const void* depth = nullptr;
        uint32_t width = 0, height = 0;
        uint64_t age = 0;
        FlatDepthEvictReason reason = FlatDepthEvictReason::None;
    };
    void clear(){slots_={};frame_=~uint64_t{0};overflow_=false;unknownMutation_=false;pinned_=nullptr;}
    void beginFrame(uint64_t frame){if(frame_!=frame){frame_=frame;overflow_=false;unknownMutation_=false;}}
    void pin(const void* depth){pinned_=depth;}
    void noteUnknownMutation(uint64_t frame){beginFrame(frame);unknownMutation_=true;}
    bool unknownMutation(uint64_t frame)const{return frame==frame_ && unknownMutation_;}
    Observation observe(const void* depth,uint64_t frame,uint32_t width=0,uint32_t height=0) {
        beginFrame(frame);
        if(!depth)return {};
        for(std::size_t i=0;i<Capacity;++i)if(slots_[i].depth==depth) {
            slots_[i].lastFrame=frame;
            if(width && height){slots_[i].width=width;slots_[i].height=height;}
            return {static_cast<int>(i),false};
        }
        std::size_t choice=Capacity;
        for(std::size_t i=0;i<Capacity;++i)if(!slots_[i].depth){choice=i;break;}
        if(choice==Capacity)for(std::size_t i=0;i<Capacity;++i)
            if(slots_[i].depth!=pinned_ && slots_[i].lastFrame!=frame &&
               (choice==Capacity || slots_[i].lastFrame<slots_[choice].lastFrame))choice=i;
        if(choice==Capacity){overflow_=true;return {};}
        slots_[choice]={depth,frame,width,height};return {static_cast<int>(choice),true};
    }
    template<class Fn>
    unsigned evict(uint64_t currentFrame,uint32_t activeW,uint32_t activeH,
                   uint32_t outputW,uint32_t outputH,Fn&& onEvict,
                   uint64_t idleFrames=kFlatDepthSlotIdleFrames,
                   uint64_t sizeMismatchGraceFrames=kFlatDepthSlotSizeMismatchGraceFrames) {
        unsigned evicted=0;
        for(std::size_t i=0;i<Capacity;++i) {
            if(!slots_[i].depth)continue;
            const FlatDepthEvictReason why=flatDepthSlotEvictReason(
                currentFrame,slots_[i].lastFrame,slots_[i].width,slots_[i].height,
                activeW,activeH,outputW,outputH,idleFrames,sizeMismatchGraceFrames);
            if(why==FlatDepthEvictReason::None)continue;
            const Evicted info{
                i,slots_[i].depth,slots_[i].width,slots_[i].height,
                currentFrame>slots_[i].lastFrame?currentFrame-slots_[i].lastFrame:0u,why};
            if(pinned_==slots_[i].depth)pinned_=nullptr;
            slots_[i]=Slot{};
            ++evicted;
            onEvict(info);
        }
        return evicted;
    }
    int selected(const void* depth,uint64_t frame)const {
        if(frame!=frame_ || !depth)return -1;
        for(std::size_t i=0;i<Capacity;++i)
            if(slots_[i].depth==depth && slots_[i].lastFrame==frame)return static_cast<int>(i);
        return -1;
    }
    const void* depth(std::size_t slot)const{return slots_[slot].depth;}
    uint32_t width(std::size_t slot)const{return slots_[slot].width;}
    uint32_t height(std::size_t slot)const{return slots_[slot].height;}
    uint64_t lastFrame(std::size_t slot)const{return slots_[slot].lastFrame;}
    unsigned count(uint64_t frame)const {
        if(frame!=frame_)return 0;
        unsigned n=0;for(const auto& slot:slots_)n+=slot.depth && slot.lastFrame==frame;return n;
    }
    bool overflowed(uint64_t frame)const{return frame==frame_ && overflow_;}
private:
    struct Slot {const void* depth=nullptr;uint64_t lastFrame=~uint64_t{0};uint32_t width=0,height=0;};
    std::array<Slot,Capacity> slots_{};
    uint64_t frame_=~uint64_t{0};bool overflow_=false,unknownMutation_=false;const void* pinned_=nullptr;
};
} // namespace edvr
