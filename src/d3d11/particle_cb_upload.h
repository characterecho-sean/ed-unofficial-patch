#pragma once

#include <cstring>

namespace edvr {
namespace particlecb {

// Tracks only the last successful upload. Reset when the buffer is created,
// released, or a Map fails; a failed upload leaves its contents unknown.
class UploadCache {
public:
    bool needsUpload(const float (&payload)[8]) const {
        return !valid_ || std::memcmp(lastUpload_, payload, sizeof lastUpload_) != 0;
    }

    void noteUploaded(const float (&payload)[8]) {
        std::memcpy(lastUpload_, payload, sizeof lastUpload_);
        valid_ = true;
    }

    void reset() { valid_ = false; }

private:
    float lastUpload_[8] = {};
    bool valid_ = false;
};

}  // namespace particlecb
}  // namespace edvr
