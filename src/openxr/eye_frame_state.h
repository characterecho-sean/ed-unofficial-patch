#pragma once

namespace edvr::openxr {

// Serialized frame-owner policy. Replay pixels live in an independent pair;
// accepting a fresh eye never changes the validity of that pair.
struct EyeFrameState {
  bool previousPairValid = false;
  bool frameWithheld = false;
  bool frameDecisionReady = false;
  bool replayPrepared = false;
  unsigned freshEyes = 0;

  void beginEyeFrame() noexcept {
    frameWithheld = frameDecisionReady = replayPrepared = false;
    freshEyes = 0;
  }
  void latchEyeDecision(bool withheld) noexcept {
    if (frameDecisionReady) return;
    frameDecisionReady = true;
    frameWithheld = withheld;
  }
  void noteFreshEye(unsigned eye) noexcept {
    if (!frameWithheld && eye < 2) freshEyes |= 1u << eye;
  }
  bool replayAvailable(bool enabled, bool sameSpace, bool sameReference) const noexcept {
    return !frameWithheld || (enabled && previousPairValid && sameSpace && sameReference);
  }
  bool wantsReplayCopy(bool pixels, bool enabled) const noexcept {
    return pixels && enabled && !frameWithheld && freshEyes == 3;
  }
  // saved means both replay copies (or a borrowed-device buffer exchange)
  // succeeded. Promote their metadata only after the XR finish also succeeds.
  bool finishEyeFrame(bool pixels, bool succeeded, bool enabled, bool saved) noexcept {
    if (!succeeded) { previousPairValid = false; return false; }
    if (!pixels || !enabled || frameWithheld) return false;
    previousPairValid = freshEyes == 3 && saved;
    return previousPairValid;
  }
};

} // namespace edvr::openxr
