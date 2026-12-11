#pragma once
// IDENTICAL PARTS ARE PAIRED BY THEIR DRAW ORDER (design doc section 104, the hand tool's claw).
//
// The first-person map matches a draw to the previous frame's draws of the same geometry by the pool record's identity (the bone base and the
// signature, flat_foreground_motion_shader.h). Parts that are identical, drawn one by one from one mesh under one pool identity (the Genetic
// Sampler's claw: rings of eight prongs, each its own draw call), all match every prior of their key, and the priors sit at different places,
// so the map refused them as ambiguous (reason 7) and gave them motion 0. Position cannot tell the prongs apart (they sit 40 to 90 pixels
// apart and the tool moves 120 to 250 pixels a frame), the spin is faster than the spacing, and the pool slot is not stable (the prongs swap
// rows between frames). What is stable is the order: the game draws a key's draws in the same order every frame, and the k-th draw of the key
// writes the same record, so the k-th draw takes the k-th draw of the frame before.
//
// That holds only while the key's draw count is steady. A part culled, a draw refused at capture or a level-of-detail change moves every
// ordinal after it, so every count must agree: the key's draws this frame, the key's draws the frame before, and the history's own count of
// the key's records the frame before. When they differ the decision is left to the identity match, as it always was. The pairing is a
// tie-break only: the shader takes the ordinal's prior only when its identity matches the draw's, and still requires its positions to be valid.
// It never chooses among parts by position and never guesses: with none or several priors of the draw's ordinal it is silent.
#include <cstdint>

namespace edvr {

constexpr unsigned kFlatOrdinalNone = ~0u;

// Which of the draw's priors the same ordinal of its key drew the frame before, or kFlatOrdinalNone. `ordinals[i]` is the ordinal prior i was
// drawn with (the number of records of its key already used when it was prepared). `ownOrdinal` is the draw's own. Two to four priors only: a
// single prior is not ambiguous, and four is what the map can hold. `countChanged` is set when two or more priors were offered and the key's
// counts disagreed.
inline unsigned flatForegroundOrdinalPrior(unsigned priorCount, const unsigned* ordinals, unsigned ownOrdinal, unsigned countNow,
                                           unsigned countBefore, unsigned priorRecords, bool* countChanged = nullptr) {
    if (countChanged) *countChanged = false;
    if (priorCount < 2 || priorCount > 4 || !ordinals) return kFlatOrdinalNone;
    if (countNow != countBefore || countNow != priorRecords) {
        if (countChanged) *countChanged = true;
        return kFlatOrdinalNone;
    }
    unsigned found = kFlatOrdinalNone;
    for (unsigned i = 0; i < priorCount; ++i) {
        if (ordinals[i] != ownOrdinal) continue;
        if (found != kFlatOrdinalNone) return kFlatOrdinalNone;   // two priors with the draw's ordinal: no pair
        found = i;
    }
    return found;
}

// THE LOOP'S SNAP (design doc section 104, the claw's one-prong glitch). The tool's spin animation loops every 45 degrees: each prong sweeps one
// spacing and the pose snaps back, and because the prongs are identical the snap cannot be seen in the picture. On the snap frame the draw of
// ordinal k sits where ordinal k+1 sat the frame before (where k-1 sat, if the loop runs the other way), so its pair by ordinal is one spacing
// away. The shader tells the frames apart by how far each candidate's motion bends the draw's triangle (flat_foreground_motion_shader.h); this
// names the candidates: the priors of the next and the previous ordinal, taken round the key's records (the last ordinal's next is the first).
// Each is the index of the prior in `ordinals`, or kFlatOrdinalNone. Offered only where the pairing itself is: the same counts agree.
inline void flatForegroundOrdinalNeighbours(unsigned priorCount, const unsigned* ordinals, unsigned ownOrdinal, unsigned records,
                                            unsigned* next, unsigned* previous) {
    *next = kFlatOrdinalNone;
    *previous = kFlatOrdinalNone;
    if (priorCount < 2 || priorCount > 4 || !ordinals || records < 2 || ownOrdinal >= records) return;
    const unsigned wantNext = (ownOrdinal + 1) % records, wantPrevious = (ownOrdinal + records - 1) % records;
    for (unsigned i = 0; i < priorCount; ++i) {
        if (ordinals[i] == wantNext && *next == kFlatOrdinalNone) *next = i;
        if (ordinals[i] == wantPrevious && *previous == kFlatOrdinalNone) *previous = i;
    }
    // With two records the next and the previous are the same draw: name it once, so the shader measures it once.
    if (wantPrevious == wantNext) *previous = kFlatOrdinalNone;
}

}  // namespace edvr
