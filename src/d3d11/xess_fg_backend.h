#pragma once

#include <memory>

struct IUnknown;

namespace edvr {

class IFgBackend;

std::unique_ptr<IFgBackend> makeXessFgBackend();
void xessFgNoteVendor(IUnknown* device);
void xessFgNoteProblem(const char* why);

}  // namespace edvr
