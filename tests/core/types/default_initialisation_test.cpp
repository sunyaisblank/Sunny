/**
 * @file default_initialisation_test.cpp
 * @brief Public model structs hold defined values when only declared
 *
 * Constant evaluation cannot read an indeterminate value, so a scalar member that loses
 * its initialiser stops this file compiling, whatever the stack held.
 */

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <memory>
#include <new>
#include <sunny/core/score/document.hpp>
#include <sunny/core/score/midi_compiler.hpp>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/queries.hpp>
#include <sunny/core/score/types.hpp>
#include <sunny/core/score/workflows.hpp>
#include <sunny/core/score/written_duration.hpp>
#include <sunny/core/timbre/types.hpp>
#include <sunny/core/types/note_event.hpp>

using namespace sunny::core;

namespace {

/// Declares a T without braces, as a caller that fills it field by field does.
template <typename T, typename Check> consteval bool declared(Check check) {
    T value;
    return check(value);
}

// Score documents
static_assert(declared<ScoreTime>([](const auto& v) { return v.bar == 0; }));
static_assert(declared<TempoEvent>([](const auto& v) {
    return v.beat_unit == BeatUnit::Quarter &&
           v.transition_type == TempoTransitionType::Immediate && v.old_unit == BeatUnit::Quarter &&
           v.new_unit == BeatUnit::Quarter;
}));
static_assert(declared<Hairpin>([](const auto& v) { return v.type == HairpinType::Crescendo; }));
static_assert(declared<PartDirective>([](const auto& v) {
    return v.directive == DirectiveType::Mute && v.divisi_count == 0;
}));
static_assert(declared<Ornament>([](const auto& v) {
    return v.type == OrnamentType::Trill && v.trill_interval == 0 &&
           v.arpeggio_direction == ArpeggioDirection::None;
}));
static_assert(declared<Diagnostic>([](const auto& v) {
    return v.severity == ValidationSeverity::Error && v.error_code == ErrorCode::Ok;
}));
static_assert(declared<TechnicalDirection>([](const auto& v) {
    return v.type == TechnicalDirection::Type::Fingering && v.number == 0 &&
           v.slide_direction == SlideDirection::Into && v.bend_cents == 0 &&
           v.vibrato_speed == VibratoSpeed::Normal;
}));
static_assert(declared<Voice>([](const auto& v) { return v.voice_index == 0; }));
static_assert(declared<NonChordToneAnnotation>([](const auto& v) {
    return v.note_index == 0 && v.type == NonChordToneType::PassingTone;
}));
static_assert(declared<HarmonicAnnotation>([](const auto& v) {
    return v.function == ScoreHarmonicFunction::Ambiguous;
}));
static_assert(declared<OrchestrationAnnotation>([](const auto& v) {
    return v.role == TexturalRole::Melody;
}));

// Score operations and queries
static_assert(declared<ScoreSpec>([](const auto& v) { return v.total_bars == 0 && v.bpm == 0.0; }));
static_assert(declared<SectionDefinition>([](const auto& v) {
    return v.start_bar == 0 && v.end_bar == 0;
}));
static_assert(declared<LocatedEvent>([](const auto& v) { return v.event == nullptr; }));
static_assert(declared<FormSummaryEntry>([](const auto& v) { return v.tempo_bpm == 0.0; }));
static_assert(declared<WrittenNoteValue>([](const auto& v) {
    return v.exponent == 0 && v.dots == 0;
}));

// Compiled MIDI
static_assert(declared<NoteEvent>([](const auto& v) { return v.velocity == 0; }));
static_assert(declared<MidiNoteData>([](const auto& v) {
    return v.tick == 0 && v.duration_ticks == 0 && v.channel == 0 && v.note == 0 && v.velocity == 0;
}));
static_assert(declared<MidiKeyswitchData>([](const auto& v) {
    return v.tick == 0 && v.duration_ticks == 0 && v.channel == 0 && v.note == 0 && v.velocity == 0;
}));
static_assert(declared<MidiControlChangeData>([](const auto& v) {
    return v.tick == 0 && v.channel == 0 && v.controller == 0 && v.value == 0;
}));
static_assert(declared<MidiProgramChangeData>([](const auto& v) {
    return v.tick == 0 && v.channel == 0 && v.program == 0;
}));
static_assert(declared<MidiTempoData>([](const auto& v) {
    return v.tick == 0 && v.microseconds_per_beat == 0;
}));
static_assert(declared<MidiTimeSigData>([](const auto& v) {
    return v.tick == 0 && v.numerator == 0 && v.denominator == 0 &&
           v.clocks_per_metronome_click == 0 && v.notated_32nds_per_quarter == 0;
}));
static_assert(declared<MidiKeySigData>([](const auto& v) {
    return v.tick == 0 && v.accidentals == 0 && !v.minor;
}));

// Timbre profiles
static_assert(declared<HarmonicPartial>([](const auto& v) {
    return v.partial_number == 0 && v.amplitude == 0.0f && v.phase == 0.0f;
}));
static_assert(declared<FMRouting>([](const auto& v) {
    return v.modulator == 0 && v.carrier == 0 && v.depth == 0.0f;
}));
static_assert(declared<SampleZone>([](const auto& v) {
    return v.low_key == 0 && v.high_key == 0 && v.low_velocity == 0 && v.high_velocity == 0;
}));

/// Declares a T in storage already full of set bits, for types without a constexpr constructor.
template <typename T, typename Check> bool declared_in_used_storage(Check check) {
    alignas(T) std::array<std::byte, sizeof(T)> storage;
    storage.fill(std::byte{0xFF});
    T* value = ::new (static_cast<void*>(storage.data())) T;
    const bool result = check(*value);
    std::destroy_at(value);
    return result;
}

} // namespace

TEST_CASE("model structs that are only declared hold their neutral values",
          "[score-ir][types][initialisation]") {
    CHECK(declared_in_used_storage<PartDefinition>(
        [](const auto& v) { return v.instrument_type == InstrumentType::Custom; }));
    CHECK(declared_in_used_storage<Measure>([](const auto& v) { return v.bar_number == 0; }));
    CHECK(declared_in_used_storage<TimeSignatureEntry>([](const auto& v) { return v.bar == 0; }));
    CHECK(declared_in_used_storage<UndoEntry>([](const auto& v) { return v.version == 0; }));
}
