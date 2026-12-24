/**
 * @file validation_clauses_test.cpp
 * @brief One defect per clause of the structural validation rules (Score IR §10.2)
 *
 * Several rules have more than one clause. Every row breaks a single clause of an otherwise valid
 * score, so that a clause that is no longer enforced cannot hide behind its neighbours.
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <string>
#include <string_view>
#include <sunny/core/score/time.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/core/score/workflows.hpp>
#include <vector>

using namespace sunny::core;

namespace {

/// Two bars of 4/4 for one piano: C4 D4 E4 F4 as quarter notes, then a bar of rest.
Score make_base_score() {
    ScoreSpec spec;
    spec.title = "Clauses";
    spec.total_bars = 2;
    spec.bpm = 120.0;
    spec.key_root = SpelledPitch{0, 0, 4};
    spec.time_sig_num = 4;
    spec.time_sig_den = 4;
    PartDefinition piano;
    piano.name = "Piano";
    piano.abbreviation = "Pno.";
    piano.instrument_type = InstrumentType::Piano;
    piano.range = PitchRange{
        SpelledPitch{5, 0, 0}, SpelledPitch{0, 0, 8}, SpelledPitch{0, 0, 3}, SpelledPitch{0, 0, 6}};
    spec.parts.push_back(piano);
    auto score = create_score(spec).value();
    auto& events = score.parts[0].measures[0].voices[0].events;
    events.clear();
    for (std::uint8_t i = 0; i < 4; ++i) {
        NoteGroup group;
        group.notes = {Note{SpelledPitch{i, 0, 4}, VelocityValue{std::nullopt, 80}}};
        group.duration = Beat{1, 4};
        events.push_back(Event{EventId{101U + i}, Beat{i, 4}, group});
    }
    return score;
}

Voice& voice_of(Score& score, std::size_t bar = 1) {
    return score.parts[0].measures[bar - 1].voices[0];
}

NoteGroup& group_of(Score& score, std::size_t index) {
    return std::get<NoteGroup>(voice_of(score).events[index].payload);
}

void add_beam(Score& score, std::uint64_t id, std::vector<EventId> members) {
    voice_of(score).beam_groups.push_back(BeamGroup{BeamGroupId{id}, std::move(members), {}});
}

/// Eighth notes, which a beam may join, in the first bar.
void use_eighths(Score& score) {
    auto& voice = voice_of(score);
    for (std::uint8_t i = 0; i < 4; ++i) {
        group_of(score, i).duration = Beat{1, 8};
        voice.events[i].offset = Beat{i, 8};
    }
    voice.events.push_back(Event{EventId{105}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}});
}

void add_direction(
    Score& score, std::uint64_t id, Beat offset, DirectionType type, std::int8_t shift = 0) {
    ScoreDirection direction;
    direction.type = type;
    direction.ottava_shift = shift;
    auto& events = voice_of(score, 2).events;
    const auto at = std::ranges::find_if(events, [&](const Event& e) { return offset < e.offset; });
    events.insert(at, Event{EventId{id}, offset, direction});
}

/// A C major triad annotated for the first bar.
HarmonicAnnotation tonic_annotation() {
    HarmonicAnnotation annotation;
    annotation.position = SCORE_START;
    annotation.duration = Beat{1, 1};
    annotation.roman_numeral = "I";
    annotation.function = ScoreHarmonicFunction::Tonic;
    annotation.chord.notes = {MidiNote{60}, MidiNote{64}, MidiNote{67}};
    annotation.chord.root = 0;
    annotation.chord.quality = "major";
    annotation.key_context.root = SpelledPitch{0, 0, 4};
    annotation.key_context.accidentals = 0;
    return annotation;
}

OrchestrationAnnotation role(const Score& score, TexturalRole texture) {
    OrchestrationAnnotation annotation{};
    annotation.part_id = score.parts[0].id;
    annotation.start = SCORE_START;
    annotation.end = {2, Beat::zero()};
    annotation.role = texture;
    return annotation;
}

void set_lyric(Score& score,
               std::size_t index,
               LyricSyllabic syllabic,
               bool extend = false,
               std::uint16_t verse = 1) {
    group_of(score, index).notes[0].lyrics.push_back(LyricSyllable{"la", verse, syllabic, extend});
}

TempoEvent tempo_at(ScoreTime position, int bpm, TempoTransitionType transition) {
    TempoEvent event;
    event.position = position;
    event.bpm = make_bpm(bpm);
    event.beat_unit = event.old_unit = event.new_unit = BeatUnit::Quarter;
    event.transition_type = transition;
    event.linear_duration = Beat::zero();
    return event;
}

/// The error-code domain that §14.3 reserves for the Score IR.
bool has_score_error_code(const Diagnostic& diagnostic) {
    const int code = static_cast<int>(diagnostic.error_code);
    return 5000 <= code && code <= 5699;
}

struct Clause {
    std::string_view rule;
    std::string_view message; ///< Fragment that identifies the clause
    std::function<void(Score&)> violate;
};

void check_clauses(const std::vector<Clause>& clauses) {
    const auto reported = [](const Score& score, const Clause& clause) {
        return std::ranges::count_if(validate_structural(score), [&](const Diagnostic& d) {
            return d.rule == clause.rule && d.severity == ValidationSeverity::Error &&
                   d.message.find(clause.message) != std::string::npos;
        });
    };
    const auto base = make_base_score();
    REQUIRE(is_compilable(base));
    for (const auto& clause : clauses) {
        CAPTURE(clause.rule, clause.message);
        CHECK(reported(base, clause) == 0);
        auto score = base;
        clause.violate(score);
        CHECK(reported(score, clause) >= 1);
        CHECK_FALSE(is_compilable(score));
        for (const auto& diagnostic : validate_structural(score))
            CHECK(has_score_error_code(diagnostic));
    }
}

} // namespace

TEST_CASE("S2 to S6 and S13 reject each single topology defect", "[score-ir][validation]") {
    check_clauses({
        {"S2",
         "do not contiguously fill",
         [](Score& s) {
             // The bar ends in time, but the second quarter of it belongs to no event.
             voice_of(s, 2).events = {
                 Event{EventId{201}, Beat::zero(), RestEvent{Beat{1, 4}, true}},
                 Event{EventId{202}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}};
         }},
        {"S3",
         "Overlapping events",
         [](Score& s) {
             voice_of(s, 2).events = {
                 Event{EventId{201}, Beat::zero(), RestEvent{Beat{3, 4}, true}},
                 Event{EventId{202}, Beat{1, 2}, RestEvent{Beat{1, 2}, true}}};
         }},
        {"S5",
         "outside the score",
         [](Score& s) {
             s.time_map.push_back(TimeSignatureEntry{3, make_time_signature(3, 4).value()});
         }},
        {"S6",
         "outside the score",
         [](Score& s) {
             s.key_map.push_back(s.key_map[0]);
             s.key_map[1].position = {1, Beat{5, 4}};
         }},
        {"S13",
         "Duplicate PartId",
         [](Score& s) {
             auto copy = s.parts[0];
             std::uint64_t id = 300;
             for (auto& measure : copy.measures)
                 for (auto& voice : measure.voices)
                     for (auto& event : voice.events)
                         event.id = EventId{++id};
             s.parts.push_back(copy);
         }},
    });
}

TEST_CASE("S14 rejects each single BeamGroup and tuplet reference defect",
          "[score-ir][validation]") {
    check_clauses({
        {"S14",
         "Duplicate BeamGroupId",
         [](Score& s) {
             use_eighths(s);
             add_beam(s, 7, {EventId{101}, EventId{102}});
             add_beam(s, 7, {EventId{103}, EventId{104}});
             for (std::size_t i = 0; i < 4; ++i)
                 group_of(s, i).beam_group = BeamGroupId{7};
         }},
        {"S14",
         "duplicate EventId",
         [](Score& s) {
             use_eighths(s);
             add_beam(s, 7, {EventId{101}, EventId{102}, EventId{102}});
             group_of(s, 0).beam_group = group_of(s, 1).beam_group = BeamGroupId{7};
         }},
        {"S14",
         "non-existent EventId",
         [](Score& s) {
             use_eighths(s);
             add_beam(s, 7, {EventId{101}, EventId{102}, EventId{999}});
             group_of(s, 0).beam_group = group_of(s, 1).beam_group = BeamGroupId{7};
         }},
        {"S14",
         "not a NoteGroup or RestEvent",
         [](Score& s) {
             use_eighths(s);
             ScoreDirection text;
             text.text = "dolce";
             auto& events = voice_of(s).events;
             events.insert(events.begin() + 1, Event{EventId{150}, Beat{1, 8}, text});
             add_beam(s, 7, {EventId{101}, EventId{150}, EventId{102}});
             group_of(s, 0).beam_group = group_of(s, 2).beam_group = BeamGroupId{7};
         }},
        {"S14",
         "more than one BeamGroup",
         [](Score& s) {
             use_eighths(s);
             add_beam(s, 7, {EventId{101}, EventId{102}});
             add_beam(s, 8, {EventId{102}, EventId{103}});
             group_of(s, 0).beam_group = group_of(s, 1).beam_group = BeamGroupId{7};
             group_of(s, 2).beam_group = BeamGroupId{8};
         }},
        {"S14",
         "does not name a containing",
         [](Score& s) { group_of(s, 0).beam_group = BeamGroupId{7}; }},
        {"S14",
         "nested_in references unknown",
         [](Score& s) {
             // A triplet of quarters in a half note, inside a tuplet that does not exist.
             auto& events = voice_of(s).events;
             const TupletContext context{TupletId{5}, 3, 2, Beat{1, 4}, TupletId{6}};
             for (std::uint8_t i = 0; i < 3; ++i) {
                 group_of(s, i).duration = Beat{1, 6};
                 group_of(s, i).tuplet_context = context;
                 events[i].offset = Beat{i, 6};
             }
             group_of(s, 3).duration = Beat{1, 2};
             events[3].offset = Beat{1, 2};
         }},
    });
}

TEST_CASE("S15 and S16 reject each single analysis defect", "[score-ir][validation]") {
    check_clauses({
        {"S15",
         "not sorted",
         [](Score& s) {
             s.harmonic_annotations = {tonic_annotation(), tonic_annotation()};
             s.harmonic_annotations[0].position = {2, Beat::zero()};
         }},
        {"S15",
         "overlap",
         [](Score& s) {
             s.harmonic_annotations = {tonic_annotation(), tonic_annotation()};
             s.harmonic_annotations[1].position = {1, Beat{3, 4}};
             s.harmonic_annotations[1].duration = Beat{1, 4};
         }},
        {"S15",
         "in-score point",
         [](Score& s) {
             s.harmonic_annotations = {tonic_annotation()};
             s.harmonic_annotations[0].duration = Beat::zero();
         }},
        {"S15",
         "exceeds the score extent",
         [](Score& s) {
             s.harmonic_annotations = {tonic_annotation()};
             s.harmonic_annotations[0].duration = Beat{9, 4};
         }},
        {"S16",
         "role is outside",
         [](Score& s) { s.orchestration_annotations = {role(s, static_cast<TexturalRole>(200))}; }},
        {"S16",
         "missing Part",
         [](Score& s) {
             s.orchestration_annotations = {role(s, TexturalRole::Melody)};
             s.orchestration_annotations[0].part_id = PartId{999};
         }},
        {"S16",
         "non-empty in-score Part span",
         [](Score& s) {
             s.orchestration_annotations = {role(s, TexturalRole::Melody)};
             s.orchestration_annotations[0].end = SCORE_START;
         }},
        {"S16",
         "missing pedal_pitch",
         [](Score& s) { s.orchestration_annotations = {role(s, TexturalRole::PedalTone)}; }},
        {"S16",
         "dialogue_partner",
         [](Score& s) {
             s.orchestration_annotations = {role(s, TexturalRole::Dialogue)};
             s.orchestration_annotations[0].dialogue_partner = s.parts[0].id;
         }},
        {"S16",
         "may not overlap",
         [](Score& s) {
             s.orchestration_annotations = {role(s, TexturalRole::Melody),
                                            role(s, TexturalRole::Tutti)};
             s.orchestration_annotations[1].start = {1, Beat{3, 4}};
         }},
    });
}

TEST_CASE("S19, S20 and S22 reject each value outside its enumeration or domain",
          "[score-ir][validation]") {
    check_clauses({
        {"S19",
         "outside the modelled enum",
         [](Score& s) { add_direction(s, 201, Beat::zero(), static_cast<DirectionType>(200)); }},
        {"S20",
         "Hairpin contains an out-of-domain",
         [](Score& s) {
             s.parts[0].hairpins = {
                 Hairpin{SCORE_START, {2, Beat::zero()}, static_cast<HairpinType>(9), {}}};
         }},
        {"S20",
         "PartDirective contains an out-of-domain",
         [](Score& s) {
             s.parts[0].part_directives = {
                 PartDirective{SCORE_START, {2, Beat::zero()}, static_cast<DirectiveType>(99), 0}};
         }},
        {"S22",
         "staff_count must be at least one",
         [](Score& s) { s.parts[0].definition.staff_count = 0; }},
        {"S22",
         "default clef",
         [](Score& s) { s.parts[0].definition.clef = static_cast<Clef>(99); }},
        {"S22",
         "staff_clefs contains",
         [](Score& s) {
             s.parts[0].definition.staff_count = 2;
             s.parts[0].definition.staff_clefs = {Clef::Treble, static_cast<Clef>(99)};
         }},
    });
}

TEST_CASE("S23 rejects each single paired-notation defect", "[score-ir][validation]") {
    using enum ArticulationType;
    using enum DirectionType;
    check_clauses({
        {"S23",
         "Overlapping slurs",
         [](Score& s) {
             group_of(s, 0).slur_start = group_of(s, 1).slur_start = true;
             group_of(s, 2).slur_end = true;
         }},
        {"S23", "Slur start has no stop", [](Score& s) { group_of(s, 0).slur_start = true; }},
        {"S23",
         "Concurrent chord glissandi",
         [](Score& s) {
             for (std::size_t i = 0; i < 2; ++i) {
                 auto& notes = group_of(s, i).notes;
                 notes.push_back(notes[0]);
                 notes[1].pitch.octave = 5;
                 notes[0].articulation = notes[1].articulation = i ? GlissandoEnd : GlissandoStart;
             }
         }},
        {"S23",
         "Glissando stop has no active start",
         [](Score& s) { group_of(s, 1).notes[0].articulation = GlissandoEnd; }},
        {"S23",
         "Overlapping glissandi",
         [](Score& s) {
             group_of(s, 0).notes[0].articulation = GlissandoStart;
             group_of(s, 1).notes[0].articulation = GlissandoStart;
             group_of(s, 2).notes[0].articulation = GlissandoEnd;
         }},
        {"S23",
         "Multiple ottava endpoints",
         [](Score& s) {
             add_direction(s, 201, Beat::zero(), OttavaStart, 12);
             add_direction(s, 202, Beat{1, 2}, OttavaEnd);
             add_direction(s, 203, Beat{1, 2}, OttavaStart, 12);
             add_direction(s, 204, Beat{3, 4}, OttavaEnd);
         }},
        {"S23",
         "Overlapping ottavas",
         [](Score& s) {
             add_direction(s, 201, Beat::zero(), OttavaStart, 12);
             add_direction(s, 202, Beat{1, 4}, OttavaStart, 12);
             add_direction(s, 203, Beat{1, 2}, OttavaEnd);
         }},
        {"S23",
         "Ottava stop has no active start",
         [](Score& s) { add_direction(s, 201, Beat{1, 2}, OttavaEnd); }},
        {"S23",
         "Ottava start has no stop",
         [](Score& s) { add_direction(s, 201, Beat{1, 2}, OttavaStart, 12); }},
        {"S23",
         "Multiple pedal endpoints",
         [](Score& s) {
             add_direction(s, 201, Beat::zero(), PedalDown);
             add_direction(s, 202, Beat{1, 2}, PedalUp);
             add_direction(s, 203, Beat{1, 2}, PedalDown);
         }},
        {"S23",
         "Repeated PedalDown",
         [](Score& s) {
             add_direction(s, 201, Beat::zero(), PedalDown);
             add_direction(s, 202, Beat{1, 2}, PedalDown);
         }},
        {"S23",
         "spans may not overlap",
         [](Score& s) {
             s.parts[0].part_directives = {
                 PartDirective{SCORE_START, {2, Beat::zero()}, DirectiveType::SustainingPedal, 0},
                 PartDirective{
                     {1, Beat{1, 2}}, {2, Beat{1, 2}}, DirectiveType::SustainingPedal, 0}};
         }},
    });
}

TEST_CASE("S24 rejects each single tempo-transition defect", "[score-ir][validation]") {
    check_clauses({
        {"S24",
         "transition type is outside",
         [](Score& s) {
             s.tempo_map.push_back(
                 tempo_at({2, Beat::zero()}, 90, static_cast<TempoTransitionType>(9)));
         }},
        {"S24",
         "must have positive duration",
         [](Score& s) {
             s.tempo_map.push_back(tempo_at({2, Beat::zero()}, 90, TempoTransitionType::Linear));
         }},
        {"S24",
         "beat_unit must equal new_unit",
         [](Score& s) {
             // The old quarter becomes the new half, so 120 quarters equal 120 halves; the event
             // states its rate in quarters.
             auto event = tempo_at({2, Beat::zero()}, 240, TempoTransitionType::MetricModulation);
             event.new_unit = BeatUnit::Half;
             s.tempo_map.push_back(event);
         }},
        {"S24",
         "exceeds exact rational arithmetic",
         [](Score& s) {
             // Twice the first rate, as old quarter = new half asks for, does not fit 64 bits.
             s.tempo_map[0].bpm = PositiveRational{std::int64_t{1} << 62, 1};
             auto event = tempo_at({2, Beat::zero()}, 240, TempoTransitionType::MetricModulation);
             event.beat_unit = event.new_unit = BeatUnit::Half;
             s.tempo_map.push_back(event);
         }},
    });
}

TEST_CASE("S26 rejects each single lyric-topology defect", "[score-ir][validation]") {
    using enum LyricSyllabic;
    check_clauses({
        {"S26",
         "only to ordinary NoteGroups",
         [](Score& s) {
             NoteGroup grace;
             grace.notes = {group_of(s, 0).notes[0]};
             grace.notes[0].grace = GraceType::Acciaccatura;
             grace.notes[0].lyrics = {LyricSyllable{"la", 1, Single, false}};
             auto& events = voice_of(s).events;
             events.insert(events.begin(), Event{EventId{100}, Beat::zero(), grace});
         }},
        {"S26",
         "unique and strictly increasing",
         [](Score& s) {
             set_lyric(s, 0, Single, false, 2);
             set_lyric(s, 0, Single, false, 1);
         }},
        {"S26",
         "An extended lyric syllable",
         [](Score& s) {
             set_lyric(s, 0, Single, true);
             set_lyric(s, 1, Single);
         }},
        {"S26",
         "cannot occur inside an open",
         [](Score& s) {
             set_lyric(s, 0, Begin);
             set_lyric(s, 1, Single);
             set_lyric(s, 2, End);
         }},
        {"S26",
         "cannot begin before",
         [](Score& s) {
             set_lyric(s, 0, Begin);
             set_lyric(s, 1, Begin);
             set_lyric(s, 2, End);
         }},
        {"S26", "middle lyric syllable", [](Score& s) { set_lyric(s, 0, Middle); }},
        {"S26", "ending lyric syllable", [](Score& s) { set_lyric(s, 0, End); }},
        {"S26", "no ending syllable", [](Score& s) { set_lyric(s, 0, Begin); }},
    });
}

TEST_CASE("M1 warns outside the comfortable range and M2 rejects outside the absolute one",
          "[score-ir][validation]") {
    // The base part is comfortable from C3 to C6 and playable from A0 to C8, ends included.
    const auto levels = [](SpelledPitch pitch) {
        auto score = make_base_score();
        group_of(score, 0).notes[0].pitch = pitch;
        std::string found;
        for (const auto& d : validate_musical(score))
            if (d.rule == "M1" || d.rule == "M2")
                found += d.rule + (d.severity == ValidationSeverity::Error ? "E" : "W");
        return found;
    };
    CHECK(levels({0, 0, 3}).empty());
    CHECK(levels({0, 0, 6}).empty());
    CHECK(levels({6, 0, 2}) == "M1W");
    CHECK(levels({0, 1, 6}) == "M1W");
    CHECK(levels({5, 0, 0}) == "M1W");
    CHECK(levels({0, 0, 8}) == "M1W");
    CHECK(levels({5, -1, 0}) == "M2E");
    CHECK(levels({0, 1, 8}) == "M2E");
}

TEST_CASE("Score error codes lie in the range of their category", "[score-ir][validation][codes]") {
    using enum ErrorCode;
    const std::vector<std::pair<int, std::vector<ErrorCode>>> categories{
        {5000, {DocumentStructure, MissingParts, MeasureCountMismatch, EmptyVoice}},
        {5100, {InvalidOffset, OverlappingEvents, TieMismatch, MeasureFillError, TupletSpanError}},
        {5200, {InvalidScoreTime, TempoMapGap, TickConversionError, KeyMapGap, TimeMapGap}},
        {5300,
         {StaleHarmonicLayer, InconsistentOrch, OverlappingAnnotation, InconsistentOrchField}},
        {5400, {InvalidMutation, InvariantViolation, InvalidRegion, PartNotFound}},
        {5500, {MissingPreset, UnmappedArticulation, InvalidRenderingConfig}},
        {5600, {SchemaVersionMismatch, CorruptDocument, ValidationOnLoadFailed}},
    };
    for (const auto& [first, codes] : categories)
        for (const auto code : codes)
            CHECK(static_cast<int>(code) / 100 * 100 == first);

    // Musical and rendering rules: a note above the piano's comfortable range, without a preset.
    auto score = make_base_score();
    group_of(score, 0).notes[0].pitch = SpelledPitch{6, 0, 7};
    score.stale_harmonic_regions = {ScoreRegion{SCORE_START, {2, Beat::zero()}, {}}};
    const auto musical = validate_musical(score);
    const auto rendering = validate_rendering(score);
    CHECK_FALSE(musical.empty());
    CHECK_FALSE(rendering.empty());
    CHECK(std::ranges::all_of(musical, has_score_error_code));
    CHECK(std::ranges::all_of(rendering, has_score_error_code));
}

TEST_CASE("only a closing Direction may stand at the Score end, and exactly there",
          "[score-ir][validation][score-end]") {
    using enum DirectionType;
    const auto has_error = [](const Score& score, std::string_view rule) {
        return std::ranges::any_of(validate_score(score), [&](const Diagnostic& diagnostic) {
            return diagnostic.rule == rule && diagnostic.severity == ValidationSeverity::Error;
        });
    };
    // The last bar has 3/4 of its own or the global 4/4.
    for (const bool local : {false, true}) {
        const Beat length = local ? Beat{3, 4} : Beat{1, 1};
        const auto with = [&](DirectionType type, std::size_t bar, Beat offset) {
            auto score = make_base_score();
            if (local) {
                for (auto& measure : score.parts[0].measures)
                    measure.local_time = make_time_signature(3, 4).value();
                voice_of(score).events.pop_back();
                voice_of(score, 2).events[0].payload = RestEvent{length, true};
            }
            ScoreDirection start;
            start.type = type == OttavaEnd ? OttavaStart : PedalDown;
            start.ottava_shift = type == OttavaEnd ? 12 : 0;
            auto& first = voice_of(score).events;
            if (type == OttavaEnd || type == PedalUp)
                first.insert(first.begin(), Event{EventId{300}, Beat::zero(), start});
            ScoreDirection direction;
            direction.type = type;
            direction.text = "text";
            direction.new_clef = Clef::Bass;
            direction.ottava_shift = type == OttavaStart ? 12 : 0;
            voice_of(score, bar).events.push_back(Event{EventId{301}, offset, direction});
            return score;
        };
        for (std::uint8_t value = 0; value <= static_cast<std::uint8_t>(Caesura); ++value) {
            const auto type = static_cast<DirectionType>(value);
            const bool closes = type == DoubleBarline || type == FinalBarline ||
                                type == RepeatEnd || type == OttavaEnd || type == PedalUp;
            CAPTURE(local, value);
            CHECK(is_closing_direction(type) == closes);
            CHECK(is_compilable(with(type, 2, length)) == closes);
            CHECK(has_error(with(type, 2, length), "S2") == !closes);
            CHECK(has_error(with(type, 1, length), "S2"));
            CHECK(has_error(with(type, 2, length + Beat{1, 1920}), "S2"));
            if (closes) CHECK(is_compilable(with(type, 2, length - Beat{1, 1920})));
        }
        auto symbol = with(FinalBarline, 2, length);
        voice_of(symbol, 2).events.back().payload =
            ChordSymbolEvent{SpelledPitch{0, 0, 4}, "major"};
        CHECK(has_error(symbol, "S2"));
        for (const EventPayload& payload :
             {EventPayload{RestEvent{Beat{1, 4}, true}}, EventPayload{group_of(symbol, 0)}}) {
            voice_of(symbol, 2).events.back().payload = payload;
            CHECK(has_error(symbol, "S2"));
        }
    }

    // The order of S3 holds there too, and a span must not be empty.
    auto unordered = make_base_score();
    ScoreDirection final_bar;
    final_bar.type = FinalBarline;
    auto& events = voice_of(unordered, 2).events;
    events.insert(events.begin(), Event{EventId{301}, Beat{1, 1}, final_bar});
    CHECK(has_error(unordered, "S3"));

    auto twice = make_base_score();
    add_direction(twice, 301, Beat::zero(), PedalDown);
    add_direction(twice, 302, Beat{1, 1}, PedalUp);
    CHECK(is_compilable(twice));
    add_direction(twice, 303, Beat{1, 1}, PedalUp);
    CHECK(has_error(twice, "S23"));

    // A PartDirective that reaches the end states the same range.
    auto agreed = make_base_score();
    add_direction(agreed, 301, Beat::zero(), PedalDown);
    add_direction(agreed, 302, Beat{1, 1}, PedalUp);
    agreed.parts[0].part_directives = {
        PartDirective{{2, Beat::zero()}, {3, Beat::zero()}, DirectiveType::SustainingPedal, 0}};
    CHECK(is_compilable(agreed));
    agreed.parts[0].part_directives[0].end = {2, Beat{3, 4}};
    CHECK(has_error(agreed, "S23"));
}
