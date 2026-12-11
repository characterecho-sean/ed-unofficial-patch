#pragma once
#include "../../src/openxr/eye_frame_state.h"

template<class Check>
void eyeFrameStateCases(Check check) {
  using edvr::openxr::EyeFrameState;
  EyeFrameState state;
  int replayLeft = 0, replayRight = 0;
  const auto publish = [&](int left, int right) {
    state.beginEyeFrame();
    state.latchEyeDecision(false);
    state.noteFreshEye(0); state.noteFreshEye(1);
    if (state.wantsReplayCopy(true, true)) {
      state.previousPairValid = false;
      replayLeft = left; replayRight = right;
      state.replayPrepared = true;
    }
    return state.finishEyeFrame(true, true, true, state.replayPrepared);
  };
  check(state.replayAvailable(true, true, true),
        "initial fresh frame does not require history");
  state.latchEyeDecision(true);
  check(!state.replayAvailable(true, true, true), "first withheld frame has no scene layer");
  check(publish(11, 12) && state.previousPairValid, "complete successful blit publishes a replay pair");

  state.beginEyeFrame(); state.latchEyeDecision(false); state.noteFreshEye(0);
  state.latchEyeDecision(true);
  check(!state.frameWithheld, "withhold is latched once, never between the two eyes");
  check(!state.wantsReplayCopy(true, true), "a partial fresh frame cannot replace replay pixels");
  state.beginEyeFrame(); state.latchEyeDecision(true);
  check(state.replayAvailable(true, true, true) && replayLeft == 11 && replayRight == 12,
        "withhold after eye zero of an incomplete frame replays the complete old pair");
  check(!state.wantsReplayCopy(true, true), "withheld frame never copies shared pixels into replay");
  state.finishEyeFrame(true, true, true, false);
  state.beginEyeFrame(); state.latchEyeDecision(true);
  check(state.replayAvailable(true, true, true) && replayLeft == 11 && replayRight == 12,
        "repeated withheld frames retain identical replay pixels");
  check(!state.replayAvailable(false, true, true) &&
        !state.replayAvailable(true, false, true) && !state.replayAvailable(true, true, false),
        "resubmit setting, space and reference generation each gate replay");

  state.beginEyeFrame(); state.latchEyeDecision(false); state.noteFreshEye(0);
  state.beginEyeFrame();
  check(!state.frameDecisionReady && !state.frameWithheld &&
        !state.wantsReplayCopy(true, true) && state.previousPairValid,
        "menu pause or alt-tab discards partial frame policy while retaining independent history");
  check(publish(21, 22) && replayLeft == 21 && replayRight == 22,
        "resume replaces history only with a complete pair");
  state.beginEyeFrame(); state.latchEyeDecision(false); state.noteFreshEye(0); state.noteFreshEye(1);
  check(!state.wantsReplayCopy(false, true) && !state.wantsReplayCopy(true, false),
        "no-render and disabled resubmit avoid replay copies");
  state.finishEyeFrame(false, true, true, false);
  check(state.previousPairValid, "empty successful finish retains prior history");
  state.previousPairValid = false;
  state.finishEyeFrame(true, true, true, false);
  check(!state.previousPairValid, "failed replay preparation cannot publish a resized half pair");
  check(publish(31, 32), "new complete dimensions can publish after resize retirement");
  state.finishEyeFrame(true, false, true, true);
  check(!state.previousPairValid, "failed XR finish invalidates prepared replay");
  state.beginEyeFrame(); state.latchEyeDecision(true);
  check(!state.replayAvailable(true, true, true), "invalidation prevents stale replay");
  state = {};
  state.latchEyeDecision(true);
  check(!state.replayAvailable(true, true, true), "fault recovery starts with no reusable pair");
  check(publish(41, 42) && replayLeft == 41 && replayRight == 42,
        "new generation recovers only after a successful complete pair");
}
