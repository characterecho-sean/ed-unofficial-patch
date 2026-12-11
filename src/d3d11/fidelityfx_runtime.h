#pragma once

#ifndef EDVR_HAVE_FSR4
#define EDVR_HAVE_FSR4 0
#endif

#if EDVR_HAVE_FSR4
#include <windows.h>
#include <d3d12.h>
#include <cstddef>
#include <string>
#include <vector>

#pragma warning(push, 0)
#include <FidelityFX/api/include/ffx_api.h>
#pragma warning(pop)

namespace edvr {

struct FidelityFxApi {
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure configure = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;
};

struct FidelityFxProvider {
    uint64_t id = 0;
    std::string name;
};

// One process-pinned loader for SR and FG. No context or callback can outlive
// its exports, including contexts retained after a failed GPU drain.
bool fidelityFxLoad(FidelityFxApi&, char* why, size_t size);
bool fidelityFxRequireFile(const wchar_t* name, char* why, size_t size);
// Names and IDs are copied together while the runtime's global query storage
// is locked. Each feature retains its own provider-selection policy.
bool fidelityFxProviders(const FidelityFxApi&, ID3D12Device*, uint64_t createType,
                         std::vector<FidelityFxProvider>&, char* why, size_t size);

}  // namespace edvr
#endif
