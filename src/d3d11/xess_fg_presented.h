#pragma once

#include "fg_presented.h"

namespace edvr::fgpresented {

inline constexpr char kXessStatusName[] = "XeSS-FG present status (framesPresented, summed per Present)";

inline const char* sourceName(Source source) { return sourceName(source, kXessStatusName); }

class Tally : public PresentedTally {
public:
    Tally() : PresentedTally(kXessStatusName) {}
};

}  // namespace edvr::fgpresented
