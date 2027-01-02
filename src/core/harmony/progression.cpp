/**
 * @file progression.cpp
 * @brief Harmonic progression as state transformation
 *
 */

#include <sunny/core/harmony/applied_chords.hpp>
#include <sunny/core/harmony/progression.hpp>
#include <sunny/core/harmony/roman_numeral.hpp>
#include <sunny/core/pitch/pitch_class.hpp>
#include <sunny/core/scale/definitions.hpp>

namespace sunny::core {

namespace {

// Get the scale intervals for a key
std::span<const Interval> key_scale(const HarmonicKey& key) {
    return key.is_minor ? std::span<const Interval>(SCALE_MINOR)
                        : std::span<const Interval>(SCALE_MAJOR);
}

// Check if every pitch class of a chord belongs to a scale on the key's tonic
bool is_chord_in_scale(PitchClass chord_root,
                       std::string_view quality,
                       PitchClass tonic,
                       std::span<const Interval> scale) {
    auto intervals_opt = chord_quality_intervals(quality);
    if (!intervals_opt) return false;

    bool in_scale[12] = {};
    for (Interval iv : scale) {
        in_scale[mod12_positive(tonic + iv)] = true;
    }

    for (Interval iv : *intervals_opt) {
        // Interval is signed: euclidean modulo, not %, keeps the index in [0, 11]
        PitchClass pc = mod12_positive(chord_root + iv);
        if (!in_scale[pc]) return false;
    }
    return true;
}

// Check if a chord is a secondary dominant or leading-tone chord of a diatonic
// degree that can be tonicised: a major or minor triad other than the tonic.
bool is_applied_chord(PitchClass chord_root, std::string_view quality, const HarmonicKey& key) {
    using Tones = std::vector<Interval>;
    const auto tones = chord_quality_intervals(quality);
    const bool is_dominant = tones == Tones{0, 4, 7} || tones == Tones{0, 4, 7, 10};
    const bool is_leading_tone =
        tones == Tones{0, 3, 6} || tones == Tones{0, 3, 6, 9} || tones == Tones{0, 3, 6, 10};
    if (!is_dominant && !is_leading_tone) return false;

    const auto scale = key_scale(key);
    // V/X lies a perfect fifth above X, vii°/X a semitone below it.
    const int above_target = is_dominant ? 7 : 11;
    for (std::size_t deg = 0; deg < scale.size(); ++deg) {
        if (!is_valid_secondary_target_degree(static_cast<int>(deg), scale)) continue;
        if (chord_root == PitchClass::wrapped(key.root + scale[deg] + above_target)) return true;
    }
    return false;
}

} // namespace

TransitionType classify_transition(const HarmonicState& current,
                                   PitchClass new_root,
                                   std::string_view new_quality) {
    // 1. Diatonic
    if (is_chord_in_scale(new_root, new_quality, current.key.root, key_scale(current.key))) {
        return TransitionType::Diatonic;
    }

    // 2. Applied / secondary dominant
    if (is_applied_chord(new_root, new_quality, current.key)) {
        return TransitionType::Applied;
    }

    // 3. Modal interchange: every chord tone belongs to the parallel mode
    const HarmonicKey parallel{current.key.root, !current.key.is_minor};
    if (is_chord_in_scale(new_root, new_quality, parallel.root, key_scale(parallel))) {
        return TransitionType::ModalInterchange;
    }

    // 4. Chromatic fallback
    return TransitionType::Chromatic;
}

TransitionType classify_transition_with_key(const HarmonicState& current,
                                            PitchClass new_root,
                                            std::string_view new_quality,
                                            const HarmonicKey& new_key) {
    if (!(new_key == current.key)) {
        return TransitionType::Modulatory;
    }
    return classify_transition(current, new_root, new_quality);
}

HarmonicState apply_transition(const HarmonicState& current,
                               PitchClass new_root,
                               std::string_view new_quality,
                               const HarmonicKey* new_key) {
    HarmonicState next;
    next.key = new_key ? *new_key : current.key;
    next.chord_root = new_root;
    next.chord_quality = std::string(new_quality);
    next.function = harmonic_function_of_root(new_root, next.key.root, next.key.is_minor);
    return next;
}

HarmonicState
make_harmonic_state(const HarmonicKey& key, PitchClass chord_root, std::string_view chord_quality) {
    HarmonicState state;
    state.key = key;
    state.chord_root = chord_root;
    state.chord_quality = std::string(chord_quality);
    state.function = harmonic_function_of_root(chord_root, key.root, key.is_minor);
    return state;
}

std::vector<TransitionType> analyze_progression(const HarmonicKey& key,
                                                std::span<const PitchClass> roots,
                                                std::span<const std::string_view> qualities) {
    std::vector<TransitionType> transitions;
    if (roots.size() < 2 || roots.size() != qualities.size()) {
        return transitions;
    }

    transitions.reserve(roots.size() - 1);

    auto state = make_harmonic_state(key, roots[0], qualities[0]);
    for (std::size_t i = 1; i < roots.size(); ++i) {
        auto type = classify_transition(state, roots[i], qualities[i]);
        transitions.push_back(type);
        state = apply_transition(state, roots[i], qualities[i]);
    }

    return transitions;
}

} // namespace sunny::core
