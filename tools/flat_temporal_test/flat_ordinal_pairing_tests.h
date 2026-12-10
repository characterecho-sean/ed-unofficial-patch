#pragma once
// IDENTICAL PARTS ARE PAIRED BY THEIR DRAW ORDER (src\d3d11\flat_foreground_ordinal.h, design doc section 104, the hand tool's claw): the rule in
// plain C++. tools\weapon_motion_test runs the class and the map's shader on WARP.
#include "../../src/d3d11/flat_foreground_ordinal.h"

inline int flatOrdinalPairingTests() {
    using namespace edvr;
    int failures = 0;
    const auto expect = [&](bool ok, const char* name) {
        if (!ok) { std::printf("FAIL: ordinal pairing %s\n", name); ++failures; }
    };
    constexpr unsigned none = kFlatOrdinalNone;

    // -- the rule --
    {
        // Eight prongs of one key, the map holds the window of four nearest the draw's ordinal: draw k gets the prior drawn as ordinal k.
        for (unsigned k = 0; k < 8; ++k) {
            const unsigned ordinals[4] = {k, (k + 1) % 8, (k + 7) % 8, (k + 2) % 8};   // the history's window: own, next, previous, second next, round the records
            bool changed = true;
            const unsigned at = flatForegroundOrdinalPrior(4, ordinals, k, 8, 8, 8, &changed);
            expect(at != none && ordinals[at] == k && !changed, "eight draws of a key, steady: draw k takes the prior drawn as ordinal k");
        }
    }
    {
        const unsigned ordinals[3] = {0, 1, 2};
        bool changed = false;
        expect(flatForegroundOrdinalPrior(3, ordinals, 1, 3, 3, 3, &changed) == 1 && !changed, "three draws of a key: the middle one takes the middle prior");
        expect(flatForegroundOrdinalPrior(3, ordinals, 1, 3, 2, 3, &changed) == none && changed,
               "this frame has three draws and the frame before had two: no pair, and the change is flagged");
        expect(flatForegroundOrdinalPrior(3, ordinals, 1, 3, 3, 2, &changed) == none && changed,
               "the history counted one record fewer than the draws: no pair, and the change is flagged");
    }
    {
        bool changed = true;
        const unsigned twice[3] = {0, 1, 1};
        expect(flatForegroundOrdinalPrior(3, twice, 1, 3, 3, 3, &changed) == none && !changed, "two priors drawn with the draw's ordinal: no pair, and no count changed");
        const unsigned missing[3] = {0, 2, 3};
        expect(flatForegroundOrdinalPrior(3, missing, 1, 3, 3, 3, &changed) == none && !changed, "no prior drawn with the draw's ordinal: no pair, and no count changed");
        const unsigned one[1] = {0};
        expect(flatForegroundOrdinalPrior(1, one, 0, 1, 1, 1, &changed) == none && !changed, "one prior is not ambiguous, so it is not this rule's");
        expect(flatForegroundOrdinalPrior(0, one, 0, 1, 1, 1, &changed) == none && !changed, "no prior is not this rule's");
        const unsigned five[5] = {0, 1, 2, 3, 4};
        expect(flatForegroundOrdinalPrior(5, five, 2, 5, 5, 5, &changed) == none, "more priors than the map can hold are not this rule's");
        expect(flatForegroundOrdinalPrior(2, nullptr, 0, 2, 2, 2, &changed) == none, "no ordinals given: no pair");
    }

    // -- the neighbours (the loop's snap) --
    {
        for (unsigned k = 0; k < 8; ++k) {
            const unsigned ordinals[4] = {k, (k + 1) % 8, (k + 7) % 8, (k + 2) % 8};
            unsigned next = 99, previous = 99;
            flatForegroundOrdinalNeighbours(4, ordinals, k, 8, &next, &previous);
            expect(next == 1 && previous == 2, "the next and the previous ordinal are found in the window, the last one's next being the first");
        }
        const unsigned three[3] = {0, 1, 2};
        unsigned next = 99, previous = 99;
        const unsigned partial[2] = {3, 5};
        flatForegroundOrdinalNeighbours(2, partial, 4, 8, &next, &previous);
        expect(next == 1 && previous == 0, "only the priors present are named, by their index");
        const unsigned absent[2] = {0, 4};
        flatForegroundOrdinalNeighbours(2, absent, 2, 8, &next, &previous);
        expect(next == none && previous == none, "a neighbour that is not among the priors is none");
        const unsigned two[2] = {0, 1};
        flatForegroundOrdinalNeighbours(2, two, 0, 2, &next, &previous);
        expect(next == 1 && previous == none, "two draws: the other one is named once, as the next");
        flatForegroundOrdinalNeighbours(1, three, 0, 3, &next, &previous);
        expect(next == none && previous == none, "one prior is not this rule's");
        flatForegroundOrdinalNeighbours(3, three, 3, 3, &next, &previous);
        expect(next == none && previous == none, "an ordinal beyond the records names nothing");
        flatForegroundOrdinalNeighbours(3, nullptr, 0, 3, &next, &previous);
        expect(next == none && previous == none, "no ordinals given: nothing");
    }

    return failures;
}
