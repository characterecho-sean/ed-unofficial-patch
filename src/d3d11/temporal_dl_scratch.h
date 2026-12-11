#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace edvr {

// All DL scratch formats are fixed by the temporal pass: RGBA8 colour/output and RG16F motion.
struct TemporalDlScratchKey {
    uint32_t width = 0, height = 0, outputWidth = 0, outputHeight = 0;

    bool operator==(const TemporalDlScratchKey& other) const {
        return width == other.width && height == other.height &&
               outputWidth == other.outputWidth && outputHeight == other.outputHeight;
    }
};

// The index holds no resources alive. Each eye owns a lease until release or resize;
// a diagnostic lease shares inputs but owns an output holding that eye's previous frame.
template<class Inputs, class Output> class TemporalDlScratchPool {
public:
    struct Lease {
        std::shared_ptr<Inputs> inputs;
        std::shared_ptr<Output> output;
    };

    template<class MakeInputs, class MakeOutput>
    Lease acquire(const TemporalDlScratchKey& key, bool diagnostics,
                  MakeInputs makeInputs, MakeOutput makeOutput) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->inputs.expired()) it = entries_.erase(it);
            else ++it;
        }
        for (Entry& entry : entries_) {
            if (!(entry.key == key)) continue;
            auto inputs = entry.inputs.lock();
            auto output = entry.output.lock();
            if (diagnostics || !output) output = makeOutput();
            if (!output) return {};
            if (!diagnostics) entry.output = output;
            return {inputs, output};
        }
        auto inputs = makeInputs();
        if (!inputs) return {};
        auto output = makeOutput();
        if (!output) return {};
        entries_.push_back({key, inputs, diagnostics ? std::weak_ptr<Output>{} : output});
        return {inputs, output};
    }

    void clear() { entries_.clear(); }

private:
    struct Entry {
        TemporalDlScratchKey key;
        std::weak_ptr<Inputs> inputs;
        std::weak_ptr<Output> output;
    };
    std::vector<Entry> entries_;
};

} // namespace edvr
