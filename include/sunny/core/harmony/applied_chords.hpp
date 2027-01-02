/**
 * @file applied_chords.hpp
 * @brief Secondary dominant and applied chord analysis
 *
 *
 * Parse applied chord notation (V/V, V7/ii, vii°/V) and generate
 * the corresponding chord voicings.
 *
 * Invariants:
 * - V/V in C major = D major (root = 2)
 * - Applied function must be V-type or vii°-type
 * - Target degree must carry a major or minor triad and not be the tonic
 */

#pragma once

#include <span>
#include <string>
#include <string_view>
#include <sunny/core/pitch/pitch_class.hpp>
#include <sunny/core/scale/definitions.hpp>
#include <sunny/core/types/music_types.hpp>
#include <sunny/core/types/note_event.hpp>

namespace sunny::core {

/**
 * @brief Parsed applied chord notation
 */
struct AppliedChord {
    std::string applied_function; ///< "V", "V7", "vii°", "viio7"
    int target_degree;            ///< 0-6 (scale degree of target)
    bool target_is_major;         ///< Whether target chord is major
};

/**
 * @brief Parse applied chord notation (e.g. "V/V", "V7/ii")
 *
 * Splits on '/', parses both halves.
 *
 * @param notation Applied chord string
 * @return AppliedChord or error
 */
[[nodiscard]] Result<AppliedChord> parse_applied_chord(std::string_view notation);

/**
 * @brief Generate a secondary dominant chord voicing
 *
 * @param notation Applied chord notation (e.g. "V/V", "V7/ii")
 * @param key_root Key root pitch class
 * @param scale_intervals Scale intervals for the key
 * @param octave Base octave for voicing
 * @return ChordVoicing or error
 */
[[nodiscard]] Result<ChordVoicing>
generate_secondary_dominant(std::string_view notation,
                            PitchClass key_root,
                            std::span<const Interval> scale_intervals,
                            int octave = 4);

/**
 * @brief Check if a scale degree is a valid secondary dominant target
 *
 * The degree must not be the tonic and its diatonic triad must be major or
 * minor. In a major key that excludes vii°; in natural minor it excludes ii°
 * and admits the subtonic VII.
 *
 * @param target_degree Scale degree (0-6)
 * @param scale Heptatonic scale of the key
 * @return true if the degree can be a secondary dominant target
 */
[[nodiscard]] bool is_valid_secondary_target_degree(int target_degree,
                                                    std::span<const Interval> scale = SCALE_MAJOR);

} // namespace sunny::core
