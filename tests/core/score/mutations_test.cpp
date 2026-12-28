/**
 * @file mutations_test.cpp
 * @brief Unit tests for Score IR mutation operations — extended coverage
 *
 *
 * Coverage: add_voice, remove_voice, reorder_parts, assign_instrument,
 *           copy_region, retrograde_region, augment_region, diminute_region,
 *           invert_region, set_dynamic_region, scale_velocity_region,
 *           reorchestrate
 */

#include "../../../src/core/score/id_allocator.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <sunny/core/score/midi_compiler.hpp>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/projection.hpp>
#include <sunny/core/score/queries.hpp>
#include <sunny/core/score/serialization.hpp>
#include <sunny/core/score/time.hpp>
#include <sunny/core/score/tuplets.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/core/score/views.hpp>
#include <sunny/core/score/workflows.hpp>
#include <tuple>

using namespace sunny::core;

// =============================================================================
// Helpers
// =============================================================================

namespace {

Score make_valid_score(std::uint32_t total_bars = 4) {
    Score score;
    score.id = ScoreId{1};
    score.metadata.title = "Test";
    score.metadata.total_bars = total_bars;

    TempoEvent tempo;
    tempo.position = SCORE_START;
    tempo.bpm = make_bpm(120);
    tempo.beat_unit = BeatUnit::Quarter;
    tempo.transition_type = TempoTransitionType::Immediate;
    tempo.linear_duration = Beat::zero();
    tempo.old_unit = BeatUnit::Quarter;
    tempo.new_unit = BeatUnit::Quarter;
    score.tempo_map.push_back(tempo);

    KeySignatureEntry key_entry;
    key_entry.position = SCORE_START;
    key_entry.key.root = SpelledPitch{0, 0, 4};
    key_entry.key.accidentals = 0;
    score.key_map.push_back(key_entry);

    auto ts = make_time_signature(4, 4);
    TimeSignatureEntry time_entry;
    time_entry.bar = 1;
    time_entry.time_signature = *ts;
    score.time_map.push_back(time_entry);

    Part piano;
    piano.id = PartId{100};
    piano.definition.name = "Piano";
    piano.definition.abbreviation = "Pno.";
    piano.definition.instrument_type = InstrumentType::Piano;
    piano.definition.range = PitchRange{
        SpelledPitch{5, 0, 0}, // A0
        SpelledPitch{0, 0, 8}, // C8
        SpelledPitch{0, 0, 3}, // C3
        SpelledPitch{0, 0, 6}  // C6
    };

    for (std::uint32_t bar = 1; bar <= total_bars; ++bar) {
        RestEvent rest{ts->measure_duration(), true};
        Event event{EventId{bar * 1000}, Beat::zero(), rest};
        Voice voice{0, {event}, {}};
        Measure measure{bar, {voice}, std::nullopt, std::nullopt};
        piano.measures.push_back(measure);
    }

    score.parts.push_back(piano);
    return score;
}

/// Place a note in the first bar of the first part, replacing the rest
void place_note_in_bar(Score& score, std::uint32_t bar, SpelledPitch pitch, Beat duration) {
    auto& voice = score.parts[0].measures[bar - 1].voices[0];
    NoteGroup ng;
    ng.notes.push_back(Note{pitch, VelocityValue{{}, 80}});
    ng.duration = duration;
    voice.events[0].payload = ng;
}

void place_primary_beam_in_bar(Score& score,
                               std::uint32_t bar,
                               std::uint64_t event_base = 9600,
                               std::uint64_t beam_id_value = 960) {
    auto& voice = score.parts[0].measures[bar - 1].voices[0];
    voice.events.clear();
    voice.beam_groups.clear();
    const BeamGroupId beam_id{beam_id_value};
    BeamGroup beam{beam_id, {}, {}};
    for (std::uint64_t i = 0; i < 4; ++i) {
        NoteGroup group;
        group.notes.push_back(
            Note{SpelledPitch{static_cast<std::uint8_t>(i), 0, 4}, VelocityValue{{}, 80}});
        group.duration = Beat{1, 8};
        group.beam_group = beam_id;
        const EventId event_id{event_base + i};
        voice.events.push_back(
            Event{event_id, Beat{static_cast<std::int64_t>(i), 8}, std::move(group)});
        beam.event_ids.push_back(event_id);
    }
    voice.events.push_back(Event{EventId{event_base + 4}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}});
    voice.beam_groups.push_back(std::move(beam));
}

} // anonymous namespace

TEST_CASE("typed chord-symbol insertion is atomic and undoable",
          "[score-ir][mutation][harmony][atomicity]") {
    auto score = make_valid_score(1);
    UndoStack history;

    ChordSymbolEvent chord;
    chord.root = SpelledPitch{4, 0, 4}; // G = V in C major
    chord.quality = "dominant";
    chord.roman = "V7";
    chord.numeral = ChordNumeral{5, 0, ChordNumeralKey{0, ChordNumeralMode::Major}};
    chord.degrees = {{9, -1, ChordDegreeType::Add}};

    const auto inserted =
        insert_chord_symbol(score, PartId{100}, 1, 0, Beat{1, 2}, chord, &history);
    REQUIRE(inserted.has_value());
    CHECK(history.can_undo());
    CHECK(score.version == 2);
    REQUIRE(score.parts[0].measures[0].voices[0].events.size() == 2);
    const auto* stored =
        std::get_if<ChordSymbolEvent>(&score.parts[0].measures[0].voices[0].events[1].payload);
    REQUIRE(stored != nullptr);
    CHECK(stored->numeral == chord.numeral);
    CHECK(stored->degrees == chord.degrees);
    CHECK(is_compilable(score));

    REQUIRE(undo(score, history));
    CHECK(score.version == 3);
    CHECK(score.parts[0].measures[0].voices[0].events.size() == 1);
    CHECK(score.parts[0].measures[0].voices[0].events[0].is_rest());

    ChordSymbolEvent contradictory = chord;
    contradictory.root = SpelledPitch{0, 0, 4}; // C contradicts V in C major
    const auto before_rejection = score_to_json(score);
    const auto rejected =
        insert_chord_symbol(score, PartId{100}, 1, 0, Beat{1, 2}, contradictory, &history);
    CHECK_FALSE(rejected.has_value());
    CHECK(score_to_json(score) == before_rejection);
    CHECK_FALSE(history.can_undo());

    contradictory = chord;
    contradictory.root.accidental = 12; // Same pitch class as G, wrong exact spelling.
    CHECK_FALSE(insert_chord_symbol(score, PartId{100}, 1, 0, Beat{1, 2}, contradictory, &history)
                    .has_value());
    CHECK(score_to_json(score) == before_rejection);
}

TEST_CASE("every closed numeral mode derives a coherent spelled root",
          "[score-ir][mutation][harmony][mode]") {
    const std::array modes{ChordNumeralMode::Major,
                           ChordNumeralMode::Minor,
                           ChordNumeralMode::NaturalMinor,
                           ChordNumeralMode::MelodicMinor,
                           ChordNumeralMode::HarmonicMinor};
    for (const auto mode : modes) {
        auto score = make_valid_score(1);
        ChordSymbolEvent chord;
        chord.root =
            mode == ChordNumeralMode::Major ? SpelledPitch{0, 0, 4} : SpelledPitch{5, 0, 4};
        chord.quality = mode == ChordNumeralMode::Major ? "major" : "minor";
        chord.numeral = ChordNumeral{1, 0, ChordNumeralKey{0, mode}};
        CAPTURE(static_cast<int>(mode));
        CHECK(insert_chord_symbol(score, PartId{100}, 1, 0, Beat{1, 2}, chord).has_value());
    }

    auto altered_score = make_valid_score(1);
    ChordSymbolEvent altered;
    altered.root = SpelledPitch{5, 1, 4}; // A-sharp = raised tonic in A harmonic minor
    altered.quality = "diminished";
    altered.numeral = ChordNumeral{1, 1, ChordNumeralKey{0, ChordNumeralMode::HarmonicMinor}};
    CHECK(insert_chord_symbol(altered_score, PartId{100}, 1, 0, Beat{1, 2}, altered).has_value());
}

TEST_CASE("event allocation fills document-local holes below uint64 max",
          "[score-ir][mutation][identity][atomicity]") {
    auto score = make_valid_score(1);
    auto& events = score.parts[0].measures[0].voices[0].events;
    events[0].id = EventId{std::numeric_limits<std::uint64_t>::max()};

    Note note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}};
    const auto result =
        insert_note(score, score.parts[0].id, 1, 0, Beat{1, 4}, std::move(note), Beat{1, 4});
    REQUIRE(result.has_value());
    REQUIRE(events.size() == 3);
    CHECK(events[0].id == EventId{std::numeric_limits<std::uint64_t>::max()});
    CHECK(events[1].id == EventId{2});
    CHECK(events[2].id == EventId{1});
    CHECK(is_compilable(score));
}

TEST_CASE("part allocation is independent of high imported identifiers",
          "[score-ir][mutation][identity][atomicity]") {
    auto score = make_valid_score(1);
    score.parts[0].id = PartId{std::numeric_limits<std::uint64_t>::max()};

    PartDefinition violin;
    violin.name = "Violin";
    violin.instrument_type = InstrumentType::Violin;
    const auto result = add_part(score, violin, 1);
    REQUIRE(result.has_value());
    REQUIRE(score.parts.size() == 2);
    CHECK(score.parts[1].id == PartId{1});
    CHECK(is_compilable(score));
}

TEST_CASE("rejected candidate allocation consumes no hidden identity state",
          "[score-ir][mutation][identity][atomicity]") {
    auto after_rejection = make_valid_score(4);
    place_note_in_bar(after_rejection, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});
    place_note_in_bar(after_rejection, 2, SpelledPitch{1, 0, 4}, Beat{1, 1});
    auto clean = after_rejection;
    const Score before_failure = after_rejection;
    const ScoreRegion source{SCORE_START, ScoreTime{3, Beat::zero()}, {PartId{100}}};

    const auto failed = copy_region(after_rejection, source, ScoreTime{4, Beat::zero()});
    REQUIRE_FALSE(failed.has_value());
    CHECK(after_rejection.version == before_failure.version);
    CHECK(score_to_json(after_rejection) == score_to_json(before_failure));

    REQUIRE(copy_region(after_rejection, source, ScoreTime{3, Beat::zero()}));
    REQUIRE(copy_region(clean, source, ScoreTime{3, Beat::zero()}));
    for (std::size_t measure_index : {std::size_t{2}, std::size_t{3}}) {
        const auto& after_events =
            after_rejection.parts[0].measures[measure_index].voices[0].events;
        const auto& clean_events = clean.parts[0].measures[measure_index].voices[0].events;
        REQUIRE(after_events.size() == clean_events.size());
        for (std::size_t event_index = 0; event_index < after_events.size(); ++event_index)
            CHECK(after_events[event_index].id == clean_events[event_index].id);
    }
}

// =============================================================================
// Voice-Level Mutations
// =============================================================================

TEST_CASE("insert_note preserves measure topology by carving rests and merging exact chords",
          "[score-ir][mutation][topology]") {
    auto score = make_valid_score(1);
    Note c;
    c.pitch = SpelledPitch{0, 0, 4};
    c.velocity.value = 80;
    REQUIRE(insert_note(score, PartId{100}, 1, 0, Beat{1, 4}, c, Beat{1, 4}));

    const auto& after_insert = score.parts[0].measures[0].voices[0].events;
    REQUIRE(after_insert.size() == 3);
    CHECK(after_insert[0].is_rest());
    CHECK(after_insert[0].duration() == Beat{1, 4});
    CHECK(after_insert[1].is_note_group());
    CHECK(after_insert[2].is_rest());
    CHECK(after_insert[2].duration() == Beat{1, 2});
    CHECK(validate_structural(score).empty());

    Note e = c;
    e.pitch = SpelledPitch{2, 0, 4};
    REQUIRE(insert_note(score, PartId{100}, 1, 0, Beat{1, 4}, e, Beat{1, 4}));
    const auto& chord = score.parts[0].measures[0].voices[0].events;
    REQUIRE(chord.size() == 3);
    REQUIRE(chord[1].as_note_group() != nullptr);
    CHECK(chord[1].as_note_group()->notes.size() == 2);
    CHECK(validate_structural(score).empty());
}

TEST_CASE("insert_note rejects partial overlap and out-of-measure ranges transactionally",
          "[score-ir][mutation][topology][trust-boundary]") {
    auto score = make_valid_score(1);
    Note note;
    note.pitch = SpelledPitch{0, 0, 4};
    REQUIRE(insert_note(score, PartId{100}, 1, 0, Beat::zero(), note, Beat{1, 2}));
    const auto before = score.parts[0].measures[0].voices[0].events;

    CHECK_FALSE(insert_note(score, PartId{100}, 1, 0, Beat{1, 4}, note, Beat{1, 2}));
    CHECK(score.parts[0].measures[0].voices[0].events.size() == before.size());
    CHECK_FALSE(insert_note(score, PartId{100}, 1, 0, Beat{1, 1}, note, Beat{1, 4}));
    CHECK(score.parts[0].measures[0].voices[0].events.size() == before.size());
    CHECK(validate_structural(score).empty());
}

TEST_CASE("event and region mutations close over BeamGroup topology",
          "[score-ir][mutation][beam][topology]") {
    SECTION("chord insertion removes the intersected primary group explicitly") {
        auto score = make_valid_score(1);
        place_primary_beam_in_bar(score, 1);
        REQUIRE(is_compilable(score));

        Note note{SpelledPitch{4, 0, 4}, VelocityValue{{}, 80}};
        const auto result = insert_note(score, PartId{100}, 1, 0, Beat::zero(), note, Beat{1, 8});
        REQUIRE(result.has_value());
        REQUIRE(result->diagnostics.size() == 1);
        CHECK(result->diagnostics.front().rule == "MUT1");
        const auto& voice = score.parts[0].measures[0].voices[0];
        CHECK(voice.beam_groups.empty());
        for (const auto& event : voice.events) {
            if (const auto* group = event.as_note_group()) CHECK_FALSE(group->beam_group);
        }
        CHECK(is_compilable(score));
    }

    SECTION("copy strips source-local beam identity from destination clones") {
        auto score = make_valid_score(2);
        place_primary_beam_in_bar(score, 1);
        REQUIRE(is_compilable(score));

        const auto result =
            copy_region(score,
                        ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {PartId{100}}},
                        ScoreTime{2, Beat::zero()});
        REQUIRE(result.has_value());
        REQUIRE(result->diagnostics.size() == 1);
        CHECK(result->diagnostics.front().rule == "MUT1");
        const auto& source = score.parts[0].measures[0].voices[0];
        const auto& destination = score.parts[0].measures[1].voices[0];
        CHECK(source.beam_groups.size() == 1);
        CHECK(destination.beam_groups.empty());
        for (const auto& event : destination.events) {
            if (const auto* group = event.as_note_group()) CHECK_FALSE(group->beam_group);
        }
        CHECK(is_compilable(score));
    }

    SECTION("retrograde removes ordered beam membership before exchanging payloads") {
        auto score = make_valid_score(1);
        place_primary_beam_in_bar(score, 1);
        REQUIRE(is_compilable(score));

        const auto result = retrograde_region(
            score, ScoreRegion{SCORE_START, ScoreTime{1, Beat{1, 2}}, {PartId{100}}});
        REQUIRE(result.has_value());
        REQUIRE(result->diagnostics.size() == 1);
        CHECK(result->diagnostics.front().rule == "MUT1");
        CHECK(score.parts[0].measures[0].voices[0].beam_groups.empty());
        CHECK(is_compilable(score));
    }
}

TEST_CASE("event mutations reject closed-domain and tie violations atomically",
          "[score-ir][mutation][S25][atomicity]") {
    SECTION("invalid inserted payload") {
        auto score = make_valid_score(1);
        Note invalid;
        invalid.pitch.letter = 7;
        invalid.velocity.value = 200;
        const auto version = score.version;
        CHECK_FALSE(insert_note(score, PartId{100}, 1, 0, Beat::zero(), invalid, Beat{1, 4}));
        CHECK(score.version == version);
        CHECK(is_compilable(score));
    }

    SECTION("tie-breaking pitch change") {
        auto score = make_valid_score(1);
        auto& events = score.parts[0].measures[0].voices[0].events;
        const Note note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}};
        events = {Event{EventId{9500}, Beat::zero(), NoteGroup{{note}, Beat{1, 2}}},
                  Event{EventId{9501}, Beat{1, 2}, NoteGroup{{note}, Beat{1, 2}}}};
        REQUIRE(set_tie(score, EventId{9500}, 0, true));
        const auto version = score.version;
        CHECK_FALSE(modify_pitch(score, EventId{9500}, 0, SpelledPitch{1, 0, 4}));
        CHECK(score.version == version);
        const auto* group = score.parts[0].measures[0].voices[0].events[0].as_note_group();
        REQUIRE(group != nullptr);
        CHECK(group->notes[0].pitch == SpelledPitch{0, 0, 4});
        CHECK(group->notes[0].tie_forward);
        CHECK(is_compilable(score));
    }
}

TEST_CASE("region mutations reject malformed coordinates and Part filters without version changes",
          "[score-ir][mutation][region][trust-boundary][atomicity]") {
    auto score = make_valid_score(1);
    const auto version = score.version;

    CHECK_FALSE(transpose_region(
        score, ScoreRegion{ScoreTime{1, Beat{1, 2}}, ScoreTime{1, Beat{1, 4}}, {}}, MAJOR_SECOND));
    CHECK_FALSE(delete_region(
        score, ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {PartId{99999}}}));
    CHECK_FALSE(
        scale_velocity_region(score, ScoreRegion{SCORE_START, ScoreTime{1, Beat{5, 4}}, {}}, 0.5));
    CHECK(score.version == version);
    CHECK(is_compilable(score));
}

TEST_CASE("clearing one glissando articulation cascades to its paired endpoint",
          "[score-ir][mutation][span-endpoint]") {
    auto score = make_valid_score(1);
    auto& events = score.parts[0].measures[0].voices[0].events;
    Note start{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}};
    Note end{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}};
    start.articulation = ArticulationType::GlissandoStart;
    end.articulation = ArticulationType::GlissandoEnd;
    events = {Event{EventId{9510}, Beat::zero(), NoteGroup{{start}, Beat{1, 2}}},
              Event{EventId{9511}, Beat{1, 2}, NoteGroup{{end}, Beat{1, 2}}}};
    REQUIRE(is_compilable(score));

    REQUIRE(set_articulation(score, EventId{9510}, 0, std::nullopt));
    const auto* first = score.parts[0].measures[0].voices[0].events[0].as_note_group();
    const auto* second = score.parts[0].measures[0].voices[0].events[1].as_note_group();
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK_FALSE(first->notes[0].articulation.has_value());
    CHECK_FALSE(second->notes[0].articulation.has_value());
    CHECK(is_compilable(score));
}

TEST_CASE("add_voice increases voice count", "[score-ir][mutation]") {
    auto score = make_valid_score(1);
    CHECK(score.parts[0].measures[0].voices.size() == 1);

    auto result = add_voice(score, 1, PartId{100}, 1);
    REQUIRE(result.has_value());
    CHECK(score.parts[0].measures[0].voices.size() == 2);
    CHECK(score.parts[0].measures[0].voices[1].voice_index == 1);

    // The new voice should contain a whole-measure rest
    CHECK(score.parts[0].measures[0].voices[1].events.size() == 1);
    CHECK(score.parts[0].measures[0].voices[1].events[0].is_rest());
}

TEST_CASE("add_voice preserves canonical voice-index order", "[score-ir][mutation][identity]") {
    auto score = make_valid_score(1);

    REQUIRE(add_voice(score, 1, PartId{100}, 2));
    REQUIRE(add_voice(score, 1, PartId{100}, 1));

    const auto& voices = score.parts[0].measures[0].voices;
    REQUIRE(voices.size() == 3);
    CHECK(voices[0].voice_index == 0);
    CHECK(voices[1].voice_index == 1);
    CHECK(voices[2].voice_index == 2);
    CHECK(is_compilable(score));
}

TEST_CASE("add_voice assigns an explicit valid staff transactionally",
          "[score-ir][mutation][staff]") {
    auto score = make_valid_score(1);
    score.parts[0].definition.staff_count = 2;
    score.parts[0].definition.staff_clefs = {Clef::Treble, Clef::Bass};

    REQUIRE(add_voice(score, 1, PartId{100}, 1, 1));
    REQUIRE(score.parts[0].measures[0].voices.size() == 2);
    CHECK(score.parts[0].measures[0].voices[1].staff_index == 1);
    CHECK(is_compilable(score));

    const auto version = score.version;
    CHECK_FALSE(add_voice(score, 1, PartId{100}, 2, 2));
    CHECK(score.version == version);
    CHECK(score.parts[0].measures[0].voices.size() == 2);
}

TEST_CASE("remove_voice removes voice", "[score-ir][mutation]") {
    auto score = make_valid_score(1);

    // Add a second voice first
    auto add_result = add_voice(score, 1, PartId{100}, 1);
    REQUIRE(add_result.has_value());
    CHECK(score.parts[0].measures[0].voices.size() == 2);

    auto result = remove_voice(score, 1, PartId{100}, 1);
    REQUIRE(result.has_value());
    CHECK(score.parts[0].measures[0].voices.size() == 1);
}

TEST_CASE("remove_voice fails on last voice", "[score-ir][mutation]") {
    auto score = make_valid_score(1);
    CHECK(score.parts[0].measures[0].voices.size() == 1);

    auto result = remove_voice(score, 1, PartId{100}, 0);
    CHECK_FALSE(result.has_value());
}

TEST_CASE("a grace slur survives storage and loses both ends with either NoteGroup",
          "[score-ir][mutation][grace][span-endpoint]") {
    auto score = make_valid_score(1);
    Note ornamental{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}};
    ornamental.grace = GraceType::Appoggiatura;
    NoteGroup grace{{ornamental}, Beat{1, 16}};
    NoteGroup principal{{Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}}, Beat{15, 16}};
    grace.slur_start = principal.slur_end = true;
    score.parts[0].measures[0].voices[0].events = {Event{EventId{9101}, Beat::zero(), grace},
                                                   Event{EventId{9102}, Beat{1, 16}, principal}};
    REQUIRE(is_compilable(score));

    const auto group = [](const Score& s, std::size_t index) {
        return s.parts[0].measures[0].voices[0].events[index].as_note_group();
    };

    SECTION("serialisation") {
        const auto restored = score_from_json(score_to_json(score));
        REQUIRE(restored);
        CHECK(group(*restored, 0)->slur_start);
        CHECK(group(*restored, 0)->notes[0].grace == GraceType::Appoggiatura);
        CHECK(group(*restored, 1)->slur_end);
    }

    SECTION("deleting the grace") {
        REQUIRE(delete_event(score, EventId{9101}));
        CHECK_FALSE(group(score, 1)->slur_end);
        CHECK(is_compilable(score));
    }

    SECTION("deleting the principal") {
        REQUIRE(delete_event(score, EventId{9102}));
        CHECK_FALSE(group(score, 0)->slur_start);
        CHECK(is_compilable(score));
    }

    SECTION("a harmonic skeleton, which has no graces") {
        const auto skeleton = harmonic_skeleton(score, ScoreId{2});
        CHECK(std::ranges::none_of(skeleton.parts[0].measures[0].voices[0].events,
                                   [](const Event& event) {
                                       const auto* kept = event.as_note_group();
                                       return kept && (kept->slur_start || kept->slur_end);
                                   }));
        CHECK(is_compilable(skeleton));
    }
}

TEST_CASE("remove_voice repairs a notation span ending in another measure",
          "[score-ir][mutation][span-endpoint]") {
    auto score = make_valid_score(2);
    REQUIRE(add_voice(score, 1, PartId{100}, 1));
    REQUIRE(add_voice(score, 2, PartId{100}, 1));
    auto& start = score.parts[0].measures[0].voices[1].events[0];
    auto& end = score.parts[0].measures[1].voices[1].events[0];
    start.payload = NoteGroup{{Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}}, Beat{1, 1}};
    end.payload = NoteGroup{{Note{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}}}, Beat{1, 1}};
    std::get<NoteGroup>(start.payload).slur_start = true;
    std::get<NoteGroup>(end.payload).slur_end = true;
    REQUIRE(is_compilable(score));

    REQUIRE(remove_voice(score, 1, PartId{100}, 1));
    REQUIRE(score.parts[0].measures[1].voices[1].events[0].as_note_group() != nullptr);
    CHECK_FALSE(score.parts[0].measures[1].voices[1].events[0].as_note_group()->slur_end);
    CHECK(is_compilable(score));
}

