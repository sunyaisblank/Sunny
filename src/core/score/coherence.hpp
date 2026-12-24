/**
 * @file coherence.hpp
 * @brief Internal repair of paired notation, closing marks and hairpins after bars or content are
 * removed
 */

#pragma once

#include <cstdint>
#include <functional>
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

/// Whether an edit or view keeps a source note as it is; an empty one keeps all.
using KeepsNote = std::function<bool(const Event& event, std::size_t index)>;

/**
 * @brief Give the notes and hairpins of bars [first, last] their velocities in the source
 *
 * Both Parts number their bars alike. A note is known by its event and its
 * index among those that the Part keeps from the source. No other is altered,
 * except to state a hairpin's level. A note that took its velocity from a
 * dynamic no longer in force carries it as a number. A hairpin that has lost
 * its starting level starts at the nearest one, at its first note.
 */
void keep_dynamics(const Part& source,
                   Part& part,
                   std::uint32_t first,
                   std::uint32_t last,
                   const TimeSignatureMap& time_map,
                   const KeepsNote& keeps_note = {});

/**
 * @brief The velocity, before articulation, that a note needs without its Part's
 *        hairpins and balance to sound as it does with them (SS-IR §8.2.1)
 */
std::uint8_t standalone_velocity(const Score& score,
                                 const Part& part,
                                 const Note& note,
                                 DynamicLevel current,
                                 ScoreTime position);

} // namespace sunny::core::detail
