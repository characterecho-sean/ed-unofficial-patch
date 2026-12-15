#pragma once

#include "../common/frame_generation_policy.h"
#include "fg_backend.h"

#include <memory>

namespace edvr {

class IDlssFgFrameSource;

struct FgBackendInstance {
    std::unique_ptr<IFgBackend> backend;
    const char* logTag = "frame generation";
    const char* statusName = "frame generation present status";
    bool (*failed)(const IFgBackend&) = nullptr;
    void (*pause)(IFgBackend&) = nullptr;
    const char* unavailable = nullptr;
};

FgBackendInstance makeFrameGenerationBackend(FgChoice, IDlssFgFrameSource*);

}  // namespace edvr