TEST_CASE("delete_measures rebases a cut tempo ramp at the splice",
          "[score-ir][mutation][tempo-transition][global-map]") {
    auto make_ramp_score = [] {
        auto score = make_valid_score(4);
        TempoEvent target = score.tempo_map.front();
        target.position = ScoreTime{4, Beat::zero()};
        target.bpm = make_bpm(60);
        target.transition_type = TempoTransitionType::Linear;
        target.linear_duration = Beat{3, 1};
        score.tempo_map.push_back(target);
        return score;
    };

    SECTION("interior deletion materialises the source end-boundary rate") {
        auto score = make_ramp_score();
        REQUIRE(delete_measures(score, 2, 1));
        REQUIRE(score.tempo_map.size() == 3);
        CHECK(score.tempo_map[1].position == ScoreTime{2, Beat::zero()});
        CHECK(score.tempo_map[1].bpm == PositiveRational{80, 1});
        CHECK(score.tempo_map[1].transition_type == TempoTransitionType::Immediate);
        CHECK(score.tempo_map[2].position == ScoreTime{3, Beat::zero()});
        CHECK(score.tempo_map[2].linear_duration == Beat{1, 1});
        CHECK(is_compilable(score));
    }

    SECTION("deleting the first measure creates a new exact origin") {
        auto score = make_ramp_score();
        REQUIRE(delete_measures(score, 1, 1));
        REQUIRE(score.tempo_map.size() == 2);
        CHECK(score.tempo_map.front().position == SCORE_START);
        CHECK(score.tempo_map.front().bpm == PositiveRational{100, 1});
        CHECK(score.tempo_map.front().transition_type == TempoTransitionType::Immediate);
        CHECK(score.tempo_map.back().position == ScoreTime{3, Beat::zero()});
        CHECK(score.tempo_map.back().linear_duration == Beat{2, 1});
        CHECK(score.key_map.front().position == SCORE_START);
        CHECK(score.time_map.front().bar == 1);
        CHECK(is_compilable(score));
    }
}

TEST_CASE("insert_measures extends incoming ramps and every position-bearing span",
          "[score-ir][mutation][tempo-transition][global-map][topology]") {
    auto score = make_valid_score(4);
    TempoEvent target = score.tempo_map.front();
    target.position = ScoreTime{4, Beat::zero()};
    target.bpm = make_bpm(60);
    target.transition_type = TempoTransitionType::Linear;
    target.linear_duration = Beat{3, 1};
    score.tempo_map.push_back(target);

    score.parts[0].hairpins.push_back(Hairpin{ScoreTime{2, Beat::zero()},
                                              ScoreTime{4, Beat::zero()},
                                              HairpinType::Crescendo,
                                              std::nullopt});
    score.parts[0].part_directives.push_back(PartDirective{
        ScoreTime{2, Beat::zero()}, ScoreTime{4, Beat::zero()}, DirectiveType::Mute, 0});
    score.orchestration_annotations.push_back(OrchestrationAnnotation{score.parts[0].id,
                                                                      ScoreTime{2, Beat::zero()},
                                                                      ScoreTime{4, Beat::zero()},
                                                                      TexturalRole::Melody,
                                                                      std::nullopt,
                                                                      std::nullopt,
                                                                      std::nullopt,
                                                                      std::nullopt,
                                                                      std::nullopt});
    ScoreSection child{SectionId{9301},
                       "child",
                       ScoreTime{2, Beat::zero()},
                       ScoreTime{4, Beat::zero()},
                       {},
                       std::nullopt};
    score.section_map.push_back(ScoreSection{
        SectionId{9300}, "parent", SCORE_START, ScoreTime{5, Beat::zero()}, {child}, std::nullopt});
    REQUIRE(is_compilable(score));

    REQUIRE(insert_measures(score, 2, 2));
    REQUIRE(score.tempo_map.size() == 2);
    CHECK(score.tempo_map.back().position == ScoreTime{6, Beat::zero()});
    CHECK(score.tempo_map.back().linear_duration == Beat{5, 1});
    CHECK(score.parts[0].hairpins.front().end == ScoreTime{6, Beat::zero()});
    CHECK(score.parts[0].part_directives.front().end == ScoreTime{6, Beat::zero()});
    CHECK(score.orchestration_annotations.front().end == ScoreTime{6, Beat::zero()});
    CHECK(score.section_map.front().end == ScoreTime{7, Beat::zero()});
    CHECK(score.section_map.front().children.front().end == ScoreTime{6, Beat::zero()});
    CHECK(is_compilable(score));
}

TEST_CASE("insert_measures rejects non-operations without changing version",
          "[score-ir][mutation][atomicity]") {
    auto score = make_valid_score(2);
    const auto version = score.version;
    CHECK_FALSE(insert_measures(score, 1, 0));
    CHECK_FALSE(insert_measures(score, 0, 1));
    CHECK(score.version == version);
    CHECK(score.metadata.total_bars == 2);
}

TEST_CASE("set_time_signature retiles rests, recomputes ramps, and rejects clipping",
          "[score-ir][mutation][tempo-transition][topology][atomicity]") {
    SECTION("rest-only affected bars and incoming ramp remain exact") {
        auto score = make_valid_score(4);
        TempoEvent target = score.tempo_map.front();
        target.position = ScoreTime{4, Beat::zero()};
        target.bpm = make_bpm(60);
        target.transition_type = TempoTransitionType::Linear;
        target.linear_duration = Beat{3, 1};
        score.tempo_map.push_back(target);
        const auto three_four = make_time_signature(3, 4);
        REQUIRE(three_four.has_value());

        REQUIRE(set_time_signature(score, 2, *three_four));
        CHECK(score.tempo_map.back().linear_duration == Beat{5, 2});
        CHECK(score.parts[0].measures[1].voices[0].events[0].duration() == Beat{3, 4});
        CHECK(is_compilable(score));
    }

    SECTION("a shorter measure cannot clip music") {
        auto score = make_valid_score(1);
        place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});
        const auto version = score.version;
        const auto three_four = make_time_signature(3, 4);
        REQUIRE(three_four.has_value());

        CHECK_FALSE(set_time_signature(score, 1, *three_four));
        CHECK(score.version == version);
        CHECK(score.parts[0].measures[0].voices[0].events[0].duration() == Beat{1, 1});
        CHECK(is_compilable(score));
    }
}

TEST_CASE("set_key_signature rejects invalid time and key domains atomically",
          "[score-ir][mutation][global-map][atomicity]") {
    auto score = make_valid_score(1);
    const auto version = score.version;
    const KeySignature valid_key = score.key_map.front().key;
    CHECK_FALSE(set_key_signature(score, ScoreTime{1, Beat{1, 1}}, valid_key));

    KeySignature invalid_key = valid_key;
    invalid_key.root.letter = 7;
    CHECK_FALSE(set_key_signature(score, SCORE_START, invalid_key));
    CHECK(score.version == version);
    CHECK(score.key_map.size() == 1);
    CHECK(is_compilable(score));
}

TEST_CASE("delete_measures clips crossing spans and removes collapsed spans",
          "[score-ir][mutation][global-map][topology]") {
    auto score = make_valid_score(5);
    score.parts[0].hairpins.push_back(Hairpin{ScoreTime{2, Beat::zero()},
                                              ScoreTime{5, Beat::zero()},
                                              HairpinType::Crescendo,
                                              std::nullopt});
    score.parts[0].part_directives = {
        PartDirective{
            ScoreTime{2, Beat::zero()}, ScoreTime{5, Beat::zero()}, DirectiveType::Mute, 0},
        PartDirective{
            ScoreTime{3, Beat::zero()}, ScoreTime{4, Beat::zero()}, DirectiveType::Solo, 0}};
    score.orchestration_annotations.push_back(OrchestrationAnnotation{score.parts[0].id,
                                                                      ScoreTime{2, Beat::zero()},
                                                                      ScoreTime{5, Beat::zero()},
                                                                      TexturalRole::Melody,
                                                                      std::nullopt,
                                                                      std::nullopt,
                                                                      std::nullopt,
                                                                      std::nullopt,
                                                                      std::nullopt});
    ScoreSection child{SectionId{9401},
                       "child",
                       ScoreTime{3, Beat::zero()},
                       ScoreTime{4, Beat::zero()},
                       {},
                       std::nullopt};
    score.section_map.push_back(ScoreSection{
        SectionId{9400}, "parent", SCORE_START, ScoreTime{6, Beat::zero()}, {child}, std::nullopt});
    REQUIRE(is_compilable(score));

    REQUIRE(delete_measures(score, 2, 2));
    REQUIRE(score.parts[0].hairpins.size() == 1);
    CHECK(score.parts[0].hairpins.front().start == ScoreTime{2, Beat::zero()});
    CHECK(score.parts[0].hairpins.front().end == ScoreTime{3, Beat::zero()});
    REQUIRE(score.parts[0].part_directives.size() == 1);
    CHECK(score.parts[0].part_directives.front().start == ScoreTime{2, Beat::zero()});
    CHECK(score.parts[0].part_directives.front().end == ScoreTime{3, Beat::zero()});
    REQUIRE(score.orchestration_annotations.size() == 1);
    CHECK(score.orchestration_annotations.front().start == ScoreTime{2, Beat::zero()});
    CHECK(score.orchestration_annotations.front().end == ScoreTime{3, Beat::zero()});
    REQUIRE(score.section_map.size() == 1);
    CHECK(score.section_map.front().end == ScoreTime{4, Beat::zero()});
    CHECK(score.section_map.front().children.empty());
    CHECK(is_compilable(score));
}

// =============================================================================
// Part Management Mutations
// =============================================================================

TEST_CASE("remove_part cascades identity-bearing orchestration and stale regions",
          "[score-ir][mutation][identity][atomicity]") {
    auto score = make_valid_score(1);
    PartDefinition violin;
    violin.name = "Violin";
    violin.instrument_type = InstrumentType::Violin;
    REQUIRE(add_part(score, violin, 1));
    const PartId removed = score.parts[1].id;
    score.orchestration_annotations.push_back(OrchestrationAnnotation{score.parts[0].id,
                                                                      SCORE_START,
                                                                      ScoreTime{2, Beat::zero()},
                                                                      TexturalRole::Doubling,
                                                                      std::nullopt,
                                                                      std::nullopt,
                                                                      removed,
                                                                      std::nullopt,
                                                                      std::nullopt});
    score.stale_harmonic_regions.push_back(
        ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {removed}});
    score.stale_orchestration_regions.push_back(
        ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {score.parts[0].id, removed}});
    REQUIRE(is_compilable(score));

    REQUIRE(remove_part(score, removed));
    CHECK(score.orchestration_annotations.empty());
    CHECK(score.stale_harmonic_regions.empty());
    REQUIRE(score.stale_orchestration_regions.size() == 1);
    CHECK(score.stale_orchestration_regions.front().parts ==
          std::vector<PartId>{score.parts[0].id});
    CHECK(is_compilable(score));
}

TEST_CASE("add_part rejects an invalid staff topology atomically",
          "[score-ir][mutation][staff][atomicity]") {
    auto score = make_valid_score(1);
    PartDefinition invalid;
    invalid.name = "Invalid";
    invalid.staff_count = 0;
    const auto version = score.version;
    CHECK_FALSE(add_part(score, invalid, 1));
    CHECK(score.version == version);
    CHECK(score.parts.size() == 1);
    CHECK(is_compilable(score));
}

TEST_CASE("reorder_parts changes order", "[score-ir][mutation]") {
    auto score = make_valid_score(2);

    // Add a second part
    PartDefinition violin_def;
    violin_def.name = "Violin I";
    violin_def.abbreviation = "Vln. I";
    violin_def.instrument_type = InstrumentType::Violin;
    auto add_result = add_part(score, violin_def, 1);
    REQUIRE(add_result.has_value());
    CHECK(score.parts.size() == 2);

    PartId piano_id = score.parts[0].id;
    PartId violin_id = score.parts[1].id;

    // Reorder: violin first, piano second
    auto result = reorder_parts(score, {violin_id, piano_id});
    REQUIRE(result.has_value());
    CHECK(score.parts[0].id == violin_id);
    CHECK(score.parts[1].id == piano_id);
}

TEST_CASE("assign_instrument changes instrument type", "[score-ir][mutation]") {
    auto score = make_valid_score();
    CHECK(score.parts[0].definition.instrument_type == InstrumentType::Piano);

    auto result = assign_instrument(score, PartId{100}, InstrumentType::Organ);
    REQUIRE(result.has_value());
    CHECK(score.parts[0].definition.instrument_type == InstrumentType::Organ);
}

TEST_CASE("set_articulation_mapping validates, replaces, removes, and participates in undo",
          "[score-ir][mutation][articulation-mapping]") {
    auto score = make_valid_score();
    UndoStack history;
    ArticulationMapping mapping;
    mapping.type = ArticulationMapping::Type::CC;
    mapping.cc_number = 64;
    mapping.cc_value = 127;

    auto added =
        set_articulation_mapping(score, PartId{100}, ArticulationType::Staccato, mapping, &history);
    REQUIRE(added);
    REQUIRE(
        score.parts[0].definition.rendering.articulation_map.contains(ArticulationType::Staccato));
    CHECK(history.can_undo());

    REQUIRE(undo(score, history));
    CHECK_FALSE(
        score.parts[0].definition.rendering.articulation_map.contains(ArticulationType::Staccato));
    REQUIRE(redo(score, history));
    REQUIRE(
        score.parts[0].definition.rendering.articulation_map.contains(ArticulationType::Staccato));

    auto removed =
        set_articulation_mapping(score, PartId{100}, ArticulationType::Staccato, std::nullopt);
    REQUIRE(removed);
    CHECK_FALSE(
        score.parts[0].definition.rendering.articulation_map.contains(ArticulationType::Staccato));

    ArticulationMapping invalid;
    invalid.type = ArticulationMapping::Type::VelocityLayer;
    invalid.velocity_min = 100;
    invalid.velocity_max = 20;
    auto rejected = set_articulation_mapping(score, PartId{100}, ArticulationType::Accent, invalid);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error() == ErrorCode::InvalidRenderingConfig);
    CHECK_FALSE(
        score.parts[0].definition.rendering.articulation_map.contains(ArticulationType::Accent));
}

// =============================================================================
// Region-Level Mutations
// =============================================================================

TEST_CASE("copy_region copies notes to destination", "[score-ir][mutation]") {
    auto score = make_valid_score(2);

    // Place a C4 whole note in bar 1
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});

    ScoreRegion src;
    src.start = SCORE_START;
    src.end = ScoreTime{2, Beat::zero()};

    // Copy bar 1 content to bar 2
    ScoreTime dest{2, Beat::zero()};
    auto result = copy_region(score, src, dest);
    REQUIRE(result.has_value());

    // Bar 2 should now have a note
    auto& bar2_voice = score.parts[0].measures[1].voices[0];
    CHECK(bar2_voice.events[0].is_note_group());
    CHECK(is_compilable(score));
}

TEST_CASE("delete_event atomically removes both ends of Voice notation spans",
          "[score-ir][mutation][span-endpoint]") {
    auto score = make_valid_score(1);
    auto& events = score.parts[0].measures[0].voices[0].events;
    events.clear();
    for (std::int64_t index = 0; index < 4; ++index) {
        Note note{SpelledPitch{static_cast<std::uint8_t>(index), 0, 4}, VelocityValue{{}, 80}};
        NoteGroup group{{note}, Beat{1, 4}};
        group.slur_start = index == 0 || index == 1;
        group.slur_end = index == 1 || index == 2;
        events.push_back(
            Event{EventId{9100 + static_cast<std::uint64_t>(index)}, Beat{index, 4}, group});
    }
    REQUIRE(is_compilable(score));

    REQUIRE(delete_event(score, EventId{9101}));
    REQUIRE(events[0].as_note_group() != nullptr);
    REQUIRE(events[2].as_note_group() != nullptr);
    CHECK_FALSE(events[0].as_note_group()->slur_start);
    CHECK(events[1].is_rest());
    CHECK_FALSE(events[2].as_note_group()->slur_end);
    CHECK(is_compilable(score));
}

TEST_CASE("delete_event closes glissando and duplicate pedal representations",
          "[score-ir][mutation][span-endpoint][pedal]") {
    SECTION("glissando counterpart metadata is cleared") {
        auto score = make_valid_score(1);
        auto& events = score.parts[0].measures[0].voices[0].events;
        Note first{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}};
        first.articulation = ArticulationType::GlissandoStart;
        Note second{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}};
        second.articulation = ArticulationType::GlissandoEnd;
        events = {Event{EventId{9110}, Beat::zero(), NoteGroup{{first}, Beat{1, 2}}},
                  Event{EventId{9111}, Beat{1, 2}, NoteGroup{{second}, Beat{1, 2}}}};
        REQUIRE(is_compilable(score));

        REQUIRE(delete_event(score, EventId{9110}));
        REQUIRE(events[1].as_note_group() != nullptr);
        CHECK_FALSE(events[1].as_note_group()->notes.front().articulation.has_value());
        CHECK(is_compilable(score));
    }

    SECTION("one pedal endpoint deletes its mate and exact PartDirective alias") {
        auto score = make_valid_score(1);
        auto& events = score.parts[0].measures[0].voices[0].events;
        ScoreDirection down;
        down.type = DirectionType::PedalDown;
        ScoreDirection up;
        up.type = DirectionType::PedalUp;
        events.push_back(Event{EventId{9120}, Beat{1, 4}, down});
        events.push_back(Event{EventId{9121}, Beat{3, 4}, up});
        score.parts[0].part_directives.push_back(PartDirective{
            ScoreTime{1, Beat{1, 4}}, ScoreTime{1, Beat{3, 4}}, DirectiveType::SustainingPedal, 0});
        REQUIRE(is_compilable(score));

        REQUIRE(delete_event(score, EventId{9120}));
        CHECK(std::ranges::none_of(events, [](const Event& event) {
            return event.id == EventId{9120} || event.id == EventId{9121};
        }));
        CHECK(score.parts[0].part_directives.empty());
        CHECK(is_compilable(score));
    }
}

TEST_CASE("delete_region repairs a span crossing its boundary",
          "[score-ir][mutation][span-endpoint]") {
    auto score = make_valid_score(2);
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});
    place_note_in_bar(score, 2, SpelledPitch{1, 0, 4}, Beat{1, 1});
    std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload).slur_start = true;
    std::get<NoteGroup>(score.parts[0].measures[1].voices[0].events[0].payload).slur_end = true;
    REQUIRE(is_compilable(score));

    REQUIRE(delete_region(score, ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {}}));
    CHECK(score.parts[0].measures[0].voices[0].events[0].is_rest());
    CHECK_FALSE(score.parts[0].measures[1].voices[0].events[0].as_note_group()->slur_end);
    CHECK(is_compilable(score));
}

TEST_CASE("copy_region preserves complete spans and strips boundary-crossing endpoints",
          "[score-ir][mutation][span-endpoint][topology]") {
    SECTION("partial selection does not clone an orphan start") {
        auto score = make_valid_score(4);
        for (std::uint32_t bar = 1; bar <= 3; ++bar)
            place_note_in_bar(
                score, bar, SpelledPitch{static_cast<std::uint8_t>(bar - 1), 0, 4}, Beat{1, 1});
        std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload).slur_start =
            true;
        std::get<NoteGroup>(score.parts[0].measures[2].voices[0].events[0].payload).slur_end = true;
        REQUIRE(is_compilable(score));

        REQUIRE(copy_region(score,
                            ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {}},
                            ScoreTime{4, Beat::zero()}));
        const auto* clone = score.parts[0].measures[3].voices[0].events[0].as_note_group();
        REQUIRE(clone != nullptr);
        CHECK_FALSE(clone->slur_start);
        CHECK(is_compilable(score));
    }

    SECTION("complete selected span remains paired at the destination") {
        auto score = make_valid_score(4);
        place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});
        place_note_in_bar(score, 2, SpelledPitch{1, 0, 4}, Beat{1, 1});
        std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload).slur_start =
            true;
        std::get<NoteGroup>(score.parts[0].measures[1].voices[0].events[0].payload).slur_end = true;
        REQUIRE(is_compilable(score));

        REQUIRE(copy_region(score,
                            ScoreRegion{SCORE_START, ScoreTime{3, Beat::zero()}, {}},
                            ScoreTime{3, Beat::zero()}));
        const auto* copied_start = score.parts[0].measures[2].voices[0].events[0].as_note_group();
        const auto* copied_end = score.parts[0].measures[3].voices[0].events[0].as_note_group();
        REQUIRE(copied_start != nullptr);
        REQUIRE(copied_end != nullptr);
        CHECK(copied_start->slur_start);
        CHECK(copied_end->slur_end);
        CHECK(is_compilable(score));
    }
}

TEST_CASE("retrograde_region reverses event payloads", "[score-ir][mutation]") {
    auto score = make_valid_score(1);

    // Set up two events: C4 half note then E4 half note
    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();

    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}); // C4
    ng1.duration = Beat{1, 2};

    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}}); // E4
    ng2.duration = Beat{1, 2};

    voice.events.push_back(Event{EventId{2001}, Beat::zero(), ng1});
    voice.events.push_back(Event{EventId{2002}, Beat{1, 2}, ng2});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto result = retrograde_region(score, region);
    REQUIRE(result.has_value());

    // After retrograde, the first event should have E4 and second C4
    const auto& transformed = score.parts[0].measures[0].voices[0].events;
    auto* first_ng = transformed[0].as_note_group();
    auto* second_ng = transformed[1].as_note_group();
    REQUIRE(first_ng != nullptr);
    REQUIRE(second_ng != nullptr);
    CHECK(first_ng->notes[0].pitch.letter == 2);  // E
    CHECK(second_ng->notes[0].pitch.letter == 0); // C
}

TEST_CASE("retrograde repacks unequal durations, preserves points, and removes unstable spans",
          "[score-ir][mutation][span-endpoint][topology]") {
    auto score = make_valid_score(1);
    auto& events = score.parts[0].measures[0].voices[0].events;
    NoteGroup short_group{{Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}}, Beat{1, 4}};
    short_group.slur_start = true;
    NoteGroup long_group{{Note{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}}}, Beat{3, 4}};
    long_group.slur_end = true;
    ScoreDirection text;
    text.type = DirectionType::Text;
    text.text = "keep time";
    events = {Event{EventId{9200}, Beat::zero(), short_group},
              Event{EventId{9201}, Beat{1, 4}, long_group},
              Event{EventId{9202}, Beat{1, 2}, text}};
    REQUIRE(is_compilable(score));

    const auto result =
        retrograde_region(score, ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {}});
    REQUIRE(result.has_value());
    REQUIRE(result->diagnostics.size() == 1);
    const auto& transformed = score.parts[0].measures[0].voices[0].events;
    const auto first_note = std::ranges::find_if(transformed, [](const Event& event) {
        return event.is_note_group() && event.offset == Beat::zero();
    });
    const auto second_note = std::ranges::find_if(transformed, [](const Event& event) {
        return event.is_note_group() && event.offset == Beat{3, 4};
    });
    const auto point =
        std::ranges::find_if(transformed, [](const Event& event) { return event.is_direction(); });
    REQUIRE(first_note != transformed.end());
    REQUIRE(second_note != transformed.end());
    REQUIRE(point != transformed.end());
    CHECK(first_note->as_note_group()->notes.front().pitch.letter == 2);
    CHECK(second_note->as_note_group()->notes.front().pitch.letter == 0);
    CHECK_FALSE(first_note->as_note_group()->slur_end);
    CHECK_FALSE(second_note->as_note_group()->slur_start);
    CHECK(point->offset == Beat{1, 2});
    CHECK(is_compilable(score));
}

TEST_CASE("augment_region doubles durations", "[score-ir][mutation]") {
    auto score = make_valid_score(2);

    // Place a C4 half note at bar 1
    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng.duration = Beat{1, 2};
    voice.events.push_back(Event{EventId{3001}, Beat::zero(), ng});
    // Pad with rest
    RestEvent rest{Beat{1, 2}, true};
    voice.events.push_back(Event{EventId{3002}, Beat{1, 2}, rest});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto result = augment_region(score, region, Beat{2, 1});
    REQUIRE(result.has_value());

    // Half note * 2 = whole note
    auto* updated = score.parts[0].measures[0].voices[0].events[0].as_note_group();
    REQUIRE(updated != nullptr);
    CHECK(updated->duration == Beat{1, 1});
    CHECK(score.parts[0].measures[0].voices[0].events.size() == 1);
    CHECK(is_compilable(score));
}

