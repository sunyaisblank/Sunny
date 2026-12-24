/**
 * @file harmonic_function.hpp
 * @brief Functional harmony analysis
 *
 *
 * Analyze chords for their harmonic function (Tonic, Subdominant, Dominant).
 */

#pragma once

#include <string>
#include <sunny/core/pitch/pitch_class_set.hpp>
#include <sunny/core/types/music_types.hpp>

namespace sunny::core {

/**
 * @brief Harmonic function categories
 */
enum class HarmonicFunction {
    Tonic,       ///< T: I, iii, vi; in minor i, III
    Subdominant, ///< Predominant: ii, IV; in minor ii°, iv, VI
    Dominant     ///< D: V, vii°; in minor also v, VII
};

/**
 * @brief Result of chord analysis
 */
struct ChordAnalysis {
    PitchClass root;           ///< Chord root
    std::string quality;       ///< major, minor, diminished, etc.
    HarmonicFunction function; ///< T, S, or D
    std::string numeral;       ///< Roman numeral
    int degree;                ///< Scale degree (1-7)
    int accidental = 0;        ///< Alteration of the degree: -1 flat, +1 sharp, 0 none
};

/**
 * @brief Analyze chord function in a key
 *
 * @param chord_pcs Pitch class set of the chord
 * @param key_root Key root pitch class
 * @param is_minor Whether the key is minor
 * @return Analysis result
 */
[[nodiscard]] ChordAnalysis
analyze_chord_function(const PitchClassSet& chord_pcs, PitchClass key_root, bool is_minor = false);

/**
 * @brief Harmonic function carried by a chord root in a major or minor key (§6.1)
 *
 * The single authority for the function tables. A lowered degree of a major
 * key takes its function in the parallel minor, from which it is borrowed.
 */
[[nodiscard]] HarmonicFunction
harmonic_function_of_root(PitchClass chord_root, PitchClass key_root, bool is_minor);

/**
 * @brief Get Roman numeral for scale degree
 *
 * @param degree Scale degree (0-6)
 * @param is_major Whether the chord is major
 * @return Roman numeral string
 */
[[nodiscard]] std::string degree_to_numeral(int degree, bool is_major);

/**
 * @brief Convert harmonic function to string
 */
[[nodiscard]] constexpr std::string_view function_to_string(HarmonicFunction func) noexcept {
    switch (func) {
    case HarmonicFunction::Tonic:
        return "T";
    case HarmonicFunction::Subdominant:
        return "S";
    case HarmonicFunction::Dominant:
        return "D";
    }
    return "T";
}

} // namespace sunny::core
