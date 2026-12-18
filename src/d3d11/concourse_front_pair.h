#pragma once

#include <mutex>
#include <utility>

namespace edvr::concourse {

// A front generation owns both textures and both views. Readers keep their own COM references until the bind/copy has returned.
// PSSetShaderResources retains the bound views for the subsequent draw: https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-pssetshaderresources
template <class Texture, class View>
struct BackdropFrontPair {
    Texture* tex[2] = {};
    View* srv[2] = {};
    BackdropFrontPair() = default;
    BackdropFrontPair(const BackdropFrontPair&) = delete;
    BackdropFrontPair& operator=(const BackdropFrontPair&) = delete;
    BackdropFrontPair(BackdropFrontPair&& other) noexcept { swap(other); }
    ~BackdropFrontPair() {
        for (auto* p : srv) if (p) p->Release();
        for (auto* p : tex) if (p) p->Release();
    }
    bool complete() const noexcept { return tex[0] && tex[1] && srv[0] && srv[1]; }
    void swap(BackdropFrontPair& other) noexcept {
        for (int k = 0; k < 2; ++k) {
            std::swap(tex[k], other.tex[k]);
            std::swap(srv[k], other.srv[k]);
        }
    }
};

// The mutex protects publication AND reference acquisition: a load followed by AddRef without it could retain an already freed view.
// No allocation on load/store. No D3D context calls or other locks under this mutex; replaced objects are released after unlocking.
template <class Texture, class View>
class BackdropFrontStore {
public:
    using Pair = BackdropFrontPair<Texture, View>;
    Pair load() const noexcept {
        Pair snapshot;
        std::lock_guard<std::mutex> lock(mutex_);
        for (int k = 0; k < 2; ++k) {
            snapshot.tex[k] = front_.tex[k];
            snapshot.srv[k] = front_.srv[k];
            if (snapshot.tex[k]) snapshot.tex[k]->AddRef();
            if (snapshot.srv[k]) snapshot.srv[k]->AddRef();
        }
        return snapshot;
    }
    void store(Pair pair) noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            front_.swap(pair);
        }
    }   // pair now owns the retired generation; readers and bound contexts retain it independently

private:
    mutable std::mutex mutex_;
    Pair front_;
};

}  // namespace edvr::concourse