TEST_CASE("diminute_region halves durations", "[score-ir][mutation]") {
    auto score = make_valid_score(1);

    // Place a C4 whole note at bar 1
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto result = diminute_region(score, region, Beat{2, 1});
    REQUIRE(result.has_value());

    // Whole note / 2 = half note
    auto* updated = score.parts[0].measures[0].voices[0].events[0].as_note_group();
    REQUIRE(updated != nullptr);
    CHECK(updated->duration == Beat{1, 2});
    REQUIRE(score.parts[0].measures[0].voices[0].events.size() == 2);
    CHECK(score.parts[0].measures[0].voices[0].events[1].is_rest());
    CHECK(score.parts[0].measures[0].voices[0].events[1].offset == Beat{1, 2});
    CHECK(is_compilable(score));
}

TEST_CASE("duration growth cannot consume musical content and is atomic",
          "[score-ir][mutation][topology][atomicity]") {
    auto score = make_valid_score(1);
    auto& events = score.parts[0].measures[0].voices[0].events;
    const NoteGroup first{{Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}}, Beat{1, 4}};
    const NoteGroup second{{Note{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}}}, Beat{1, 4}};
    events = {Event{EventId{9300}, Beat::zero(), first},
              Event{EventId{9301}, Beat{1, 4}, second},
              Event{EventId{9302}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}};
    REQUIRE(is_compilable(score));
    const std::uint64_t version_before = score.version;

    const auto result =
        augment_region(score, ScoreRegion{SCORE_START, ScoreTime{1, Beat{1, 4}}, {}}, Beat{2, 1});
    CHECK_FALSE(result.has_value());
    CHECK(score.version == version_before);
    REQUIRE(score.parts[0].measures[0].voices[0].events.size() == 3);
    CHECK(score.parts[0].measures[0].voices[0].events[0].duration() == Beat{1, 4});
    CHECK(score.parts[0].measures[0].voices[0].events[1].duration() == Beat{1, 4});
    CHECK(is_compilable(score));
}

TEST_CASE("invert_region inverts pitches around axis", "[score-ir][mutation]") {
    auto score = make_valid_score(1);

    // Place a C4 whole note — invert around C4 should stay C4
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});

    SpelledPitch axis{0, 0, 4}; // C4
    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto result = invert_region(score, region, axis);
    REQUIRE(result.has_value());

    // C4 inverted around C4 = C4 (axis pitch stays the same)
    auto* updated = score.parts[0].measures[0].voices[0].events[0].as_note_group();
    REQUIRE(updated != nullptr);
    CHECK(midi_value(updated->notes[0].pitch) == midi_value(axis));
}

TEST_CASE("set_dynamic_region applies dynamic", "[score-ir][mutation]") {
    auto score = make_valid_score(1);
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto result = set_dynamic_region(score, region, DynamicLevel::ff);
    REQUIRE(result.has_value());

    auto* ng = score.parts[0].measures[0].voices[0].events[0].as_note_group();
    REQUIRE(ng != nullptr);
    REQUIRE(ng->notes[0].dynamic.has_value());
    CHECK(*ng->notes[0].dynamic == DynamicLevel::ff);
}

TEST_CASE("scale_velocity_region scales by factor", "[score-ir][mutation]") {
    auto score = make_valid_score(1);
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});

    // Initial velocity is 80
    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto result = scale_velocity_region(score, region, 0.5);
    REQUIRE(result.has_value());

    auto* ng = score.parts[0].measures[0].voices[0].events[0].as_note_group();
    REQUIRE(ng != nullptr);
    CHECK(ng->notes[0].velocity.value == 40); // 80 * 0.5 = 40
}

// =============================================================================
// Orchestration Mutations
// =============================================================================

TEST_CASE("reorchestrate copies notes to target part", "[score-ir][mutation]") {
    auto score = make_valid_score(1);

    // Add a violin part
    PartDefinition violin_def;
    violin_def.name = "Violin I";
    violin_def.abbreviation = "Vln. I";
    violin_def.instrument_type = InstrumentType::Violin;
    violin_def.range = PitchRange{
        SpelledPitch{4, 0, 3}, // G3
        SpelledPitch{2, 0, 7}, // E7
        SpelledPitch{4, 0, 3}, // G3
        SpelledPitch{2, 0, 7}  // E7
    };
    auto add_result = add_part(score, violin_def, 1);
    REQUIRE(add_result.has_value());
    CHECK(score.parts.size() == 2);

    PartId violin_id = score.parts[1].id;

    // Place a note in the piano part (bar 1)
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};
    region.parts = {PartId{100}}; // Source from piano

    auto result = reorchestrate(score, region, violin_id);
    REQUIRE(result.has_value());

    // The violin part should now have a note in bar 1
    auto& violin_bar1 = score.parts[1].measures[0].voices[0];
    CHECK(violin_bar1.events[0].is_note_group());
    CHECK(is_compilable(score));
}

TEST_CASE("reorchestration does not invent cross-Part Voice-span identity",
          "[score-ir][mutation][span-endpoint][orchestration]") {
    auto score = make_valid_score(2);
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});
    place_note_in_bar(score, 2, SpelledPitch{1, 0, 4}, Beat{1, 1});
    std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload).slur_start = true;
    std::get<NoteGroup>(score.parts[0].measures[1].voices[0].events[0].payload).slur_end = true;

    PartDefinition violin;
    violin.name = "Violin";
    violin.instrument_type = InstrumentType::Violin;
    REQUIRE(add_part(score, violin, 1));
    const PartId target = score.parts[1].id;
    REQUIRE(is_compilable(score));

    ScoreRegion region{SCORE_START, ScoreTime{3, Beat::zero()}, {PartId{100}}};
    const auto result = reorchestrate(score, region, target);
    REQUIRE(result.has_value());
    REQUIRE(result->diagnostics.size() == 1);
    CHECK(result->diagnostics.front().rule == "MUT1");
    const auto* first = score.parts[1].measures[0].voices[0].events[0].as_note_group();
    const auto* second = score.parts[1].measures[1].voices[0].events[0].as_note_group();
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK_FALSE(first->slur_start);
    CHECK_FALSE(second->slur_end);
    CHECK(is_compilable(score));
}

TEST_CASE("retired Event and Part IDs survive deletion and undo",
          "[score-ir][identity][reservation]") {
    auto score = make_valid_score(1);
    UndoStack history;
    ChordSymbolEvent chord;
    chord.root = SpelledPitch{0, 0, 4};
    chord.quality = "major";
    const auto point_id = [&] {
        for (const auto& event : score.parts[0].measures[0].voices[0].events)
            if (std::holds_alternative<ChordSymbolEvent>(event.payload)) return event.id;
        return EventId{};
    };
    REQUIRE(insert_chord_symbol(score, PartId{100}, 1, 0, Beat{1, 4}, chord, &history));
    REQUIRE(point_id() == EventId{1});
    SECTION("delete then allocate") {
        REQUIRE(delete_event(score, EventId{1}, &history));
    }
    SECTION("undo then allocate") {
        REQUIRE(undo(score, history));
    }
    REQUIRE(score.identity_reservations.events.contains(EventId{1}));
    REQUIRE(insert_chord_symbol(score, PartId{100}, 1, 0, Beat{1, 4}, chord, &history));
    REQUIRE(point_id() == EventId{2});
    REQUIRE_FALSE(history.can_redo());

    PartDefinition violin;
    violin.name = "Violin";
    violin.instrument_type = InstrumentType::Violin;
    REQUIRE(add_part(score, violin, 1, &history));
    REQUIRE(score.parts[1].id == PartId{1}); // Typed domains remain independent.
    const auto removed_part = score.parts[1].id;
    REQUIRE(remove_part(score, removed_part));
    REQUIRE(score.identity_reservations.parts.contains(removed_part));
    REQUIRE(add_part(score, violin, 1));
    REQUIRE(score.parts[1].id == PartId{2});
    REQUIRE(is_compilable(score));
}

TEST_CASE("identity reservations survive save/load and failed candidate edits",
          "[score-ir][identity][reservation][atomicity]") {
    auto score = make_valid_score(1);
    ChordSymbolEvent chord;
    chord.root = SpelledPitch{0, 0, 4};
    chord.quality = "major";
    REQUIRE(insert_chord_symbol(score, PartId{100}, 1, 0, Beat{1, 4}, chord));
    REQUIRE(delete_event(score, EventId{1}));
    const auto stored = score_to_json_string(score);
    auto loaded = score_from_json_string(stored);
    REQUIRE(loaded);
    REQUIRE(loaded->identity_reservations == score.identity_reservations);
    auto clean = *loaded;
    UndoStack history;
    ChordSymbolEvent invalid = chord;
    invalid.quality.clear();
    const auto before = score_to_json(*loaded);
    REQUIRE_FALSE(insert_chord_symbol(*loaded, PartId{100}, 1, 0, Beat{1, 4}, invalid, &history));
    REQUIRE(score_to_json(*loaded) == before);
    REQUIRE_FALSE(history.can_undo());
    REQUIRE(insert_chord_symbol(*loaded, PartId{100}, 1, 0, Beat{1, 4}, chord));
    REQUIRE(insert_chord_symbol(clean, PartId{100}, 1, 0, Beat{1, 4}, chord));
    REQUIRE(score_to_json(*loaded) == score_to_json(clean));
    REQUIRE(loaded->identity_reservations.events.contains(EventId{2}));
}

TEST_CASE("retired Tuplet and Beam IDs participate in lowest-free allocation",
          "[score-ir][identity][reservation]") {
    auto score = make_valid_score(2);
    const Note c{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}};
    REQUIRE(insert_note(score, PartId{100}, 1, 0, Beat::zero(), c, Beat{1, 12}));
    REQUIRE(score.identity_reservations.tuplets == std::set<TupletId>{TupletId{1}});
    REQUIRE(delete_measures(score, 1, 1));
    REQUIRE(insert_note(score, PartId{100}, 1, 0, Beat::zero(), c, Beat{1, 12}));
    const auto& group = *score.parts[0].measures[0].voices[0].events[0].as_note_group();
    REQUIRE(group.tuplet_context->id == TupletId{2});
    REQUIRE(score.identity_reservations.tuplets.contains(TupletId{1}));

    auto beamed = make_valid_score(1);
    place_primary_beam_in_bar(beamed, 1, 31, 1);
    REQUIRE(is_compilable(beamed));
    // An exactly coincident eighth joins the first chord and explicitly
    // removes its intersected primary beam; a quarter would overlap two groups.
    REQUIRE(insert_note(beamed, PartId{100}, 1, 0, Beat::zero(), c, Beat{1, 8}));
    REQUIRE(beamed.parts[0].measures[0].voices[0].beam_groups.empty());
    REQUIRE(beamed.identity_reservations.beams.contains(BeamGroupId{1}));
    auto beams = detail::beam_id_allocator(beamed);
    REQUIRE(beams.allocate().value() == BeamGroupId{2});
    REQUIRE(is_compilable(beamed));
}

TEST_CASE("retired Section IDs and imported maxima reserve values rather than ranges",
          "[score-ir][identity][reservation]") {
    auto score = make_valid_score(1);
    const std::vector<SectionDefinition> plan{{"A", 1, 1, std::nullopt}};
    UndoStack history;
    REQUIRE(set_formal_plan(score, plan, &history));
    REQUIRE(score.section_map[0].id == SectionId{1});
    REQUIRE(undo(score, history));
    REQUIRE(set_formal_plan(score, plan));
    REQUIRE(score.section_map[0].id == SectionId{2});
    REQUIRE(set_formal_plan(score, plan));
    REQUIRE(score.section_map[0].id == SectionId{3});
    REQUIRE(score.identity_reservations.sections ==
            std::set<SectionId>{SectionId{1}, SectionId{2}, SectionId{3}});

    Score imported = make_valid_score(1);
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    imported.parts[0].id = PartId{maximum};
    imported.parts[0].measures[0].voices[0].events[0].id = EventId{maximum};
    auto legacy = score_to_json(imported);
    legacy["schema_version"] = 8;
    legacy.erase("identity_reservations");
    auto migrated = score_from_json(legacy);
    REQUIRE(migrated);
    REQUIRE(migrated->identity_reservations.events == std::set<EventId>{EventId{maximum}});
    REQUIRE(migrated->identity_reservations.parts == std::set<PartId>{PartId{maximum}});
    auto events = detail::event_id_allocator(*migrated);
    auto parts = detail::part_id_allocator(*migrated);
    REQUIRE(events.allocate().value() == EventId{1});
    REQUIRE(parts.allocate().value() == PartId{1});
}

// =============================================================================
// Exact tempo / standalone tuplet authoring and instrument profiles (issue #25)
// =============================================================================

namespace {

Score make_unannotated_tuplet(std::uint8_t count, Beat member_duration, bool middle_rest = false) {
    auto score = make_valid_score(1);
    auto& events = score.parts[0].measures[0].voices[0].events;
    events.clear();
    Beat offset = Beat::zero();
    for (std::uint8_t index = 0; index < count; ++index) {
        EventPayload payload;
        if (middle_rest && index == 1)
            payload = RestEvent{member_duration, true};
        else {
            NoteGroup group;
            group.duration = member_duration;
            group.notes = {Note{SpelledPitch{index, 0, 4}, VelocityValue{{}, 80}}};
            payload = group;
        }
        events.push_back(Event{EventId{1400000ULL + index}, offset, payload});
        offset = offset + member_duration;
    }
    events.push_back(Event{EventId{1400100}, offset, RestEvent{Beat::one() - offset, true}});
    REQUIRE(is_compilable(score));
    return score;
}

std::vector<EventId> first_member_ids(const Score& score, std::size_t count) {
    std::vector<EventId> ids;
    for (std::size_t index = 0; index < count; ++index)
        ids.push_back(score.parts[0].measures[0].voices[0].events[index].id);
    return ids;
}

} // namespace

TEST_CASE("ordered tempo replacement preserves exact units, incoming ramps and modulation",
          "[score-ir][mutation][tempo][authoring]") {
    auto score = make_valid_score();
    UndoStack history;
    TempoMap tempos{score.tempo_map.front(), score.tempo_map.front(), score.tempo_map.front()};
    tempos[0].beat_unit = BeatUnit::DottedQuarter; // 120 dotted quarters = 180 quarters/min
    tempos[1].position = {3, Beat::zero()};
    tempos[1].bpm = PositiveRational{60, 1};
    tempos[1].transition_type = TempoTransitionType::Linear;
    tempos[1].linear_duration = Beat{2, 1};
    tempos[2].position = {4, Beat::zero()};
    tempos[2].bpm = PositiveRational{60, 1};
    tempos[2].beat_unit = BeatUnit::DottedQuarter;
    tempos[2].transition_type = TempoTransitionType::MetricModulation;
    tempos[2].old_unit = BeatUnit::Quarter;
    tempos[2].new_unit = BeatUnit::DottedQuarter; // previous quarter = current dotted quarter
    REQUIRE(set_tempo_map(score, tempos, &history));
    CHECK(score.tempo_map[0].beat_unit == BeatUnit::DottedQuarter);
    CHECK(score.tempo_map[1].linear_duration == Beat{2, 1});
    CHECK(score.tempo_map[2].bpm == PositiveRational{60, 1});
    CHECK(score.version == 2);
    CHECK(history.undo_entries.size() == 1);
    const auto middle =
        effective_quarter_tempo_at({2, Beat::zero()}, score.tempo_map, score.time_map);
    REQUIRE(middle);
    CHECK(*middle == PositiveRational{120, 1});
    const auto modulated =
        effective_quarter_tempo_at({4, Beat::zero()}, score.tempo_map, score.time_map);
    REQUIRE(modulated);
    CHECK(*modulated == PositiveRational{90, 1});
    REQUIRE(undo(score, history));
    CHECK(score.tempo_map.size() == 1);
    CHECK(score.version == 3);
    REQUIRE(redo(score, history));
    CHECK(score.tempo_map.size() == 3);
    CHECK(score.version == 4);
}

TEST_CASE("tempo replacement rejects incoherent payloads without repair or history changes",
          "[score-ir][mutation][tempo][atomicity]") {
    auto score = make_valid_score();
    UndoStack history;
    const auto before = score_to_json(score);
    auto later = score.tempo_map.front();
    later.position = {3, Beat::zero()};
    later.bpm = PositiveRational{60, 1};
    later.transition_type = TempoTransitionType::Linear;
    later.linear_duration = Beat{1, 1}; // actual previous-event span is two whole notes
    CHECK_FALSE(set_tempo_map(score, {score.tempo_map.front(), later}, &history));
    later.linear_duration = Beat{2, 1};
    CHECK_FALSE(
        set_tempo_map(score, {later, score.tempo_map.front()}, &history)); // order is authoritative
    later.transition_type = TempoTransitionType::MetricModulation;
    later.linear_duration = Beat::zero();
    later.beat_unit = BeatUnit::DottedQuarter;
    later.old_unit = BeatUnit::Quarter;
    later.new_unit = BeatUnit::DottedQuarter;
    later.bpm = PositiveRational{61, 1}; // exact modulation requires 120 dotted quarters/min
    CHECK_FALSE(set_tempo_map(score, {score.tempo_map.front(), later}, &history));
    CHECK_FALSE(set_tempo_map(score, {}, &history));
    CHECK(score_to_json(score) == before);
    CHECK(history.undo_entries.empty());
    CHECK(history.redo_entries.empty());
}

TEST_CASE("standalone triplet notation retains scaled intervals, identities and retired group IDs",
          "[score-ir][mutation][tuplet][authoring][identity]") {
    auto score = make_unannotated_tuplet(3, Beat{1, 12});
    UndoStack history;
    const auto members = first_member_ids(score, 3);
    const auto before_midi = compile_to_midi(score);
    REQUIRE(before_midi);
    const auto created =
        create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 4}, &history);
    REQUIRE(created);
    CHECK(*created == TupletId{1});
    const auto& events = score.parts[0].measures[0].voices[0].events;
    for (std::size_t index = 0; index < 3; ++index) {
        CHECK(events[index].id == members[index]);
        CHECK(events[index].offset == Beat{static_cast<std::int64_t>(index), 12});
        CHECK(events[index].duration() == Beat{1, 12});
        REQUIRE(event_tuplet_context(events[index]));
        CHECK(event_tuplet_context(events[index])->id == *created);
    }
    REQUIRE(remove_tuplet_group(score, *created, &history));
    CHECK(score.identity_reservations.tuplets.contains(*created));
    const auto after_midi = compile_to_midi(score);
    REQUIRE(after_midi);
    REQUIRE(after_midi->midi.notes.size() == 3);
    for (std::size_t index = 0; index < 3; ++index) {
        CHECK_FALSE(event_tuplet_context(score.parts[0].measures[0].voices[0].events[index]));
        CHECK(after_midi->midi.notes[index].tick == static_cast<std::int64_t>(index * 160));
        CHECK(after_midi->midi.notes[index].duration_ticks == 160);
        CHECK(after_midi->midi.notes[index].note == before_midi->midi.notes[index].note);
    }
    REQUIRE(undo(score, history)); // restores group 1
    REQUIRE(undo(score, history)); // restores plain durations, retains retired group 1
    const auto next = create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 4}, &history);
    REQUIRE(next);
    CHECK(*next == TupletId{2});
    REQUIRE(remove_tuplet_group(score, *next, &history));
    const auto restored = score_from_json(score_to_json(score));
    REQUIRE(restored);
    score = *restored;
    const auto after_restart = create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 4});
    REQUIRE(after_restart);
    CHECK(*after_restart == TupletId{3});
}

TEST_CASE("fivelet creation counts first-class rest members without scaling them twice",
          "[score-ir][mutation][tuplet][authoring]") {
    auto score = make_unannotated_tuplet(5, Beat{1, 20}, true);
    auto members = first_member_ids(score, 5);
    std::reverse(members.begin(),
                 members.end()); // source topology, not caller order, governs membership
    const auto group = create_tuplet_group(score, members, 5, 4, Beat{1, 16}, Beat{1, 4});
    REQUIRE(group);
    const auto& events = score.parts[0].measures[0].voices[0].events;
    REQUIRE(events[1].is_rest());
    for (std::size_t index = 0; index < 5; ++index) {
        CHECK(events[index].duration() == Beat{1, 20});
        REQUIRE(event_tuplet_context(events[index]));
        CHECK(event_tuplet_context(events[index])->actual == 5);
        CHECK(event_tuplet_context(events[index])->normal == 4);
    }
    REQUIRE(remove_tuplet_group(score, *group));
    CHECK(score.parts[0].measures[0].voices[0].events[1].duration() == Beat{1, 20});
}

TEST_CASE("mixed-duration triplet creation retains literal quarter-plus-eighth allocations",
          "[score-ir][mutation][tuplet][authoring][mixed-tuplet]") {
    auto score = make_valid_score(1);
    NoteGroup quarter;
    quarter.notes = {{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}};
    quarter.duration = Beat{1, 6};
    NoteGroup eighth;
    eighth.notes = {{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}}};
    eighth.duration = Beat{1, 12};
    score.parts[0].measures[0].voices[0].events = {
        {EventId{8601}, Beat::zero(), quarter},
        {EventId{8602}, Beat{1, 6}, eighth},
        {EventId{8603}, Beat{1, 4}, RestEvent{Beat{3, 4}, true}}};
    REQUIRE(is_compilable(score));
    const std::array members{EventId{8601}, EventId{8602}};
    UndoStack history;
    const auto annotated =
        create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 4}, &history);
    REQUIRE(annotated);
    CHECK(*annotated == TupletId{1});
    REQUIRE(is_compilable(score));
    const auto midi = compile_to_midi(score);
    REQUIRE(midi);
    REQUIRE(midi->midi.notes.size() == 2);
    CHECK(midi->midi.notes[0].note == 60);
    CHECK(midi->midi.notes[0].tick == 0);
    CHECK(midi->midi.notes[0].duration_ticks == 320);
    CHECK(midi->midi.notes[1].note == 64);
    CHECK(midi->midi.notes[1].tick == 320);
    CHECK(midi->midi.notes[1].duration_ticks == 160);
    REQUIRE(remove_tuplet_group(score, *annotated, &history));
    CHECK(score.parts[0].measures[0].voices[0].events[0].duration() == Beat{1, 6});
    CHECK(score.parts[0].measures[0].voices[0].events[1].duration() == Beat{1, 12});
    REQUIRE(undo(score, history));
    CHECK(event_tuplet_context(score.parts[0].measures[0].voices[0].events[0])->id == *annotated);
}

TEST_CASE("inserting a folded tied-triplet phrase can split an inferred tuplet unit",
          "[score-ir][mutation][tuplet][mixed-tuplet][ingestion]") {
    auto score = make_valid_score(1);
    const Note c{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}};
    const Note e{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}};
    // MIDI merges the first two tied eighth-triplet notes into C4 [0,1/6),
    // followed by E4 [1/6,1/4). Inserting that exact performance must retain it.
    REQUIRE(insert_note(score, PartId{100}, 1, 0, Beat::zero(), c, Beat{1, 6}));
    REQUIRE(insert_note(score, PartId{100}, 1, 0, Beat{1, 6}, e, Beat{1, 12}));
    REQUIRE(is_compilable(score));
    const auto notes = project_symbolic_notes(score);
    REQUIRE(notes);
    REQUIRE(notes->size() == 2);
    CHECK((*notes)[0].pitch == SpelledPitch{0, 0, 4});
    CHECK((*notes)[0].start == Beat::zero());
    CHECK((*notes)[0].end == Beat{1, 6});
    CHECK((*notes)[1].pitch == SpelledPitch{2, 0, 4});
    CHECK((*notes)[1].start == Beat{1, 6});
    CHECK((*notes)[1].end == Beat{1, 4});
    const auto& events = score.parts[0].measures[0].voices[0].events;
    REQUIRE(events.size() == 5);
    // The inferred quarter-note triplet has four mixed-duration direct events:
    // quarter, eighth, eighth rest, quarter rest in written units.
    for (std::size_t index = 0; index < 4; ++index) {
        REQUIRE(event_tuplet_context(events[index]));
        CHECK(event_tuplet_context(events[index])->actual == 3);
        CHECK(event_tuplet_context(events[index])->normal_type == Beat{1, 4});
    }
    const auto midi = compile_to_midi(score);
    REQUIRE(midi);
    REQUIRE(midi->midi.notes.size() == 2);
    CHECK(midi->midi.notes[0].tick == 0);
    CHECK(midi->midi.notes[0].duration_ticks == 320);
    CHECK(midi->midi.notes[1].tick == 320);
    CHECK(midi->midi.notes[1].duration_ticks == 160);
}

