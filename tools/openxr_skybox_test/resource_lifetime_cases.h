#pragma once

#include <memory>
#include "../../src/openxr/stereo_resource_lifetime.h"

namespace skybox_lifetime_test {

struct Texture { int pixel = 0; };
struct View { std::shared_ptr<Texture> texture; int color = 0; };
struct Transfer {
  std::shared_ptr<Texture> shared = std::make_shared<Texture>();
  std::shared_ptr<Texture> copy = std::make_shared<Texture>();
  int shutdownResult = 0;

  int shutdown() {
    if (shutdownResult != 0) return shutdownResult;
    shared.reset();
    copy.reset();
    return 0;
  }
};
using Resources = edvr::openxr::SkyboxResources<
    std::shared_ptr<Texture>, std::shared_ptr<View>, Transfer, int>;

inline Resources::Snapshot fillBank(Resources& resources, unsigned bank, int pixel) {
  Resources::Snapshot next{};
  for (unsigned face = 0; face < 6; ++face) {
    auto transfer = std::make_unique<Transfer>();
    transfer->copy->pixel = pixel;
    next[face].copy = transfer->copy;
    resources.bank(bank)[face] = std::move(transfer);
  }
  return next;
}

template<class Checks>
void run(Checks& checks) {
  Resources resources;
  resources.commit(fillBank(resources, 0, 17), 0);
  std::weak_ptr<Texture> retiredShared[6], retiredCopy[6];
  for (unsigned face = 0; face < 6; ++face) {
    retiredShared[face] = resources.bank(0)[face]->shared;
    retiredCopy[face] = resources.face(face).copy;
  }
  resources.commit(fillBank(resources, 1, 29), 1);
  for (unsigned face = 0; face < 6; ++face) {
    checks.expect(retiredShared[face].expired() && retiredCopy[face].expired(),
                  "commit releases each retired shared and private surface");
    // Drop the active transfer's reference too: publication must own its copy.
    resources.bank(1)[face]->shutdown();
    resources.bank(1)[face].reset();
    checks.expect(resources.face(face).copy && resources.face(face).copy->pixel == 29,
                  "published face survives transfer shutdown and destruction");
  }

  Resources retained;
  retained.commit(fillBank(retained, 0, 41), 0);
  auto* undrained = retained.bank(0)[4].get();
  undrained->shutdownResult = 258;  // A positive wait status is not success.
  retained.commit(fillBank(retained, 1, 53), 1);
  checks.expect(retained.bank(0)[4].get() == undrained && undrained->copy &&
                    retained.face(4).copy->pixel == 53,
                "failed retirement keeps the transfer and the replacement snapshot alive");
  undrained->shutdownResult = 0;
  retained.commit(fillBank(retained, 1, 67), 1);
  checks.expect(!retained.bank(0)[4], "later retirement retries a previously undrained transfer");

  for (unsigned bank = 0; bank < 2; ++bank) {
    Resources cleared;
    cleared.commit(fillBank(cleared, bank, 59), int(bank));
    std::weak_ptr<Texture> shared[6], copies[6];
    for (unsigned face = 0; face < 6; ++face) {
      shared[face] = cleared.bank(bank)[face]->shared;
      copies[face] = cleared.face(face).copy;
    }
    cleared.clear();
    bool released = !cleared.ready();
    for (unsigned face = 0; face < 6; ++face)
      released = released && shared[face].expired() && copies[face].expired();
    checks.expect(released, "clear releases all twelve surfaces after a single commit in either bank");
  }

  Resources pending;
  pending.commit(fillBank(pending, 0, 61), 0);
  // A failed replacement can leave an unpublished handoff in the other bank.
  fillBank(pending, 1, 63);
  pending.bank(0)[4]->shutdownResult = 258;
  pending.bank(1)[3]->shutdownResult = -1;
  std::weak_ptr<Texture> pendingShared[2], pendingCopy[2];
  for (unsigned bank = 0; bank < 2; ++bank) {
    const auto& transfer = pending.bank(bank)[bank == 0 ? 4 : 3];
    pendingShared[bank] = transfer->shared;
    pendingCopy[bank] = transfer->copy;
  }
  pending.clear();
  checks.expect(!pending.ready() && !pendingShared[0].expired() && !pendingCopy[0].expired() &&
                    !pendingShared[1].expired() && !pendingCopy[1].expired(),
                "clear hides the snapshot but retains both banks' surfaces when drains fail");
  for (unsigned bank = 0; bank < 2; ++bank) {
    for (auto& transfer : pending.bank(bank)) {
      if (transfer) transfer->shutdownResult = 0;
    }
  }
  pending.clear();
  pending.clear();
  checks.expect(pendingShared[0].expired() && pendingCopy[0].expired() &&
                    pendingShared[1].expired() && pendingCopy[1].expired(),
                "repeated clear retries failed drains and releases unpublished handoffs safely");

  Resources cached;
  auto snapshot = fillBank(cached, 0, 71);
  for (auto& face : snapshot) face.color = 2;
  cached.commit(std::move(snapshot), 0);
  unsigned creations = 0;
  const auto create = [&](const auto& texture, int color) {
    ++creations;
    return std::make_shared<View>(View{texture, color});
  };
  std::shared_ptr<View> originalViews[6];
  for (unsigned face = 0; face < 6; ++face) {
    originalViews[face] = cached.shaderView(face, create);
    checks.expect(cached.shaderView(face, create) == originalViews[face],
                  "repeated skybox sampling reuses each face view");
  }
  checks.expect(creations == 6, "six faces create exactly six views across repeated sampling");
  cached.commit(fillBank(cached, 1, 83), 1);
  for (unsigned face = 0; face < 6; ++face) {
    auto replacement = cached.shaderView(face, create);
    checks.expect(replacement != originalViews[face] && replacement->texture->pixel == 83 &&
                      replacement->color == 0 && originalViews[face]->texture->pixel == 71,
                  "new commit replaces views and color metadata while outstanding views stay valid");
  }
  checks.expect(creations == 12, "replacement creates exactly one new view per face");
  std::weak_ptr<View> clearedView = cached.shaderView(0, create);
  std::weak_ptr<Texture> clearedCopy = cached.face(0).copy;
  const auto heldView = cached.shaderView(5, create);
  cached.clear();
  checks.expect(!cached.ready() && !cached.shaderView(0, create) &&
                    !cached.shaderView(6, create) && creations == 12 && clearedView.expired(),
                "clear discards publication and cached views without invoking creation");
  checks.expect(clearedCopy.expired(), "clear releases the private texture without manual transfer shutdown");
  checks.expect(heldView && heldView->texture->pixel == 83 && heldView->color == 0,
                "an outstanding caller-owned view remains valid after clear");
  cached.commit(fillBank(cached, 0, 97), 0);
  unsigned attempts = 0;
  const auto retry = [&](const auto& texture, int color) -> std::shared_ptr<View> {
    if (++attempts == 1) return {};
    return std::make_shared<View>(View{texture, color});
  };
  checks.expect(!cached.shaderView(0, retry), "view creation failure returns no view");
  const auto recovered = cached.shaderView(0, retry);
  checks.expect(recovered && recovered->texture->pixel == 97 && attempts == 2 &&
                    cached.shaderView(0, retry) == recovered && attempts == 2,
                "failed view creation retries and then caches the successful view");

  edvr::openxr::NoticeIdlePolicy idle;
  bool expired = false;
  for (unsigned frame = 0; frame < 240; ++frame) expired |= idle.frame(false);
  checks.expect(!expired, "unused notices never request retirement");
  checks.expect(!idle.frame(true), "notice use starts its idle interval");
  for (unsigned frame = 0; frame < 119; ++frame) expired |= idle.frame(false);
  checks.expect(!expired, "notice survives the first 119 idle frames");
  checks.expect(idle.frame(false), "notice retires on the 120th idle frame");
  expired = false;
  for (unsigned frame = 0; frame < 240; ++frame) expired |= idle.frame(false);
  checks.expect(!expired, "an expired notice is not repeatedly retired");
  idle.frame(true);
  for (unsigned frame = 0; frame < 119; ++frame) idle.frame(false);
  idle.frame(true);
  for (unsigned frame = 0; frame < 119; ++frame) expired |= idle.frame(false);
  checks.expect(!expired && idle.frame(false), "notice use restarts the full idle interval");
  idle.frame(true);
  idle.reset();
  expired = false;
  for (unsigned frame = 0; frame < 240; ++frame) expired |= idle.frame(false);
  checks.expect(!expired, "shutdown resets the notice idle interval");
}

}  // namespace skybox_lifetime_test
