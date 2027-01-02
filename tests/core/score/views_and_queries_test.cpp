/**
 * @file views_and_queries_test.cpp
 * @brief Unit tests for Score IR views and queries
 *
 *
 * Coverage: part_extract, piano_reduction, region_view,
 *           query_notes_in_range, query_tempo_at, query_key_at,
 *           query_voice_count, query_note_density, query_diagnostics,
 *           query_harmony_range, query_melody_for, query_chord_progression,
 *           query_orchestration, query_parts_with_role, query_pitch_content,
 *           query_time_signature_at, query_sections, query_form_summary,
 *           query_find_motif
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <sunny/core/form/motif.hpp>
#include <sunny/core/score/harmony_analysis.hpp>
#include <sunny/core/score/midi_compiler.hpp>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/projection.hpp>
#include <sunny/core/score/queries.hpp>
#include <sunny/core/score/views.hpp>

using namespace sunny::core;

// =============================================================================
// Helpers
// =============================================================================

namespace {

Score require_reduction(Result<Score> reduction) {
    REQUIRE(reduction.has_value());
    return std::move(*reduction);
}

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

/// Create a two-part score with notes in both parts
Score make_two_part_score() {
    auto score = make_valid_score(4);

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
    (void)add_part(score, violin_def, 1);

    // Place C4 whole note in piano bar 1
    auto& piano_voice = score.parts[0].measures[0].voices[0];
    NoteGroup ng_piano;
    ng_piano.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng_piano.duration = Beat{1, 1};
    piano_voice.events[0].payload = ng_piano;

    // Place E5 whole note in violin bar 1
    auto& violin_voice = score.parts[1].measures[0].voices[0];
    NoteGroup ng_violin;
    ng_violin.notes.push_back(Note{SpelledPitch{2, 0, 5}, VelocityValue{{}, 80}});
    ng_violin.duration = Beat{1, 1};
    violin_voice.events[0].payload = ng_violin;

    return score;
}

} // anonymous namespace

// =============================================================================
// Views
// =============================================================================

TEST_CASE("part_extract produces single-part score", "[score-ir][view]") {
    auto score = make_two_part_score();
    CHECK(score.parts.size() == 2);

    auto result = part_extract(score, ScoreId{2}, PartId{100}); // Piano
    REQUIRE(result.has_value());
    auto& extracted = *result;
    CHECK(extracted.parts.size() == 1);
    CHECK(extracted.parts[0].definition.name == "Piano");
    CHECK(extracted.metadata.total_bars == score.metadata.total_bars);

    // Tempo and key maps should be preserved
    CHECK(extracted.tempo_map.size() == score.tempo_map.size());
    CHECK(extracted.key_map.size() == score.key_map.size());
}

TEST_CASE("part_extract with nonexistent id returns PartNotFound", "[score-ir][view]") {
    auto score = make_valid_score();
    auto result = part_extract(score, ScoreId{2}, PartId{999});
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == ErrorCode::PartNotFound);
}

TEST_CASE("piano_reduction collapses to one part", "[score-ir][view]") {
    auto score = make_two_part_score();
    CHECK(score.parts.size() == 2);

    auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));
    CHECK(reduced.id == ScoreId{2});
    CHECK(reduced.parts.size() == 1);

    // The reduced part should be a Piano
    CHECK(reduced.parts[0].definition.instrument_type == InstrumentType::Piano);

    // Should have measures matching the original score
    CHECK(reduced.parts[0].measures.size() == score.metadata.total_bars);
}

TEST_CASE("derived score event identifiers are deterministic per output document",
          "[score-ir][view][identity]") {
    const auto score = make_two_part_score();
    const auto first = require_reduction(piano_reduction(score, ScoreId{2}));
    const auto second = require_reduction(piano_reduction(score, ScoreId{2}));
    REQUIRE(first.parts.size() == 1);
    REQUIRE(second.parts.size() == 1);
    REQUIRE(first.parts[0].measures.size() == second.parts[0].measures.size());
    for (std::size_t measure_index = 0; measure_index < first.parts[0].measures.size();
         ++measure_index) {
        const auto& first_voices = first.parts[0].measures[measure_index].voices;
        const auto& second_voices = second.parts[0].measures[measure_index].voices;
        REQUIRE(first_voices.size() == second_voices.size());
        for (std::size_t voice_index = 0; voice_index < first_voices.size(); ++voice_index) {
            REQUIRE(first_voices[voice_index].events.size() ==
                    second_voices[voice_index].events.size());
            for (std::size_t event_index = 0; event_index < first_voices[voice_index].events.size();
                 ++event_index) {
                CHECK(first_voices[voice_index].events[event_index].id ==
                      second_voices[voice_index].events[event_index].id);
            }
        }
    }
}

TEST_CASE("region_view extracts bars 2-3 from 4-bar score", "[score-ir][view]") {
    auto score = make_valid_score(4);

    // Place notes in bars 2 and 3
    for (std::uint32_t bar : {2u, 3u}) {
        auto& voice = score.parts[0].measures[bar - 1].voices[0];
        NoteGroup ng;
        ng.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
        ng.duration = Beat{1, 1};
        voice.events[0].payload = ng;
    }

    ScoreRegion region;
    region.start = ScoreTime{2, Beat::zero()};
    region.end = ScoreTime{4, Beat::zero()}; // bars 2-3

    auto result = region_view(score, ScoreId{2}, region);
    REQUIRE(result.has_value());
    auto& view = *result;

    // Should have 2 bars, renumbered starting from 1
    CHECK(view.metadata.total_bars == 2);
    CHECK(view.parts.size() == 1);
    CHECK(view.parts[0].measures.size() == 2);
    CHECK(view.parts[0].measures[0].bar_number == 1);
    CHECK(view.parts[0].measures[1].bar_number == 2);

    // Both bars should have notes
    CHECK(view.parts[0].measures[0].voices[0].events[0].is_note_group());
    CHECK(view.parts[0].measures[1].voices[0].events[0].is_note_group());
}

TEST_CASE("region_view rebases an intersected tempo ramp without orphaning its destination",
          "[score-ir][view][tempo-transition]") {
    auto score = make_valid_score(4);
    TempoEvent target = score.tempo_map.front();
    target.position = ScoreTime{3, Beat::zero()};
    target.bpm = make_bpm(60);
    target.transition_type = TempoTransitionType::Linear;
    target.linear_duration = Beat{2, 1};
    score.tempo_map.push_back(target);

    ScoreRegion region;
    region.start = ScoreTime{2, Beat::zero()};
    region.end = ScoreTime{4, Beat::zero()};
    auto result = region_view(score, ScoreId{2}, region);
    REQUIRE(result.has_value());
    REQUIRE(result->tempo_map.size() == 2);
    CHECK(result->tempo_map.front().position == SCORE_START);
    CHECK(result->tempo_map.front().bpm == PositiveRational{90, 1});
    CHECK(result->tempo_map.front().beat_unit == BeatUnit::Quarter);
    CHECK(result->tempo_map.front().transition_type == TempoTransitionType::Immediate);
    CHECK(result->tempo_map.back().position == ScoreTime{2, Beat::zero()});
    CHECK(result->tempo_map.back().linear_duration == Beat{1, 1});
    CHECK(is_compilable(*result));
}

TEST_CASE("region_view always materialises global state at its new origin",
          "[score-ir][view][global-map]") {
    auto score = make_valid_score(4);
    auto three_four = make_time_signature(3, 4);
    REQUIRE(three_four.has_value());
    score.time_map.push_back(TimeSignatureEntry{2, *three_four});
    for (std::size_t measure = 1; measure < score.parts[0].measures.size(); ++measure)
        score.parts[0].measures[measure].voices[0].events[0].payload = RestEvent{Beat{3, 4}, true};

    KeySignatureEntry key = score.key_map.front();
    key.position = ScoreTime{2, Beat{1, 4}};
    key.key.root = SpelledPitch{4, 0, 4};
    key.key.accidentals = 1;
    score.key_map.push_back(key);

    TempoEvent tempo = score.tempo_map.front();
    tempo.position = ScoreTime{2, Beat{1, 4}};
    tempo.bpm = make_bpm(100);
    score.tempo_map.push_back(tempo);

    ScoreRegion region{ScoreTime{2, Beat::zero()}, ScoreTime{4, Beat::zero()}, {}};
    auto result = region_view(score, ScoreId{2}, region);
    REQUIRE(result.has_value());
    CHECK(result->time_map.front().bar == 1);
    CHECK(result->time_map.front().time_signature.numerator() == 3);
    CHECK(result->time_map.front().time_signature.denominator() == 4);
    CHECK(result->key_map.front().position == SCORE_START);
    CHECK(result->tempo_map.front().position == SCORE_START);
    CHECK(result->key_map[1].position == ScoreTime{1, Beat{1, 4}});
    CHECK(result->tempo_map[1].position == ScoreTime{1, Beat{1, 4}});
    CHECK(is_compilable(*result));
}

// =============================================================================
// Queries
// =============================================================================

TEST_CASE("query_notes_in_range finds notes in region", "[score-ir][query]") {
    auto score = make_two_part_score();

    // Query bar 1 of all parts
    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto notes = query_notes_in_range(score, region);
    // Piano has C4, Violin has E5 — both in bar 1
    CHECK(notes.size() == 2);

    // Verify they are note events
    for (const auto& located : notes) {
        REQUIRE(located.event != nullptr);
        CHECK(located.event->is_note_group());
    }
}

TEST_CASE("query_notes_in_range returns empty for rest-only region", "[score-ir][query]") {
    auto score = make_valid_score(4);

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{5, Beat::zero()};

    auto notes = query_notes_in_range(score, region);
    CHECK(notes.empty());
}

TEST_CASE("query_tempo_at returns tempo at position", "[score-ir][query]") {
    auto score = make_valid_score();

    auto tempo = query_tempo_at(score, SCORE_START);
    REQUIRE(tempo.has_value());
    CHECK(tempo->bpm.to_float() == 120.0);
    CHECK(tempo->beat_unit == BeatUnit::Quarter);
}

TEST_CASE("query_key_at returns key at position", "[score-ir][query]") {
    auto score = make_valid_score();

    auto key = query_key_at(score, SCORE_START);
    REQUIRE(key.has_value());
    CHECK(key->root.letter == 0);     // C
    CHECK(key->root.accidental == 0); // Natural
    CHECK(key->accidentals == 0);     // No sharps/flats
}

TEST_CASE("query_tempo_at empty map returns nullopt", "[score-ir][query]") {
    auto score = make_valid_score();
    score.tempo_map.clear();
    auto tempo = query_tempo_at(score, SCORE_START);
    CHECK_FALSE(tempo.has_value());
}

TEST_CASE("query_key_at empty map returns nullopt", "[score-ir][query]") {
    auto score = make_valid_score();
    score.key_map.clear();
    auto key = query_key_at(score, SCORE_START);
    CHECK_FALSE(key.has_value());
}

TEST_CASE("query_voice_count returns correct count", "[score-ir][query]") {
    auto score = make_valid_score(1);
    CHECK(query_voice_count(score, 1, PartId{100}) == 1);

    // Add a second voice
    auto result = add_voice(score, 1, PartId{100}, 1);
    REQUIRE(result.has_value());
    CHECK(query_voice_count(score, 1, PartId{100}) == 2);
}

TEST_CASE("query_note_density calculates notes per bar", "[score-ir][query]") {
    auto score = make_valid_score(4);

    // All rests: density should be 0
    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{5, Beat::zero()};

    double density = query_note_density(score, region);
    CHECK(density == 0.0);

    // Add 2 notes in bar 1 (replace rest with two half-note events)
    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();

    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng1.duration = Beat{1, 2};

    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}});
    ng2.duration = Beat{1, 2};

    voice.events.push_back(Event{EventId{5001}, Beat::zero(), ng1});
    voice.events.push_back(Event{EventId{5002}, Beat{1, 2}, ng2});

    density = query_note_density(score, region);
    // 2 note events across 4 bars = 0.5 notes per bar
    CHECK(density > 0.0);
}

TEST_CASE("query_diagnostics returns validation results", "[score-ir][query]") {
    auto score = make_valid_score();

    // A valid score should still produce some diagnostics (e.g., R1 missing preset)
    auto diags = query_diagnostics(score);
    // At minimum, R1 should fire (no instrument preset)
    bool found_r1 = false;
    for (const auto& d : diags) {
        if (d.rule == "R1") {
            found_r1 = true;
            break;
        }
    }
    CHECK(found_r1);
}

TEST_CASE("query_diagnostics on empty-parts score returns S0", "[score-ir][query]") {
    Score score;
    score.id = ScoreId{1};
    score.metadata.total_bars = 1;

    auto diags = query_diagnostics(score);
    bool found_s0 = false;
    for (const auto& d : diags) {
        if (d.rule == "S0") {
            found_s0 = true;
            break;
        }
    }
    CHECK(found_s0);
}

// =============================================================================
// Source immutability
// =============================================================================

TEST_CASE("views do not modify source score", "[score-ir][view]") {
    auto score = make_two_part_score();
    auto original_version = score.version;
    auto original_part_count = score.parts.size();

    // Generate views
    auto extracted = part_extract(score, ScoreId{2}, PartId{100}).value();
    auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{3, Beat::zero()};
    auto view = region_view(score, ScoreId{2}, region).value();

    // Source should be unchanged
    CHECK(score.version == original_version);
    CHECK(score.parts.size() == original_part_count);
    CHECK(score.parts[0].definition.name == "Piano");
}

// =============================================================================
// Extended Queries (§12.1)
// =============================================================================

TEST_CASE("query_harmony_range returns overlapping annotations", "[score-ir][query]") {
    auto score = make_valid_score(4);

    // Add two harmonic annotations: bar 1 and bar 2
    HarmonicAnnotation ha1;
    ha1.position = SCORE_START;
    ha1.duration = Beat{1, 1}; // whole note
    ha1.roman_numeral = "I";
    ha1.function = ScoreHarmonicFunction::Tonic;
    score.harmonic_annotations.push_back(ha1);

    HarmonicAnnotation ha2;
    ha2.position = ScoreTime{2, Beat::zero()};
    ha2.duration = Beat{1, 1};
    ha2.roman_numeral = "V";
    ha2.function = ScoreHarmonicFunction::Dominant;
    score.harmonic_annotations.push_back(ha2);

    // Query bar 1 only — should find ha1
    auto result = query_harmony_range(score, SCORE_START, ScoreTime{2, Beat::zero()});
    REQUIRE(result.size() == 1);
    CHECK(result[0].roman_numeral == "I");

    // Query both bars — should find both
    auto both = query_harmony_range(score, SCORE_START, ScoreTime{3, Beat::zero()});
    CHECK(both.size() == 2);

    // Query bar 3 only — empty
    auto empty = query_harmony_range(score, ScoreTime{3, Beat::zero()}, ScoreTime{4, Beat::zero()});
    CHECK(empty.empty());
}

TEST_CASE("query_melody_for extracts melody line from voice 0", "[score-ir][query]") {
    auto score = make_valid_score(2);

    // Place C4 half note and E4 half note in bar 1
    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();

    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}); // C4
    ng1.duration = Beat{1, 2};
    voice.events.push_back(Event{EventId{5001}, Beat::zero(), ng1});

    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}}); // E4
    ng2.duration = Beat{1, 2};
    voice.events.push_back(Event{EventId{5002}, Beat{1, 2}, ng2});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto melody = query_melody_for(score, PartId{100}, region);
    REQUIRE(melody.size() == 2);
    CHECK(melody[0].pitch.letter == 0); // C
    CHECK(melody[0].pitch.octave == 4);
    CHECK(melody[1].pitch.letter == 2); // E
    CHECK(melody[1].pitch.octave == 4);
}

TEST_CASE("query_melody_for picks highest note from chord", "[score-ir][query]") {
    auto score = make_valid_score(1);

    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();

    // Chord: C4 + E4 + G4 — melody should be G4
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}); // C4
    ng.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}}); // E4
    ng.notes.push_back(Note{SpelledPitch{4, 0, 4}, VelocityValue{{}, 80}}); // G4
    ng.duration = Beat{1, 1};
    voice.events.push_back(Event{EventId{6001}, Beat::zero(), ng});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto melody = query_melody_for(score, PartId{100}, region);
    REQUIRE(melody.size() == 1);
    CHECK(melody[0].pitch.letter == 4); // G
    CHECK(melody[0].pitch.octave == 4);
}

TEST_CASE("query_chord_progression returns annotations in region", "[score-ir][query]") {
    auto score = make_valid_score(4);

    HarmonicAnnotation ha1;
    ha1.position = SCORE_START;
    ha1.duration = Beat{1, 1};
    ha1.roman_numeral = "I";
    ha1.function = ScoreHarmonicFunction::Tonic;
    score.harmonic_annotations.push_back(ha1);

    HarmonicAnnotation ha2;
    ha2.position = ScoreTime{2, Beat::zero()};
    ha2.duration = Beat{1, 1};
    ha2.roman_numeral = "IV";
    ha2.function = ScoreHarmonicFunction::Predominant;
    score.harmonic_annotations.push_back(ha2);

    HarmonicAnnotation ha3;
    ha3.position = ScoreTime{3, Beat::zero()};
    ha3.duration = Beat{1, 1};
    ha3.roman_numeral = "V";
    ha3.function = ScoreHarmonicFunction::Dominant;
    score.harmonic_annotations.push_back(ha3);

    // Query bars 1-2
    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{3, Beat::zero()};

    auto progression = query_chord_progression(score, region);
    REQUIRE(progression.size() == 2);
    CHECK(progression[0].roman_numeral == "I");
    CHECK(progression[1].roman_numeral == "IV");
}

TEST_CASE("query_orchestration returns overlapping annotations", "[score-ir][query]") {
    auto score = make_two_part_score();

    OrchestrationAnnotation oa1;
    oa1.part_id = PartId{100};
    oa1.start = SCORE_START;
    oa1.end = ScoreTime{3, Beat::zero()};
    oa1.role = TexturalRole::HarmonicFill;
    score.orchestration_annotations.push_back(oa1);

    OrchestrationAnnotation oa2;
    oa2.part_id = score.parts[1].id;
    oa2.start = SCORE_START;
    oa2.end = ScoreTime{3, Beat::zero()};
    oa2.role = TexturalRole::Melody;
    score.orchestration_annotations.push_back(oa2);

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{2, Beat::zero()};

    auto orch = query_orchestration(score, region);
    CHECK(orch.size() == 2);

    // Check roles are as assigned
    bool found_melody = false;
    bool found_fill = false;
    for (const auto& [pid, role] : orch) {
        if (role == TexturalRole::Melody) found_melody = true;
        if (role == TexturalRole::HarmonicFill) found_fill = true;
    }
    CHECK(found_melody);
    CHECK(found_fill);
}

TEST_CASE("query_parts_with_role filters by role", "[score-ir][query]") {
    auto score = make_two_part_score();

    OrchestrationAnnotation oa1;
    oa1.part_id = PartId{100};
    oa1.start = SCORE_START;
    oa1.end = ScoreTime{5, Beat::zero()};
    oa1.role = TexturalRole::Melody;
    score.orchestration_annotations.push_back(oa1);

    OrchestrationAnnotation oa2;
    oa2.part_id = score.parts[1].id;
    oa2.start = SCORE_START;
    oa2.end = ScoreTime{5, Beat::zero()};
    oa2.role = TexturalRole::BassLine;
    score.orchestration_annotations.push_back(oa2);

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{5, Beat::zero()};

    auto melody_parts = query_parts_with_role(score, TexturalRole::Melody, region);
    REQUIRE(melody_parts.size() == 1);
    CHECK(melody_parts[0] == PartId{100});

    auto bass_parts = query_parts_with_role(score, TexturalRole::BassLine, region);
    REQUIRE(bass_parts.size() == 1);
    CHECK(bass_parts[0] == score.parts[1].id);

    auto fill_parts = query_parts_with_role(score, TexturalRole::HarmonicFill, region);
    CHECK(fill_parts.empty());
}

TEST_CASE("query_pitch_content returns deduplicated sorted PCs", "[score-ir][query]") {
    auto score = make_valid_score(2);

    // Bar 1: C4 and E4
    auto& voice1 = score.parts[0].measures[0].voices[0];
    voice1.events.clear();
    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}}); // C4 → PC 0
    ng1.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}}); // E4 → PC 4
    ng1.duration = Beat{1, 1};
    voice1.events.push_back(Event{EventId{7001}, Beat::zero(), ng1});

    // Bar 2: C5 (duplicate PC 0) and G4
    auto& voice2 = score.parts[0].measures[1].voices[0];
    voice2.events.clear();
    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}}); // C5 → PC 0
    ng2.notes.push_back(Note{SpelledPitch{4, 0, 4}, VelocityValue{{}, 80}}); // G4 → PC 7
    ng2.duration = Beat{1, 1};
    voice2.events.push_back(Event{EventId{7002}, Beat::zero(), ng2});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{3, Beat::zero()};

    auto pcs = query_pitch_content(score, region);
    // Should be {0, 4, 7} — deduplicated and sorted
    REQUIRE(pcs.size() == 3);
    CHECK(pcs[0] == 0); // C
    CHECK(pcs[1] == 4); // E
    CHECK(pcs[2] == 7); // G
}

TEST_CASE("query_time_signature_at returns active time signature", "[score-ir][query]") {
    auto score = make_valid_score(4);

    // Default is 4/4 from bar 1
    auto ts1 = query_time_signature_at(score, 1);
    CHECK(ts1.denominator() == 4);

    // Add 3/4 starting at bar 3
    auto ts34 = make_time_signature(3, 4);
    REQUIRE(ts34.has_value());
    TimeSignatureEntry entry;
    entry.bar = 3;
    entry.time_signature = *ts34;
    score.time_map.push_back(entry);

    // Bar 2 should still be 4/4
    auto ts2 = query_time_signature_at(score, 2);
    CHECK(ts2.denominator() == 4);
    CHECK(ts2.numerator() == 4);

    // Bar 3 should now be 3/4
    auto ts3 = query_time_signature_at(score, 3);
    CHECK(ts3.denominator() == 4); // denominator stays 4
    // Check numerator encodes 3 beats
    CHECK(ts3.measure_duration() == ts34->measure_duration());
}

TEST_CASE("query_sections returns full section list", "[score-ir][query]") {
    auto score = make_valid_score(8);

    ScoreSection secA;
    secA.id = SectionId{1};
    secA.label = "A";
    secA.start = SCORE_START;
    secA.end = ScoreTime{5, Beat::zero()};
    secA.form_function = FormFunction::Expository;

    ScoreSection secB;
    secB.id = SectionId{2};
    secB.label = "B";
    secB.start = ScoreTime{5, Beat::zero()};
    secB.end = ScoreTime{9, Beat::zero()};
    secB.form_function = FormFunction::Developmental;

    score.section_map = {secA, secB};

    auto sections = query_sections(score);
    REQUIRE(sections.size() == 2);
    CHECK(sections[0].label == "A");
    CHECK(sections[1].label == "B");
}

TEST_CASE("query_form_summary produces correct entries", "[score-ir][query]") {
    auto score = make_valid_score(8);

    ScoreSection secA;
    secA.id = SectionId{1};
    secA.label = "Exposition";
    secA.start = SCORE_START;
    secA.end = ScoreTime{5, Beat::zero()};
    score.section_map.push_back(secA);

    ScoreSection secB;
    secB.id = SectionId{2};
    secB.label = "Development";
    secB.start = ScoreTime{5, Beat::zero()};
    secB.end = ScoreTime{9, Beat::zero()};
    score.section_map.push_back(secB);

    auto summary = query_form_summary(score);
    REQUIRE(summary.size() == 2);

    CHECK(summary[0].label == "Exposition");
    CHECK(summary[0].start == SCORE_START);
    CHECK(summary[0].tempo_bpm == 120.0);
    CHECK(summary[0].key.root.letter == 0); // C major

    CHECK(summary[1].label == "Development");
    CHECK(summary[1].start == ScoreTime{5, Beat::zero()});

    score.tempo_map.front().bpm = make_bpm(80);
    score.tempo_map.front().beat_unit = BeatUnit::DottedQuarter;
    summary = query_form_summary(score);
    CHECK(summary[0].tempo_bpm == 120.0);
}

// =============================================================================
// short_score family collapsing (§8.2.2)
// =============================================================================

TEST_CASE("short_score groups three families into three parts", "[score-ir][view]") {
    auto score = make_valid_score(1);

    // Add Violin (Strings family)
    PartDefinition violin_def;
    violin_def.name = "Violin";
    violin_def.abbreviation = "Vln.";
    violin_def.instrument_type = InstrumentType::Violin;
    (void)add_part(score, violin_def, 1);

    // Add Flute (Woodwinds family)
    PartDefinition flute_def;
    flute_def.name = "Flute";
    flute_def.abbreviation = "Fl.";
    flute_def.instrument_type = InstrumentType::Flute;
    (void)add_part(score, flute_def, 2);

    // Add Trumpet (Brass family)
    PartDefinition trumpet_def;
    trumpet_def.name = "Trumpet";
    trumpet_def.abbreviation = "Tpt.";
    trumpet_def.instrument_type = InstrumentType::Trumpet;
    (void)add_part(score, trumpet_def, 3);

    // Place a note in each non-piano part
    for (std::size_t i = 1; i < score.parts.size(); ++i) {
        auto& voice = score.parts[i].measures[0].voices[0];
        NoteGroup ng;
        ng.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}});
        ng.duration = Beat{1, 1};
        voice.events[0].payload = ng;
    }

    // Piano part has no notes — Keyboard family should be omitted
    auto result = require_reduction(short_score(score, ScoreId{2}));

    // Should have 3 parts: Strings, Woodwinds, Brass
    CHECK(result.parts.size() == 3);

    bool found_strings = false, found_woodwinds = false, found_brass = false;
    for (const auto& part : result.parts) {
        if (part.definition.name == "Strings") found_strings = true;
        if (part.definition.name == "Woodwinds") found_woodwinds = true;
        if (part.definition.name == "Brass") found_brass = true;
    }
    CHECK(found_strings);
    CHECK(found_woodwinds);
    CHECK(found_brass);
}

TEST_CASE("short_score merges two instruments in same family", "[score-ir][view]") {
    auto score = make_valid_score(1);

    // Remove the default piano
    score.parts.clear();

    // Add Violin and Viola (both Strings)
    PartDefinition violin_def;
    violin_def.name = "Violin";
    violin_def.abbreviation = "Vln.";
    violin_def.instrument_type = InstrumentType::Violin;
    (void)add_part(score, violin_def, 0);

    PartDefinition viola_def;
    viola_def.name = "Viola";
    viola_def.abbreviation = "Vla.";
    viola_def.instrument_type = InstrumentType::Viola;
    (void)add_part(score, viola_def, 1);

    // Place high note in Violin, low note in Viola
    auto& vln_voice = score.parts[0].measures[0].voices[0];
    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{4, 0, 5}, VelocityValue{{}, 80}}); // G5 (MIDI 79)
    ng1.duration = Beat{1, 1};
    vln_voice.events[0].payload = ng1;

    auto& vla_voice = score.parts[1].measures[0].voices[0];
    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{0, 0, 3}, VelocityValue{{}, 80}}); // C3 (MIDI 48)
    ng2.duration = Beat{1, 1};
    vla_voice.events[0].payload = ng2;

    auto result = require_reduction(short_score(score, ScoreId{2}));

    // Should merge into a single "Strings" part
    REQUIRE(result.parts.size() == 1);
    CHECK(result.parts[0].definition.name == "Strings");

    // Two voices: treble (G5) and bass (C3)
    REQUIRE(result.parts[0].measures[0].voices.size() == 2);
}

TEST_CASE("short_score splits notes at C4 boundary", "[score-ir][view]") {
    auto score = make_valid_score(1);

    // Place notes spanning the C4 boundary in the Piano part
    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();

    // G5 (MIDI 79) → treble, B3 (MIDI 59) → bass
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{4, 0, 5}, VelocityValue{{}, 80}}); // G5
    ng.notes.push_back(Note{SpelledPitch{6, 0, 3}, VelocityValue{{}, 80}}); // B3
    ng.duration = Beat{1, 1};
    voice.events.push_back(Event{EventId{9001}, Beat::zero(), ng});

    auto result = require_reduction(short_score(score, ScoreId{2}));

    REQUIRE(result.parts.size() == 1);
    auto& treble = result.parts[0].measures[0].voices[0];
    auto& bass = result.parts[0].measures[0].voices[1];

    // Treble should have G5
    auto* treble_ng = treble.events[0].as_note_group();
    if (treble_ng) {
        CHECK(midi_value(treble_ng->notes[0].pitch) >= 60);
    }

    // Bass should have B3
    bool bass_has_note = false;
    for (const auto& ev : bass.events) {
        auto* bng = ev.as_note_group();
        if (bng) {
            CHECK(midi_value(bng->notes[0].pitch) < 60);
            bass_has_note = true;
        }
    }
    CHECK(bass_has_note);
}

TEST_CASE("short_score omits families with only rests", "[score-ir][view]") {
    auto score = make_valid_score(1);

    // Add a Trumpet part with no notes
    PartDefinition trumpet_def;
    trumpet_def.name = "Trumpet";
    trumpet_def.abbreviation = "Tpt.";
    trumpet_def.instrument_type = InstrumentType::Trumpet;
    (void)add_part(score, trumpet_def, 1);

    // Place a note in the Piano (Keyboard family) only
    auto& voice = score.parts[0].measures[0].voices[0];
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng.duration = Beat{1, 1};
    voice.events[0].payload = ng;

    auto result = require_reduction(short_score(score, ScoreId{2}));

    // Only the Keyboard family should appear; Brass family omitted
    REQUIRE(result.parts.size() == 1);
    CHECK(result.parts[0].definition.name == "Keyboard");
}

// =============================================================================
// short_score inner-voice marking (§8.2.2)
// =============================================================================

TEST_CASE("short_score 3-note chord marks middle as Cue", "[score-ir][view][short-score]") {
    auto score = make_valid_score(1);
    score.parts.clear();

    // Violin with 3-note chord spanning the treble register
    PartDefinition violin_def;
    violin_def.name = "Violin";
    violin_def.abbreviation = "Vln.";
    violin_def.instrument_type = InstrumentType::Violin;
    (void)add_part(score, violin_def, 0);

    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}}); // C5 (MIDI 72)
    ng.notes.push_back(Note{SpelledPitch{2, 0, 5}, VelocityValue{{}, 80}}); // E5 (MIDI 76)
    ng.notes.push_back(Note{SpelledPitch{4, 0, 5}, VelocityValue{{}, 80}}); // G5 (MIDI 79)
    ng.duration = Beat{1, 1};
    voice.events.push_back(Event{EventId{12001}, Beat::zero(), ng});

    auto result = require_reduction(short_score(score, ScoreId{2}));
    REQUIRE(result.parts.size() == 1);

    // Treble voice should have the 3 notes; middle one (E5) should be Cue
    auto& treble = result.parts[0].measures[0].voices[0];
    int cue_count = 0;
    int normal_count = 0;
    for (const auto& ev : treble.events) {
        const auto* ng_ptr = ev.as_note_group();
        if (!ng_ptr) continue;
        for (const auto& note : ng_ptr->notes) {
            if (note.notation_head == NoteHeadType::Cue)
                ++cue_count;
            else
                ++normal_count;
        }
    }
    CHECK(cue_count == 1);    // E5 is the inner voice
    CHECK(normal_count == 2); // C5 (lowest) and G5 (highest)
}

TEST_CASE("short_score inner note has NoteHeadType::Cue", "[score-ir][view][short-score]") {
    auto score = make_valid_score(1);
    score.parts.clear();

    PartDefinition violin_def;
    violin_def.name = "Violin";
    violin_def.abbreviation = "Vln.";
    violin_def.instrument_type = InstrumentType::Violin;
    (void)add_part(score, violin_def, 0);

    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}}); // C5 (low)
    ng.notes.push_back(Note{SpelledPitch{1, 0, 5}, VelocityValue{{}, 80}}); // D5 (inner)
    ng.notes.push_back(Note{SpelledPitch{4, 0, 5}, VelocityValue{{}, 80}}); // G5 (high)
    ng.duration = Beat{1, 1};
    voice.events.push_back(Event{EventId{12010}, Beat::zero(), ng});

    auto result = require_reduction(short_score(score, ScoreId{2}));
    auto& treble = result.parts[0].measures[0].voices[0];
    for (const auto& ev : treble.events) {
        const auto* ng_ptr = ev.as_note_group();
        if (!ng_ptr) continue;
        for (const auto& note : ng_ptr->notes) {
            int mv = midi_value(note.pitch);
            if (mv == midi_value(SpelledPitch{1, 0, 5})) {
                CHECK(note.notation_head == NoteHeadType::Cue);
            }
        }
    }
}

TEST_CASE("short_score single note retains Normal notehead", "[score-ir][view][short-score]") {
    auto score = make_valid_score(1);
    score.parts.clear();

    PartDefinition violin_def;
    violin_def.name = "Violin";
    violin_def.abbreviation = "Vln.";
    violin_def.instrument_type = InstrumentType::Violin;
    (void)add_part(score, violin_def, 0);

    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}});
    ng.duration = Beat{1, 1};
    voice.events.push_back(Event{EventId{12020}, Beat::zero(), ng});

    auto result = require_reduction(short_score(score, ScoreId{2}));
    auto& treble = result.parts[0].measures[0].voices[0];
    for (const auto& ev : treble.events) {
        const auto* ng_ptr = ev.as_note_group();
        if (!ng_ptr) continue;
        for (const auto& note : ng_ptr->notes) {
            CHECK(note.notation_head != NoteHeadType::Cue);
        }
    }
}

TEST_CASE("short_score two notes at offset both Normal", "[score-ir][view][short-score]") {
    auto score = make_valid_score(1);
    score.parts.clear();

    PartDefinition violin_def;
    violin_def.name = "Violin";
    violin_def.abbreviation = "Vln.";
    violin_def.instrument_type = InstrumentType::Violin;
    (void)add_part(score, violin_def, 0);

    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}}); // C5
    ng.notes.push_back(Note{SpelledPitch{4, 0, 5}, VelocityValue{{}, 80}}); // G5
    ng.duration = Beat{1, 1};
    voice.events.push_back(Event{EventId{12030}, Beat::zero(), ng});

    auto result = require_reduction(short_score(score, ScoreId{2}));
    auto& treble = result.parts[0].measures[0].voices[0];
    for (const auto& ev : treble.events) {
        const auto* ng_ptr = ev.as_note_group();
        if (!ng_ptr) continue;
        for (const auto& note : ng_ptr->notes) {
            CHECK(note.notation_head != NoteHeadType::Cue);
        }
    }
}

// =============================================================================
// piano_reduction fidelity (§8.2.1)
// =============================================================================

TEST_CASE("piano_reduction melody note preserved as top voice with orchestration",
          "[score-ir][view][reduction]") {
    auto score = make_two_part_score();

    // Annotate violin as Melody role
    OrchestrationAnnotation oa;
    oa.part_id = score.parts[1].id; // Violin
    oa.start = SCORE_START;
    oa.end = ScoreTime{5, Beat::zero()};
    oa.role = TexturalRole::Melody;
    score.orchestration_annotations.push_back(oa);

    auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));
    REQUIRE(reduced.parts.size() == 1);

    // Bar 1 treble voice should contain the violin's E5 melody note
    auto& treble = reduced.parts[0].measures[0].voices[0];
    bool found_e5 = false;
    for (const auto& ev : treble.events) {
        const auto* ng = ev.as_note_group();
        if (!ng) continue;
        for (const auto& note : ng->notes) {
            // E5 = letter 2, octave 5 (MIDI 76)
            if (note.pitch.letter == 2 && note.pitch.octave == 5) found_e5 = true;
        }
    }
    CHECK(found_e5);
}

TEST_CASE("piano_reduction removes octave doublings", "[score-ir][view][reduction]") {
    auto score = make_valid_score(1);

    // Add a second part with an octave doubling
    PartDefinition violin_def;
    violin_def.name = "Violin";
    violin_def.abbreviation = "Vln.";
    violin_def.instrument_type = InstrumentType::Violin;
    (void)add_part(score, violin_def, 1);

    // Piano: C4 (MIDI 60)
    auto& piano_voice = score.parts[0].measures[0].voices[0];
    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng1.duration = Beat{1, 1};
    piano_voice.events[0].payload = ng1;

    // Violin: C5 (MIDI 72) — same pitch class, different octave
    auto& vln_voice = score.parts[1].measures[0].voices[0];
    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}});
    ng2.duration = Beat{1, 1};
    vln_voice.events[0].payload = ng2;

    // Add orchestration annotations to trigger post-processing
    OrchestrationAnnotation oa;
    oa.part_id = score.parts[1].id;
    oa.start = SCORE_START;
    oa.end = ScoreTime{2, Beat::zero()};
    oa.role = TexturalRole::Melody;
    score.orchestration_annotations.push_back(oa);

    auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));

    // Treble voice: C4 and C5 are same PC. After dedup, only one should remain.
    auto& treble = reduced.parts[0].measures[0].voices[0];
    int c_count = 0;
    for (const auto& ev : treble.events) {
        const auto* ng = ev.as_note_group();
        if (!ng) continue;
        for (const auto& note : ng->notes) {
            if (midi_value(note.pitch) % 12 == 0) ++c_count;
        }
    }
    CHECK(c_count == 1);
}

TEST_CASE("piano_reduction limits to 4 voices per staff", "[score-ir][view][reduction]") {
    auto score = make_valid_score(1);

    // Create 6 notes above MIDI 60 from multiple parts
    auto& piano_voice = score.parts[0].measures[0].voices[0];
    piano_voice.events.clear();
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 5}, VelocityValue{{}, 80}}); // C5
    ng.notes.push_back(Note{SpelledPitch{1, 0, 5}, VelocityValue{{}, 80}}); // D5
    ng.notes.push_back(Note{SpelledPitch{2, 0, 5}, VelocityValue{{}, 80}}); // E5
    ng.notes.push_back(Note{SpelledPitch{3, 0, 5}, VelocityValue{{}, 80}}); // F5
    ng.notes.push_back(Note{SpelledPitch{4, 0, 5}, VelocityValue{{}, 80}}); // G5
    ng.notes.push_back(Note{SpelledPitch{5, 0, 5}, VelocityValue{{}, 80}}); // A5
    ng.duration = Beat{1, 1};
    piano_voice.events.push_back(Event{EventId{11001}, Beat::zero(), ng});

    // Add orchestration to trigger post-processing
    OrchestrationAnnotation oa;
    oa.part_id = PartId{100};
    oa.start = SCORE_START;
    oa.end = ScoreTime{2, Beat::zero()};
    oa.role = TexturalRole::HarmonicFill;
    score.orchestration_annotations.push_back(oa);

    auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));

    // Count notes in treble voice at offset 0
    auto& treble = reduced.parts[0].measures[0].voices[0];
    int note_count = 0;
    for (const auto& ev : treble.events) {
        const auto* ng_ptr = ev.as_note_group();
        if (ng_ptr) note_count += static_cast<int>(ng_ptr->notes.size());
    }
    CHECK(note_count <= 4);
}

TEST_CASE("piano_reduction bass line preserved as bottom voice", "[score-ir][view][reduction]") {
    auto score = make_two_part_score();

    // Annotate piano as BassLine role
    OrchestrationAnnotation oa;
    oa.part_id = PartId{100}; // Piano — has C4 (MIDI 60)
    oa.start = SCORE_START;
    oa.end = ScoreTime{5, Beat::zero()};
    oa.role = TexturalRole::BassLine;
    score.orchestration_annotations.push_back(oa);

    // Add a low note to piano for the bass staff
    auto& piano_voice = score.parts[0].measures[0].voices[0];
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 3}, VelocityValue{{}, 80}}); // C3 (MIDI 48)
    ng.duration = Beat{1, 1};
    piano_voice.events[0].payload = ng;

    auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));

    // Bass voice should contain C3
    auto& bass = reduced.parts[0].measures[0].voices[1];
    bool found_c3 = false;
    for (const auto& ev : bass.events) {
        const auto* ng_ptr = ev.as_note_group();
        if (!ng_ptr) continue;
        for (const auto& note : ng_ptr->notes) {
            if (note.pitch.letter == 0 && note.pitch.octave == 3) found_c3 = true;
        }
    }
    CHECK(found_c3);
}

TEST_CASE("piano_reduction fallback without orchestration retains all notes",
          "[score-ir][view][reduction]") {
    auto score = make_two_part_score();

    // No orchestration annotations — should behave as before (no filtering)
    auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));
    REQUIRE(reduced.parts.size() == 1);

    // Both C4 (Piano) and E5 (Violin) should appear
    bool found_c4 = false;
    bool found_e5 = false;
    for (const auto& m : reduced.parts[0].measures) {
        for (const auto& v : m.voices) {
            for (const auto& ev : v.events) {
                const auto* ng = ev.as_note_group();
                if (!ng) continue;
                for (const auto& note : ng->notes) {
                    int mv = midi_value(note.pitch);
                    if (mv == 60) found_c4 = true;
                    if (note.pitch.letter == 2 && note.pitch.octave == 5) found_e5 = true;
                }
            }
        }
    }
    CHECK(found_c4);
    CHECK(found_e5);
}

namespace {

struct Chord {
    Beat offset;
    Beat duration;
    std::vector<SpelledPitch> pitches;
};

/// One 4/4 bar with a Part for each list of chords.
Score make_reduction_source(const std::vector<std::vector<Chord>>& parts) {
    auto score = make_valid_score(1);
    const Part model = score.parts[0];
    score.parts.clear();
    std::uint64_t event_id = 0;
    for (const auto& chords : parts) {
        Part part = model;
        part.id = PartId{score.parts.size() + 1};
        auto& events = part.measures[0].voices[0].events;
        events.clear();
        for (const auto& chord : chords) {
            NoteGroup group;
            group.duration = chord.duration;
            for (const auto& pitch : chord.pitches)
                group.notes.push_back(Note{pitch, VelocityValue{{}, 80}});
            events.push_back(Event{EventId{++event_id}, chord.offset, group});
        }
        score.parts.push_back(std::move(part));
    }
    return score;
}

void give_role(
    Score& score, std::uint64_t part, TexturalRole role, ScoreTime start, ScoreTime end) {
    OrchestrationAnnotation annotation{};
    annotation.part_id = PartId{part};
    annotation.start = start;
    annotation.end = end;
    annotation.role = role;
    score.orchestration_annotations.push_back(annotation);
}

using StaffNote = std::pair<Beat, int>;

/// Onset and MIDI pitch of every note on one staff of the first bar, in order.
std::vector<StaffNote> staff_notes(const Score& score, std::uint8_t staff) {
    std::vector<StaffNote> result;
    for (const auto& voice : score.parts.at(0).measures.at(0).voices) {
        if (voice.staff_index != staff) continue;
        for (const auto& event : voice.events)
            if (const auto* group = event.as_note_group())
                for (const auto& note : group->notes)
                    result.emplace_back(event.offset, midi_value(note.pitch));
    }
    std::ranges::sort(result);
    return result;
}

constexpr SpelledPitch C(std::int8_t octave) {
    return {0, 0, octave};
}
constexpr SpelledPitch D(std::int8_t octave) {
    return {1, 0, octave};
}
constexpr SpelledPitch E(std::int8_t octave) {
    return {2, 0, octave};
}
constexpr SpelledPitch F(std::int8_t octave) {
    return {3, 0, octave};
}
constexpr SpelledPitch G(std::int8_t octave) {
    return {4, 0, octave};
}
constexpr SpelledPitch A(std::int8_t octave) {
    return {5, 0, octave};
}
constexpr SpelledPitch B(std::int8_t octave) {
    return {6, 0, octave};
}

} // namespace

TEST_CASE("piano_reduction prefers the leading Part's note of a pitch class, then the outermost",
          "[score-ir][view][reduction]") {
    constexpr Beat half{1, 2};
    // Part 1 has the melody, Part 2 fills and Part 3 has the bass line.
    auto score = make_reduction_source({
        {{Beat::zero(), half, {C(5)}}, {half, half, {G(5)}}},
        {{Beat::zero(), half, {C(6), E(5), G(2)}}, {half, half, {C(5), C(6), E(2), E(3)}}},
        {{Beat::zero(), half, {E(2), G(3)}}, {half, half, {A(2)}}},
    });
    give_role(score, 1, TexturalRole::Melody, SCORE_START, ScoreTime{2, Beat::zero()});
    give_role(score, 3, TexturalRole::BassLine, SCORE_START, ScoreTime{2, Beat::zero()});
    REQUIRE(is_compilable(score));

    // The melody's C5 displaces the filler's higher C6, and the bass line's G3 the filler's
    // lower G2. At the half bar neither leading Part has a C or an E, so the outermost stay.
    const auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));
    CHECK(staff_notes(reduced, 0) ==
          std::vector<StaffNote>{{Beat::zero(), 72}, {Beat::zero(), 76}, {half, 79}, {half, 84}});
    CHECK(staff_notes(reduced, 1) ==
          std::vector<StaffNote>{{Beat::zero(), 40}, {Beat::zero(), 55}, {half, 40}, {half, 45}});

    // A role that ends at the half bar gives no preference after it.
    auto brief = make_reduction_source({
        {{Beat::zero(), half, {C(5)}}, {half, half, {C(5)}}},
        {{Beat::zero(), half, {C(6)}}, {half, half, {C(6)}}},
    });
    give_role(brief, 1, TexturalRole::Melody, SCORE_START, ScoreTime{1, half});
    CHECK(staff_notes(require_reduction(piano_reduction(brief, ScoreId{2})), 0) ==
          std::vector<StaffNote>{{Beat::zero(), 72}, {half, 84}});
}

TEST_CASE("piano_reduction keeps the leading note and the outermost three on each staff",
          "[score-ir][view][reduction]") {
    constexpr Beat whole{1, 1};
    auto score = make_reduction_source({
        {{Beat::zero(), whole, {C(5)}}},
        {{Beat::zero(), whole, {D(5), E(5), F(5), G(5), A(5), C(3), D(3), E(3), F(3), G(3)}}},
        {{Beat::zero(), whole, {B(3)}}},
    });
    give_role(score, 1, TexturalRole::Melody, SCORE_START, ScoreTime{2, Beat::zero()});
    give_role(score, 3, TexturalRole::BassLine, SCORE_START, ScoreTime{2, Beat::zero()});

    const auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));
    CHECK(staff_notes(reduced, 0) ==
          std::vector<StaffNote>{
              {Beat::zero(), 72}, {Beat::zero(), 77}, {Beat::zero(), 79}, {Beat::zero(), 81}});
    CHECK(staff_notes(reduced, 1) ==
          std::vector<StaffNote>{
              {Beat::zero(), 48}, {Beat::zero(), 50}, {Beat::zero(), 52}, {Beat::zero(), 59}});

    // Without annotations every note stays, on a two-staff piano Part divided at middle C.
    score.orchestration_annotations.clear();
    const auto full = require_reduction(piano_reduction(score, ScoreId{2}));
    CHECK(staff_notes(full, 0).size() == 6);
    CHECK(staff_notes(full, 1).size() == 6);
    REQUIRE(full.parts.size() == 1);
    CHECK(full.parts[0].definition.instrument_type == InstrumentType::Piano);
    CHECK(full.parts[0].definition.staff_count == 2);
    CHECK(full.parts[0].definition.staff_clefs == std::vector<Clef>{Clef::Treble, Clef::Bass});
}

TEST_CASE("piano_reduction assigns middle C to the treble staff and keeps octave doublings",
          "[score-ir][view][reduction]") {
    constexpr Beat whole{1, 1};
    const auto score = make_reduction_source({{{Beat::zero(), whole, {C(4), C(5), B(3), B(2)}}}});
    const auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));
    CHECK(staff_notes(reduced, 0) ==
          std::vector<StaffNote>{{Beat::zero(), 60}, {Beat::zero(), 72}});
    CHECK(staff_notes(reduced, 1) ==
          std::vector<StaffNote>{{Beat::zero(), 47}, {Beat::zero(), 59}});
}

TEST_CASE("piano_reduction divides at each change, ties the pieces and marks only the attack",
          "[score-ir][view][reduction]") {
    constexpr Beat half{1, 2};
    auto score = make_reduction_source({
        {{Beat::zero(), Beat{1, 1}, {C(5)}}},
        {{Beat::zero(), half, {E(5)}}, {half, half, {G(5)}}},
    });
    auto& held = std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload);
    held.notes[0].articulation = ArticulationType::Accent;
    held.notes[0].dynamic = DynamicLevel::f;
    held.notes[0].ornament = Ornament{};
    held.notes[0].technical = {TechnicalDirection{}};
    held.notes[0].lyrics = {LyricSyllable{"la", 1, LyricSyllabic::Single, false}};
    auto& moving = score.parts[1].measures[0].voices[0].events;
    std::get<NoteGroup>(moving[0].payload).notes[0].articulation = ArticulationType::GlissandoStart;
    std::get<NoteGroup>(moving[1].payload).notes[0].articulation = ArticulationType::GlissandoEnd;

    const auto reduced = require_reduction(piano_reduction(score, ScoreId{2}));
    CHECK(staff_notes(reduced, 0) ==
          std::vector<StaffNote>{{Beat::zero(), 72}, {Beat::zero(), 76}, {half, 72}, {half, 79}});
    for (const auto& event : reduced.parts[0].measures[0].voices[0].events) {
        const auto* group = event.as_note_group();
        REQUIRE(group != nullptr);
        CHECK(group->duration == half);
        for (const auto& note : group->notes) {
            CAPTURE(event.offset.to_float(), midi_value(note.pitch));
            const bool attack = note.pitch == C(5) && event.offset == Beat::zero();
            CHECK(note.tie_forward == attack);
            CHECK(note.articulation.has_value() == attack);
            CHECK(note.dynamic.has_value() == attack);
            CHECK(note.ornament.has_value() == attack);
            CHECK(note.technical.empty() != attack);
            CHECK(note.lyrics.empty());
        }
    }
}

// =============================================================================
// Extended Queries (§12.1, continued)
// =============================================================================

// =============================================================================
// part_extract cue notes (§8.2.3)
// =============================================================================

namespace {

/// Build a two-part score where the second part has long rest runs.
/// Part 0 (Flute) has notes in every bar; Part 1 (Clarinet) has rests.
Score make_cue_note_test_score(std::uint32_t total_bars = 8) {
    Score score;
    score.id = ScoreId{50};
    score.metadata.title = "Cue Test";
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

    // Part 0: Flute with E5 in every bar
    Part flute;
    flute.id = PartId{200};
    flute.definition.name = "Flute";
    flute.definition.abbreviation = "Fl.";
    flute.definition.instrument_type = InstrumentType::Flute;
    for (std::uint32_t bar = 1; bar <= total_bars; ++bar) {
        NoteGroup ng;
        ng.notes.push_back(Note{SpelledPitch{2, 0, 5}, VelocityValue{{}, 80}}); // E5
        ng.duration = Beat{1, 1};
        Event ev{EventId{bar * 100}, Beat::zero(), ng};
        Voice voice{0, {ev}, {}};
        Measure measure{bar, {voice}, std::nullopt, std::nullopt};
        flute.measures.push_back(measure);
    }
    score.parts.push_back(flute);

    // Part 1: Clarinet with all rests
    Part clarinet;
    clarinet.id = PartId{201};
    clarinet.definition.name = "Clarinet";
    clarinet.definition.abbreviation = "Cl.";
    clarinet.definition.instrument_type = InstrumentType::Clarinet;
    for (std::uint32_t bar = 1; bar <= total_bars; ++bar) {
        RestEvent rest{ts->measure_duration(), true};
        Event ev{EventId{bar * 100 + 50}, Beat::zero(), rest};
        Voice voice{0, {ev}, {}};
        Measure measure{bar, {voice}, std::nullopt, std::nullopt};
        clarinet.measures.push_back(measure);
    }
    score.parts.push_back(clarinet);

    return score;
}

} // anonymous namespace

TEST_CASE("part_extract inserts cue note after 4-bar rest (default threshold)",
          "[score-ir][view][cue]") {
    auto score = make_cue_note_test_score(8);

    // Clarinet has 8 bars of rest; flute has notes in every bar.
    // With threshold 4, a cue note should appear in the last rest bar
    // before the run breaks (here, entire score is rests so cue goes in bar 8).
    auto result = part_extract(score, ScoreId{2}, PartId{201});
    REQUIRE(result.has_value());
    auto& extracted = *result;

    REQUIRE(extracted.parts.size() == 1);
    auto& cl = extracted.parts[0];

    // The last bar (bar 8) should have a cue note inserted
    auto& last_voice = cl.measures[7].voices[0];
    bool found_cue = false;
    for (const auto& ev : last_voice.events) {
        const auto* ng = ev.as_note_group();
        if (ng && !ng->notes.empty() && ng->notes[0].notation_head == NoteHeadType::Cue) {
            found_cue = true;
        }
    }
    CHECK(found_cue);
}

TEST_CASE("part_extract cue allocation does not collide with imported high identifiers",
          "[score-ir][view][cue][identity]") {
    auto score = make_cue_note_test_score(8);
    score.parts[1].measures.back().voices[0].events[0].id =
        EventId{std::numeric_limits<std::uint64_t>::max()};

    const auto result = part_extract(score, ScoreId{2}, PartId{201});
    REQUIRE(result.has_value());
    const auto& cue_events = result->parts[0].measures.back().voices[0].events;
    REQUIRE(cue_events.size() == 2);
    CHECK(cue_events[0].id == EventId{1});
    CHECK(cue_events[1].id == EventId{2});
    CHECK(is_compilable(*result));
}

TEST_CASE("part_extract no cue note for 3-bar rest (below threshold)", "[score-ir][view][cue]") {
    auto score = make_cue_note_test_score(8);

    // Put a note in clarinet bar 1, so bars 2-4 are only 3 rests before bar 5 note
    auto& cl_voice_b1 = score.parts[1].measures[0].voices[0];
    NoteGroup ng;
    ng.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng.duration = Beat{1, 1};
    cl_voice_b1.events[0].payload = ng;

    // Also put a note in clarinet bar 5
    auto& cl_voice_b5 = score.parts[1].measures[4].voices[0];
    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}});
    ng2.duration = Beat{1, 1};
    cl_voice_b5.events[0].payload = ng2;

    auto extracted = part_extract(score, ScoreId{2}, PartId{201}).value();
    auto& cl = extracted.parts[0];

    // Bars 2-4 are 3 rests (below threshold of 4). No cue note expected there.
    for (std::uint32_t bar = 2; bar <= 4; ++bar) {
        auto& voice = cl.measures[bar - 1].voices[0];
        for (const auto& ev : voice.events) {
            const auto* ng_ptr = ev.as_note_group();
            if (ng_ptr && !ng_ptr->notes.empty()) {
                CHECK(ng_ptr->notes[0].notation_head != NoteHeadType::Cue);
            }
        }
    }
}

TEST_CASE("part_extract custom threshold of 2 triggers cue insertion", "[score-ir][view][cue]") {
    auto score = make_cue_note_test_score(8);

    // Place a note in clarinet bar 1 and bar 4, leaving bars 2-3 as 2-bar rest run
    auto& cl_b1 = score.parts[1].measures[0].voices[0];
    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng1.duration = Beat{1, 1};
    cl_b1.events[0].payload = ng1;

    auto& cl_b4 = score.parts[1].measures[3].voices[0];
    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}});
    ng2.duration = Beat{1, 1};
    cl_b4.events[0].payload = ng2;

    // Threshold of 2: bars 2-3 form a 2-bar rest run, which meets the threshold
    auto extracted = part_extract(score, ScoreId{2}, PartId{201}, 2).value();
    auto& cl = extracted.parts[0];

    // Cue note should be in bar 3 (last rest bar before bar 4's note)
    auto& cue_voice = cl.measures[2].voices[0];
    bool found_cue = false;
    for (const auto& ev : cue_voice.events) {
        const auto* ng_ptr = ev.as_note_group();
        if (ng_ptr && !ng_ptr->notes.empty() &&
            ng_ptr->notes[0].notation_head == NoteHeadType::Cue) {
            found_cue = true;
        }
    }
    CHECK(found_cue);
}

TEST_CASE("part_extract cue note has NoteHeadType::Cue", "[score-ir][view][cue]") {
    auto score = make_cue_note_test_score(8);

    auto extracted = part_extract(score, ScoreId{2}, PartId{201}).value();
    auto& cl = extracted.parts[0];

    // Find any cue note and verify its notation_head
    bool found = false;
    for (const auto& m : cl.measures) {
        for (const auto& v : m.voices) {
            for (const auto& ev : v.events) {
                const auto* ng = ev.as_note_group();
                if (!ng) continue;
                for (const auto& note : ng->notes) {
                    if (note.notation_head == NoteHeadType::Cue) {
                        found = true;
                    }
                }
            }
        }
    }
    CHECK(found);
}

TEST_CASE("part_extract cue pitch matches melody part with orchestration",
          "[score-ir][view][cue]") {
    auto score = make_cue_note_test_score(8);

    // Annotate flute as Melody role across the entire score
    OrchestrationAnnotation oa;
    oa.part_id = PartId{200}; // Flute
    oa.start = SCORE_START;
    oa.end = ScoreTime{9, Beat::zero()};
    oa.role = TexturalRole::Melody;
    score.orchestration_annotations.push_back(oa);

    auto extracted = part_extract(score, ScoreId{2}, PartId{201}).value();
    auto& cl = extracted.parts[0];

    // The cue note pitch should come from the flute melody (E5)
    for (const auto& m : cl.measures) {
        for (const auto& v : m.voices) {
            for (const auto& ev : v.events) {
                const auto* ng = ev.as_note_group();
                if (!ng) continue;
                for (const auto& note : ng->notes) {
                    if (note.notation_head == NoteHeadType::Cue) {
                        // Flute plays E5 (letter=2, octave=5)
                        CHECK(note.pitch.letter == 2);
                        CHECK(note.pitch.octave == 5);
                    }
                }
            }
        }
    }
}

TEST_CASE("query_find_motif locates pitch class pattern", "[score-ir][query]") {
    auto score = make_valid_score(4);

    // Place notes: C4, D4, E4, C4 across bars 1-2
    auto& voice = score.parts[0].measures[0].voices[0];
    voice.events.clear();

    // C4 (PC 0)
    NoteGroup ng1;
    ng1.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng1.duration = Beat{1, 4};
    voice.events.push_back(Event{EventId{8001}, Beat::zero(), ng1});

    // D4 (PC 2)
    NoteGroup ng2;
    ng2.notes.push_back(Note{SpelledPitch{1, 0, 4}, VelocityValue{{}, 80}});
    ng2.duration = Beat{1, 4};
    voice.events.push_back(Event{EventId{8002}, Beat{1, 4}, ng2});

    // E4 (PC 4)
    NoteGroup ng3;
    ng3.notes.push_back(Note{SpelledPitch{2, 0, 4}, VelocityValue{{}, 80}});
    ng3.duration = Beat{1, 4};
    voice.events.push_back(Event{EventId{8003}, Beat{1, 2}, ng3});

    // C4 again (PC 0)
    NoteGroup ng4;
    ng4.notes.push_back(Note{SpelledPitch{0, 0, 4}, VelocityValue{{}, 80}});
    ng4.duration = Beat{1, 4};
    voice.events.push_back(Event{EventId{8004}, Beat{3, 4}, ng4});

    ScoreRegion region;
    region.start = SCORE_START;
    region.end = ScoreTime{5, Beat::zero()};

    // Search for C-D-E (PCs 0, 2, 4)
    std::vector<PitchClass> pattern = {0, 2, 4};
    auto occurrences = query_find_motif(score, pattern, region);
    REQUIRE(occurrences.size() == 1);
    CHECK(occurrences[0].part_id == PartId{100});
    CHECK(occurrences[0].position == SCORE_START);

    // Search for pattern not present
    std::vector<PitchClass> absent = {0, 1, 2};
    auto none = query_find_motif(score, absent, region);
    CHECK(none.empty());
}

TEST_CASE("query_find_motif follows one Voice across barlines and ties", "[score-ir][query]") {
    auto score = make_valid_score(2);
    const auto whole = [](std::uint64_t id, SpelledPitch pitch, bool tie = false) {
        NoteGroup group;
        group.notes.push_back(Note{pitch, VelocityValue{{}, 80}});
        group.notes.back().tie_forward = tie;
        group.duration = Beat{1, 1};
        return Event{EventId{id}, Beat::zero(), group};
    };
    const SpelledPitch c4{0, 0, 4};
    const SpelledPitch e4{2, 0, 4};
    const SpelledPitch g3{4, 0, 3};
    auto& measures = score.parts[0].measures;
    measures[0].voices = {Voice{0, {whole(1, c4)}, {}}, Voice{1, {whole(2, g3)}, {}}};
    measures[1].voices = {Voice{0, {whole(3, e4)}, {}}, Voice{1, {whole(4, g3)}, {}}};
    const ScoreRegion all{SCORE_START, ScoreTime{3, Beat::zero()}, {}};

    REQUIRE(query_find_motif(score, {0, 4}, all).size() == 1);
    CHECK(query_find_motif(score, {0, 4}, all)[0].position == SCORE_START);
    CHECK(query_find_motif(score, {0, 7}, all).empty()); // C and G are in different Voices
    CHECK(query_find_motif(score, {7, 7}, all).size() == 1);

    measures[0].voices[1].events = {whole(5, g3, true)};
    CHECK(query_find_motif(score, {7, 7}, all).empty()); // one tied attack
    CHECK(query_find_motif(score, {7}, all).size() == 1);
}

TEST_CASE("exact projection separates held notes, releases and attacks", "[score-ir][projection]") {
    auto score = make_valid_score(1);
    auto& measure = score.parts[0].measures[0];
    Note held;
    held.pitch = SpelledPitch{0, 0, 5};
    Note e;
    e.pitch = SpelledPitch{2, 0, 5};
    Note g;
    g.pitch = SpelledPitch{4, 0, 5};
    measure.voices = {Voice{0,
                            {{EventId{10}, Beat::zero(), NoteGroup{{held}, Beat{1, 2}}},
                             {EventId{11}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}},
                            {}},
                      Voice{1,
                            {{EventId{12}, Beat::zero(), RestEvent{Beat{1, 4}, true}},
                             {EventId{13}, Beat{1, 4}, NoteGroup{{e, g}, Beat{1, 4}}},
                             {EventId{14}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}},
                            {}}};
    auto notes = project_symbolic_notes(score);
    REQUIRE(notes.has_value());
    REQUIRE(notes->size() == 3);
    CHECK((*notes)[0].part_id == score.parts[0].id);
    CHECK((*notes)[0].voice_index == 0);
    CHECK((*notes)[0].event_id == EventId{10});
    CHECK((*notes)[0].end == Beat{1, 2});
    const std::array<Beat, 2> bounds{Beat::zero(), Beat::one()};
    auto slices = partition_symbolic_notes(*notes, bounds);
    REQUIRE(slices.has_value());
    REQUIRE(slices->size() == 3);
    CHECK((*slices)[0].sounding_indices == std::vector<std::size_t>{0});
    CHECK((*slices)[1].start == Beat{1, 4});
    CHECK((*slices)[1].end == Beat{1, 2});
    CHECK((*slices)[1].sounding_indices == std::vector<std::size_t>{0, 1, 2});
    CHECK((*slices)[1].attack_indices == std::vector<std::size_t>{1, 2});
    CHECK((*slices)[2].sounding_indices.empty());

    for (const std::string view : {"piano", "short"}) {
        auto reduced =
            view == "piano" ? piano_reduction(score, ScoreId{2}) : short_score(score, ScoreId{2});
        REQUIRE(reduced.has_value());
        auto compilation = compile_to_midi(*reduced, 960);
        REQUIRE(compilation.has_value());
        REQUIRE(compilation->midi.notes.size() == 3);
        for (const auto& note : compilation->midi.notes) {
            if (note.note == 72) {
                CHECK(note.tick == 0);
                CHECK(note.duration_ticks == 1920);
            } else {
                CHECK((note.note == 76 || note.note == 79));
                CHECK(note.tick == 960);
                CHECK(note.duration_ticks == 960);
            }
        }
        const auto diagnostics = validate_score(*reduced);
        std::string errors;
        for (const auto& diagnostic : diagnostics)
            if (diagnostic.severity == ValidationSeverity::Error)
                errors += diagnostic.rule + ": " + diagnostic.message + "\n";
        CAPTURE(view, errors);
        CHECK(std::none_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& d) {
            return d.severity == ValidationSeverity::Error;
        }));
    }
}

TEST_CASE("projection folds individual ties across changing chord membership",
          "[score-ir][projection][tie]") {
    auto score = make_valid_score(1);
    Note c;
    c.pitch = SpelledPitch{0, 0, 4};
    c.tie_forward = true;
    Note tail = c;
    tail.tie_forward = false;
    Note e;
    e.pitch = SpelledPitch{2, 0, 4};
    auto& events = score.parts[0].measures[0].voices[0].events;
    events = {{EventId{10}, Beat::zero(), NoteGroup{{c}, Beat{1, 2}}},
              {EventId{11}, Beat{1, 2}, NoteGroup{{tail, e}, Beat{1, 4}}},
              {EventId{12}, Beat{3, 4}, RestEvent{Beat{1, 4}, true}}};
    auto notes = project_symbolic_notes(score);
    REQUIRE(notes.has_value());
    REQUIRE(notes->size() == 3);
    CHECK_FALSE((*notes)[1].attack);
    CHECK((*notes)[2].attack);
    auto folded = fold_symbolic_ties(*notes);
    REQUIRE(folded.has_value());
    REQUIRE(folded->size() == 2);
    CHECK((*folded)[0].event_id == EventId{10});
    CHECK((*folded)[0].start == Beat::zero());
    CHECK((*folded)[0].end == Beat{3, 4});
    ScoreRegion region;
    region.start = SCORE_START;
    region.end = {2, Beat::zero()};
    auto melody = query_melody_for(score, score.parts[0].id, region);
    REQUIRE(melody.size() == 2);
    CHECK(melody[0].duration == Beat{3, 4});
    CHECK(melody[1].pitch == e.pitch);
    CHECK(melody[1].position.beat == Beat{1, 2});

    SECTION("broken ties return an error") {
        std::get<NoteGroup>(events[1].payload)
            .notes.erase(std::get<NoteGroup>(events[1].payload).notes.begin());
        CHECK_FALSE(project_symbolic_notes(score).has_value());
    }
}

TEST_CASE("symbolic grace allocation remains distinct from MIDI performance timing",
          "[score-ir][projection][grace]") {
    auto score = make_valid_score(1);
    Note c;
    c.pitch = SpelledPitch{0, 0, 5};
    Note grace;
    grace.pitch = SpelledPitch{1, 0, 5};
    grace.grace = GraceType::Acciaccatura;
    score.parts[0].measures[0].voices = {
        Voice{0, {{EventId{10}, Beat::zero(), NoteGroup{{c}, Beat::one()}}}, {}},
        Voice{1,
              {{EventId{11}, Beat::zero(), NoteGroup{{grace}, Beat{1, 4}}},
               {EventId{12}, Beat{1, 4}, RestEvent{Beat{3, 4}, true}}},
              {}}};
    auto spans = project_symbolic_notes(score);
    REQUIRE(spans.has_value());
    REQUIRE(spans->size() == 2);
    CHECK((*spans)[1].grace);
    CHECK((*spans)[1].start == Beat::zero());
    CHECK((*spans)[1].end == Beat{1, 4});
    auto reduced = piano_reduction(score, ScoreId{2});
    REQUIRE(reduced.has_value());
    auto projected = project_symbolic_notes(*reduced);
    REQUIRE(projected.has_value());
    REQUIRE(projected->size() == 2);
    auto compilation = compile_to_midi(*reduced, 960);
    REQUIRE(compilation.has_value());
    REQUIRE(compilation->midi.notes.size() == 2);
    CHECK(compilation->midi.notes[1].tick == 840);
    CHECK(compilation->midi.notes[1].duration_ticks == 120);
}

TEST_CASE("reduction voice assignments preserve cross-bar independent unison ties",
          "[score-ir][projection][tie]") {
    auto score = make_valid_score(2);
    Note c;
    c.pitch = SpelledPitch{0, 0, 5};
    auto first = score.parts[0];
    first.id = PartId{200};
    first.measures[0].voices[0].events = {{EventId{20}, Beat::zero(), NoteGroup{{c}, Beat::one()}}};
    auto second = score.parts[0];
    second.id = PartId{201};
    c.tie_forward = true;
    second.measures[0].voices[0].events = {
        {EventId{21}, Beat::zero(), NoteGroup{{c}, Beat::one()}}};
    c.tie_forward = false;
    second.measures[1].voices[0].events = {
        {EventId{22}, Beat::zero(), NoteGroup{{c}, Beat::one()}}};
    first.measures[1].voices[0].events[0].id = EventId{23};
    score.parts = {first, second};
    auto reduced = piano_reduction(score, ScoreId{2});
    REQUIRE(reduced.has_value());
    auto spans = project_symbolic_notes(*reduced);
    REQUIRE(spans.has_value());
    auto folded = fold_symbolic_ties(*spans);
    REQUIRE(folded.has_value());
    REQUIRE(folded->size() == 2);
    CHECK((*folded)[0].end == Beat::one());
    CHECK((*folded)[1].end == Beat{2, 1});
}

TEST_CASE("reductions keep a tie that passes to another Voice", "[score-ir][projection][tie]") {
    auto score = make_valid_score(2);
    auto& part = score.parts[0];
    const auto tone = [](std::int8_t octave, std::optional<std::uint8_t> tie_voice = {}) {
        Note note;
        note.pitch = SpelledPitch{0, 0, octave};
        note.tie_forward = tie_voice.has_value();
        note.tie_voice = tie_voice;
        return note;
    };
    // The octave below overlaps itself between the Voices, so that each needs its own lane.
    part.measures[0].voices[0].events = {
        {EventId{20}, Beat::zero(), NoteGroup{{tone(5, 1), tone(4)}, Beat::one()}}};
    part.measures[0].voices.push_back(
        {1, {{EventId{21}, Beat::zero(), NoteGroup{{tone(4)}, Beat::one()}}}, {}});
    part.measures[1].voices[0].events = {{EventId{22}, Beat::zero(), RestEvent{Beat::one(), true}}};
    part.measures[1].voices.push_back(
        {1, {{EventId{23}, Beat::zero(), NoteGroup{{tone(5)}, Beat::one()}}}, {}});
    REQUIRE(is_compilable(score));

    for (const auto& reduced :
         {piano_reduction(score, ScoreId{2}), short_score(score, ScoreId{3})}) {
        REQUIRE(reduced.has_value());
        CHECK(is_compilable(*reduced));
        auto spans = project_symbolic_notes(*reduced);
        REQUIRE(spans.has_value());
        auto folded = fold_symbolic_ties(*spans);
        REQUIRE(folded.has_value());
        REQUIRE(folded->size() == 3);
        CHECK(std::ranges::count(*folded, Beat{2, 1}, &SymbolicNoteSpan::end) == 1);
    }
}

TEST_CASE("harmony interval queries cross meter changes and expire exactly",
          "[score-ir][projection][query]") {
    auto score = make_valid_score(4);
    score.time_map.push_back({2, *make_time_signature(3, 4)});
    HarmonicAnnotation annotation;
    annotation.position = SCORE_START;
    annotation.duration = Beat{5, 2}; // 4/4 + 3/4 + 3/4
    score.harmonic_annotations = {annotation};
    CHECK(query_harmony_range(score, {2, Beat::zero()}, {3, Beat::zero()}).size() == 1);
    CHECK(query_harmony_at(score, {3, Beat{1, 2}}).has_value());
    CHECK_FALSE(query_harmony_at(score, {4, Beat::zero()}).has_value());
    CHECK(query_harmony_range(score, {4, Beat::zero()}, {5, Beat::zero()}).empty());
}

TEST_CASE("harmony derives off-grid chords and same-root in-bar mode changes",
          "[score-ir][projection][harmony]") {
    auto score = make_valid_score(1);
    const auto chord = [](std::initializer_list<SpelledPitch> pitches, Beat duration) {
        NoteGroup group;
        group.duration = duration;
        for (const auto pitch : pitches) {
            Note note;
            note.pitch = pitch;
            group.notes.push_back(note);
        }
        return group;
    };
    auto& events = score.parts[0].measures[0].voices[0].events;
    events = {{EventId{10}, Beat::zero(), chord({{0, 0, 4}, {2, 0, 4}, {4, 0, 4}}, Beat{1, 8})},
              {EventId{11}, Beat{1, 8}, chord({{1, 0, 4}, {3, 0, 4}, {5, 0, 4}}, Beat{1, 8})},
              {EventId{12}, Beat{1, 4}, RestEvent{Beat{3, 4}, true}}};
    auto layer = derive_harmonic_layer(score);
    REQUIRE(layer.has_value());
    REQUIRE(layer->size() == 2);
    CHECK((*layer)[0].duration == Beat{1, 8});
    CHECK((*layer)[1].position.beat == Beat{1, 8});
    CHECK((*layer)[1].chord.root == 2);
    CHECK((*layer)[1].duration == Beat{1, 8});

    events = {{EventId{10}, Beat::zero(), chord({{0, 0, 4}, {2, 0, 4}, {4, 0, 4}}, Beat::one())}};
    auto minor = score.key_map[0];
    minor.position.beat = Beat{1, 8};
    minor.key.mode = *find_scale("minor");
    minor.key.accidentals = -3;
    score.key_map.push_back(minor);
    layer = derive_harmonic_layer(score);
    REQUIRE(layer.has_value());
    REQUIRE(layer->size() == 2);
    CHECK((*layer)[0].duration == Beat{1, 8});
    CHECK((*layer)[1].key_context.mode.name == "minor");
    CHECK((*layer)[1].position.beat == Beat{1, 8});
    CHECK((*layer)[1].duration == Beat{7, 8});
}

TEST_CASE("reduction reports its finite voice domain instead of truncating",
          "[score-ir][projection][boundary]") {
    auto score = make_valid_score(1);
    const auto prototype = score.parts[0];
    score.parts.clear();
    for (std::uint32_t index = 0; index < 256; ++index) {
        auto part = prototype;
        part.id = PartId{index + 1};
        Note c;
        c.pitch = SpelledPitch{0, 0, 5};
        part.measures[0].voices[0].events = {
            {EventId{index + 1}, Beat::zero(), NoteGroup{{c}, Beat::one()}}};
        score.parts.push_back(part);
    }
    auto reduced = piano_reduction(score, ScoreId{2});
    REQUIRE_FALSE(reduced.has_value());
    CHECK(reduced.error() == ErrorCode::ExcessiveVoices);
    score.parts.pop_back();
    reduced = piano_reduction(score, ScoreId{2});
    REQUIRE(reduced.has_value());
    CHECK(reduced->parts[0].measures[0].voices.size() == 256);
}

TEST_CASE("stale harmony refresh clips exact overlaps and commits only on success",
          "[score-ir][projection][harmony]") {
    auto score = make_valid_score(1);
    Note c;
    c.pitch = SpelledPitch{0, 0, 4};
    Note e;
    e.pitch = SpelledPitch{2, 0, 4};
    Note g;
    g.pitch = SpelledPitch{4, 0, 4};
    score.parts[0].measures[0].voices[0].events = {
        {EventId{10}, Beat::zero(), NoteGroup{{c, e, g}, Beat::one()}}};
    HarmonicAnnotation old;
    old.position = SCORE_START;
    old.duration = Beat::one();
    old.roman_numeral = "manual";
    score.harmonic_annotations = {old};
    ScoreRegion stale;
    stale.start = {1, Beat{1, 4}};
    stale.end = {1, Beat{1, 2}};
    score.stale_harmonic_regions = {stale, stale};
    REQUIRE(refresh_stale_regions(score).has_value());
    REQUIRE(score.harmonic_annotations.size() == 3);
    CHECK(score.harmonic_annotations[0].roman_numeral == "manual");
    CHECK(score.harmonic_annotations[0].duration == Beat{1, 4});
    CHECK(score.harmonic_annotations[1].position.beat == Beat{1, 4});
    CHECK(score.harmonic_annotations[1].roman_numeral == "I");
    CHECK(score.harmonic_annotations[1].duration == Beat{1, 4});
    CHECK(score.harmonic_annotations[2].position.beat == Beat{1, 2});
    CHECK(score.harmonic_annotations[2].duration == Beat{1, 2});
    CHECK(score.harmonic_annotations[2].roman_numeral == "manual");
    CHECK(score.stale_harmonic_regions.empty());
    score.stale_harmonic_regions = {stale};
    std::get<NoteGroup>(score.parts[0].measures[0].voices[0].events[0].payload)
        .notes[0]
        .tie_forward = true;
    REQUIRE_FALSE(refresh_stale_regions(score).has_value());
    CHECK(score.harmonic_annotations.size() == 3);
    CHECK(score.harmonic_annotations[0].roman_numeral == "manual");
    CHECK(score.stale_harmonic_regions.size() == 1);
}

TEST_CASE("validated duplicate-pitch notes preserve independent tie origins",
          "[score-ir][projection][tie]") {
    auto score = make_valid_score(1);
    Note tied;
    tied.pitch = SpelledPitch{0, 0, 5};
    tied.tie_forward = true;
    Note tail = tied;
    tail.tie_forward = false;
    Note untied = tail;
    auto& events = score.parts[0].measures[0].voices[0].events;
    SECTION("two independently tied unisons") {
        events = {{EventId{10}, Beat::zero(), NoteGroup{{tied, tied}, Beat{1, 4}}},
                  {EventId{11}, Beat{1, 4}, NoteGroup{{tail, tail}, Beat{1, 4}}},
                  {EventId{12}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}};
    }
    SECTION("an untied unison precedes the tied unison in its group") {
        events = {{EventId{10}, Beat::zero(), NoteGroup{{untied, tied}, Beat{1, 4}}},
                  {EventId{11}, Beat{1, 4}, NoteGroup{{tail}, Beat{1, 4}}},
                  {EventId{12}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}};
    }
    const auto diagnostics = validate_score(score);
    for (const auto& diagnostic : diagnostics) {
        INFO(diagnostic.rule + ": " + diagnostic.message);
        REQUIRE(diagnostic.severity != ValidationSeverity::Error);
    }
    auto projected = project_symbolic_notes(score);
    REQUIRE(projected.has_value());
    REQUIRE(projected->size() >= 3);
    REQUIRE((*projected)[0].attack_event_id == EventId{10});
    REQUIRE((*projected)[0].attack_note_index == 0);
    REQUIRE((*projected)[1].attack_event_id == EventId{10});
    REQUIRE((*projected)[1].attack_note_index == 1);
    REQUIRE_FALSE((*projected)[2].attack);
    REQUIRE((*projected)[2].attack_event_id == EventId{10});
    auto folded = fold_symbolic_ties(*projected);
    REQUIRE(folded.has_value());
    REQUIRE(folded->size() == 2);
    REQUIRE((*folded)[0].note_index == 0);
    REQUIRE((*folded)[1].note_index == 1);
    if (projected->size() == 4) {
        REQUIRE((*projected)[2].attack_note_index == 0);
        REQUIRE((*projected)[3].attack_note_index == 1);
        REQUIRE((*folded)[0].end == Beat{1, 2});
        REQUIRE((*folded)[1].end == Beat{1, 2});
    } else {
        REQUIRE((*projected)[2].attack_note_index == 1);
        REQUIRE((*folded)[0].end == Beat{1, 4});
        REQUIRE((*folded)[1].end == Beat{1, 2});
    }
}

TEST_CASE("S7 consumes tie continuations and checks exact adjacency",
          "[score-ir][projection][tie]") {
    auto score = make_valid_score(1);
    Note tied;
    tied.pitch = SpelledPitch{0, 0, 5};
    tied.tie_forward = true;
    Note tail = tied;
    tail.tie_forward = false;
    auto& events = score.parts[0].measures[0].voices[0].events;
    events = {{EventId{10}, Beat::zero(), NoteGroup{{tied, tied}, Beat{1, 4}}},
              {EventId{11}, Beat{1, 4}, NoteGroup{{tail}, Beat{1, 4}}},
              {EventId{12}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}};
    SECTION("two tie heads cannot consume one continuation") {}
    SECTION("a gap prevents continuation") {
        std::get<NoteGroup>(events[0].payload).notes.resize(1);
        events[1].offset = Beat{3, 8};
    }
    SECTION("an enharmonic spelling cannot continue a tie") {
        std::get<NoteGroup>(events[0].payload).notes.resize(1);
        std::get<NoteGroup>(events[1].payload).notes[0].pitch = SpelledPitch{6, 1, 4};
    }
    SECTION("a grace cannot continue a duration tie") {
        std::get<NoteGroup>(events[0].payload).notes.resize(1);
        std::get<NoteGroup>(events[1].payload).notes[0].grace = GraceType::Acciaccatura;
    }
    const auto diagnostics = validate_score(score);
    REQUIRE(std::count_if(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& d) {
                return d.rule == "S7" && d.error_code == ErrorCode::TieMismatch &&
                       d.severity == ValidationSeverity::Error;
            }) == 1);
    REQUIRE_FALSE(project_symbolic_notes(score).has_value());
}

TEST_CASE("note queries respect the bounds of time, Part and Voice they are given",
          "[score-ir][query]") {
    // Bar 1: piano C4 for half a bar, then D4; violin E5 for the whole bar. Bars 2 to 4 are silent.
    auto score = make_two_part_score();
    const PartId piano = score.parts[0].id;
    const PartId violin = score.parts[1].id;
    auto& events = score.parts[0].measures[0].voices[0].events;
    std::get<NoteGroup>(events[0].payload).duration = Beat{1, 2};
    events.push_back(events[0]);
    events[1].id = EventId{8101};
    events[1].offset = Beat{1, 2};
    std::get<NoteGroup>(events[1].payload).notes[0].pitch = SpelledPitch{1, 0, 4};
    REQUIRE(is_compilable(score));

    // A Part plays until its last note ends, that instant excluded.
    CHECK(query_parts_playing_at(score, {1, Beat{15, 16}}) == std::vector<PartId>{piano, violin});
    CHECK(query_parts_playing_at(score, {2, Beat::zero()}).empty());

    const ScoreRegion second_half{{1, Beat{1, 2}}, {2, Beat::zero()}, {}};
    CHECK(query_pitch_content(score, second_half) == std::vector<PitchClass>{2});
    const ScoreRegion piano_bar{SCORE_START, {2, Beat::zero()}, {piano}};
    CHECK(query_pitch_content(score, piano_bar) == std::vector<PitchClass>{0, 2});

    // The range keeps the extremes wherever they stand: here the highest note comes first.
    std::get<NoteGroup>(events[0].payload).notes[0].pitch = SpelledPitch{4, 0, 5};
    const auto range = query_pitch_range(score, piano, piano_bar);
    REQUIRE(range.has_value());
    CHECK(range->first == SpelledPitch{1, 0, 4});
    CHECK(range->second == SpelledPitch{4, 0, 5});
}

TEST_CASE("orchestration queries keep to the Parts and time of their region", "[score-ir][query]") {
    auto score = make_two_part_score();
    const PartId piano = score.parts[0].id;
    const PartId violin = score.parts[1].id;
    const auto annotate = [&](PartId part, std::uint32_t from, std::uint32_t to) {
        OrchestrationAnnotation annotation{};
        annotation.part_id = part;
        annotation.start = {from, Beat::zero()};
        annotation.end = {to, Beat::zero()};
        annotation.role = TexturalRole::Melody;
        score.orchestration_annotations.push_back(annotation);
    };
    annotate(piano, 1, 2);
    annotate(violin, 1, 3);
    annotate(piano, 3, 4);

    using Roles = std::vector<std::pair<PartId, TexturalRole>>;
    const ScoreRegion second_bar{{2, Beat::zero()}, {3, Beat::zero()}, {}};
    CHECK(query_orchestration(score, second_bar) == Roles{{violin, TexturalRole::Melody}});
    CHECK(query_parts_with_role(score, TexturalRole::Melody, second_bar) ==
          std::vector<PartId>{violin});

    const ScoreRegion of_piano{SCORE_START, {5, Beat::zero()}, {piano}};
    CHECK(query_orchestration(score, of_piano) ==
          Roles{{piano, TexturalRole::Melody}, {piano, TexturalRole::Melody}});
    CHECK(query_parts_with_role(score, TexturalRole::Melody, of_piano) ==
          std::vector<PartId>{piano});
    CHECK(query_parts_with_role(score, TexturalRole::BassLine, of_piano).empty());
}

TEST_CASE("section queries report the innermost section and the key in force at its start",
          "[score-ir][query]") {
    auto score = make_valid_score(8);
    ScoreSection inner;
    inner.id = SectionId{2};
    inner.label = "Second group";
    inner.start = {3, Beat::zero()};
    inner.end = {5, Beat::zero()};
    ScoreSection outer;
    outer.id = SectionId{1};
    outer.label = "Exposition";
    outer.start = SCORE_START;
    outer.end = {5, Beat::zero()};
    outer.children = {inner};
    ScoreSection next;
    next.id = SectionId{3};
    next.label = "Development";
    next.start = {5, Beat::zero()};
    next.end = {9, Beat::zero()};
    score.section_map = {outer, next};
    auto dominant = score.key_map[0];
    dominant.position = {4, Beat::zero()};
    dominant.key.root = SpelledPitch{4, 0, 4};
    dominant.key.accidentals = 1;
    score.key_map.push_back(dominant);

    CHECK(query_section_at(score, {2, Beat{3, 4}})->label == "Exposition");
    CHECK(query_section_at(score, {3, Beat::zero()})->label == "Second group");
    CHECK(query_section_at(score, {4, Beat{3, 4}})->label == "Second group");
    CHECK(query_section_at(score, {5, Beat::zero()})->label == "Development");
    CHECK_FALSE(query_section_at(score, {9, Beat::zero()}).has_value());

    const auto summary = query_form_summary(score);
    REQUIRE(summary.size() == 2);
    CHECK(summary[0].key.accidentals == 0);
    CHECK(summary[1].key.accidentals == 1);
    CHECK(summary[1].key.root == SpelledPitch{4, 0, 4});
    CHECK(summary[1].end == ScoreTime{9, Beat::zero()});
}

TEST_CASE("a chord counts as one attack of a motif", "[score-ir][query]") {
    auto score = make_valid_score(1);
    const auto chord = [](std::uint64_t id, Beat offset, SpelledPitch low, SpelledPitch high) {
        NoteGroup group;
        group.notes = {Note{low, VelocityValue{{}, 80}}, Note{high, VelocityValue{{}, 80}}};
        group.duration = Beat{1, 2};
        return Event{EventId{id}, offset, group};
    };
    score.parts[0].measures[0].voices[0].events = {chord(1, Beat::zero(), {0, 0, 4}, {2, 0, 4}),
                                                   chord(2, Beat{1, 2}, {1, 0, 4}, {3, 0, 4})};
    REQUIRE(is_compilable(score));
    const ScoreRegion bar{SCORE_START, {2, Beat::zero()}, {}};
    // C and D are successive attacks; the E sounding with C is not an attack between them.
    CHECK(query_find_motif(score, {0, 2}, bar).size() == 1);
    CHECK(query_find_motif(score, {0, 4}, bar).empty());
}