TEST_CASE("tuplet member, span, nesting and postvalidation failures are atomic",
          "[score-ir][mutation][tuplet][atomicity]") {
    auto score = make_unannotated_tuplet(3, Beat{1, 12});
    UndoStack history;
    const auto members = first_member_ids(score, 3);
    const auto before = score_to_json(score);
    const std::array duplicate{members[0], members[0], members[2]};
    CHECK_FALSE(create_tuplet_group(score, duplicate, 3, 2, Beat{1, 8}, Beat{1, 4}, &history));
    CHECK_FALSE(create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 2}, &history));
    CHECK_FALSE(create_tuplet_group(score, members, 3, 2, Beat{1, 4}, Beat{1, 2}, &history));
    const std::array noncontiguous{members[0], members[2]};
    CHECK_FALSE(create_tuplet_group(score, noncontiguous, 2, 2, Beat{1, 12}, Beat{1, 6}, &history));
    CHECK_FALSE(remove_tuplet_group(score, TupletId{99}, &history));
    CHECK(score_to_json(score) == before);
    CHECK(history.undo_entries.empty());

    // Allocation can occur inside a private candidate before unrelated S7
    // rejects it. The failed candidate must not publish the new TupletId.
    std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[2].payload)
        .notes[0]
        .tie_forward = true;
    const auto invalid_before = score_to_json(score);
    CHECK_FALSE(create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 4}, &history));
    CHECK(score_to_json(score) == invalid_before);
    std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[2].payload)
        .notes[0]
        .tie_forward = false;
    const auto group = create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 4}, &history);
    REQUIRE(group);
    CHECK(*group == TupletId{1});
    const auto with_group = score_to_json(score);
    CHECK_FALSE(create_tuplet_group(score, members, 3, 2, Beat{1, 8}, Beat{1, 4}, &history));
    CHECK(score_to_json(score) == with_group);
}

TEST_CASE("nested tuplets cannot be removed by the standalone notation editor",
          "[score-ir][mutation][tuplet][nesting][atomicity]") {
    auto score = make_valid_score(1);
    const TupletContext outer{TupletId{40}, 3, 2, Beat{1, 4}, std::nullopt};
    const TupletContext inner{TupletId{41}, 3, 2, Beat{1, 8}, TupletId{40}};
    auto& events = score.parts[0].measures[0].voices[0].events;
    events.clear();
    const auto group = [](Beat duration, TupletContext context) {
        NoteGroup result;
        result.notes = {Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}};
        result.duration = duration;
        result.tuplet_context = context;
        return result;
    };
    events = {{EventId{1500001}, Beat::zero(), group(Beat{1, 6}, outer)},
              {EventId{1500002}, Beat{1, 6}, group(Beat{1, 6}, outer)},
              {EventId{1500003}, Beat{1, 3}, group(Beat{1, 18}, inner)},
              {EventId{1500004}, Beat{7, 18}, group(Beat{1, 18}, inner)},
              {EventId{1500005}, Beat{4, 9}, group(Beat{1, 18}, inner)},
              {EventId{1500006}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}};
    REQUIRE(is_compilable(score));
    const auto before = score_to_json(score);
    CHECK_FALSE(remove_tuplet_group(score, TupletId{40}));
    CHECK_FALSE(remove_tuplet_group(score, TupletId{41}));
    CHECK(score_to_json(score) == before);
}

TEST_CASE("instrument assignment applies the standard profile and preserves concert content and "
          "custom configuration",
          "[score-ir][mutation][instrument][authoring]") {
    auto score = make_valid_score(1);
    place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat::one());
    auto& definition = score.parts[0].definition;
    definition.staff_clefs = {Clef::Bass};
    definition.rendering.midi_channel = 7;
    definition.custom_descriptor = "Explicit routing";
    definition.articulation_vocabulary = {ArticulationType::Staccato};
    ArticulationMapping custom;
    custom.type = ArticulationMapping::Type::CC;
    custom.cc_number = 20;
    custom.cc_value = 96;
    definition.rendering.articulation_map[ArticulationType::Staccato] = custom;
    REQUIRE(is_compilable(score));
    UndoStack history;
    REQUIRE(assign_instrument(score, PartId{100}, InstrumentType::Clarinet, &history));
    const auto& assigned = score.parts[0].definition;
    CHECK(assigned.transposition == -2);
    CHECK(assigned.clef == Clef::Treble);
    CHECK(assigned.range.absolute_low == SpelledPitch{1, 0, 3});
    CHECK(assigned.range.absolute_high == SpelledPitch{6, -1, 6});
    CHECK(assigned.staff_clefs == std::vector<Clef>{Clef::Bass});
    CHECK(assigned.rendering.midi_channel == 7);
    CHECK(assigned.custom_descriptor == "Explicit routing");
    CHECK(assigned.articulation_vocabulary ==
          std::vector<ArticulationType>{ArticulationType::Staccato});
    CHECK(assigned.rendering.articulation_map.at(ArticulationType::Staccato).cc_value == 96);
    CHECK(std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload)
              .notes[0]
              .pitch == SpelledPitch{0, 0, 4});
    const auto midi = compile_to_midi(score);
    REQUIRE(midi);
    REQUIRE(midi->midi.notes.size() == 1);
    CHECK(midi->midi.notes[0].note == 60);
    CHECK(midi->midi.notes[0].channel == 7);
    REQUIRE(undo(score, history));
    CHECK(score.parts[0].definition.instrument_type == InstrumentType::Piano);
}

TEST_CASE("instrument assignment rejects unknown enums and percussion role migration atomically",
          "[score-ir][mutation][instrument][atomicity]") {
    auto score = make_valid_score(1);
    UndoStack history;
    const auto before = score_to_json(score);
    CHECK_FALSE(assign_instrument(score, PartId{100}, static_cast<InstrumentType>(255), &history));
    CHECK_FALSE(assign_instrument(score, PartId{100}, InstrumentType::SnareDrum, &history));
    CHECK(score_to_json(score) == before);
    CHECK(history.undo_entries.empty());
    score.parts[0].definition.rendering.midi_channel = 0;
    const auto invalid_rendering = score_to_json(score);
    CHECK_FALSE(assign_instrument(score, PartId{100}, InstrumentType::Clarinet, &history));
    CHECK(score_to_json(score) == invalid_rendering);
    // Same-role custom non-GM channel routing is retained, not normalized.
    score.parts[0].definition.instrument_type = InstrumentType::SnareDrum;
    score.parts[0].definition.rendering.midi_channel = 4;
    REQUIRE(is_compilable(score));
    REQUIRE(assign_instrument(score, PartId{100}, InstrumentType::BassDrum, &history));
    CHECK(score.parts[0].definition.rendering.midi_channel == 4);
}

TEST_CASE("new authoring mutations give version exhaustion precedence and consume nothing",
          "[score-ir][mutation][authoring][version]") {
    auto score = make_valid_score(1);
    score.version = std::numeric_limits<std::uint64_t>::max();
    UndoStack history;
    const auto before = score_to_json(score);
    const auto tempo = set_tempo_map(score, {}, &history);
    const auto create = create_tuplet_group(score, {}, 0, 0, Beat::zero(), Beat::zero(), &history);
    const auto remove = remove_tuplet_group(score, TupletId{0}, &history);
    const auto instrument =
        assign_instrument(score, PartId{0}, static_cast<InstrumentType>(255), &history);
    REQUIRE_FALSE(tempo);
    REQUIRE_FALSE(create);
    REQUIRE_FALSE(remove);
    REQUIRE_FALSE(instrument);
    CHECK(tempo.error() == ErrorCode::ArithmeticOverflow);
    CHECK(create.error() == ErrorCode::ArithmeticOverflow);
    CHECK(remove.error() == ErrorCode::ArithmeticOverflow);
    CHECK(instrument.error() == ErrorCode::ArithmeticOverflow);
    CHECK(score_to_json(score) == before);
    CHECK(history.undo_entries.empty());
}

// =============================================================================
// Mutation laws over varied documents (SS-IR §16.4)
// =============================================================================

namespace {

/// Two Parts over six bars with a meter change at bar 4 and a local meter in
/// bar 2 of the second Part. Each Voice carries chords, rests, beams, slurs
/// and ties, some of them across barlines.
Score make_varied_score(std::mt19937& rng, bool local_metre = true) {
    auto score = make_valid_score(6);
    score.time_map.push_back(TimeSignatureEntry{4, *make_time_signature(3, 4)});
    score.parts.push_back(score.parts[0]);
    score.parts[1].id = PartId{101};
    if (local_metre) score.parts[1].measures[1].local_time = *make_time_signature(5, 4);

    const auto below = [&](unsigned bound) { return static_cast<unsigned>(rng() % bound); };
    std::uint64_t id = 20000;
    for (auto& part : score.parts) {
        std::vector<Event*> attacks;
        for (auto& measure : part.measures) {
            const Beat length = measure.local_time       ? measure.local_time->measure_duration()
                                : measure.bar_number < 4 ? Beat{1, 1}
                                                         : Beat{3, 4};
            auto& voice = measure.voices[0];
            voice.events.clear();
            for (Beat at = Beat::zero(); at < length;) {
                const bool pair = below(3) == 0;
                const Beat duration = pair || below(2) == 0 ? Beat{1, 8} : Beat{1, 4};
                if (!pair && at + duration > length) continue;
                if (pair && at + Beat{1, 4} > length) continue;
                if (!pair && below(4) == 0) {
                    voice.events.push_back(Event{EventId{++id}, at, RestEvent{duration, true}});
                    at = at + duration;
                    continue;
                }
                BeamGroup beam{BeamGroupId{++id}, {}, {}};
                for (int member = 0; member < (pair ? 2 : 1); ++member) {
                    NoteGroup group;
                    group.duration = duration;
                    for (unsigned note = 0; note <= below(2); ++note)
                        group.notes.push_back(
                            Note{SpelledPitch{static_cast<std::uint8_t>(below(7)), 0, 4},
                                 VelocityValue{{}, static_cast<std::uint8_t>(1 + below(127))}});
                    voice.events.push_back(Event{EventId{++id}, at, std::move(group)});
                    if (pair) {
                        beam.event_ids.push_back(EventId{id});
                        std::get<NoteGroup>(voice.events.back().payload).beam_group = beam.id;
                    }
                    at = at + duration;
                }
                if (pair) voice.beam_groups.push_back(std::move(beam));
            }
            for (auto& event : voice.events)
                attacks.push_back(&event);
        }
        for (std::size_t i = 0; i + 1 < attacks.size(); ++i) {
            auto* group = std::get_if<NoteGroup>(&attacks[i]->payload);
            auto* next = std::get_if<NoteGroup>(&attacks[i + 1]->payload);
            if (!group || !next) continue;
            const auto choice = below(6);
            if (choice == 0) {
                next->notes = {group->notes[0]};
                group->notes[0].tie_forward = true;
            } else if (choice == 1) {
                group->slur_start = next->slur_end = true;
            }
        }
    }
    for (std::uint32_t bar : {1u, 2u, 4u, 5u}) {
        HarmonicAnnotation annotation;
        annotation.position = ScoreTime{bar, Beat::zero()};
        annotation.duration = bar == 2   ? Beat{2, 1}
                              : bar == 5 ? Beat{3, 2}
                              : bar == 4 ? Beat{3, 4}
                                         : Beat{1, 1};
        annotation.chord.root = bar % 2 == 0 ? PitchClass{7} : PitchClass{0};
        annotation.chord.quality = "major";
        annotation.chord.notes =
            bar % 2 == 0 ? std::vector<MidiNote>{55, 59, 62} : std::vector<MidiNote>{60, 64, 67};
        annotation.roman_numeral = bar % 2 == 0 ? "V" : "I";
        annotation.function =
            bar % 2 == 0 ? ScoreHarmonicFunction::Dominant : ScoreHarmonicFunction::Tonic;
        score.harmonic_annotations.push_back(annotation);
    }
    return score;
}

/// The document without the counters that undo deliberately leaves advanced.
std::string content_of(Score score) {
    score.version = 1;
    score.identity_reservations = {};
    return score_to_json(score).dump();
}

} // namespace

TEST_CASE("Every mutation keeps a valid document, rejects atomically and has an exact inverse",
          "[score-ir][mutation][property]") {
    std::mt19937 rng{20260731};
    std::map<int, int> accepted;
    for (int trial = 0; trial < 1500; ++trial) {
        const auto below = [&](unsigned bound) { return static_cast<unsigned>(rng() % bound); };
        auto score = make_varied_score(rng);
        const auto errors = validate_structural(score);
        for (const auto& diagnostic : errors)
            if (diagnostic.severity == ValidationSeverity::Error) UNSCOPED_INFO(diagnostic.message);
        REQUIRE(is_compilable(score));

        const auto point = [&](std::uint32_t bar) {
            return ScoreTime{bar, Beat{static_cast<std::int64_t>(below(6)), 8}};
        };
        const std::uint32_t first = 1 + below(5);
        ScoreRegion region{point(first), point(first + 1 + below(6 - first)), {}};
        if (below(2) == 0) region.parts = {PartId{100 + below(2)}};
        const auto& lane = score.parts[below(2)].measures[below(6)].voices[0].events;
        const auto event = lane[below(static_cast<unsigned>(lane.size()))].id;
        const auto target = point(1 + below(6));
        const DiatonicInterval third{4, 2};

        UndoStack history;
        const auto before = score;
        const int operation = trial % 18;
        const auto apply = [&]() -> bool {
            switch (operation) {
            case 0:
                return delete_event(score, event, &history).has_value();
            case 1:
                return delete_region(score, region, &history).has_value();
            case 2:
                return copy_region(score, region, target, &history).has_value();
            case 3:
                return move_region(score, region, target, &history).has_value();
            case 4:
                return transpose_region(score, region, third, &history).has_value();
            case 5:
                return transpose_event(score, event, third, &history).has_value();
            case 6:
                return invert_region(score, region, SpelledPitch{4, 0, 4}, &history).has_value();
            case 7:
                return retrograde_region(score, region, &history).has_value();
            case 8:
                return augment_region(score, region, Beat{2, 1}, &history).has_value();
            case 9:
                return diminute_region(score, region, Beat{2, 1}, &history).has_value();
            case 10:
                return insert_measures(score, first, 1 + below(3), &history).has_value();
            case 11:
                return delete_measures(score, first, 1 + below(7 - first), &history).has_value();
            case 12:
                return add_voice(score, first, PartId{100 + below(2)}, 1, &history).has_value();
            case 13:
                return scale_velocity_region(score, region, below(30) / 10.0, &history).has_value();
            case 14:
                return set_time_signature(
                           score, first, *make_time_signature(2 + below(5), 4), &history)
                    .has_value();
            case 15:
                return apply_voice_leading(
                           score, region, static_cast<VoiceLeadingStyle>(below(4)), &history)
                    .has_value();
            case 16:
                return modify_duration(score, event, Beat{1, 8}, &history).has_value();
            default:
                region.parts = {PartId{100}};
                return delete_region(score, ScoreRegion{region.start, region.end, {PartId{101}}}) &&
                       double_at_interval(score, region, PartId{101}, third, &history).has_value();
            }
        };
        INFO("operation " << operation << ", trial " << trial);
        const bool succeeded = apply();
        for (const auto& diagnostic : validate_structural(score))
            if (diagnostic.severity == ValidationSeverity::Error) UNSCOPED_INFO(diagnostic.message);
        CHECK(is_compilable(score));
        if (!succeeded) {
            if (operation != 17) CHECK(score_to_json(score) == score_to_json(before));
            CHECK(history.undo_entries.empty());
            continue;
        }
        ++accepted[operation];
        CHECK(score.version > before.version);
        // Stale regions stay disjoint within one selection of Parts.
        const auto& stale = score.stale_harmonic_regions;
        for (std::size_t i = 0; i < stale.size(); ++i)
            for (std::size_t j = i + 1; j < stale.size(); ++j)
                CHECK((stale[i].parts != stale[j].parts || stale[i].end < stale[j].start ||
                       stale[j].end < stale[i].start));
        const auto after = content_of(score);
        REQUIRE(undo(score, history));
        if (operation != 17) CHECK(content_of(score) == content_of(before));
        REQUIRE(redo(score, history));
        CHECK(content_of(score) == after);
    }
    for (int operation = 0; operation < 18; ++operation) {
        INFO("operation " << operation << " never succeeded");
        CHECK(accepted[operation] > 0);
    }
}

TEST_CASE("Inversion mirrors staff step and pitch about the axis and undoes itself",
          "[score-ir][mutation][property]") {
    // Expected values follow from reflection: the step count from the axis
    // and the semitone count from the axis both change sign.
    for (std::uint8_t axis_letter = 0; axis_letter < 7; ++axis_letter)
        for (std::uint8_t letter = 0; letter < 7; ++letter)
            for (int accidental = -2; accidental <= 2; ++accidental)
                for (int octave = 3; octave <= 5; ++octave) {
                    auto score = make_valid_score(1);
                    const SpelledPitch axis{axis_letter, 0, 4};
                    const SpelledPitch pitch{letter,
                                             static_cast<std::int8_t>(accidental),
                                             static_cast<std::int8_t>(octave)};
                    place_note_in_bar(score, 1, pitch, Beat{1, 1});
                    const ScoreRegion all{SCORE_START, ScoreTime{2, Beat::zero()}, {}};
                    const auto note = [&] {
                        return score.parts[0]
                            .measures[0]
                            .voices[0]
                            .events[0]
                            .as_note_group()
                            ->notes[0]
                            .pitch;
                    };
                    const auto step = [](SpelledPitch p) { return 7 * p.octave + p.letter; };
                    REQUIRE(invert_region(score, all, axis));
                    CHECK(midi_value(note()) - midi_value(axis) ==
                          midi_value(axis) - midi_value(pitch));
                    CHECK(step(note()) - step(axis) == step(axis) - step(pitch));
                    REQUIRE(invert_region(score, all, axis));
                    CHECK(note() == pitch);
                }
}

TEST_CASE("A moved passage keeps its exact rhythm across a barline and over its own source",
          "[score-ir][mutation]") {
    auto score = make_valid_score(2);
    auto& events = score.parts[0].measures[0].voices[0].events;
    const auto note = [](std::uint8_t letter) {
        return NoteGroup{{Note{SpelledPitch{letter, 0, 4}, VelocityValue{{}, 80}}}, Beat{1, 4}};
    };
    events = {Event{EventId{1}, Beat::zero(), note(0)},
              Event{EventId{2}, Beat{1, 4}, note(1)},
              Event{EventId{3}, Beat{1, 2}, note(2)},
              Event{EventId{4}, Beat{3, 4}, note(3)}};
    REQUIRE(is_compilable(score));

    const ScoreRegion bar_one{SCORE_START, ScoreTime{2, Beat::zero()}, {}};
    REQUIRE(move_region(score, bar_one, ScoreTime{1, Beat{1, 2}}));
    const auto onsets = [&] {
        std::vector<std::pair<Beat, int>> result;
        for (const auto& measure : score.parts[0].measures)
            for (const auto& event : measure.voices[0].events)
                if (const auto* group = event.as_note_group())
                    result.emplace_back(Beat{measure.bar_number - 1, 1} + event.offset,
                                        group->notes[0].pitch.letter);
        return result;
    }();
    CHECK(onsets == std::vector<std::pair<Beat, int>>{
                        {Beat{1, 2}, 0}, {Beat{3, 4}, 1}, {Beat{1, 1}, 2}, {Beat{5, 4}, 3}});
    REQUIRE(score.stale_harmonic_regions.size() == 1);
    CHECK(score.stale_harmonic_regions[0].start == SCORE_START);
    CHECK(score.stale_harmonic_regions[0].end == ScoreTime{2, Beat{1, 2}});
}

TEST_CASE("Velocity scaling rounds and never yields the unresolved value", "[score-ir][mutation]") {
    // 80*0.99 = 79.2, 3*0.5 = 1.5, 1*0.1 = 0.1, 100*2 = 200, 0 stays unresolved.
    const std::vector<std::tuple<int, double, int>> cases{
        {80, 0.99, 79}, {3, 0.5, 2}, {1, 0.1, 1}, {90, 0.0, 1}, {100, 2.0, 127}, {0, 2.0, 0}};
    for (const auto& [value, factor, expected] : cases) {
        auto score = make_valid_score(1);
        place_note_in_bar(score, 1, SpelledPitch{0, 0, 4}, Beat{1, 1});
        auto& group = std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload);
        group.notes[0].velocity.value = static_cast<std::uint8_t>(value);
        REQUIRE(scale_velocity_region(
            score, ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {}}, factor));
        CHECK(static_cast<int>(group.notes[0].velocity.value) == expected);
    }
}

TEST_CASE("Deleting a ramp's endpoint reports the lost tempo transition",
          "[score-ir][mutation][tempo]") {
    auto score = make_valid_score(4);
    TempoEvent ramp = score.tempo_map[0];
    ramp.position = ScoreTime{3, Beat::zero()};
    ramp.bpm = make_bpm(60);
    ramp.transition_type = TempoTransitionType::Linear;
    ramp.linear_duration = Beat{2, 1};
    score.tempo_map.push_back(ramp);
    REQUIRE(is_compilable(score));

    auto kept = score;
    const auto after_ramp = delete_measures(kept, 4, 1);
    REQUIRE(after_ramp);
    CHECK(after_ramp->diagnostics.empty());

    const auto severed = delete_measures(score, 2, 2);
    REQUIRE(severed);
    REQUIRE(severed->diagnostics.size() == 1);
    CHECK(severed->diagnostics[0].rule == "MUT1");
}

TEST_CASE("Voice leading spells and voices the chord it leads to", "[score-ir][voice-leading]") {
    // C4-E4-G4 to G major: least total motion keeps G4 and moves the lower
    // voices to B3 and D4 (3 semitones). In bar 3 A minor's dominant needs G#4.
    auto score = make_valid_score(3);
    const auto annotate = [&](std::uint32_t bar, PitchClass root, std::vector<MidiNote> notes) {
        HarmonicAnnotation annotation;
        annotation.position = ScoreTime{bar, Beat::zero()};
        annotation.duration = Beat{1, 1};
        annotation.chord.root = root;
        annotation.chord.quality = "major";
        annotation.chord.notes = std::move(notes);
        annotation.roman_numeral = "I";
        annotation.function = ScoreHarmonicFunction::Ambiguous;
        annotation.key_context.root = SpelledPitch{5, 0, 4};
        annotation.key_context.mode = *find_scale("minor");
        score.harmonic_annotations.push_back(annotation);
    };
    annotate(1, 0, {60, 64, 67});
    annotate(2, 7, {55, 59, 62});
    annotate(3, 4, {64, 68, 71});
    for (auto& measure : score.parts[0].measures) {
        NoteGroup group;
        group.duration = Beat{1, 1};
        for (std::uint8_t letter : {0, 2, 4})
            group.notes.push_back(Note{SpelledPitch{letter, 0, 4}, VelocityValue{{}, 80}});
        measure.voices[0].events[0].payload = group;
    }
    REQUIRE(is_compilable(score));
    REQUIRE(apply_voice_leading(score,
                                ScoreRegion{SCORE_START, ScoreTime{4, Beat::zero()}, {}},
                                VoiceLeadingStyle::NearestTone));
    const auto pitches = [&](std::size_t bar) {
        std::vector<SpelledPitch> result;
        for (const auto& note :
             score.parts[0].measures[bar].voices[0].events[0].as_note_group()->notes)
            result.push_back(note.pitch);
        return result;
    };
    CHECK(pitches(1) == std::vector<SpelledPitch>{{6, 0, 3}, {1, 0, 4}, {4, 0, 4}}); // B3 D4 G4
    // B3 D4 G4 to E major: B3 stays, D4 to E4, G4 to G#4 (3 semitones).
    CHECK(pitches(2) == std::vector<SpelledPitch>{{6, 0, 3}, {2, 0, 4}, {4, 1, 4}}); // B3 E4 G#4
}

