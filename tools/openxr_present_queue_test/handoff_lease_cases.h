#pragma once
#include "../../src/openxr/shared_texture_transfer_state.h"

template<class Check>
void eyeHandoffLeaseCases(Check check) {
  using edvr::openxr::SharedTextureTransferState;
  SharedTextureTransferState eye;
  int owner = 0, peer = 0;
  check(eye.ready(), "idle eye admits producer work");
  eye.pendingOwner = &owner;
  check(!eye.ready() && !eye.holdFor(&peer), "published eye rejects producer reuse and foreign consumer");
  check(eye.holdFor(&owner) && eye.heldFor(&owner), "consumer can lease its published eye for the blit");
  check(!eye.holdFor(&owner), "consumer lease cannot be acquired recursively");
  check(!eye.ready() && !eye.canExchange(eye), "producer and resize cannot enter during a consumer read");
  check(!eye.releaseFor(&peer) && eye.heldFor(&owner), "foreign release cannot unlock a live blit");
  check(eye.releaseFor(&owner) && eye.ready(), "post-blit release admits the next producer without owner rendezvous");
  check(!eye.holdFor(&owner) && !eye.releaseFor(&owner), "idle eye has no lease to acquire or release");
  eye.pendingOwner = &owner;
  check(eye.pendingFor(&owner) && !eye.ready(), "consumer timeout retains publication without admitting another write");
  check(eye.holdFor(&owner) && eye.releaseFor(&owner) && eye.ready(),
        "partial-frame retirement returns key zero before a resized producer handoff");
  eye.pendingOwner = &owner;
  check(eye.holdFor(&owner), "resized eye is independently leased");
  eye.faulted = true;
  check(!eye.ready() && !eye.canExchange(eye), "faulted lease cannot resume producer work");
  check(eye.releaseFor(&owner) && !eye.ready(), "lease cleanup cannot erase a terminal transport fault");
  eye.pendingOwner = &owner;
  check(!eye.holdFor(&owner), "fault cannot reacquire history");
  SharedTextureTransferState nextGeneration;
  check(nextGeneration.ready(), "fresh transport generation recovers independently");

  SharedTextureTransferState left, right;
  left.pendingOwner = right.pendingOwner = &owner;
  check(left.holdFor(&owner) && !left.ready() && !right.ready(),
        "partial consumer acquire excludes producer writes on both eyes");
  check(left.releaseFor(&owner) && left.ready() && right.pendingFor(&owner),
        "failed second-eye acquire releases the first and retains the second for retry");
  check(right.holdFor(&owner) && right.releaseFor(&owner) && left.ready() && right.ready(),
        "consumer-only retry retires the unacquired eye before resume");
}
