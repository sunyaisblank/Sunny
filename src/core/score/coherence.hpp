/**
 * @file coherence.hpp
 * @brief Internal repair of paired notation and end marks after bars or content are removed
 */

#pragma once

#include <cstdint>
#include <sunny/core/score/document.hpp>
#include <vector>

namespace sunny::core::detail {

/**
 * @brief Clear every forward tie whose continuation is no longer there
 *
 * A valid document holds none, so after a removal only the severed ties change.
 */
void clear_severed_ties(Score& score);

/// A closing Direction at the Score end, with the Voice that states it.
struct EndMark {
    std::uint8_t voice_index;
    std::uint8_t staff_index;
    Event event;
};

/**
 * @brief Put marks at the end of a new last bar
 *
 * Each keeps its Voice if that is on its Staff there, or takes the first Voice
 * on its Staff, or the first Voice. Validation then rejects an ottava that has
 * left its Staff.
 */
void place_end_marks(Measure& last, Beat duration, std::vector<EndMark> marks);

} // namespace sunny::core::detail