TEST_CASE("Voice leading writes C flat in the octave of the B it sounds",
          "[score-ir][voice-leading]") {
    // G flat major to its subdominant: Gb4 Bb4 Db5 (66 70 73) moves to Gb4 Cb5 Eb5 (66 71 75).
    auto score = make_valid_score(2);
    const auto annotate = [&](std::uint32_t bar, PitchClass root, std::vector<MidiNote> notes) {
        HarmonicAnnotation annotation;
        annotation.position = ScoreTime{bar, Beat::zero()};
        annotation.duration = Beat{1, 1};
        annotation.chord.root = root;
        annotation.chord.quality = "major";
        annotation.chord.notes = std::move(notes);
        annotation.roman_numeral = "I";
        annotation.function = ScoreHarmonicFunction::Ambiguous;
        annotation.key_context.root = SpelledPitch{4, -1, 4};
        annotation.key_context.accidentals = -6;
        score.harmonic_annotations.push_back(annotation);
    };
    annotate(1, 6, {54, 58, 61});
    annotate(2, 11, {59, 63, 66});
    for (auto& measure : score.parts[0].measures) {
        NoteGroup group;
        group.duration = Beat{1, 1};
        group.notes = {Note{SpelledPitch{4, -1, 4}, VelocityValue{{}, 80}},
                       Note{SpelledPitch{6, -1, 4}, VelocityValue{{}, 80}},
                       Note{SpelledPitch{1, -1, 5}, VelocityValue{{}, 80}}};
        measure.voices[0].events[0].payload = group;
    }
    REQUIRE(is_compilable(score));
    REQUIRE(apply_voice_leading(score,
                                ScoreRegion{SCORE_START, ScoreTime{3, Beat::zero()}, {}},
                                VoiceLeadingStyle::NearestTone));
    std::vector<SpelledPitch> led;
    for (const auto& note : score.parts[0].measures[1].voices[0].events[0].as_note_group()->notes)
        led.push_back(note.pitch);
    CHECK(led == std::vector<SpelledPitch>{{4, -1, 4}, {0, -1, 5}, {2, -1, 5}});
}

namespace {

/// Lay lyrics, glissandi, a pedal, ottavas, note roles and Part roles over a
/// varied score. Every span type may cross barlines.
void add_paired_notation(Score& score, std::mt19937& rng) {
    const auto below = [&](std::size_t bound) { return static_cast<std::size_t>(rng() % bound); };
    const auto groups_of = [](Part& part) {
        std::vector<NoteGroup*> groups;
        for (auto& measure : part.measures)
            for (auto& event : measure.voices[0].events)
                if (auto* group = std::get_if<NoteGroup>(&event.payload)) groups.push_back(group);
        return groups;
    };

    const auto sung = groups_of(score.parts[0]);
    LyricSyllable* last = nullptr;
    for (std::size_t i = 0; i < sung.size(); ++i) {
        const bool open = last && (last->syllabic == LyricSyllabic::Begin ||
                                   last->syllabic == LyricSyllabic::Middle);
        if (below(3) == 0) {
            if (last && !open && sung[i - 1]->notes[0].lyrics.size() == 1) last->extend = true;
            continue;
        }
        LyricSyllable syllable{};
        syllable.verse = 1;
        syllable.text = "la";
        syllable.syllabic = open ? (below(2) == 0 ? LyricSyllabic::Middle : LyricSyllabic::End)
                                 : (below(2) == 0 ? LyricSyllabic::Begin : LyricSyllabic::Single);
        sung[i]->notes[0].lyrics = {syllable};
        last = &sung[i]->notes[0].lyrics[0];
    }
    if (last && last->syllabic == LyricSyllabic::Begin) last->syllabic = LyricSyllabic::Single;
    if (last && last->syllabic == LyricSyllabic::Middle) last->syllabic = LyricSyllabic::End;

    bool sliding = false;
    const auto played = groups_of(score.parts[1]);
    for (std::size_t i = 0; i < played.size(); ++i) {
        if (below(4) != 0 || (!sliding && i + 1 == played.size())) continue;
        played[i]->notes[0].articulation =
            sliding ? ArticulationType::GlissandoEnd : ArticulationType::GlissandoStart;
        sliding = !sliding;
    }
    if (sliding)
        for (auto group = played.rbegin(); group != played.rend(); ++group)
            if (auto& mark = (*group)->notes[0].articulation;
                mark == ArticulationType::GlissandoStart) {
                mark.reset();
                break;
            }

    std::uint64_t id = 50000;
    const auto mark_part = [&](Part& part, DirectionType on, DirectionType off, bool close) {
        bool active = false;
        std::vector<Event>* opened_in = nullptr;
        std::uint64_t opened = 0;
        for (auto& measure : part.measures) {
            auto& events = measure.voices[0].events;
            for (std::size_t i = 0; i < events.size(); ++i) {
                if (events[i].duration() == Beat::zero() || below(5) != 0) continue;
                ScoreDirection direction{};
                direction.type = active ? off : on;
                if (direction.type == DirectionType::OttavaStart) direction.ottava_shift = 12;
                active = !active;
                if (active) {
                    opened = ++id;
                    opened_in = &events;
                } else {
                    ++id;
                }
                events.insert(events.begin() + static_cast<std::ptrdiff_t>(i),
                              Event{EventId{id}, events[i].offset, direction});
                ++i;
            }
        }
        if (active && close)
            std::erase_if(*opened_in, [&](const Event& event) { return event.id.value == opened; });
    };
    mark_part(score.parts[0], DirectionType::OttavaStart, DirectionType::OttavaEnd, true);
    mark_part(score.parts[1], DirectionType::PedalDown, DirectionType::PedalUp, false);

    for (auto& annotation : score.harmonic_annotations)
        for (const auto& part : score.parts)
            for (const auto& event : part.measures[annotation.position.bar - 1].voices[0].events)
                if (event.is_note_group() && below(3) == 0)
                    annotation.non_chord_tones.push_back(
                        {event.id, 0, NonChordToneType::PassingTone});
    if (below(2) == 0)
        for (std::uint64_t part = 0; part < 2; ++part) {
            OrchestrationAnnotation role{};
            role.part_id = PartId{100 + part};
            role.start = SCORE_START;
            role.end = ScoreTime{static_cast<std::uint32_t>(4 + below(4)), Beat::zero()};
            role.role = part == 0 ? TexturalRole::Melody : TexturalRole::Doubling;
            if (part == 1) role.doubled_part = PartId{100};
            score.orchestration_annotations.push_back(role);
        }
}

/// Part, absolute onset, duration, pitch, whether tied onward, whether the
/// pedal is down.
using HeardNote = std::tuple<std::uint64_t, Beat, Beat, int, bool, bool>;

/// Every written note, timed by adding up the bars before it.
std::vector<HeardNote> heard_notes(const Score& score) {
    std::vector<HeardNote> result;
    for (const auto& part : score.parts) {
        Beat bar_start = Beat::zero();
        bool pedal = false;
        for (const auto& measure : part.measures) {
            Beat length = Beat::zero();
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events) {
                    if (const auto* direction = std::get_if<ScoreDirection>(&event.payload)) {
                        if (direction->type == DirectionType::PedalDown) pedal = true;
                        if (direction->type == DirectionType::PedalUp) pedal = false;
                    }
                    length = std::max(length, event.offset + event.duration());
                    if (const auto* group = event.as_note_group())
                        for (const auto& note : group->notes)
                            result.emplace_back(part.id.value,
                                                bar_start + event.offset,
                                                group->duration,
                                                midi_value(note.pitch),
                                                note.tie_forward,
                                                pedal);
                }
            bar_start = bar_start + length;
        }
    }
    return result;
}

/// Pitches sounding in each eighth, the shortest value the generator writes.
std::set<std::pair<Beat, int>> sounding_eighths(const Score& score) {
    std::set<std::pair<Beat, int>> result;
    for (const auto& [part, onset, duration, pitch, tied, pedal] : heard_notes(score))
        for (Beat at = onset; at < onset + duration; at = at + Beat{1, 8})
            result.emplace(at, pitch);
    return result;
}

} // namespace

TEST_CASE("Every view of a valid document is a valid document with the content it names",
          "[score-ir][view][property]") {
    std::mt19937 rng{20260801};
    for (int trial = 0; trial < 400; ++trial) {
        const auto below = [&](unsigned bound) { return static_cast<unsigned>(rng() % bound); };
        const bool aligned = trial % 2 == 0;
        auto score = make_varied_score(rng, !aligned);
        add_paired_notation(score, rng);
        INFO("trial " << trial);
        for (const auto& diagnostic : validate_structural(score))
            if (diagnostic.severity == ValidationSeverity::Error)
                UNSCOPED_INFO(diagnostic.rule << ' ' << diagnostic.message);
        REQUIRE(is_compilable(score));

        const auto valid = [&](const char* name, const Result<Score>& view) {
            INFO(name);
            REQUIRE(view);
            for (const auto& diagnostic : validate_structural(*view)) {
                INFO(diagnostic.rule << ' ' << diagnostic.message);
                CHECK(diagnostic.severity != ValidationSeverity::Error);
            }
            REQUIRE(is_compilable(*view));
            CHECK(view->id == ScoreId{7});
        };

        const auto piano = piano_reduction(score, ScoreId{7});
        const auto condensed = short_score(score, ScoreId{7});
        if (aligned) {
            valid("piano", piano);
            valid("short", condensed);
            CHECK(sounding_eighths(*condensed) == sounding_eighths(score));
            if (score.orchestration_annotations.empty())
                CHECK(sounding_eighths(*piano) == sounding_eighths(score));
        } else {
            // Bars of unequal length have no common vertical alignment.
            CHECK_FALSE(piano);
            CHECK_FALSE(condensed);
        }

        const PartId chosen{100 + below(2)};
        valid("extract", part_extract(score, ScoreId{7}, chosen, 1 + below(3)));

        const auto skeleton = harmonic_skeleton(score, ScoreId{7});
        valid("skeleton", skeleton);
        std::set<std::uint64_t> decorated;
        for (const auto& annotation : score.harmonic_annotations)
            for (const auto& tone : annotation.non_chord_tones)
                decorated.insert(tone.event_id.value);
        std::size_t kept = 0;
        for (const auto& part : score.parts)
            for (const auto& measure : part.measures)
                for (const auto& event : measure.voices[0].events)
                    if (const auto* group = event.as_note_group())
                        kept += group->notes.size() - decorated.count(event.id.value);
        CHECK(heard_notes(skeleton).size() == kept);

        // The view of bars [first, last] holds exactly the source notes whose
        // onset lies there, moved to the start, under the same pedal and chord.
        const std::uint32_t first = 1 + below(6);
        const std::uint32_t last = first + below(7 - first);
        const auto view = region_view(score,
                                      ScoreId{7},
                                      ScoreRegion{ScoreTime{first, Beat::zero()},
                                                  below(2) == 0 ? ScoreTime{last + 1, Beat::zero()}
                                                                : ScoreTime{last, Beat{1, 8}},
                                                  {}});
        valid("region", view);
        CHECK(view->metadata.total_bars == last - first + 1);
        std::vector<HeardNote> expected;
        for (const auto& [part, onset, duration, pitch, tied, pedal] : heard_notes(score)) {
            Beat from = Beat::zero();
            Beat until = Beat::zero();
            for (std::uint32_t bar = 1; bar <= last; ++bar) {
                const Beat length = !aligned && part == 101 && bar == 2 ? Beat{5, 4}
                                    : bar < 4                           ? Beat{1, 1}
                                                                        : Beat{3, 4};
                if (bar < first) from = from + length;
                until = until + length;
            }
            if (onset < from || onset >= until) continue;
            expected.emplace_back(
                part, onset - from, duration, pitch, tied && onset + duration < until, pedal);
        }
        CHECK(heard_notes(*view) == expected);
        for (std::uint32_t bar = first; bar <= last; ++bar) {
            const auto source = query_harmony_at(score, ScoreTime{bar, Beat{1, 2}});
            const auto shown = query_harmony_at(*view, ScoreTime{bar - first + 1, Beat{1, 2}});
            REQUIRE(source.has_value() == shown.has_value());
            if (source) CHECK(source->roman_numeral == shown->roman_numeral);
        }
    }
}

// =============================================================================
// Closing Directions at the Score end
// =============================================================================

namespace {

/// Two bars for two staves. An ottava over the upper staff and the pedal, which
/// a PartDirective repeats, last from bar 1 to the Score end, where a final
/// barline stands.
Score make_end_marked_score() {
    auto score = make_valid_score(2);
    auto& part = score.parts[0];
    part.definition.staff_count = 2;
    part.definition.staff_clefs = {Clef::Treble, Clef::Bass};
    for (auto& measure : part.measures) {
        Voice lower{1,
                    {Event{EventId{measure.bar_number * 1000 + 1},
                           Beat::zero(),
                           RestEvent{Beat{1, 1}, true}}},
                    {}};
        lower.staff_index = 1;
        measure.voices.push_back(lower);
    }
    const auto mark =
        [&](std::size_t bar, std::size_t voice, std::uint64_t id, Beat offset, DirectionType type) {
            ScoreDirection direction;
            direction.type = type;
            if (type == DirectionType::OttavaStart) direction.ottava_shift = 12;
            part.measures[bar - 1].voices[voice].events.push_back(
                Event{EventId{id}, offset, direction});
        };
    mark(1, 0, 11, Beat{1, 4}, DirectionType::OttavaStart);
    mark(1, 1, 12, Beat{1, 2}, DirectionType::PedalDown);
    mark(2, 0, 21, Beat{1, 1}, DirectionType::OttavaEnd);
    mark(2, 0, 22, Beat{1, 1}, DirectionType::FinalBarline);
    mark(2, 1, 23, Beat{1, 1}, DirectionType::PedalUp);
    part.part_directives = {
        PartDirective{{1, Beat{1, 2}}, {3, Beat::zero()}, DirectiveType::SustainingPedal, 0}};
    return score;
}

/// Identity, bar, offset, voice and staff of every Direction, in document order.
using PlacedMark = std::tuple<std::uint64_t, std::uint32_t, Beat, int, int>;

std::vector<PlacedMark> placed_marks(const Score& score) {
    std::vector<PlacedMark> result;
    for (const auto& part : score.parts)
        for (const auto& measure : part.measures)
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events)
                    if (event.is_direction())
                        result.emplace_back(event.id.value,
                                            measure.bar_number,
                                            event.offset,
                                            voice.voice_index,
                                            voice.staff_index);
    return result;
}

std::vector<PlacedMark> end_marks_at(std::uint32_t bar, Beat offset) {
    return {{11, 1, Beat{1, 4}, 0, 0},
            {12, 1, Beat{1, 2}, 1, 1},
            {21, bar, offset, 0, 0},
            {22, bar, offset, 0, 0},
            {23, bar, offset, 1, 1}};
}

/// Undo restores the exact document; redo brings back the exact edit.
void check_undo(Score score, UndoStack& stack, const Score& before) {
    const auto content = [](Score value) {
        value.version = 1;
        value.identity_reservations = {};
        return score_to_json(value);
    };
    const auto after = content(score);
    REQUIRE(undo(score, stack));
    CHECK(content(score) == content(before));
    REQUIRE(redo(score, stack));
    CHECK(content(score) == after);
}

} // namespace

TEST_CASE("appended bars follow what closes the music, but not the final barline",
          "[score-ir][mutation][score-end]") {
    auto score = make_end_marked_score();
    REQUIRE(is_compilable(score));
    const auto before = score;
    UndoStack stack;

    SECTION("after the last bar") {
        // Only the final barline goes on to the new end. The rest close bar 2.
        REQUIRE(insert_measures(score, 2, 2, &stack));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{11, 1, Beat{1, 4}, 0, 0},
                                                             {12, 1, Beat{1, 2}, 1, 1},
                                                             {21, 3, Beat::zero(), 0, 0},
                                                             {23, 3, Beat::zero(), 1, 1},
                                                             {22, 4, Beat{1, 1}, 0, 0}});
        CHECK(score.parts[0].part_directives[0].end == ScoreTime{3, Beat::zero()});
        auto shortened = score;
        REQUIRE(delete_measures(shortened, 3, 2));
        CHECK(shortened.parts[0].part_directives[0].end == ScoreTime{3, Beat::zero()});
        CHECK(std::ranges::is_permutation(placed_marks(shortened), end_marks_at(2, Beat{1, 1})));
    }
    SECTION("a pedal without an end lasts to the new one, and its directive with it") {
        const bool drawn = GENERATE(true, false);
        for (auto& measure : score.parts[0].measures)
            std::erase_if(measure.voices[1].events, [&](const Event& event) {
                return event.id == EventId{23} || (!drawn && event.id == EventId{12});
            });
        auto muted = score.parts[0].part_directives[0];
        muted.directive = DirectiveType::ConSordino;
        score.parts[0].part_directives.push_back(muted);
        REQUIRE(is_compilable(score));
        REQUIRE(insert_measures(score, 2, 2));
        CHECK(score.parts[0].part_directives[0].end == ScoreTime{drawn ? 5U : 3U, Beat::zero()});
        CHECK(score.parts[0].part_directives[1].end == ScoreTime{3, Beat::zero()});
        CHECK(is_compilable(score));
        score = before;
        REQUIRE(insert_measures(score, 1, 1, &stack));
    }
    SECTION("before the last bar") {
        REQUIRE(insert_measures(score, 1, 2, &stack));
        CHECK(placed_marks(score) == end_marks_at(4, Beat{1, 1}));
    }
    CHECK(is_compilable(score));
    check_undo(score, stack, before);
}

TEST_CASE("an appended bar takes marks from a last bar with its own metre",
          "[score-ir][mutation][score-end][local-meter]") {
    auto score = make_valid_score(1);
    auto& measure = score.parts[0].measures[0];
    measure.local_time = make_time_signature(3, 4).value();
    ScoreDirection close;
    close.type = DirectionType::RepeatEnd;
    measure.voices[0].voice_index = 5;
    measure.voices[0].events = {Event{EventId{1}, Beat::zero(), RestEvent{Beat{3, 4}, true}},
                                Event{EventId{2}, Beat{3, 4}, close}};
    REQUIRE(is_compilable(score));

    // The global metre is not this bar's, so neither is the end it moves.
    auto changed = score;
    REQUIRE(set_time_signature(changed, 1, make_time_signature(5, 4).value()));
    CHECK(placed_marks(changed) == std::vector<PlacedMark>{{2, 1, Beat{3, 4}, 5, 0}});

    REQUIRE(insert_measures(score, 1, 1));
    CHECK(placed_marks(score) == std::vector<PlacedMark>{{2, 2, Beat::zero(), 0, 0}});
    CHECK(is_compilable(score));

    // It returns to the end of a bar that has its own length.
    REQUIRE(delete_measures(score, 2, 1));
    CHECK(placed_marks(score) == std::vector<PlacedMark>{{2, 1, Beat{3, 4}, 5, 0}});
    CHECK(is_compilable(score));
}

TEST_CASE("marks at the Score end close the new last bar when the last bars are deleted",
          "[score-ir][mutation][score-end]") {
    auto score = make_end_marked_score();
    UndoStack stack;

    SECTION("spans that began earlier end there") {
        const auto before = score;
        REQUIRE(delete_measures(score, 2, 1, &stack));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{11, 1, Beat{1, 4}, 0, 0},
                                                             {21, 1, Beat{1, 1}, 0, 0},
                                                             {22, 1, Beat{1, 1}, 0, 0},
                                                             {12, 1, Beat{1, 2}, 1, 1},
                                                             {23, 1, Beat{1, 1}, 1, 1}});
        CHECK(score.parts[0].part_directives[0].end == ScoreTime{2, Beat::zero()});
        CHECK(is_compilable(score));
        check_undo(score, stack, before);
    }
    SECTION("a span that began in a deleted bar goes as a whole") {
        REQUIRE(insert_measures(score, 2, 1));
        auto& measures = score.parts[0].measures;
        for (const std::size_t voice : {0U, 1U}) {
            auto& from = measures[0].voices[voice].events;
            auto moved = from.back();
            from.pop_back();
            auto& to = measures[1].voices[voice].events;
            to.push_back(moved);
        }
        score.parts[0].part_directives[0].start.bar = 2;
        REQUIRE(is_compilable(score));
        const auto before = score;
        REQUIRE(delete_measures(score, 2, 2, &stack));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{22, 1, Beat{1, 1}, 0, 0}});
        CHECK(score.parts[0].part_directives.empty());
        CHECK(is_compilable(score));
        check_undo(score, stack, before);
    }
    SECTION("deleting an earlier bar leaves them at the end") {
        REQUIRE(insert_measures(score, 1, 1));
        REQUIRE(delete_measures(score, 2, 1, &stack));
        CHECK(placed_marks(score) == end_marks_at(2, Beat{1, 1}));
        CHECK(is_compilable(score));
    }
    SECTION("only an ottava needs its Staff in the new last bar") {
        REQUIRE(insert_measures(score, 1, 1));
        auto& middle = score.parts[0].measures[1].voices;
        middle.erase(middle.begin());
        REQUIRE(is_compilable(score));
        const auto before = placed_marks(score);
        const auto rejected = delete_measures(score, 3, 1);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error() == ErrorCode::InvalidMutation);
        CHECK(placed_marks(score) == before);

        REQUIRE(delete_event(score, EventId{21}));
        REQUIRE(delete_measures(score, 3, 1));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{12, 1, Beat{1, 2}, 1, 1},
                                                             {22, 2, Beat{1, 1}, 1, 1},
                                                             {23, 2, Beat{1, 1}, 1, 1}});
        CHECK(is_compilable(score));
    }
}

TEST_CASE("marks at the Score end follow the metre of the last bar",
          "[score-ir][mutation][score-end]") {
    auto score = make_end_marked_score();
    UndoStack stack;
    const auto metre = GENERATE(std::pair{3, 4}, std::pair{5, 4}, std::pair{4, 4});
    const auto before = score;
    const auto signature = make_time_signature(metre.first, metre.second).value();
    const std::uint32_t from = GENERATE(1U, 2U);
    REQUIRE(set_time_signature(score, from, signature, &stack));
    CHECK(placed_marks(score) == end_marks_at(2, signature.measure_duration()));
    CHECK(score.parts[0].part_directives[0].end == ScoreTime{3, Beat::zero()});
    CHECK(is_compilable(score));
    check_undo(score, stack, before);
}

TEST_CASE("a shorter last bar may end on a closing Direction and cut nothing else",
          "[score-ir][mutation][score-end]") {
    const auto shorten = [](std::uint32_t bar, Beat offset, DirectionType type) {
        auto score = make_valid_score(2);
        ScoreDirection direction;
        direction.type = type;
        score.parts[0].measures[bar - 1].voices[0].events.push_back(
            Event{EventId{9}, offset, direction});
        REQUIRE(is_compilable(score));
        const auto result = set_time_signature(score, 1, make_time_signature(3, 4).value());
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{9, bar, offset, 0, 0}});
        CHECK(is_compilable(score));
        return result.has_value();
    };
    CHECK(shorten(2, Beat{3, 4}, DirectionType::RepeatEnd));
    CHECK_FALSE(shorten(1, Beat{3, 4}, DirectionType::RepeatEnd));
    CHECK_FALSE(shorten(2, Beat{7, 8}, DirectionType::RepeatEnd));
    CHECK_FALSE(shorten(2, Beat{3, 4}, DirectionType::RepeatStart));
}

TEST_CASE("no region contains a mark at the Score end", "[score-ir][mutation][score-end]") {
    auto score = make_end_marked_score();
    UndoStack stack;
    SECTION("deleting the last bar's content keeps it") {
        place_note_in_bar(score, 2, SpelledPitch{0, 0, 4}, Beat{1, 1});
        const auto before = score;
        REQUIRE(
            delete_region(score, ScoreRegion{{2, Beat::zero()}, {3, Beat::zero()}, {}}, &stack));
        CHECK(score.parts[0].measures[1].voices[0].events[0].is_rest());
        CHECK(placed_marks(score) == end_marks_at(2, Beat{1, 1}));
        check_undo(score, stack, before);
    }
    SECTION("deleting its start removes the pair") {
        REQUIRE(delete_region(score, ScoreRegion{SCORE_START, {3, Beat::zero()}, {}}));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{22, 2, Beat{1, 1}, 0, 0}});
        CHECK(score.parts[0].part_directives.empty());
    }
    SECTION("DeleteEvent removes it with its start and directive") {
        REQUIRE(delete_event(score, EventId{23}));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{11, 1, Beat{1, 4}, 0, 0},
                                                             {21, 2, Beat{1, 1}, 0, 0},
                                                             {22, 2, Beat{1, 1}, 0, 0}});
        CHECK(score.parts[0].part_directives.empty());
    }
    SECTION("note edits in the last bar keep it last") {
        REQUIRE(insert_note(score,
                            PartId{100},
                            2,
                            0,
                            Beat{1, 4},
                            Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}},
                            Beat{1, 4}));
        const ScoreRegion last{{2, Beat::zero()}, {3, Beat::zero()}, {}};
        REQUIRE(retrograde_region(score, last));
        REQUIRE(copy_region(score, last, SCORE_START));
        CHECK(placed_marks(score) == end_marks_at(2, Beat{1, 1}));
    }
    CHECK(is_compilable(score));
}

