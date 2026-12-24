/**
 * @file coherence.hpp
 * @brief Internal repair of paired notation, closing marks and hairpins after bars or content are
 * removed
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

/// A closing Direction that moves with the music before it, with the Voice that states it.
struct EndMark {
    std::uint8_t voice_index;
    std::uint8_t staff_index;
    Event event;
};

/**
 * @brief Put marks at the end of a new last bar, or at offset zero of a bar ahead of its events
 *
 * Each keeps its Voice if that is on its Staff there, or takes the first Voice
 * on its Staff, or the first Voice. Validation then rejects an ottava that has
 * left its Staff.
 */
void place_end_marks(Measure& measure, Beat offset, std::vector<EndMark> marks);

/// The hairpin's stored target, or the one its type implies from its starting dynamic.
DynamicLevel hairpin_target(const Part& part, const Hairpin& hairpin);

/// The velocity a hairpin gives a time from its start to its end (SS-IR §9.5).
double hairpin_velocity(const Part& part,
                        const Hairpin& hairpin,
                        ScoreTime position,
                        const TimeSignatureMap& time_map);

/// The level from pppp to ffff nearest to a velocity, the softer of two equally near.
DynamicLevel nearest_level(double velocity);

} // namespace sunny::core::detail
