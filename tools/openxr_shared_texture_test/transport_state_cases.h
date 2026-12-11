#pragma once
#include "../../src/openxr/shared_texture_transfer_state.h"

template<class Check>
void transportStateCases(Check check) {
  using edvr::openxr::SharedTextureTransferState;
  SharedTextureTransferState transport, otherEye;
  int current = 0, previous = 0;
  check(transport.ready() && transport.canExchange(transport),
    "idle slots on one transport can exchange");
  check(!transport.canExchange(otherEye),
    "independent eye transports cannot exchange private buffers");
  transport.pendingOwner = &current;
  check(!transport.ready() && !transport.canExchange(transport),
    "capture blocks exchange until consumer completion");
  check(transport.pendingFor(&current) && !transport.pendingFor(&previous),
    "only the publishing capture can receive its pixels");
  transport.pendingOwner = nullptr;
  check(transport.canExchange(transport), "completed capture permits exchange");
  transport.pendingOwner = &previous;
  check(transport.pendingFor(&previous) && !transport.pendingFor(&current) && !transport.ready(),
    "next capture owns the single pending slot after exchange");
  transport.pendingOwner = nullptr;
  check(transport.ready() && !otherEye.pending(), "retirement leaves both eyes idle");
  transport.faulted = true;
  check(!transport.ready() && !transport.canExchange(transport),
    "fault blocks reuse and exchange for every slot on the transport");
  check(!transport.pendingFor(nullptr) && otherEye.ready(),
    "fault is per eye and an empty owner is never pending");
}