TEST_CASE("views keep the marks of the Score end they contain", "[score-ir][view][score-end]") {
    const auto score = make_end_marked_score();
    const auto bars = [&](std::uint32_t first, std::uint32_t end) {
        auto view = region_view(
            score, ScoreId{2}, ScoreRegion{{first, Beat::zero()}, {end, Beat::zero()}, {}});
        REQUIRE(view);
        CHECK(is_compilable(*view));
        return placed_marks(*view);
    };
    CHECK(bars(1, 3) == placed_marks(score));
    // The pedal stays down past a cut and is taken again after one.
    CHECK(bars(1, 2) == std::vector<PlacedMark>{{12, 1, Beat{1, 2}, 1, 1}});
    const auto tail = bars(2, 3);
    REQUIRE(tail.size() == 3);
    CHECK(std::get<2>(tail[0]) == Beat::zero());
    CHECK(tail[1] == PlacedMark{22, 1, Beat{1, 1}, 0, 0});
    CHECK(tail[2] == PlacedMark{23, 1, Beat{1, 1}, 1, 1});

    const auto extracted = part_extract(score, ScoreId{2}, PartId{100}, 1);
    REQUIRE(extracted);
    CHECK(placed_marks(*extracted) == placed_marks(score));
    CHECK(is_compilable(*extracted));
    CHECK(placed_marks(harmonic_skeleton(score, ScoreId{2})) == placed_marks(score));
    // Reductions carry no Directions.
    for (const auto& reduced :
         {piano_reduction(score, ScoreId{2}), short_score(score, ScoreId{2})}) {
        REQUIRE(reduced);
        CHECK(placed_marks(*reduced).empty());
        CHECK(is_compilable(*reduced));
    }
}

namespace {

/// Four bars for two staves. At the barline after bar 2 an ottava, the pedal
/// and its PartDirective, a hairpin and another directive all end, two closing
/// barlines stand, and a repeat and a text open bar 3. Notes fill every bar, tied
/// within bar 2 and across that barline.
Score make_barline_marked_score() {
    auto score = make_valid_score(4);
    auto& part = score.parts[0];
    part.definition.staff_count = 2;
    part.definition.staff_clefs = {Clef::Treble, Clef::Bass};
    const auto note = [](std::uint64_t id, Beat offset, bool tied) {
        NoteGroup group;
        group.duration = Beat{1, 2};
        group.notes = {Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}};
        group.notes[0].tie_forward = tied;
        return Event{EventId{id}, offset, group};
    };
    const auto mark = [](std::uint64_t id, Beat offset, DirectionType type) {
        ScoreDirection direction;
        direction.type = type;
        if (type == DirectionType::OttavaStart) direction.ottava_shift = 12;
        if (type == DirectionType::Text) direction.text = "next";
        return Event{EventId{id}, offset, direction};
    };
    for (auto& measure : part.measures) {
        const std::uint64_t base = measure.bar_number * 1000;
        const bool tied = measure.bar_number == 2;
        measure.voices[0].events = {note(base + 1, Beat::zero(), tied),
                                    note(base + 2, Beat{1, 2}, tied)};
        Voice lower{1, {Event{EventId{base + 3}, Beat::zero(), RestEvent{Beat{1, 1}, true}}}, {}};
        lower.staff_index = 1;
        measure.voices.push_back(lower);
    }
    using enum DirectionType;
    auto& upper = part.measures[1].voices[0].events;
    upper.insert(upper.begin(), mark(11, Beat::zero(), OttavaStart));
    auto& pedalled = part.measures[0].voices[1].events;
    pedalled.push_back(mark(12, Beat{1, 2}, PedalDown));
    auto& next = part.measures[2].voices[0].events;
    next.insert(next.begin(),
                {mark(21, Beat::zero(), OttavaEnd),
                 mark(22, Beat::zero(), DoubleBarline),
                 mark(23, Beat::zero(), RepeatEnd),
                 mark(24, Beat::zero(), RepeatStart),
                 mark(25, Beat::zero(), Text)});
    auto& released = part.measures[2].voices[1].events;
    released.insert(released.begin(), mark(26, Beat::zero(), PedalUp));
    const ScoreTime cut{3, Beat::zero()};
    part.part_directives = {PartDirective{{1, Beat{1, 2}}, cut, DirectiveType::SustainingPedal, 0},
                            PartDirective{{2, Beat::zero()}, cut, DirectiveType::UnaCorda, 0}};
    part.hairpins = {Hairpin{{2, Beat::zero()}, cut, HairpinType::Crescendo, DynamicLevel::ff},
                     Hairpin{cut, {4, Beat::zero()}, HairpinType::Diminuendo, DynamicLevel::p}};
    return score;
}

} // namespace

TEST_CASE("a view keeps what closes its last bar and leaves out what closed the bar before it",
          "[score-ir][view][score-end]") {
    const auto score = make_barline_marked_score();
    REQUIRE(is_compilable(score));
    const auto bars = [&](std::uint32_t first, ScoreTime end) {
        auto view = region_view(score, ScoreId{2}, ScoreRegion{{first, Beat::zero()}, end, {}});
        REQUIRE(view);
        CHECK(is_compilable(*view));
        return *view;
    };
    const auto tied = [](const Score& view, std::size_t bar) {
        std::vector<bool> result;
        for (const auto& event : view.parts[0].measures[bar - 1].voices[0].events)
            if (const auto* group = event.as_note_group())
                result.push_back(group->notes[0].tie_forward);
        return result;
    };

    SECTION("the cut follows the bar, wherever in it the region ends") {
        const auto end = GENERATE(ScoreTime{3, Beat::zero()}, ScoreTime{2, Beat{1, 8}});
        const auto view = bars(1, end);
        CHECK(placed_marks(view) == std::vector<PlacedMark>{{12, 1, Beat{1, 2}, 1, 1},
                                                            {11, 2, Beat::zero(), 0, 0},
                                                            {21, 2, Beat{1, 1}, 0, 0},
                                                            {22, 2, Beat{1, 1}, 0, 0},
                                                            {23, 2, Beat{1, 1}, 0, 0},
                                                            {26, 2, Beat{1, 1}, 1, 1}});
        CHECK(tied(view, 2) == std::vector<bool>{true, false});
        const auto& part = view.parts[0];
        REQUIRE(part.hairpins.size() == 1);
        CHECK(part.hairpins[0].end == ScoreTime{3, Beat::zero()});
        CHECK(part.hairpins[0].target == DynamicLevel::ff);
        REQUIRE(part.part_directives.size() == 2);
        CHECK(part.part_directives[0].end == ScoreTime{3, Beat::zero()});
        CHECK(part.part_directives[1].end == ScoreTime{3, Beat::zero()});
        const auto midi = compile_to_midi(view, 480);
        REQUIRE(midi);
        CHECK(midi->midi.control_changes.back().tick == 3840);
        CHECK(midi->midi.control_changes.back().value == 0);
    }
    SECTION("a pedal taken before the view is taken again and released at its end") {
        const auto marks = placed_marks(bars(2, {3, Beat::zero()}));
        REQUIRE(marks.size() == 6);
        for (const auto& measure : score.parts[0].measures)
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events)
                    CHECK(event.id.value != std::get<0>(marks[0]));
        CHECK(std::get<1>(marks[0]) == 1);
        CHECK(std::get<2>(marks[0]) == Beat::zero());
        CHECK(marks[1] == PlacedMark{11, 1, Beat::zero(), 0, 0});
        CHECK(marks[2] == PlacedMark{21, 1, Beat{1, 1}, 0, 0});
        CHECK(marks[5] == PlacedMark{26, 1, Beat{1, 1}, 1, 1});
    }
    SECTION("pedal Directions and directives are cut alike") {
        const std::uint32_t first = GENERATE(1U, 2U);
        const std::uint32_t end = GENERATE(3U, 4U, 5U);
        const auto view = bars(first, {end, Beat::zero()});
        const auto& directives = view.parts[0].part_directives;
        REQUIRE(directives.size() == 2);
        CHECK(directives[0].start ==
              (first == 1 ? ScoreTime{1, Beat{1, 2}} : ScoreTime{1, Beat::zero()}));
        CHECK(directives[0].end == ScoreTime{4 - first, Beat::zero()});
    }
    SECTION("a view after one pedal keeps the next") {
        auto two = score;
        auto& part = two.parts[0];
        ScoreDirection pedal;
        pedal.type = DirectionType::PedalDown;
        auto& voice = part.measures[2].voices[1].events;
        voice.push_back(Event{EventId{31}, Beat{1, 4}, pedal});
        pedal.type = DirectionType::PedalUp;
        voice.push_back(Event{EventId{32}, Beat{1, 2}, pedal});
        if (GENERATE(false, true)) { // The first pedal ends before the barline.
            auto release = voice.front();
            voice.erase(voice.begin());
            release.offset = Beat{1, 2};
            part.measures[1].voices[1].events.push_back(release);
            part.part_directives[0].end = ScoreTime{2, Beat{1, 2}};
        }
        part.part_directives.push_back(
            PartDirective{{3, Beat{1, 4}}, {3, Beat{1, 2}}, DirectiveType::SustainingPedal, 0});
        REQUIRE(is_compilable(two));
        const auto view =
            region_view(two, ScoreId{2}, ScoreRegion{{3, Beat::zero()}, {4, Beat::zero()}, {}});
        REQUIRE(view);
        CHECK(is_compilable(*view));
        REQUIRE(view->parts[0].part_directives.size() == 1);
        CHECK(view->parts[0].part_directives[0].start == ScoreTime{1, Beat{1, 4}});
    }
    SECTION("the next view starts with what opens its first bar") {
        const auto view = bars(3, {5, Beat::zero()});
        CHECK(placed_marks(view) ==
              std::vector<PlacedMark>{{24, 1, Beat::zero(), 0, 0}, {25, 1, Beat::zero(), 0, 0}});
        REQUIRE(view.parts[0].hairpins.size() == 1);
        CHECK(view.parts[0].hairpins[0].start == SCORE_START);
        CHECK(view.parts[0].part_directives.empty());
    }
    SECTION("a cut elsewhere still drops the ottava that crosses it") {
        CHECK(placed_marks(bars(1, {2, Beat::zero()})) ==
              std::vector<PlacedMark>{{12, 1, Beat{1, 2}, 1, 1}});
        const auto across = placed_marks(bars(2, {4, Beat::zero()}));
        CHECK(std::ranges::count(
                  across, 21U, [](const PlacedMark& mark) { return std::get<0>(mark); }) == 1);
    }
}

TEST_CASE("a view places closing Directions by Voice, Staff and local length",
          "[score-ir][view][score-end]") {
    auto score = make_barline_marked_score();
    auto& part = score.parts[0];
    const auto view_of_two = [&] {
        REQUIRE(is_compilable(score));
        auto view = region_view(
            score, ScoreId{2}, ScoreRegion{SCORE_START, ScoreTime{3, Beat::zero()}, {}});
        REQUIRE(view);
        CHECK(is_compilable(*view));
        return placed_marks(*view);
    };
    SECTION("the pedal release moves to a Voice that is there") {
        part.measures[1].voices.pop_back();
        CHECK(view_of_two().back() == PlacedMark{26, 2, Beat{1, 1}, 0, 0});
    }
    SECTION("an ottava whose Staff has no Voice there cannot end and goes") {
        for (const std::size_t bar : {0U, 1U, 2U})
            part.measures[bar].voices[0].staff_index = 1;
        part.measures[0].voices[0].events.insert(part.measures[0].voices[0].events.begin(),
                                                 part.measures[1].voices[0].events.front());
        auto& second = part.measures[1].voices;
        second[0].events.erase(second[0].events.begin());
        second[0].staff_index = 0;
        second.pop_back();
        const auto marks = view_of_two();
        CHECK(marks.size() == 4);
        CHECK(std::ranges::none_of(marks, [](const PlacedMark& mark) {
            return std::get<0>(mark) == 11 || std::get<0>(mark) == 21;
        }));
    }
    SECTION("the end is that of the bar's own metre") {
        part.measures[1].local_time = make_time_signature(5, 4).value();
        for (auto& voice : part.measures[1].voices)
            voice.events.push_back(
                Event{EventId{90U + voice.voice_index}, Beat{1, 1}, RestEvent{Beat{1, 4}, true}});
        std::get<NoteGroup>(part.measures[1].voices[0].events[2].payload).notes[0].tie_forward =
            false;
        const auto marks = view_of_two();
        CHECK(std::get<2>(marks.back()) == Beat{5, 4});
    }
}

TEST_CASE("a view of bar 1 keeps a closing barline stored before the first note",
          "[score-ir][view][score-end]") {
    auto score = make_valid_score(2);
    ScoreDirection barline;
    barline.type = DirectionType::DoubleBarline;
    auto& events = score.parts[0].measures[0].voices[0].events;
    events.insert(events.begin(), Event{EventId{9}, Beat::zero(), barline});
    const auto view =
        region_view(score, ScoreId{2}, ScoreRegion{SCORE_START, ScoreTime{2, Beat::zero()}, {}});
    REQUIRE(view);
    CHECK(placed_marks(*view) == std::vector<PlacedMark>{{9, 1, Beat::zero(), 0, 0}});
}

TEST_CASE("region edits keep a closing Direction at their start",
          "[score-ir][mutation][score-end]") {
    auto score = make_barline_marked_score();
    const ScoreTime barline{3, Beat::zero()};
    SECTION("deleting the bars before it keeps its barlines") {
        REQUIRE(delete_region(score, ScoreRegion{SCORE_START, barline, {}}));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{22, 3, Beat::zero(), 0, 0},
                                                             {23, 3, Beat::zero(), 0, 0},
                                                             {24, 3, Beat::zero(), 0, 0},
                                                             {25, 3, Beat::zero(), 0, 0}});
    }
    SECTION("deleting the bars after it keeps what closes the bars before it") {
        const auto before = score;
        UndoStack stack;
        REQUIRE(delete_region(score, ScoreRegion{barline, {5, Beat::zero()}, {}}, &stack));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{12, 1, Beat{1, 2}, 1, 1},
                                                             {11, 2, Beat::zero(), 0, 0},
                                                             {21, 3, Beat::zero(), 0, 0},
                                                             {22, 3, Beat::zero(), 0, 0},
                                                             {23, 3, Beat::zero(), 0, 0},
                                                             {26, 3, Beat::zero(), 1, 1}});
        CHECK(score.parts[0].part_directives.size() == 2);
        CHECK(is_compilable(score));
        check_undo(score, stack, before);
    }
    SECTION("so does a region that starts within a bar") {
        const ScoreTime middle{3, Beat{1, 2}};
        auto& lower = score.parts[0].measures[2].voices[1].events;
        auto release = lower.front();
        lower.erase(lower.begin());
        release.offset = middle.beat;
        lower.push_back(release);
        score.parts[0].part_directives[0].end = middle;
        REQUIRE(is_compilable(score));
        const auto before = placed_marks(score);
        auto earlier = score;
        REQUIRE(delete_region(score, ScoreRegion{middle, {5, Beat::zero()}, {}}));
        CHECK(placed_marks(score) == before);
        CHECK(score.parts[0].part_directives.size() == 2);
        // A pedal that is still down at the start crosses it.
        REQUIRE(delete_region(earlier, ScoreRegion{{3, Beat{1, 4}}, {5, Beat::zero()}, {}}));
        CHECK(std::ranges::none_of(placed_marks(earlier), [](const PlacedMark& mark) {
            return std::get<0>(mark) == 12 || std::get<0>(mark) == 26;
        }));
        CHECK(earlier.parts[0].part_directives.size() == 1);
        CHECK(is_compilable(earlier));
    }
    SECTION("nothing comes before the first bar") {
        ScoreDirection closing;
        closing.type = DirectionType::DoubleBarline;
        auto& first = score.parts[0].measures[0].voices[0].events;
        first.insert(first.begin(), Event{EventId{31}, Beat::zero(), closing});
        REQUIRE(delete_region(score, ScoreRegion{SCORE_START, {2, Beat::zero()}, {}}));
        CHECK(std::get<0>(placed_marks(score).front()) == 11);
    }
    SECTION("a copy carries notes alone and clears the tie that leaves it") {
        const auto before = placed_marks(score);
        REQUIRE(delete_region(score, ScoreRegion{{4, Beat::zero()}, {5, Beat::zero()}, {}}));
        REQUIRE(copy_region(score, ScoreRegion{{2, Beat::zero()}, barline, {}}, {4, Beat::zero()}));
        CHECK(placed_marks(score) == before);
        const auto& copied = score.parts[0].measures[3].voices[0].events;
        REQUIRE(copied.size() == 2);
        CHECK(copied[0].as_note_group()->notes[0].tie_forward);
        CHECK_FALSE(copied[1].as_note_group()->notes[0].tie_forward);
    }
    CHECK(is_compilable(score));
}

TEST_CASE("deleted bars leave the marks that close the music before them",
          "[score-ir][mutation][score-end]") {
    auto score = make_barline_marked_score();
    // An edit replaces the document, so its Part is looked up each time.
    const auto part = [&]() -> Part& { return score.parts[0]; };
    const auto direction = [](std::uint64_t id, Beat offset, DirectionType type) {
        ScoreDirection mark;
        mark.type = type;
        if (type == DirectionType::OttavaStart) mark.ottava_shift = 12;
        return Event{EventId{id}, offset, mark};
    };
    const std::vector<PlacedMark> opened{{12, 1, Beat{1, 2}, 1, 1}, {11, 2, Beat::zero(), 0, 0}};
    const auto with = [&](std::vector<PlacedMark> marks) {
        marks.insert(marks.begin(), opened.begin(), opened.end());
        return marks;
    };
    const auto rejected = [&](const Score& source) {
        REQUIRE(is_compilable(source));
        auto edited = source;
        UndoStack stack;
        const auto result = delete_measures(edited, 3, 1, &stack);
        CHECK(stack.undo_entries.empty());
        CHECK(score_to_json(edited) == score_to_json(source));
        return !result && result.error() == ErrorCode::InvalidMutation;
    };
    UndoStack stack;

    SECTION("at the start of the bar that follows, ahead of what stands there") {
        auto& next = part().measures[3].voices[0].events;
        next.insert(next.begin(), direction(41, Beat::zero(), DirectionType::DoubleBarline));
        next.insert(next.begin() + 1, direction(42, Beat::zero(), DirectionType::RepeatStart));
        REQUIRE(is_compilable(score));
        const auto before = score;
        REQUIRE(delete_measures(score, 3, 1, &stack));
        CHECK(placed_marks(score) == with({{21, 3, Beat::zero(), 0, 0},
                                           {22, 3, Beat::zero(), 0, 0},
                                           {23, 3, Beat::zero(), 0, 0},
                                           {41, 3, Beat::zero(), 0, 0},
                                           {42, 3, Beat::zero(), 0, 0},
                                           {26, 3, Beat::zero(), 1, 1}}));
        const auto& events = part().measures[2].voices[0].events;
        REQUIRE(events.size() == 7);
        CHECK(events[5].id == EventId{4001});
        REQUIRE(part().part_directives.size() == 2);
        CHECK(part().part_directives[0].end == ScoreTime{3, Beat::zero()});
        CHECK(is_compilable(score));
        // The pedal still lifts after two bars of 4/4.
        const auto midi = compile_to_midi(score, 480);
        REQUIRE(midi);
        std::vector<std::pair<std::int64_t, int>> damper;
        for (const auto& change : midi->midi.control_changes)
            if (change.controller == 64) damper.emplace_back(change.tick, change.value);
        CHECK(damper == std::vector<std::pair<std::int64_t, int>>{{960, 127}, {3840, 0}});
        check_undo(score, stack, before);
    }
    SECTION("or at the Score end, ahead of the marks there") {
        const std::uint32_t kept = GENERATE(2U, 1U);
        // With bar 2 gone too, the pedal alone still began in a bar that stays.
        part().measures[3].voices[0].events.push_back(
            direction(51, Beat{1, 1}, DirectionType::FinalBarline));
        if (kept == 1) {
            auto& second = part().measures[1].voices[1].events;
            auto& third = part().measures[2].voices[1].events;
            second.insert(second.begin(), third.front());
            third.erase(third.begin());
            part().part_directives[0].end = ScoreTime{2, Beat::zero()};
        }
        REQUIRE(is_compilable(score));
        const auto before = score;
        REQUIRE(delete_measures(score, kept + 1, 4 - kept, &stack));
        if (kept == 2)
            CHECK(placed_marks(score) == with({{21, 2, Beat{1, 1}, 0, 0},
                                               {22, 2, Beat{1, 1}, 0, 0},
                                               {23, 2, Beat{1, 1}, 0, 0},
                                               {51, 2, Beat{1, 1}, 0, 0},
                                               {26, 2, Beat{1, 1}, 1, 1}}));
        else
            CHECK(placed_marks(score) == std::vector<PlacedMark>{{51, 1, Beat{1, 1}, 0, 0},
                                                                 {12, 1, Beat{1, 2}, 1, 1},
                                                                 {26, 1, Beat{1, 1}, 1, 1}});
        REQUIRE(!part().part_directives.empty());
        CHECK(part().part_directives[0].end == ScoreTime{kept + 1, Beat::zero()});
        CHECK(is_compilable(score));
        check_undo(score, stack, before);
    }
    SECTION("a pedal within the deleted bars goes, and one across their start") {
        auto& lower = part().measures[2].voices[1].events;
        auto& next = part().measures[3].voices[1].events;
        lower.push_back(direction(61, Beat{1, 4}, DirectionType::PedalDown));
        next.insert(next.begin(), direction(62, Beat::zero(), DirectionType::PedalUp));
        part().part_directives.push_back(
            PartDirective{{3, Beat{1, 4}}, {4, Beat::zero()}, DirectiveType::SustainingPedal, 0});
        REQUIRE(is_compilable(score));
        REQUIRE(delete_measures(score, 3, 1));
        CHECK(placed_marks(score) == with({{21, 3, Beat::zero(), 0, 0},
                                           {22, 3, Beat::zero(), 0, 0},
                                           {23, 3, Beat::zero(), 0, 0},
                                           {26, 3, Beat::zero(), 1, 1}}));
        CHECK(part().part_directives.size() == 2);
        CHECK(is_compilable(score));
        REQUIRE(delete_measures(score, 2, 1));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{12, 1, Beat{1, 2}, 1, 1},
                                                             {22, 2, Beat::zero(), 0, 0},
                                                             {23, 2, Beat::zero(), 0, 0},
                                                             {26, 2, Beat::zero(), 1, 1}});
        CHECK(is_compilable(score));
    }
    SECTION("in a Voice that is there") {
        part().measures[3].voices.pop_back();
        SECTION("on another Staff for a pedal") {
            REQUIRE(delete_measures(score, 3, 1));
            CHECK(placed_marks(score) == with({{21, 3, Beat::zero(), 0, 0},
                                               {22, 3, Beat::zero(), 0, 0},
                                               {23, 3, Beat::zero(), 0, 0},
                                               {26, 3, Beat::zero(), 0, 0}}));
            CHECK(is_compilable(score));
        }
        SECTION("on its own Staff for an ottava") {
            part().measures[3].voices[0].voice_index = 7;
            REQUIRE(delete_measures(score, 3, 1));
            CHECK(placed_marks(score).at(2) == PlacedMark{21, 3, Beat::zero(), 7, 0});
            CHECK(is_compilable(score));
        }
        SECTION("even if its Voice is there on another Staff") {
            auto& voices = part().measures[3].voices;
            auto other = voices[0];
            voices[0].staff_index = 1;
            other.voice_index = 1;
            for (auto& event : other.events)
                event.id.value += 900;
            voices.push_back(other);
            REQUIRE(is_compilable(score));
            REQUIRE(delete_measures(score, 3, 1));
            CHECK(std::ranges::count(placed_marks(score), PlacedMark{21, 3, Beat::zero(), 1, 0}) ==
                  1);
            CHECK(is_compilable(score));
        }
        SECTION("or not at all without its Staff") {
            part().measures[3].voices[0].staff_index = 1;
            CHECK(rejected(score));
        }
    }
    SECTION("no two ottavas or pedals meet at one time") {
        auto& next = part().measures[3].voices[0].events;
        const bool ottava = GENERATE(true, false);
        const auto [starts, ends] =
            ottava ? std::pair{DirectionType::OttavaStart, DirectionType::OttavaEnd}
                   : std::pair{DirectionType::PedalDown, DirectionType::PedalUp};
        next.insert(next.begin(), direction(71, Beat::zero(), starts));
        next.push_back(direction(72, Beat{1, 2}, ends));
        part().part_directives.erase(part().part_directives.begin());
        CHECK(rejected(score));
    }
    SECTION("nothing comes before the first bar") {
        auto& events = part().measures[0].voices[0].events;
        events.insert(events.begin(), direction(81, Beat::zero(), DirectionType::DoubleBarline));
        REQUIRE(delete_measures(score, 1, 1));
        CHECK(std::get<0>(placed_marks(score).front()) == 11);
        CHECK(is_compilable(score));
    }
}

