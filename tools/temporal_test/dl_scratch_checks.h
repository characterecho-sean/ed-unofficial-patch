#pragma once

#include "../../src/d3d11/temporal_dl_scratch.h"
#include "../../src/d3d11/upscaler_input_identity.h"

template<class Check> void checkDlScratch(Check check) {
    using Key = edvr::TemporalDlScratchKey;
    using Pool = edvr::TemporalDlScratchPool<int, int>;
    const Key native{1800, 1900, 2700, 2800};
    auto makeResource = [] { return std::make_shared<int>(42); };
    {
        int colour = 0, otherColour = 0;
        check(edvr::upscalerInputIdentityMatches(&colour, 0, &colour, 0),
              "FSR4 direct input identity accepts the same texture in the same eye");
        check(!edvr::upscalerInputIdentityMatches(&colour, 1, &colour, 0),
              "FSR4 direct input identity rejects the same texture from another eye");
        check(!edvr::upscalerInputIdentityMatches(&otherColour, 0, &colour, 0) &&
              !edvr::upscalerInputIdentityMatches(nullptr, 0, nullptr, 0),
              "FSR4 direct input identity rejects different and null textures");
    }
    {
        Pool pool;
        auto left = pool.acquire(native, false, makeResource, makeResource);
        auto right = pool.acquire(native, false, makeResource, makeResource);
        check(left.inputs == right.inputs && left.output == right.output,
              "equal DL scratch keys share both eyes' inputs and output");
        std::weak_ptr<int> inputs = left.inputs, output = left.output;
        left = {};
        check(!inputs.expired() && !output.expired() && *right.inputs == 42 && *right.output == 42,
              "releasing one DL eye preserves the other eye's scratch");
        right = {};
        check(inputs.expired() && output.expired(), "final DL eye release frees scratch resources");
    }
    {
        Pool pool;
        auto left = pool.acquire(native, false, makeResource, makeResource);
        const Key resized[] = {{1801, 1900, 2700, 2800}, {1800, 1901, 2700, 2800},
                               {1800, 1900, 2701, 2800}, {1800, 1900, 2700, 2801}};
        const char* names[] = {"DL render width changes allocate a separate set",
                               "DL render height changes allocate a separate set",
                               "DL output width changes allocate a separate set",
                               "DL output height changes allocate a separate set"};
        for (unsigned i = 0; i < 4; ++i) {
            auto right = pool.acquire(resized[i], false, makeResource, makeResource);
            check(right.inputs != left.inputs && right.output != left.output, names[i]);
        }
        auto twin = pool.acquire(native, false, makeResource, makeResource);
        check(twin.inputs == left.inputs && twin.output == left.output,
              "a resize leaves the other eye's old key available until release");
    }
    {
        Pool pool;
        auto normal = pool.acquire(native, false, makeResource, makeResource);
        auto left = pool.acquire(native, true, makeResource, makeResource);
        auto right = pool.acquire(native, true, makeResource, makeResource);
        *normal.output = 5;
        *left.output = 11;
        *right.output = 22;
        check(left.inputs == right.inputs && left.inputs == normal.inputs,
              "diagnostic eyes still share DL colour and motion scratch");
        check(*normal.output == 5 && *left.output == 11 && *right.output == 22,
              "diagnostic outputs retain independent previous-eye contents");
        std::weak_ptr<int> previous = left.output;
        left = {};
        check(previous.expired() && *right.output == 22,
              "releasing a diagnostic eye frees only its private output");
        auto resumed = pool.acquire(native, false, makeResource, makeResource);
        check(resumed.output == normal.output && *resumed.output == 5,
              "diagnostic outputs do not replace the shared DL output");
    }
    {
        Pool pool;
        std::weak_ptr<int> partial;
        auto failOutput = [] { return std::shared_ptr<int>{}; };
        auto pending = [&] { auto resource = makeResource(); partial = resource; return resource; };
        auto failed = pool.acquire(native, false, pending, failOutput);
        check(!failed.inputs && !failed.output && partial.expired(),
              "a failed DL output allocation releases the partial scratch set");
        auto retried = pool.acquire(native, false, makeResource, makeResource);
        check(retried.inputs && retried.output && *retried.inputs == 42 && *retried.output == 42,
              "a failed allocation can retry the same DL key");
    }
}
