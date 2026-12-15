#pragma once

#include <unknwn.h>

// The object behind a COM wrapper, found through its identity.
//
// A wrapper in the d3d11 chain (3DMigoto, as EDHM's d3d11_edhm.dll) hands the
// game its own device and context, and forwards QueryInterface(IUnknown) to
// the runtime's object. So the identity is the runtime's object, and asking
// the identity for the interface again returns the runtime's pointer, the one
// the game's draws reach and the flat resolve works on.
//
// Returns that object with a reference held, or the object itself (also with a
// reference) when it is not wrapped or its identity cannot answer. Null in,
// null out.
template <class T>
T* fgRuntimeObject(T* object) {
    if (!object) return nullptr;
    IUnknown* identity = nullptr;
    if (FAILED(object->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&identity))) || !identity) {
        object->AddRef();
        return object;
    }
    T* inner = nullptr;
    const HRESULT hr = identity->QueryInterface(__uuidof(T), reinterpret_cast<void**>(&inner));
    identity->Release();
    if (FAILED(hr) || !inner) {
        object->AddRef();
        return object;
    }
    return inner;
}