TEST_CASE("marks at the Score end survive the document encoding",
          "[score-ir][serialization][score-end]") {
    const auto score = make_end_marked_score();
    const auto decoded = score_from_json(score_to_json(score));
    REQUIRE(decoded);
    CHECK(placed_marks(*decoded) == placed_marks(score));
    CHECK(is_compilable(*decoded));
}

// =============================================================================
// Dynamics of what a view or deletion keeps
// =============================================================================

namespace {

/// One Part of 4/4 bars with two half notes to a bar and no dynamic of their own.
Score make_plain_notes(std::uint32_t bars) {
    auto score = make_valid_score(bars);
    for (auto& measure : score.parts[0].measures) {
        measure.voices[0].events.clear();
        for (std::int64_t half = 0; half < 2; ++half) {
            NoteGroup group;
            group.duration = Beat{1, 2};
            group.notes = {Note{SpelledPitch{0, 0, 4}, VelocityValue{}}};
            measure.voices[0].events.push_back(
                Event{EventId{measure.bar_number * 10U + static_cast<std::uint64_t>(half)},
                      Beat{half, 2},
                      group});
        }
    }
    return score;
}

Note& note_at(Score& score, std::uint32_t bar, std::size_t half = 0) {
    return std::get<NoteGroup>(score.parts[0].measures[bar - 1].voices[0].events[half].payload)
        .notes[0];
}

std::vector<int> velocities(const Score& score) {
    const auto midi = compile_to_midi(score, 480);
    REQUIRE(midi);
    std::vector<int> result;
    for (const auto& note : midi->midi.notes)
        result.push_back(note.velocity);
    return result;
}

Score bars_of(const Score& score, std::uint32_t first, std::uint32_t last) {
    REQUIRE(is_compilable(score));
    auto view = region_view(
        score, ScoreId{2}, ScoreRegion{{first, Beat::zero()}, {last + 1, Beat::zero()}, {}});
    REQUIRE(view);
    CHECK(is_compilable(*view));
    return *view;
}

} // namespace

TEST_CASE("a view keeps the velocity of notes whose dynamic was stated before it",
          "[score-ir][view][dynamics]") {
    auto score = make_plain_notes(4);
    CHECK(content_of(bars_of(score, 3, 4)).find("\"value\":88") == std::string::npos);
    if (GENERATE(true, false))
        note_at(score, 1).dynamic = DynamicLevel::p;
    else
        note_at(score, 1).velocity.written = DynamicLevel::p;
    note_at(score, 3).velocity.value = 70;
    note_at(score, 4).dynamic = DynamicLevel::ff;
    // p is 56 and ff is 116; a numeric attack does not change the dynamic.
    CHECK(velocities(score) == std::vector<int>{56, 56, 56, 56, 70, 56, 116, 116});
    auto view = bars_of(score, 2, 4);
    CHECK(velocities(view) == std::vector<int>{56, 56, 70, 56, 116, 116});
    // The page gains no marking, and what follows a marking still depends on it.
    CHECK_FALSE(note_at(view, 1).dynamic);
    CHECK_FALSE(note_at(view, 1).velocity.written);
    CHECK(note_at(view, 3, 1).velocity.value == 0);
}

TEST_CASE("a hairpin that a view cuts stops and starts at the nearest level",
          "[score-ir][view][dynamics]") {
    // p (56) to ff (116) over eight half notes rises 7.5 at each.
    auto score = make_plain_notes(5);
    note_at(score, 1).dynamic = DynamicLevel::p;
    score.parts[0].hairpins = {
        Hairpin{SCORE_START, {5, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ff}};
    REQUIRE(velocities(score) == std::vector<int>{56, 64, 71, 79, 86, 94, 101, 109, 116, 116});

    SECTION("at its end") {
        // It has reached 86 after two bars; mf is 88.
        auto view = bars_of(score, 1, 2);
        CHECK(view.parts[0].hairpins[0].target == DynamicLevel::mf);
        CHECK(velocities(view) == std::vector<int>{56, 64, 72, 80});
    }
    SECTION("at its start, which a note states") {
        // It has reached 71 after one bar; mp is 72.
        auto view = bars_of(score, 2, 5);
        const auto& hairpin = view.parts[0].hairpins[0];
        CHECK(hairpin.start == SCORE_START);
        CHECK(hairpin.target == DynamicLevel::ff);
        CHECK(note_at(view, 1).dynamic == DynamicLevel::mp);
        CHECK(velocities(view) == std::vector<int>{72, 79, 87, 94, 101, 109, 116, 116});
        CHECK_FALSE(note_at(view, 4).dynamic);
    }
    SECTION("unless a view already starts there") {
        // 86 is nearest to mf, which an unmarked Part has.
        auto view = bars_of(score, 3, 4);
        CHECK_FALSE(note_at(view, 1).dynamic);
        CHECK(velocities(view) == std::vector<int>{88, 95, 102, 109});
    }
    SECTION("at the first note, when a rest opens the view") {
        score.parts[0].measures[1].voices[0].events[0].payload = RestEvent{Beat{1, 2}, true};
        auto view = bars_of(score, 2, 4);
        CHECK(view.parts[0].hairpins[0].start == ScoreTime{1, Beat{1, 2}});
        // It has reached 78.5; mp is 72 and mf is 88.
        CHECK(note_at(view, 1, 1).dynamic == DynamicLevel::mp);
        CHECK(velocities(view) == std::vector<int>{72, 81, 90, 98, 107});
    }
    SECTION("at the first note of any Voice") {
        auto& measure = score.parts[0].measures[1];
        measure.voices.push_back(measure.voices[0]);
        measure.voices[1].voice_index = 1;
        for (auto& event : measure.voices[1].events)
            event.id.value += 900;
        measure.voices[0].events[0].payload = RestEvent{Beat{1, 2}, true};
        auto view = bars_of(score, 2, 4);
        CHECK(view.parts[0].hairpins[0].start == SCORE_START);
        CHECK(std::get<NoteGroup>(view.parts[0].measures[0].voices[1].events[0].payload)
                  .notes[0]
                  .dynamic == DynamicLevel::mp);
        CHECK_FALSE(note_at(view, 1, 1).dynamic);
    }
    SECTION("but a dynamic that the source states there stands") {
        const std::size_t marked = GENERATE(0U, 1U);
        auto& group = std::get<NoteGroup>(score.parts[0].measures[1].voices[0].events[0].payload);
        group.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{}});
        group.notes[marked].dynamic = DynamicLevel::f;
        auto view = bars_of(score, 2, 4);
        CHECK(std::get<NoteGroup>(view.parts[0].measures[0].voices[0].events[0].payload)
                  .notes[1 - marked]
                  .dynamic == std::nullopt);
        CHECK(velocities(view).front() == 104);
    }
}

TEST_CASE("a view states the target that a cut hairpin implied", "[score-ir][view][dynamics]") {
    auto score = make_plain_notes(4);
    note_at(score, 1).dynamic = DynamicLevel::p;
    auto& hairpin = score.parts[0].hairpins.emplace_back(
        Hairpin{SCORE_START, {5, Beat::zero()}, HairpinType::Crescendo, std::nullopt});
    SECTION("rising from p to mp") {
        // One step is 16, so bar 4 opens at 68: mp is nearest, and mp is still the end.
        auto view = bars_of(score, 4, 4);
        CHECK(note_at(view, 1).dynamic == DynamicLevel::mp);
        CHECK(view.parts[0].hairpins[0].target == DynamicLevel::mp);
    }
    SECTION("falling from p to pp") {
        hairpin.type = HairpinType::Diminuendo;
        // Bar 2 opens at 52, bar 3 at 48, midway: the softer of two equal levels.
        CHECK(bars_of(score, 1, 2).parts[0].hairpins[0].target == DynamicLevel::pp);
        CHECK(bars_of(score, 1, 1).parts[0].hairpins[0].target == DynamicLevel::p);
    }
    SECTION("a whole hairpin leaves it implied") {
        hairpin.start = {3, Beat::zero()};
        auto view = bars_of(score, 2, 4);
        CHECK_FALSE(view.parts[0].hairpins[0].target);
        CHECK(note_at(view, 2).dynamic == DynamicLevel::p);
        CHECK(velocities(view) == std::vector<int>{56, 56, 56, 60, 64, 68});
    }
}

TEST_CASE("an implied target is one step away and stays on the ladder",
          "[score-ir][midi][dynamics]") {
    const auto over_a_bar = [](DynamicLevel level, HairpinType type) {
        auto score = make_plain_notes(1);
        note_at(score, 1).dynamic = level;
        score.parts[0].hairpins = {Hairpin{SCORE_START, {2, Beat::zero()}, type, std::nullopt}};
        return velocities(score);
    };
    using Pair = std::vector<int>;
    CHECK(over_a_bar(DynamicLevel::fff, HairpinType::Crescendo) == Pair{123, 125});
    CHECK(over_a_bar(DynamicLevel::ffff, HairpinType::Crescendo) == Pair{127, 127});
    CHECK(over_a_bar(DynamicLevel::ppp, HairpinType::Diminuendo) == Pair{24, 18});
    CHECK(over_a_bar(DynamicLevel::pppp, HairpinType::Diminuendo) == Pair{12, 12});
}

