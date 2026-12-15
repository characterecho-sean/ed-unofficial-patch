#pragma once

#include "fg_backend.h"

#include <memory>

namespace edvr {

std::unique_ptr<IFgBackend> makeFsrFgBackend();
bool fsrFgBackendFailed(const IFgBackend&);
void fsrFgBackendPause(IFgBackend&);

}  // namespace edvr
