#pragma once

#include <array>
#include <cstdint>

namespace edvr {

enum class DlssFgPhase { SimulationStart, InputPing, SimulationEnd, RenderStart, RenderEnd, PresentStart, PresentEnd };

// Called under the backend's timing lock. Simulation, rendering and Present
// can come from different threads and more than one frame can be in flight.
class DlssFgFrameOrder {
public:
    bool Accept(uint32_t id, DlssFgPhase phase) {
        if (!id) return false;
        Frame& frame = frames_[id % frames_.size()];
        if (phase == DlssFgPhase::SimulationStart) {
            if (id <= newest_) return false;
            newest_ = id;
            frame = {id, DlssFgPhase::SimulationStart, false};
            return true;
        }
        if (frame.id != id) return false;
        if (phase == DlssFgPhase::InputPing) {
            if (frame.phase != DlssFgPhase::SimulationStart || frame.ping) return false;
            frame.ping = true;
            return true;
        }
        const DlssFgPhase previous = phase == DlssFgPhase::SimulationEnd
            ? DlssFgPhase::SimulationStart : static_cast<DlssFgPhase>(static_cast<int>(phase) - 1);
        if (frame.phase != previous) return false;
        frame.phase = phase;
        return true;
    }

private:
    struct Frame {
        uint32_t id = 0;
        DlssFgPhase phase = DlssFgPhase::PresentEnd;
        bool ping = false;
    };
    std::array<Frame, 8> frames_{};
    uint32_t newest_ = 0;
};

}  // namespace edvr
