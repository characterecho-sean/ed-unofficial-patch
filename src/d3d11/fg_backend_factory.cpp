#include "fg_backend_factory.h"

#include "dlss_fg_backend.h"
#include "fsr_fg_backend.h"
#include "xess_fg_backend.h"
#include "xess_fg_presented.h"

namespace edvr {

FgBackendInstance makeFrameGenerationBackend(FgChoice choice, IDlssFgFrameSource* dlssSource) {
    switch (choice) {
        case FgChoice::Xess:
            return {makeXessFgBackend(), "xess-fg", fgpresented::kXessStatusName};
        case FgChoice::Dlss:
            return {makeDlssFgBackend(dlssSource), "dlss-fg", "DLSS-G present status (frames actually presented)",
                    &dlssFgBackendFailed, &dlssFgBackendPause, dlssFgUnavailableReason(dlssSource)};
        case FgChoice::Fsr:
            return {makeFsrFgBackend(), "fsr-fg", "FSR frame generation present status (frames actually presented)",
                    &fsrFgBackendFailed, &fsrFgBackendPause};
        default:
            return {};
    }
}

}  // namespace edvr
