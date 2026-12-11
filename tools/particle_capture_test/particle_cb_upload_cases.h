#pragma once

#include "particle_cb_upload.h"

#include <cstdint>
#include <cstring>

template <class Check>
void particleCbUploadCases(Check check) {
    const float empty[8] = {};
    edvr::particlecb::UploadCache fresh;
    check(fresh.needsUpload(empty), "P7.first-zero-payload-uploads");

    const float payload[8] = {2.0f, 3.0f, 4.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    edvr::particlecb::UploadCache cache;
    check(cache.needsUpload(payload), "P7.first-draw-uploads");
    cache.noteUploaded(payload);
    const float equal[8] = {2.0f, 3.0f, 4.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    check(!cache.needsUpload(equal), "P7.equal-bytes-skip");

    for (int i = 0; i < 8; ++i) {
        float changed[8];
        std::memcpy(changed, payload, sizeof changed);
        changed[i] = 9.0f;
        check(cache.needsUpload(changed), "P7.each-payload-float-can-force-an-upload");
    }

    cache.reset();
    check(cache.needsUpload(payload), "P7.reset-forces-equal-payload-to-upload");

    cache.noteUploaded(payload);
    float signedZero[8];
    std::memcpy(signedZero, payload, sizeof signedZero);
    signedZero[4] = -0.0f;
    check(cache.needsUpload(signedZero), "P7.negative-zero-differs-from-positive-zero");

    float nanPayload[8];
    std::memcpy(nanPayload, payload, sizeof nanPayload);
    const uint32_t nanBits = 0x7FC00001u;
    std::memcpy(&nanPayload[0], &nanBits, sizeof nanBits);
    cache.noteUploaded(nanPayload);
    float equalNan[8];
    std::memcpy(equalNan, nanPayload, sizeof equalNan);
    check(!cache.needsUpload(equalNan), "P7.identical-nan-bits-skip");
    const uint32_t otherNanBits = 0x7FC00002u;
    std::memcpy(&equalNan[0], &otherNanBits, sizeof otherNanBits);
    check(cache.needsUpload(equalNan), "P7.different-nan-bits-upload");
}
