/**
 * @file spelled_pitch.cpp
 * @brief Spelled pitch non-constexpr implementations
 *
 */

#include <cctype>
#include <charconv>
#include <limits>
#include <sunny/core/pitch/spelled_pitch.hpp>

namespace sunny::core {

Result<std::string> to_spn(SpelledPitch sp) {
    if (sp.letter >= 7) {
        return std::unexpected(ErrorCode::InvalidLetterName);
    }

    constexpr std::array<char, 7> LETTER_CHAR = {'C', 'D', 'E', 'F', 'G', 'A', 'B'};

    std::string result;
    result += LETTER_CHAR[sp.letter];

    if (sp.accidental > 0) {
        for (int i = 0; i < sp.accidental; ++i) {
            result += '#';
        }
    } else if (sp.accidental < 0) {
        for (int i = 0; i < -sp.accidental; ++i) {
            result += 'b';
        }
    }

    result += std::to_string(static_cast<int>(sp.octave));
    return result;
}

Result<SpelledPitch> from_spn(std::string_view s) {
    if (s.empty()) {
        return std::unexpected(ErrorCode::InvalidSpelledPitch);
    }

    // Parse letter
    uint8_t letter;
    switch (std::toupper(static_cast<unsigned char>(s[0]))) {
    case 'C':
        letter = 0;
        break;
    case 'D':
        letter = 1;
        break;
    case 'E':
        letter = 2;
        break;
    case 'F':
        letter = 3;
        break;
    case 'G':
        letter = 4;
        break;
    case 'A':
        letter = 5;
        break;
    case 'B':
        letter = 6;
        break;
    default:
        return std::unexpected(ErrorCode::InvalidLetterName);
    }

    // Parse accidentals
    int accidental_acc = 0;
    std::size_t pos = 1;
    while (pos < s.size()) {
        if (s[pos] == '#') {
            accidental_acc += 1;
            ++pos;
        } else if (s[pos] == 'b') {
            accidental_acc -= 1;
            ++pos;
        } else if (s[pos] == 'x') {
            accidental_acc += 2;
            ++pos;
        } else {
            break;
        }
        if (accidental_acc < -127 || accidental_acc > 127) {
            return std::unexpected(ErrorCode::InvalidSpelledPitch);
        }
    }
    int8_t accidental = static_cast<int8_t>(accidental_acc);

    // Parse octave (remaining characters must form an integer)
    if (pos >= s.size()) {
        return std::unexpected(ErrorCode::InvalidSpelledPitch);
    }

    int octave_val = 0;
    const auto* end = s.data() + s.size();
    const auto parsed = std::from_chars(s.data() + pos, end, octave_val);
    if (parsed.ec != std::errc{} || parsed.ptr != end || octave_val < -128 || octave_val > 127) {
        return std::unexpected(ErrorCode::InvalidSpelledPitch);
    }

    return SpelledPitch{letter, accidental, static_cast<int8_t>(octave_val)};
}

SpelledPitch default_spelling(PitchClass target_pc, int key_lof, int8_t octave) {
    // Search the LoF neighbourhood centred on key_lof for a spelling that
    // matches target_pc. Prefer positions closest to the key centre.
    // Search radius of 6 covers all 12 pitch classes.
    int best_q = key_lof;
    int best_dist = 100;

    // Search outward from key centre. On equal distance, prefer the
    // sharp (positive LoF) direction by checking positive offsets first.
    for (int dist = 0; dist <= 6; ++dist) {
        for (int sign : {1, -1}) {
            if (dist == 0 && sign == -1) continue;
            int offset = dist * sign;
            int q = key_lof + offset;
            SpelledPitch candidate = from_line_of_fifths(q, octave);
            if (pc(candidate) == target_pc && dist < best_dist) {
                best_dist = dist;
                best_q = q;
                break;
            }
        }
        if (best_dist <= dist) break;
    }

    return from_line_of_fifths(best_q, octave);
}

Result<SpelledPitch>
spell_midi(MidiNote note, const SpellingContext& context, SpellingPolicy policy) {
    if (policy != SpellingPolicy::LineOfFifths && policy != SpellingPolicy::MelodicRule)
        return std::unexpected(ErrorCode::InvalidSpelledPitch);

    // Position q on the line of fifths has pitch class 7q, and 7 is its own inverse modulo 12.
    // Return the one position with the note's pitch class among the twelve from `first`.
    const std::int64_t position = 7 * static_cast<std::int64_t>(static_cast<int>(note) % 12);
    const auto from = [position](std::int64_t first) {
        return first + (((position - first) % 12) + 12) % 12;
    };

    // Six fifths on either side of the tonic are equally near; the sharp side is taken.
    std::int64_t q = from(static_cast<std::int64_t>(context.tonic_lof) - 5);
    if (policy == SpellingPolicy::MelodicRule) {
        // The diatonic collection occupies seven positions from signature - 1; the five after
        // it are its raised degrees, and the five before it the lowered ones.
        const std::int64_t diatonic = static_cast<std::int64_t>(context.signature) - 1;
        const auto raised = from(diatonic);
        const int step = context.next ? static_cast<int>(*context.next) - note : 0;
        if (raised < diatonic + 7 || step == 1)
            q = raised;
        else if (step == -1)
            q = raised - 12;
    }

    const std::int64_t shifted = q + 1;
    const std::int64_t accidental = shifted >= 0 ? shifted / 7 : (shifted - 6) / 7;
    if (accidental < std::numeric_limits<std::int8_t>::min() ||
        accidental > std::numeric_limits<std::int8_t>::max())
        return std::unexpected(ErrorCode::InvalidSpelledPitch);

    auto spelled = from_line_of_fifths(static_cast<int>(q), 0);
    // The accidental can carry the letter over an octave boundary: MIDI 59 as Cb is Cb4.
    // It is at most 127, so the octave always fits.
    spelled.octave = static_cast<std::int8_t>((note - midi_value(spelled)) / 12);
    return spelled;
}

Result<SpelledPitch> spell_midi(MidiNote note, int key_lof) {
    return spell_midi(note, SpellingContext{key_lof, key_lof, std::nullopt});
}

} // namespace sunny::core