TEST_CASE("each hairpin of a view starts from its own level", "[score-ir][view][dynamics]") {
    auto score = make_plain_notes(6);
    const bool marked = GENERATE(true, false);
    if (marked) note_at(score, 1).dynamic = DynamicLevel::p;
    // Stored out of order. The second starts from p, or from an unmarked mf, and not from
    // what the first states.
    score.parts[0].hairpins = {
        Hairpin{{5, Beat::zero()}, {6, Beat::zero()}, HairpinType::Diminuendo, DynamicLevel::ppp},
        Hairpin{SCORE_START, {4, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ffff}};
    const auto source = velocities(score);
    const auto view = velocities(bars_of(score, 3, 6));
    REQUIRE(view.size() == 8);
    // Two thirds of the way to 127 it has reached 103.3 from 56, or 114 from 88: f or ff.
    CHECK(view[0] == (marked ? 104 : 116));
    for (std::size_t i = 2; i < view.size(); ++i)
        CHECK(view[i] == source[i + 4]);
}

TEST_CASE("deleted bars leave a hairpin before them at the level it reached",
          "[score-ir][mutation][dynamics]") {
    auto score = make_plain_notes(6);
    note_at(score, 1).dynamic = DynamicLevel::p;
    score.parts[0].hairpins.push_back(
        Hairpin{SCORE_START, {5, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ff});
    const auto hairpin = [&]() -> Hairpin& { return score.parts[0].hairpins.at(0); };
    SECTION("when it ends within them") {
        const std::uint32_t count = GENERATE(2U, 3U, 4U);
        const auto before = score;
        UndoStack stack;
        REQUIRE(delete_measures(score, 3, count, &stack));
        CHECK(hairpin().target == DynamicLevel::mf);
        CHECK(hairpin().end == ScoreTime{3, Beat::zero()});
        auto kept = velocities(score);
        kept.resize(4);
        CHECK(kept == std::vector<int>{56, 64, 72, 80});
        CHECK(is_compilable(score));
        check_undo(score, stack, before);
    }
    SECTION("but not when it goes on after them") {
        REQUIRE(delete_measures(score, 2, 2));
        CHECK(hairpin().target == DynamicLevel::ff);
        CHECK(hairpin().end == ScoreTime{3, Beat::zero()});
    }
    SECTION("nor when it ended before them") {
        REQUIRE(delete_measures(score, 5, 1));
        CHECK(hairpin().target == DynamicLevel::ff);
    }
    SECTION("nor when it starts in them") {
        hairpin().start = {3, Beat::zero()};
        REQUIRE(delete_measures(score, 3, 1));
        CHECK(hairpin().target == DynamicLevel::ff);
        CHECK(hairpin().start == ScoreTime{3, Beat::zero()});
        CHECK_FALSE(note_at(score, 3).dynamic);
    }
}

TEST_CASE("retained notes keep their velocities, within half a dynamic step in a cut hairpin",
          "[score-ir][view][mutation][dynamics][property]") {
    std::mt19937 rng{20261223};
    const auto below = [&](std::size_t bound) { return static_cast<std::size_t>(rng() % bound); };
    using Heard = std::tuple<std::uint64_t, std::int64_t, int, int>;
    // Part, onset in 480ths of a quarter, pitch, velocity.
    const auto heard = [](const Score& score, std::int64_t from, std::int64_t until) {
        const auto midi = compile_to_midi(score, 480);
        REQUIRE(midi);
        std::vector<Heard> result;
        for (const auto& note : midi->midi.notes)
            if (note.tick >= from && note.tick < until)
                result.emplace_back(note.part_id.value, note.tick - from, note.note, note.velocity);
        std::ranges::sort(result);
        return result;
    };
    // Bars 1 to 3 are 4/4 and the rest 3/4.
    const auto tick_of = [](ScoreTime time) {
        const std::int64_t whole = std::min(time.bar - 1, 3U);
        return whole * 1920 + (time.bar - 1 - whole) * 1440 +
               time.beat.numerator() * 1920 / time.beat.denominator();
    };
    int worst = 0;
    int in_cut_hairpins = 0;
    for (int trial = 0; trial < 1500; ++trial) {
        auto score = make_varied_score(rng, false);
        std::uint64_t id = 90000;
        for (auto& part : score.parts) {
            for (auto& measure : part.measures) {
                auto second = measure.voices[0];
                second.voice_index = 1;
                second.beam_groups.clear();
                for (auto& event : second.events)
                    event.id = EventId{++id};
                measure.voices.push_back(second);
            }
            for (std::uint32_t bar = 1 + static_cast<std::uint32_t>(below(3)); bar <= 6;) {
                const std::uint32_t end = bar + 1 + static_cast<std::uint32_t>(below(7 - bar));
                const ScoreTime start{bar, Beat{static_cast<std::int64_t>(below(5)), 8}};
                Hairpin hairpin{start,
                                {end, Beat::zero()},
                                below(2) == 0 ? HairpinType::Crescendo : HairpinType::Diminuendo,
                                std::nullopt};
                if (below(3) != 0) hairpin.target = static_cast<DynamicLevel>(below(14));
                part.hairpins.push_back(hairpin);
                bar = end + static_cast<std::uint32_t>(below(2));
            }
            for (auto& measure : part.measures)
                for (auto& voice : measure.voices)
                    for (auto& event : voice.events) {
                        auto* group = std::get_if<NoteGroup>(&event.payload);
                        if (!group) continue;
                        group->beam_group.reset();
                        group->slur_start = group->slur_end = false;
                        const ScoreTime at{measure.bar_number, event.offset};
                        const bool within =
                            std::ranges::any_of(part.hairpins, [&](const Hairpin& hairpin) {
                                return hairpin.start < at && at < hairpin.end;
                            });
                        for (auto& note : group->notes) {
                            note.tie_forward = false;
                            if (below(4) != 0) note.velocity.value = 0;
                            // A dynamic inside a hairpin stands where it is cut.
                            if (within || below(12) != 0) continue;
                            const auto level = static_cast<DynamicLevel>(below(14));
                            if (below(2) == 0)
                                note.dynamic = level;
                            else
                                note.velocity.written = level;
                        }
                    }
            for (auto& measure : part.measures)
                measure.voices[0].beam_groups.clear();
        }
        REQUIRE(is_compilable(score));
        INFO("trial " << trial);

        const auto compare = [&](const Score& edited,
                                 std::int64_t from,
                                 std::int64_t until,
                                 const auto& may_differ) {
            CHECK(is_compilable(edited));
            const auto expected = heard(score, from, until);
            const auto actual = heard(edited, 0, until - from);
            REQUIRE(actual.size() == expected.size());
            for (std::size_t i = 0; i < actual.size(); ++i) {
                const auto [part, tick, pitch, velocity] = expected[i];
                const auto [part_shown, tick_shown, pitch_shown, shown] = actual[i];
                REQUIRE(std::tie(part, tick, pitch) ==
                        std::tie(part_shown, tick_shown, pitch_shown));
                const auto& hairpins = score.parts[part - 100].hairpins;
                const auto hairpin = std::ranges::find_if(hairpins, [&](const Hairpin& entry) {
                    return tick_of(entry.start) <= tick + from && tick + from < tick_of(entry.end);
                });
                if (hairpin == hairpins.end() || !may_differ(score.parts[part - 100], *hairpin)) {
                    CHECK(shown == velocity);
                } else {
                    ++in_cut_hairpins;
                    worst = std::max(worst, std::abs(shown - velocity));
                }
            }
        };

        const auto first = static_cast<std::uint32_t>(1 + below(6));
        const auto last = static_cast<std::uint32_t>(first + below(7 - first));
        const auto view = region_view(
            score, ScoreId{7}, ScoreRegion{{first, Beat::zero()}, {last + 1, Beat::zero()}, {}});
        REQUIRE(view);
        const ScoreTime origin{first, Beat::zero()};
        compare(*view,
                tick_of(origin),
                tick_of({last + 1, Beat::zero()}),
                [&](const Part& part, const Hairpin& hairpin) {
                    // A whole hairpin is exact if a note at its start can state its level.
                    const auto& voice = part.measures[hairpin.start.bar - 1].voices[0];
                    return hairpin.start < origin || hairpin.end.bar > last + 1 ||
                           query_dynamics_at(part, hairpin.start) == DynamicLevel::rfz ||
                           std::ranges::none_of(voice.events, [&](const Event& event) {
                               return event.is_note_group() && event.offset == hairpin.start.beat;
                           });
                });

        const auto bar = static_cast<std::uint32_t>(2 + below(5));
        const auto count = static_cast<std::uint32_t>(1 + below(7 - bar));
        // A hairpin over bars on both sides keeps its target and is stretched by the cut.
        const bool spans = std::ranges::any_of(score.parts, [&](const Part& part) {
            return std::ranges::any_of(part.hairpins, [&](const Hairpin& hairpin) {
                return hairpin.start.bar < bar &&
                       ScoreTime{bar + count, Beat::zero()} < hairpin.end;
            });
        });
        if (spans) continue;
        auto shortened = score;
        REQUIRE(delete_measures(shortened, bar, count));
        compare(shortened,
                0,
                tick_of({bar, Beat::zero()}),
                [&](const Part&, const Hairpin& hairpin) { return hairpin.end.bar > bar; });
    }
    // Neighbouring levels are at most 16 apart, so half a step is at most 8.
    CHECK(worst <= 8);
    CHECK(worst >= 5);
    CHECK(in_cut_hairpins > 1000);
}

// =============================================================================
// Sound that an edit or view does not name (§4.7, §8.2, §11.1)
// =============================================================================

TEST_CASE("inserted bars follow what closes the music before them",
          "[score-ir][mutation][score-end][dynamics]") {
    SECTION("a hairpin does not stretch over them") {
        // p (56) to ff (116) over four half notes rises 15 at each.
        auto score = make_plain_notes(4);
        note_at(score, 1).dynamic = DynamicLevel::p;
        auto& hairpin = score.parts[0].hairpins.emplace_back(
            Hairpin{SCORE_START, {3, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ff});
        const std::uint32_t after = GENERATE(2U, 4U);
        if (after == 4) {
            hairpin.start = {3, Beat::zero()};
            hairpin.end = {5, Beat::zero()};
        }
        const auto whole = after == 4 ? std::vector<int>{56, 56, 56, 56, 56, 71, 86, 101}
                                      : std::vector<int>{56, 71, 86, 101, 116, 116, 116, 116};
        REQUIRE(velocities(score) == whole);
        const auto end = hairpin.end;
        REQUIRE(insert_measures(score, after, 2));
        CHECK(velocities(score) == whole);
        CHECK(score.parts[0].hairpins[0].end == end);
        // One that goes on over them does: a quarter of the way at bar 2.
        REQUIRE(insert_measures(score, after - 1, 2));
        CHECK(score.parts[0].hairpins[0].end == ScoreTime{end.bar + 2, Beat::zero()});
        CHECK(velocities(score)[after == 4 ? 5 : 1] == 64);
    }
    SECTION("nor do pedals, ottavas, barlines, directives and annotations") {
        auto score = make_barline_marked_score();
        const ScoreTime barline{3, Beat::zero()};
        const auto tied = score;
        std::get<NoteGroup>(score.parts[0].measures[1].voices[0].events[2].payload)
            .notes[0]
            .tie_forward = false;
        score.orchestration_annotations = {OrchestrationAnnotation{
            PartId{100}, SCORE_START, barline, TexturalRole::Melody, {}, {}, {}, {}, {}}};
        score.section_map = {
            {SectionId{1}, "A", SCORE_START, barline, {}, std::nullopt},
            {SectionId{2}, "B", barline, ScoreTime{5, Beat::zero()}, {}, std::nullopt}};
        score.stale_harmonic_regions = {ScoreRegion{SCORE_START, barline, {}}};
        REQUIRE(is_compilable(score));
        const auto before = score;
        UndoStack stack;
        REQUIRE(insert_measures(score, 2, 2, &stack));
        CHECK(is_compilable(score));
        CHECK(placed_marks(score) == std::vector<PlacedMark>{{12, 1, Beat{1, 2}, 1, 1},
                                                             {11, 2, Beat::zero(), 0, 0},
                                                             {21, 3, Beat::zero(), 0, 0},
                                                             {22, 3, Beat::zero(), 0, 0},
                                                             {23, 3, Beat::zero(), 0, 0},
                                                             {26, 3, Beat::zero(), 1, 1},
                                                             {24, 5, Beat::zero(), 0, 0},
                                                             {25, 5, Beat::zero(), 0, 0}});
        const auto& part = score.parts[0];
        CHECK(part.part_directives[0].end == barline);
        CHECK(part.part_directives[1].end == barline);
        CHECK(part.hairpins[0].end == barline);
        CHECK(part.hairpins[1].start == ScoreTime{5, Beat::zero()});
        CHECK(score.orchestration_annotations[0].end == barline);
        CHECK(score.section_map[0].end == barline);
        CHECK(score.section_map[1].start == ScoreTime{5, Beat::zero()});
        CHECK(score.stale_harmonic_regions[0].end == barline);
        check_undo(score, stack, before);
        REQUIRE(delete_measures(score, 3, 2));
        CHECK(score_to_json(score)["parts"] == score_to_json(before)["parts"]);
        CHECK(score_to_json(score)["section_map"] == score_to_json(before)["section_map"]);

        // A tie cannot reach over rests.
        auto rejected = tied;
        CHECK_FALSE(insert_measures(rejected, 2, 2));
        CHECK(score_to_json(rejected) == score_to_json(tied));
    }
}

TEST_CASE("a tempo ramp ends where inserted bars begin, and deleting them keeps it",
          "[score-ir][mutation][tempo-transition]") {
    auto score = make_valid_score(5);
    TempoEvent slower = score.tempo_map.front();
    slower.position = ScoreTime{3, Beat::zero()};
    slower.bpm = make_bpm(60);
    slower.transition_type = TempoTransitionType::Linear;
    slower.linear_duration = Beat{2, 1};
    score.tempo_map.push_back(slower);
    REQUIRE(is_compilable(score));
    const auto rate = [&](std::uint32_t bar) {
        return effective_quarter_tempo_at({bar, Beat::zero()}, score.tempo_map, score.time_map)
            .value();
    };
    SECTION("insertion") {
        const auto before = score_to_json(score)["tempo_map"];
        REQUIRE(insert_measures(score, 2, 1));
        CHECK(score_to_json(score)["tempo_map"][1] == before[1]);
        REQUIRE(score.tempo_map.size() == 3);
        CHECK(score.tempo_map[2].position == ScoreTime{4, Beat::zero()});
        CHECK(score.tempo_map[2].transition_type == TempoTransitionType::Immediate);
        CHECK(rate(2) == make_bpm(90));
        CHECK(rate(4) == make_bpm(60));
        const auto deleted = delete_measures(score, 3, 1);
        REQUIRE(deleted);
        CHECK(deleted->diagnostics.empty());
        CHECK(score_to_json(score)["tempo_map"] == before);
    }
    SECTION("a following ramp starts from the bar that moved") {
        auto faster = slower;
        faster.position = ScoreTime{5, Beat::zero()};
        faster.bpm = make_bpm(120);
        score.tempo_map.push_back(faster);
        REQUIRE(insert_measures(score, 2, 3));
        CHECK(rate(6) == make_bpm(60));
        CHECK(rate(7) == make_bpm(90));
    }
    SECTION("a step moves with the bar it opens") {
        score.tempo_map[1].transition_type = TempoTransitionType::Immediate;
        score.tempo_map[1].linear_duration = Beat::zero();
        REQUIRE(insert_measures(score, 2, 1));
        CHECK(score.tempo_map.size() == 2);
        CHECK(rate(3) == make_bpm(120));
        CHECK(rate(4) == make_bpm(60));
    }
    SECTION("deletion up to another tempo cannot keep the ramp") {
        auto step = score.tempo_map.front();
        step.position = ScoreTime{4, Beat::zero()};
        score.tempo_map.push_back(step);
        const auto deleted = delete_measures(score, 3, 1);
        REQUIRE(deleted);
        CHECK(deleted->diagnostics.size() == 1);
        CHECK(rate(2) == make_bpm(120));
        CHECK(rate(3) == make_bpm(120));
    }
}

TEST_CASE("deleted bars do not tie the note before them to another after them",
          "[score-ir][mutation][ties]") {
    auto score = make_plain_notes(4);
    note_at(score, 1, 1).tie_forward = true;
    const auto durations = [&] {
        const auto midi = compile_to_midi(score, 480);
        REQUIRE(midi);
        std::vector<std::int64_t> result;
        for (const auto& note : midi->midi.notes)
            result.push_back(note.duration_ticks);
        return result;
    };
    SECTION("which was struck again") {
        const std::uint32_t count = GENERATE(1U, 2U);
        REQUIRE(delete_measures(score, 2, count));
        CHECK(durations() == std::vector<std::int64_t>(6 - 2 * (count - 1), 960));
    }
    SECTION("unless the tie went on through them") {
        note_at(score, 2, 0).tie_forward = true;
        note_at(score, 2, 1).tie_forward = true;
        ScoreDirection text;
        text.type = DirectionType::Text;
        text.text = "dolce";
        score.parts[0].measures[1].voices[0].events.push_back(Event{EventId{77}, Beat{3, 4}, text});
        REQUIRE(delete_measures(score, 2, 1));
        CHECK(durations() == std::vector<std::int64_t>{960, 1920, 960, 960, 960});
    }
    SECTION("nor when another note was tied through them") {
        // The D goes on into bar 3, where the C is struck again beside it.
        auto& last = note_at(score, 2, 1);
        last.pitch = SpelledPitch{1, 0, 4};
        last.tie_forward = true;
        auto& chord = std::get<NoteGroup>(score.parts[0].measures[2].voices[0].events[0].payload);
        chord.notes.push_back(chord.notes[0]);
        chord.notes[1].pitch = SpelledPitch{1, 0, 4};
        REQUIRE(delete_measures(score, 2, 1));
        CHECK(durations() == std::vector<std::int64_t>(7, 960));
    }
}

TEST_CASE("a region that holds a tie is not reversed", "[score-ir][mutation][ties]") {
    // Reversed, the tie would absorb the first note of bar 2.
    auto score = make_plain_notes(2);
    note_at(score, 1).tie_forward = true;
    const auto before = score;
    CHECK_FALSE(retrograde_region(score, ScoreRegion{SCORE_START, {2, Beat::zero()}, {}}));
    CHECK(score_to_json(score) == score_to_json(before));
}

TEST_CASE("a reversed note takes the dynamic in force where it arrives",
          "[score-ir][mutation][dynamics]") {
    auto score = make_plain_notes(2);
    note_at(score, 1).dynamic = DynamicLevel::p;
    auto& events = score.parts[0].measures[0].voices[0].events;
    std::get<NoteGroup>(events[1].payload).duration = Beat{1, 4};
    events.push_back(events[1]);
    events[2].id = EventId{12};
    events[2].offset = Beat{3, 4};
    REQUIRE(velocities(score) == std::vector<int>(5, 56));
    REQUIRE(retrograde_region(score, ScoreRegion{SCORE_START, {2, Beat::zero()}, {}}));
    CHECK(velocities(score) == std::vector<int>{88, 88, 56, 56, 56});
}

TEST_CASE("a new dynamic replaces a written level", "[score-ir][mutation][dynamics]") {
    auto score = make_plain_notes(1);
    note_at(score, 1).velocity.written = DynamicLevel::p;
    if (GENERATE(true, false))
        REQUIRE(set_dynamic(score, PartId{100}, SCORE_START, DynamicLevel::ff));
    else
        REQUIRE(set_dynamic_region(
            score, ScoreRegion{SCORE_START, {1, Beat{1, 4}}, {}}, DynamicLevel::ff));
    CHECK(velocities(score) == std::vector<int>{116, 116});
}

TEST_CASE("an edit that takes a dynamic away leaves later notes as they sound",
          "[score-ir][mutation][dynamics]") {
    auto score = make_plain_notes(4);
    note_at(score, 1).velocity.written = DynamicLevel::p;
    const ScoreRegion opening{SCORE_START, {1, Beat{1, 2}}, {}};
    const auto remove = [&](Score& edited) {
        switch (GENERATE(0, 1, 2)) {
        case 0:
            return delete_event(edited, EventId{10}).has_value();
        case 1:
            return delete_region(edited, opening).has_value();
        default:
            return modify_velocity(edited, EventId{10}, 0, VelocityValue{{}, 56}).has_value();
        }
    };
    const auto last_seven = [](const Score& edited) {
        auto result = velocities(edited);
        return std::vector<int>(result.end() - 7, result.end());
    };
    SECTION("outside a hairpin exactly, without a new mark") {
        REQUIRE(remove(score));
        CHECK(last_seven(score) == std::vector<int>(7, 56));
        CHECK_FALSE(note_at(score, 1, 1).dynamic);
    }
    SECTION("in a hairpin from the nearest level") {
        // From p it has risen 15 to 71 at the second note, and mp is 72.
        score.parts[0].hairpins = {
            Hairpin{SCORE_START, {3, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ff}};
        REQUIRE(delete_event(score, EventId{10}));
        CHECK(note_at(score, 1, 1).dynamic == DynamicLevel::mp);
        CHECK(velocities(score) == std::vector<int>{72, 87, 101, 116, 116, 116, 116});
    }
    SECTION("and a hairpin keeps the target it implied") {
        // rfz is 110, so its diminuendo falls from f to mf. The ff in force once it has gone
        // is as near, but falls only to f.
        note_at(score, 1).velocity.written = DynamicLevel::ff;
        note_at(score, 1, 1).dynamic = DynamicLevel::rfz;
        score.parts[0].hairpins = {
            Hairpin{{2, Beat::zero()}, {4, Beat::zero()}, HairpinType::Diminuendo, std::nullopt}};
        REQUIRE(delete_event(score, EventId{11}));
        CHECK(score.parts[0].hairpins[0].target == DynamicLevel::mf);
        CHECK(velocities(score) == std::vector<int>{116, 116, 109, 102, 95, 88, 88});
    }
}

TEST_CASE("deleted bars take their dynamics away but not from the music after them",
          "[score-ir][mutation][dynamics]") {
    // p is 56, ff 116, mf 88 and mp 72.
    auto score = make_plain_notes(5);
    note_at(score, 1).dynamic = DynamicLevel::p;
    note_at(score, 2).dynamic = DynamicLevel::ff;
    SECTION("outside a hairpin exactly, without a new mark") {
        const auto before = score;
        UndoStack stack;
        REQUIRE(delete_measures(score, 2, 1, &stack));
        CHECK(velocities(score) == std::vector<int>{56, 56, 116, 116, 116, 116, 116, 116});
        CHECK_FALSE(note_at(score, 2).dynamic);
        check_undo(score, stack, before);
    }
    SECTION("until the next mark") {
        note_at(score, 4).velocity.written = DynamicLevel::mp;
        REQUIRE(delete_measures(score, 1, 2));
        CHECK(velocities(score) == std::vector<int>{116, 116, 72, 72, 72, 72});
    }
    SECTION("nor from a hairpin after them, which implies the same target") {
        // One step below ff is f, 104.
        score.parts[0].hairpins = {
            Hairpin{{4, Beat::zero()}, {5, Beat::zero()}, HairpinType::Diminuendo, std::nullopt}};
        REQUIRE(delete_measures(score, 2, 1));
        CHECK(velocities(score) == std::vector<int>{56, 56, 116, 116, 116, 110, 104, 104});
        CHECK(note_at(score, 3).dynamic == DynamicLevel::ff);
    }
    SECTION("nor from a hairpin that starts in them") {
        // From 116 to 56 over bars 2 to 4 it has reached 96 at bar 3, and mf is 88.
        score.parts[0].hairpins = {Hairpin{
            {2, Beat::zero()}, {5, Beat::zero()}, HairpinType::Diminuendo, DynamicLevel::p}};
        REQUIRE(delete_measures(score, 2, 1));
        CHECK(velocities(score) == std::vector<int>{56, 56, 88, 80, 72, 64, 56, 56});
    }
}

TEST_CASE("a numeric velocity replaces the note's own dynamic", "[score-ir][mutation][dynamics]") {
    auto score = make_plain_notes(3);
    const auto edit = [&](std::uint64_t id, VelocityValue value) {
        return modify_velocity(score, EventId{id}, 0, value).has_value();
    };
    SECTION("and later notes keep theirs") {
        note_at(score, 1).dynamic = DynamicLevel::p;
        REQUIRE(edit(10, {{}, 99}));
        CHECK_FALSE(note_at(score, 1).dynamic);
        CHECK(velocities(score) == std::vector<int>{99, 56, 56, 56, 56, 56});
    }
    SECTION("as a written level does") {
        note_at(score, 1).dynamic = DynamicLevel::p;
        REQUIRE(edit(10, {DynamicLevel::ff, 0}));
        CHECK(velocities(score) == std::vector<int>{116, 56, 56, 56, 56, 56});
    }
    SECTION("but the unresolved value leaves it") {
        note_at(score, 1).dynamic = DynamicLevel::p;
        REQUIRE(edit(10, {}));
        CHECK(velocities(score) == std::vector<int>(6, 56));
    }
    SECTION("except where a hairpin sets the velocity") {
        note_at(score, 2).dynamic = DynamicLevel::p;
        score.parts[0].hairpins = {Hairpin{
            {2, Beat::zero()}, {3, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ff}};
        const auto before = score_to_json(score);
        CHECK_FALSE(edit(20, {{}, 99})); // Starts it.
        CHECK_FALSE(edit(21, {{}, 99})); // Stands in it.
        CHECK(score_to_json(score) == before);
        CHECK(edit(21, {}));
        CHECK(edit(11, {{}, 98}));
        CHECK(edit(30, {{}, 99}));
        CHECK(velocities(score) == std::vector<int>{88, 98, 56, 86, 99, 116});
    }
    SECTION("nor on a note that a tie leads into") {
        note_at(score, 1, 1).tie_forward = true;
        CHECK_FALSE(edit(20, {{}, 99}));
        CHECK(edit(11, {{}, 99}));
        CHECK(edit(21, {{}, 98}));
        CHECK(velocities(score) == std::vector<int>{88, 99, 98, 88, 88});
    }
    SECTION("but on the notes beside it") {
        note_at(score, 1, 1).tie_forward = true;
        note_at(score, 2, 1).tie_forward = true;
        auto& measure = score.parts[0].measures[1];
        std::get<NoteGroup>(measure.voices[0].events[0].payload)
            .notes.push_back(Note{SpelledPitch{4, 0, 4}, VelocityValue{}});
        NoteGroup other;
        other.duration = Beat{1, 1};
        other.notes = {Note{SpelledPitch{0, 0, 4}, VelocityValue{}}};
        measure.voices.push_back(Voice{1, {Event{EventId{900}, Beat::zero(), other}}, {}, 0});
        // A symbol between the tied notes does not part them.
        ChordSymbolEvent symbol;
        symbol.quality = "major";
        measure.voices[0].events.insert(measure.voices[0].events.begin(),
                                        Event{EventId{901}, Beat::zero(), symbol});
        CHECK_FALSE(edit(20, {{}, 99}));
        CHECK(modify_velocity(score, EventId{20}, 1, {{}, 97}));
        CHECK(edit(900, {{}, 96}));
    }
}

TEST_CASE("a dynamic governs the whole chord", "[score-ir][mutation][dynamics]") {
    auto score = make_plain_notes(1);
    auto& chord = std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload);
    chord.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{{}, 40}});
    chord.notes.push_back(Note{SpelledPitch{4, 0, 4}, VelocityValue{}});
    chord.notes[2].dynamic = DynamicLevel::p;
    if (GENERATE(true, false))
        REQUIRE(set_dynamic(score, PartId{100}, SCORE_START, DynamicLevel::ff));
    else
        REQUIRE(set_dynamic_region(
            score, ScoreRegion{SCORE_START, {1, Beat{1, 4}}, {}}, DynamicLevel::ff));
    CHECK(velocities(score) == std::vector<int>(4, 116));
}

TEST_CASE("an edit reports the velocities that will not sound", "[score-ir][mutation][dynamics]") {
    auto score = make_plain_notes(3);
    score.parts[0].hairpins = {
        Hairpin{{2, Beat::zero()}, {3, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ff}};
    const auto reports = [](const Result<MutationResult>& result) {
        REQUIRE(result);
        for (const auto& diagnostic : result->diagnostics) {
            CHECK(diagnostic.severity == ValidationSeverity::Warning);
            CHECK(diagnostic.rule == "MUT1");
        }
        return result->diagnostics.size();
    };
    const auto bar = [](std::uint32_t first, std::uint32_t last) {
        return ScoreRegion{{first, Beat::zero()}, {last + 1, Beat::zero()}, {}};
    };
    SECTION("SetDynamic within a hairpin, but not at its start or after it") {
        const auto set = [&](ScoreTime at) {
            return reports(set_dynamic(score, PartId{100}, at, DynamicLevel::pp));
        };
        CHECK(set({2, Beat::zero()}) == 0);
        CHECK(set({2, Beat{1, 2}}) == 1);
        CHECK(set({3, Beat::zero()}) == 0);
        CHECK(reports(set_dynamic_region(score, bar(1, 3), DynamicLevel::pp)) == 1);
        CHECK(reports(set_dynamic_region(score, bar(3, 3), DynamicLevel::pp)) == 0);
        CHECK(reports(set_dynamic_region(
                  score, ScoreRegion{SCORE_START, {2, Beat{1, 2}}, {}}, DynamicLevel::pp)) == 0);
        // Once for the three notes after its start.
        score.parts[0].hairpins[0].start = SCORE_START;
        CHECK(reports(set_dynamic_region(score, bar(1, 3), DynamicLevel::pp)) == 1);
    }
    SECTION("InsertNote and a melody with a dynamic after the start of a hairpin") {
        for (std::size_t half = 0; half < 2; ++half)
            REQUIRE(delete_event(score, EventId{20 + half}));
        const auto write = [&](Beat offset) {
            auto edited = score;
            return reports(write_melody(edited,
                                        PartId{100},
                                        0,
                                        {{{2, offset},
                                          SpelledPitch{0, 0, 5},
                                          Beat{1, 2},
                                          DynamicLevel::pp,
                                          std::nullopt}}));
        };
        CHECK(write(Beat::zero()) == 0);
        CHECK(write(Beat{1, 2}) == 1);
        Note written{SpelledPitch{0, 0, 5}, VelocityValue{DynamicLevel::pp, 0}};
        CHECK(reports(insert_note(score, PartId{100}, 2, 0, Beat{1, 2}, written, Beat{1, 2})) == 1);
    }
    SECTION("InsertNote with a number in a hairpin") {
        const auto insert = [&](std::uint32_t at, std::uint8_t letter, std::uint8_t value) {
            return reports(insert_note(score,
                                       PartId{100},
                                       at,
                                       0,
                                       Beat::zero(),
                                       Note{SpelledPitch{letter, 0, 5}, VelocityValue{{}, value}},
                                       Beat{1, 2}));
        };
        CHECK(insert(2, 0, 40) == 1);
        CHECK(insert(2, 1, 0) == 0);
        CHECK(insert(1, 0, 40) == 0);
        CHECK(insert(3, 0, 40) == 0);
    }
    SECTION("ScaleVelocityRegion over notes that no number governs") {
        for (std::uint32_t at = 1; at <= 3; ++at)
            for (std::size_t half = 0; half < 2; ++half)
                note_at(score, at, half).velocity.value = 100;
        const auto scale = [&](std::uint32_t at) {
            return reports(scale_velocity_region(score, bar(at, at), 0.5));
        };
        CHECK(scale(1) == 0);
        CHECK(scale(2) == 1);
        CHECK(scale(3) == 0);
        // The tied note sounds as part of the one before it.
        note_at(score, 1).tie_forward = true;
        note_at(score, 1, 1).velocity.value = 0;
        CHECK(scale(1) == 0);
        note_at(score, 1).tie_forward = false;
        CHECK(scale(1) == 1);
        note_at(score, 3).dynamic = DynamicLevel::p;
        CHECK(scale(3) == 1);
        note_at(score, 3).dynamic.reset();
        note_at(score, 3).velocity.written = DynamicLevel::p;
        CHECK(scale(3) == 1);
    }
}

TEST_CASE("a merged view states the velocities of its source", "[score-ir][view][dynamics]") {
    auto score = make_plain_notes(3);
    score.parts.push_back(score.parts[0]);
    auto& second = score.parts[1];
    second.id = PartId{101};
    for (auto& measure : second.measures)
        for (auto& event : measure.voices[0].events) {
            event.id.value += 500;
            std::get<NoteGroup>(event.payload).notes[0].pitch = SpelledPitch{4, 0, 4};
        }
    // The upper Part has a crescendo and the lower one an f that goes on.
    note_at(score, 1).dynamic = DynamicLevel::p;
    score.parts[0].hairpins = {
        Hairpin{SCORE_START, {3, Beat::zero()}, HairpinType::Crescendo, DynamicLevel::ff}};
    auto& forte = std::get<NoteGroup>(second.measures[0].voices[0].events[0].payload).notes[0];
    forte.dynamic = DynamicLevel::f;
    const bool family = GENERATE(true, false);
    const auto view = [&] {
        REQUIRE(is_compilable(score));
        auto result = family ? short_score(score, ScoreId{2}) : piano_reduction(score, ScoreId{2});
        REQUIRE(result);
        CHECK(is_compilable(*result));
        return *result;
    };
    const auto heard = [](const Score& reduced, int pitch) {
        const auto midi = compile_to_midi(reduced, 480);
        REQUIRE(midi);
        std::vector<int> result;
        for (const auto& note : midi->midi.notes)
            if (note.note == pitch) result.push_back(note.velocity);
        return result;
    };
    SECTION("through a hairpin and carried dynamics") {
        const auto reduced = view();
        CHECK(heard(reduced, 60) == std::vector<int>{56, 71, 86, 101, 116, 116});
        CHECK(heard(reduced, 67) == std::vector<int>(6, 104));
        CHECK(reduced.parts[0].hairpins.empty());
        // The marks that hold are kept, and none is added.
        int marks = 0;
        for (const auto& measure : reduced.parts[0].measures)
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events)
                    if (const auto* group = event.as_note_group())
                        for (const auto& note : group->notes)
                            marks += note.dynamic ? 1 : 0;
        CHECK(marks == 2);
    }
    SECTION("a mark stays on the attack of a note that is divided") {
        auto& events = second.measures[0].voices[0].events;
        events.pop_back();
        std::get<NoteGroup>(events[0].payload).duration = Beat{1, 1};
        forte.dynamic.reset();
        forte.velocity.written = DynamicLevel::f;
        const auto reduced = view();
        CHECK(heard(reduced, 67) == std::vector<int>(5, 104));
        int pieces = 0;
        int marks = 0;
        for (const auto& voice : reduced.parts[0].measures[0].voices)
            for (const auto& event : voice.events)
                if (const auto* group = event.as_note_group())
                    for (const auto& note : group->notes) {
                        pieces += note.pitch == forte.pitch ? 1 : 0;
                        marks += note.velocity.written ? 1 : 0;
                    }
        CHECK(pieces == 2);
        CHECK(marks == 1);
    }
    SECTION("a mark inside the hairpin is not heard there") {
        note_at(score, 2).dynamic = DynamicLevel::pp;
        const auto reduced = view();
        CHECK(heard(reduced, 60) == std::vector<int>{56, 71, 86, 101, 40, 40});
    }
    SECTION("with the balance of the Part, which scales an accent too") {
        // f is 104 and an accent adds 20; Background is 0.7 of that.
        forte.articulation = ArticulationType::Accent;
        OrchestrationAnnotation soft;
        soft.part_id = PartId{101};
        soft.start = SCORE_START;
        soft.end = ScoreTime{2, Beat::zero()};
        soft.role = TexturalRole::HarmonicFill;
        soft.dynamic_balance = DynamicBalance::Background;
        score.orchestration_annotations = {soft};
        CHECK(heard(view(), 67) == std::vector<int>{87, 73, 104, 104, 104, 104});
        // (12 + 40) * 0.7 is 36, less than sforzando adds by itself, so 1 + 40 remains.
        forte.dynamic = DynamicLevel::pppp;
        forte.articulation = ArticulationType::Sforzando;
        CHECK(heard(view(), 67) == std::vector<int>{41, 8, 12, 12, 12, 12});
        // Foreground scales nothing, so a mark whose sforzando is capped at 127 still holds.
        forte.dynamic = DynamicLevel::fff;
        score.orchestration_annotations[0].dynamic_balance = DynamicBalance::Foreground;
        const auto reduced = view();
        CHECK(heard(reduced, 67) == std::vector<int>{127, 123, 123, 123, 123, 123});
        int marks = 0;
        for (const auto& voice : reduced.parts[0].measures[0].voices)
            for (const auto& event : voice.events)
                if (const auto* group = event.as_note_group())
                    marks += static_cast<int>(
                        std::ranges::count(group->notes, DynamicLevel::fff, &Note::dynamic));
        CHECK(marks == 1);
    }
}

TEST_CASE("a skeleton keeps what a removed note stated", "[score-ir][view][dynamics]") {
    auto score = make_plain_notes(2);
    auto& chord = std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload);
    chord.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{}});
    chord.notes[0].dynamic = DynamicLevel::p;
    HarmonicAnnotation harmony;
    harmony.position = SCORE_START;
    harmony.duration = Beat{2, 1};
    harmony.chord.root = PitchClass{4};
    harmony.chord.quality = "minor";
    harmony.chord.notes = {64, 67, 71};
    harmony.roman_numeral = "iii";
    harmony.non_chord_tones = {{EventId{10}, 0, NonChordToneType::Suspension}};
    score.harmonic_annotations = {harmony};
    OrchestrationAnnotation balance;
    balance.part_id = PartId{100};
    balance.start = {2, Beat::zero()};
    balance.end = {3, Beat::zero()};
    balance.role = TexturalRole::HarmonicFill;
    balance.dynamic_balance = DynamicBalance::Background;
    score.orchestration_annotations = {balance};
    REQUIRE(is_compilable(score));
    REQUIRE(velocities(score) == std::vector<int>{56, 56, 56, 39, 39});
    const auto view = harmonic_skeleton(score, ScoreId{2});
    CHECK(is_compilable(view));
    CHECK(velocities(view) == std::vector<int>{56, 56, 39, 39});
}

TEST_CASE("a cue leaves room for a Direction inside it", "[score-ir][view]") {
    auto score = make_plain_notes(2);
    score.parts.push_back(make_valid_score(2).parts[0]);
    score.parts[1].id = PartId{101};
    ScoreDirection text;
    text.type = DirectionType::Text;
    text.text = "ready";
    score.parts[1].measures[1].voices[0].events.push_back(Event{EventId{77}, Beat{1, 8}, text});
    REQUIRE(is_compilable(score));
    const auto view = part_extract(score, ScoreId{2}, PartId{101}, 1);
    REQUIRE(view);
    CHECK(is_compilable(*view));
    CHECK(view->parts[0].measures[1].voices[0].events.size() == 3);
}
