/**
 * @file pitch_class.cpp
 * @brief Pitch class operations implementation
 *
 */

#include <sunny/core/pitch/pitch_class.hpp>

namespace sunny::core {

namespace {

/// Semitones of a note name above the C of its own octave, below 0 or above 11 for Cb or B#.
Result<int> note_semitones(std::string_view name) noexcept {
    if (name.empty()) {
        return std::unexpected(ErrorCode::InvalidNoteName);
    }

    // Parse base note
    int base_pc;
    switch (name[0]) {
    case 'C':
    case 'c':
        base_pc = 0;
        break;
    case 'D':
    case 'd':
        base_pc = 2;
        break;
    case 'E':
    case 'e':
        base_pc = 4;
        break;
    case 'F':
    case 'f':
        base_pc = 5;
        break;
    case 'G':
    case 'g':
        base_pc = 7;
        break;
    case 'A':
    case 'a':
        base_pc = 9;
        break;
    case 'B':
    case 'b':
        base_pc = 11;
        break;
    default:
        return std::unexpected(ErrorCode::InvalidNoteName);
    }

    // Parse accidentals
    int modifier = 0;
    for (std::size_t i = 1; i < name.size(); ++i) {
        switch (name[i]) {
        case '#':
            modifier += 1;
            break;
        case 'b':
            modifier -= 1;
            break;
        case 'x':
            modifier += 2;
            break; // Double sharp
        default:
            // Ignore octave numbers
            if (name[i] >= '0' && name[i] <= '9') continue;
            return std::unexpected(ErrorCode::InvalidNoteName);
        }
    }

    return base_pc + modifier;
}

} // namespace

Result<PitchClass> note_to_pitch_class(std::string_view name) noexcept {
    const auto semitones = note_semitones(name);
    if (!semitones) return std::unexpected(semitones.error());
    return PitchClass::wrapped(*semitones);
}

Result<int> note_octave_offset(std::string_view name) noexcept {
    const auto semitones = note_semitones(name);
    if (!semitones) return std::unexpected(semitones.error());
    return *semitones >= 0 ? *semitones / 12 : -((11 - *semitones) / 12);
}

} // namespace sunny::core
