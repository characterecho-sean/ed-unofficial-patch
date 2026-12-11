#pragma once

#include "../../src/d3d11/scope_zoom_idle.h"

namespace scopeidlecases {

template <class Check>
void releaseAtLimit(Check check) {
    edvr::scopezoom::LensIdlePolicy idle;
    idle.used(10);
    check(!idle.endFrame(10), "the frame using the textures is not idle");
    for (uint64_t sequence = 11; sequence < 310; ++sequence)
        check(!idle.endFrame(sequence), "retain textures for the first 299 idle frames");
    check(idle.endFrame(310), "release textures on the 300th idle frame");
}

template <class Check>
void duplicateFrames(Check check) {
    edvr::scopezoom::LensIdlePolicy idle;
    idle.used(0);
    for (uint64_t sequence = 1; sequence < 300; ++sequence) {
        check(!idle.endFrame(sequence), "one idle frame stays below the limit");
        check(!idle.endFrame(sequence), "a duplicate composite does not age the textures");
    }
    check(idle.endFrame(300), "duplicates leave release at exactly 300 idle frames");
}

template <class Check>
void reuseRestartsLimit(Check check) {
    edvr::scopezoom::LensIdlePolicy idle;
    idle.used(5);
    for (uint64_t sequence = 6; sequence < 305; ++sequence)
        check(!idle.endFrame(sequence), "retain textures before renewed use");
    idle.used(305);
    check(!idle.endFrame(305), "left-eye use protects textures at the right door in the same frame");
    for (uint64_t sequence = 306; sequence < 605; ++sequence)
        check(!idle.endFrame(sequence), "renewed use restarts the full idle interval");
    check(idle.endFrame(605), "release 300 idle frames after the latest use");
}

template <class Check>
void releaseOnlyRetainedTextures(Check check) {
    edvr::scopezoom::LensIdlePolicy idle;
    for (uint64_t sequence = 0; sequence < 600; ++sequence)
        check(!idle.endFrame(sequence), "an unused lens has nothing to release");
    idle.used(600);
    for (uint64_t sequence = 601; sequence < 900; ++sequence)
        check(!idle.endFrame(sequence), "the first use gets a full idle interval");
    check(idle.endFrame(900), "the first retained textures expire");
    for (uint64_t sequence = 900; sequence < 1500; ++sequence)
        check(!idle.endFrame(sequence), "expired textures are released only once");
    idle.used(1500);
    for (uint64_t sequence = 1501; sequence < 1800; ++sequence)
        check(!idle.endFrame(sequence), "recreated textures start with no stale idle count");
    check(idle.endFrame(1800), "recreated textures expire after their own full idle interval");
}

template <class Check>
void sequenceChanges(Check check) {
    edvr::scopezoom::LensIdlePolicy idle;
    idle.used(100);
    check(!idle.endFrame(1000000), "a sequence gap is one observed idle frame");
    for (uint64_t sequence = 0; sequence < 298; ++sequence)
        check(!idle.endFrame(sequence), "a restarted sequence still counts observed frames");
    check(idle.endFrame(298), "sequence numbering does not change the idle limit");
}

template <class Check>
void run(Check check) {
    releaseAtLimit(check);
    duplicateFrames(check);
    reuseRestartsLimit(check);
    releaseOnlyRetainedTextures(check);
    sequenceChanges(check);
}

}  // namespace scopeidlecases
