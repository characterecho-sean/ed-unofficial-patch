#pragma once

#include "../../src/openxr/producer_gpu_timing_sample.h"
#include <array>

template <class Checks>
void producerGpuTimingSamplingCases(Checks& c) {
    using edvr::openxr::sampleProducerGpuCopy;
    {
        std::atomic<uint32_t> copies{0};
        c.check(sampleProducerGpuCopy(copies), "first producer copy is sampled");
    }
    {
        std::atomic<uint32_t> copies{0};
        std::array<unsigned, 64> sampled{};
        unsigned count = 0;
        for (unsigned copy = 1; copy <= 64; ++copy)
            if (sampleProducerGpuCopy(copies)) sampled[count++] = copy;
        c.check(count == 4 && sampled[0] == 1 && sampled[1] == 17 &&
                sampled[2] == 33 && sampled[3] == 49,
                "exactly one producer copy in 16 is sampled");
    }
    {
        std::atomic<uint32_t> copies{UINT32_MAX};
        c.check(!sampleProducerGpuCopy(copies) && sampleProducerGpuCopy(copies),
                "counter wrap samples zero immediately after the last skipped copy");
        bool skipped = true;
        for (unsigned copy = 0; copy < 15; ++copy)
            skipped = !sampleProducerGpuCopy(copies) && skipped;
        c.check(skipped && sampleProducerGpuCopy(copies),
                "one-in-16 cadence continues after counter wrap");
    }
}
