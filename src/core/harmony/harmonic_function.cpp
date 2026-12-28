/**
 * @file harmonic_function.cpp
 * @brief Functional harmony analysis implementation
 *
 */

#include <algorithm>
#include <array>
#include <sunny/core/harmony/harmonic_function.hpp>
#include <sunny/core/harmony/roman_numeral.hpp>
#include <sunny/core/pitch/pitch_class.hpp>
#include <sunny/core/scale/definitions.hpp>

namespace sunny::core {

namespace {

// Functional roles by scale degree in major key
// Degree 0=I, 1=ii, 2=iii, 3=IV, 4=V, 5=vi, 6=vii
constexpr std::array<HarmonicFunction, 7> MAJOR_FUNCTIONS = {
    HarmonicFunction::Tonic,       // I
    HarmonicFunction::Subdominant, // ii
    HarmonicFunction::Tonic,       // iii (tonic substitute)
    HarmonicFunction::Subdominant, // IV
    HarmonicFunction::Dominant,    // V
    HarmonicFunction::Tonic,       // vi (tonic substitute)
    HarmonicFunction::Dominant,    // vii° (dominant substitute)
};

// Functional roles in minor key
constexpr std::array<HarmonicFunction, 7> MINOR_FUNCTIONS = {
    HarmonicFunction::Tonic,       // i
    HarmonicFunction::Subdominant, // ii°
    HarmonicFunction::Tonic,       // III
    HarmonicFunction::Subdominant, // iv
    HarmonicFunction::Dominant,    // v (or V with raised 7th)
    HarmonicFunction::Subdominant, // VI
    HarmonicFunction::Dominant,    // vii°
};

// Determine chord quality from intervals
std::string determine_quality(const std::vector<int>& intervals) {
    if (intervals.size() < 2) return "unknown";
    if (intervals == std::vector<int>{0, 7}) return "power";

    bool has_m3 = std::find(intervals.begin(), intervals.end(), 3) != intervals.end();
    bool has_M3 = std::find(intervals.begin(), intervals.end(), 4) != intervals.end();
    bool has_d5 = std::find(intervals.begin(), intervals.end(), 6) != intervals.end();
    bool has_P5 = std::find(intervals.begin(), intervals.end(), 7) != intervals.end();
    bool has_A5 = std::find(intervals.begin(), intervals.end(), 8) != intervals.end();
    bool has_m7 = std::find(intervals.begin(), intervals.end(), 10) != intervals.end();
    bool has_M7 = std::find(intervals.begin(), intervals.end(), 11) != intervals.end();

    if (has_M3 && has_A5) return "augmented";
    if (has_m3 && has_d5) {
        if (has_m7) return "half-diminished";
        return "diminished";
    }
    if (has_M3 && has_P5) {
        if (has_M7) return "major7";
        if (has_m7) return "dominant7";
        return "major";
    }
    if (has_m3 && has_P5) {
        if (has_m7) return "minor7";
        if (has_M7) return "minorMaj7";
        return "minor";
    }
    if (has_P5) return "sus";

    return "unknown";
}

} // namespace

HarmonicFunction
harmonic_function_of_root(PitchClass chord_root, PitchClass key_root, bool is_minor) {
    const std::span<const Interval> scale =
        is_minor ? std::span<const Interval>(SCALE_MINOR) : std::span<const Interval>(SCALE_MAJOR);
    const auto spelled =
        spell_scale_degree(chord_root - key_root, scale, is_minor).value_or(SpelledDegree{0, 0});
    // A lowered degree in major is borrowed from the parallel minor and takes
    // its function there (bVI is predominant, bIII tonic); other degrees take
    // the function of their own mode.
    const auto& functions =
        (is_minor || spelled.accidental < 0) ? MINOR_FUNCTIONS : MAJOR_FUNCTIONS;
    return functions[static_cast<std::size_t>(spelled.degree)];
}

ChordAnalysis
analyze_chord_function(const PitchClassSet& chord_pcs, PitchClass key_root, bool is_minor) {
    ChordAnalysis result{};

    if (chord_pcs.empty()) {
        result.root = key_root;
        result.quality = "unknown";
        result.function = HarmonicFunction::Tonic;
        result.numeral = "?";
        result.degree = 1;
        return result;
    }

    // A registered chord has the root it is known by. Otherwise try each pitch
    // class, from the lowest, and take the one with the best stack of thirds.
    PitchClass chord_root = 0;
    const auto recognised = recognize_chord(chord_pcs);
    if (recognised) {
        chord_root = chord_root_in_key(recognised->first, recognised->second, key_root, is_minor);
    } else {
        int best_score = -1;
        for (int value = 0; value < 12; ++value) {
            const PitchClass candidate = PitchClass::wrapped(value);
            if (!chord_pcs.contains(candidate)) continue;
            int score = 0;
            for (PitchClass pc : chord_pcs) {
                const int interval = (pc - candidate + 12) % 12;
                // Root, minor and major 3rd, perfect 5th, minor and major 7th
                if (interval == 0 || interval == 3 || interval == 4 || interval == 7 ||
                    interval == 10 || interval == 11)
                    score += 2;
                // Diminished and augmented 5th
                if (interval == 6 || interval == 8) score += 1;
            }
            if (score > best_score) {
                best_score = score;
                chord_root = candidate;
            }
        }
    }
    result.root = chord_root;

    // Calculate intervals from root
    std::vector<int> intervals;
    for (auto pc : chord_pcs) {
        int interval = (pc - chord_root + 12) % 12;
        intervals.push_back(interval);
    }
    std::sort(intervals.begin(), intervals.end());

    // Determine quality
    result.quality = determine_quality(intervals);

    // Find the scale degree with its alteration. Every chromatic interval
    // has a spelling against the major or natural minor scale, so the
    // result is always present.
    const std::span<const Interval> scale =
        is_minor ? std::span<const Interval>(SCALE_MINOR) : std::span<const Interval>(SCALE_MAJOR);
    const auto spelled = spell_scale_degree(chord_root - key_root, scale, is_minor);
    const int degree = spelled ? spelled->degree : 0;
    const int accidental = spelled ? spelled->accidental : 0;
    result.degree = degree + 1; // 1-indexed
    result.accidental = accidental;
    result.function = harmonic_function_of_root(chord_root, key_root, is_minor);

    // The canonical numeral (§6.2). A chord outside the registry has no suffix,
    // only its degree in the case of its third.
    if (recognised) {
        const auto numeral =
            chord_to_numeral(chord_root, recognised->second, key_root, scale, is_minor);
        result.numeral = numeral ? *numeral : "?";
        return result;
    }
    const auto has = [&](int interval) {
        return std::ranges::find(intervals, interval) != intervals.end();
    };
    result.numeral = accidental < 0 ? "b" : (accidental > 0 ? "#" : "");
    result.numeral += degree_to_numeral(degree, has(4) || !has(3));

    return result;
}

std::string degree_to_numeral(int degree, bool is_major) {
    static constexpr std::array<std::string_view, 7> UPPER = {
        "I", "II", "III", "IV", "V", "VI", "VII"};
    static constexpr std::array<std::string_view, 7> LOWER = {
        "i", "ii", "iii", "iv", "v", "vi", "vii"};

    if (degree < 0 || degree >= 7) {
        return "?";
    }

    return std::string(is_major ? UPPER[degree] : LOWER[degree]);
}

} // namespace sunny::core
