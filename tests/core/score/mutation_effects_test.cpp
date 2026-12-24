/**
 * @file mutation_effects_test.cpp
 * @brief The effect that Score IR §11 states for each mutation, on one small score
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <string>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/tuplets.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/core/score/workflows.hpp>
#include <vector>

using namespace sunny::core;

namespace {

/// Four bars of 4/4 in C major for a piano and a flute. The piano plays C4 D4 E4 F4 in quarter
/// notes (events 101 to 104), then G4 for a bar (event 105); all other bars are silent.
Score make_base_score() {
    ScoreSpec spec;
    spec.title = "Effects";
    spec.total_bars = 4;
    spec.bpm = 120.0;
    spec.key_root = SpelledPitch{0, 0, 4};
    PartDefinition piano;
    piano.name = "Piano";
    piano.abbreviation = "Pno.";
    piano.instrument_type = InstrumentType::Piano;
    piano.range = standard_instrument_profile(InstrumentType::Piano).range;
    PartDefinition flute = piano;
    flute.name = "Flute";
    flute.abbreviation = "Fl.";
    spec.parts = {piano, flute};
    auto score = create_score(spec).value();

    const auto note = [](std::uint64_t id, std::uint8_t letter, Beat offset, Beat duration) {
        NoteGroup group;
        group.notes = {Note{SpelledPitch{letter, 0, 4}, VelocityValue{std::nullopt, 80}}};
        group.duration = duration;
        return Event{EventId{id}, offset, group};
    };
    auto& measures = score.parts[0].measures;
    measures[0].voices[0].events.clear();
    for (std::uint8_t i = 0; i < 4; ++i)
        measures[0].voices[0].events.push_back(note(101U + i, i, Beat{i, 4}, Beat{1, 4}));
    measures[1].voices[0].events = {note(105, 4, Beat::zero(), Beat{1, 1})};
    REQUIRE(is_compilable(score));
    return score;
}

std::vector<Event>& events_of(Score& score, std::size_t part, std::size_t bar) {
    return score.parts[part].measures[bar - 1].voices[0].events;
}

NoteGroup& group_of(Score& score, std::size_t bar, std::size_t index) {
    return std::get<NoteGroup>(events_of(score, 0, bar)[index].payload);
}

ScoreRegion bars(std::uint32_t first, std::uint32_t last, std::vector<PartId> parts = {}) {
    return ScoreRegion{{first, Beat::zero()}, {last + 1, Beat::zero()}, std::move(parts)};
}

/// Staff positions as text: letter name, octave, and "~" for a tie, with "-" for each rest.
std::string content(const Score& score, std::size_t part, std::size_t bar) {
    std::string text;
    for (const auto& event : score.parts[part].measures[bar - 1].voices[0].events) {
        if (const auto* group = event.as_note_group()) {
            for (const auto& note : group->notes)
                text += std::string{"CDEFGAB"[note.pitch.letter]} +
                        std::to_string(static_cast<int>(note.pitch.octave)) +
                        (note.tie_forward ? "~ " : " ");
        } else {
            text += "- ";
        }
    }
    return text;
}

std::string describe(const std::vector<ScoreRegion>& regions) {
    std::string text;
    for (const auto& region : regions) {
        text += std::to_string(region.start.bar) + "-" + std::to_string(region.end.bar);
        for (const auto part : region.parts)
            text += "p" + std::to_string(part.value);
        text += " ";
    }
    return text;
}

} // namespace

TEST_CASE("Every edit of note content marks exactly its own bars stale",
          "[score-ir][mutation][stale]") {
    const auto base = make_base_score();
    const auto piano = base.parts[0].id;
    const auto flute = base.parts[1].id;
    const std::string of_flute = "p" + std::to_string(flute.value) + " ";
    const DiatonicInterval third{4, 2};

    struct Edit {
        const char* name;
        std::function<bool(Score&)> apply;
        std::string harmonic;
        std::string orchestration;
    };
    const Note a4{SpelledPitch{5, 0, 4}, VelocityValue{std::nullopt, 80}};
    const std::vector<Edit> edits{
        {"insert_note",
         [&](Score& s) {
             return insert_note(s, piano, 3, 0, Beat::zero(), a4, Beat{1, 4}).has_value();
         },
         "3-4 ",
         ""},
        {"delete_event",
         [](Score& s) { return delete_event(s, EventId{105}).has_value(); },
         "2-3 ",
         ""},
        {"modify_pitch",
         [](Score& s) { return modify_pitch(s, EventId{105}, 0, {5, 0, 4}).has_value(); },
         "2-3 ",
         ""},
        {"modify_duration",
         [](Score& s) { return modify_duration(s, EventId{105}, Beat{1, 2}).has_value(); },
         "2-3 ",
         ""},
        {"transpose_event",
         [&](Score& s) { return transpose_event(s, EventId{105}, third).has_value(); },
         "2-3 ",
         ""},
        {"transpose_region",
         [&](Score& s) { return transpose_region(s, bars(1, 2), third).has_value(); },
         "1-3 ",
         ""},
        {"delete_region",
         [](Score& s) { return delete_region(s, bars(2, 2)).has_value(); },
         "2-3 ",
         ""},
        {"copy_region",
         [](Score& s) { return copy_region(s, bars(1, 1), {3, Beat::zero()}).has_value(); },
         "3-4 ",
         ""},
        {"retrograde_region",
         [](Score& s) { return retrograde_region(s, bars(1, 1)).has_value(); },
         "1-2 ",
         ""},
        {"invert_region",
         [](Score& s) { return invert_region(s, bars(1, 1), {0, 0, 4}).has_value(); },
         "1-2 ",
         ""},
        {"augment_region",
         [](Score& s) {
             return delete_region(s, bars(2, 2)).has_value() &&
                    delete_event(s, EventId{102}).has_value() &&
                    delete_event(s, EventId{104}).has_value() &&
                    (s.stale_harmonic_regions.clear(), true) &&
                    augment_region(s, bars(1, 1), Beat{2, 1}).has_value();
         },
         "1-2 ",
         ""},
        {"diminute_region",
         [](Score& s) { return diminute_region(s, bars(1, 1), Beat{2, 1}).has_value(); },
         "1-2 ",
         ""},
        {"reorchestrate",
         [&](Score& s) { return reorchestrate(s, bars(1, 1, {piano}), flute).has_value(); },
         "1-2" + of_flute,
         "1-2p" + std::to_string(piano.value) + " "},
        {"double_at_interval",
         [&](Score& s) {
             return double_at_interval(s, bars(2, 2, {piano}), flute, third).has_value();
         },
         "2-3" + of_flute,
         "2-3p" + std::to_string(piano.value) + " "},
        {"set_texture_role",
         [&](Score& s) {
             return set_texture_role(s, bars(1, 2, {piano}), piano, TexturalRole::Melody)
                 .has_value();
         },
         "",
         "1-3p" + std::to_string(piano.value) + " "},
        {"assign_instrument",
         [&](Score& s) { return assign_instrument(s, flute, InstrumentType::Flute).has_value(); },
         "",
         "1-5" + of_flute},
        // Neither the pitches nor the parts that sound change here.
        {"modify_velocity",
         [](Score& s) {
             return modify_velocity(s, EventId{105}, 0, VelocityValue{std::nullopt, 40})
                 .has_value();
         },
         "",
         ""},
    };
    for (const auto& edit : edits) {
        CAPTURE(edit.name);
        auto score = base;
        REQUIRE(edit.apply(score));
        CHECK(describe(score.stale_harmonic_regions) == edit.harmonic);
        CHECK(describe(score.stale_orchestration_regions) == edit.orchestration);
    }
}

TEST_CASE("Velocity edits and hairpins store the stated values", "[score-ir][mutation]") {
    auto score = make_base_score();
    REQUIRE(modify_velocity(score, EventId{102}, 0, VelocityValue{DynamicLevel::pp, 33}));
    REQUIRE(modify_release_velocity(score, EventId{103}, 0, 17));
    CHECK(group_of(score, 1, 0).notes[0].velocity.value == 80);
    CHECK(group_of(score, 1, 1).notes[0].velocity.value == 33);
    CHECK(group_of(score, 1, 1).notes[0].velocity.written == DynamicLevel::pp);
    CHECK(group_of(score, 1, 2).notes[0].release_velocity == 17);
    CHECK(group_of(score, 1, 3).notes[0].release_velocity == 64);

    const auto piano = score.parts[0].id;
    REQUIRE(insert_hairpin(score,
                           piano,
                           {1, Beat{1, 4}},
                           {2, Beat::zero()},
                           HairpinType::Diminuendo,
                           DynamicLevel::p));
    REQUIRE(score.parts[0].hairpins.size() == 1);
    const auto& hairpin = score.parts[0].hairpins[0];
    CHECK(hairpin.start == ScoreTime{1, Beat{1, 4}});
    CHECK(hairpin.end == ScoreTime{2, Beat::zero()});
    CHECK(hairpin.type == HairpinType::Diminuendo);
    CHECK(hairpin.target == DynamicLevel::p);
    CHECK_FALSE(
        insert_hairpin(score, piano, {1, Beat{3, 4}}, {2, Beat{1, 4}}, HairpinType::Crescendo));
    CHECK(score.parts[0].hairpins.size() == 1);
}

TEST_CASE("Metre and key changes hold until the next entry of their map", "[score-ir][mutation]") {
    auto score = make_base_score();
    const auto four_four = make_time_signature(4, 4).value();
    const auto three_four = make_time_signature(3, 4).value();
    REQUIRE(delete_region(score, bars(1, 2)));
    REQUIRE(set_time_signature(score, 4, four_four));
    REQUIRE(set_time_signature(score, 2, three_four));

    std::string map;
    for (const auto& entry : score.time_map)
        map += std::to_string(entry.bar) + ":" + std::to_string(entry.time_signature.numerator()) +
               " ";
    CHECK(map == "1:4 2:3 4:4 ");
    for (const auto& part : score.parts) {
        const auto bar_length = [&](std::size_t bar) {
            Beat total = Beat::zero();
            for (const auto& event : part.measures[bar - 1].voices[0].events)
                total = total + event.duration();
            return total;
        };
        CHECK(bar_length(1) == Beat{1, 1});
        CHECK(bar_length(2) == Beat{3, 4});
        CHECK(bar_length(3) == Beat{3, 4});
        CHECK(bar_length(4) == Beat{1, 1});
    }
    // Replacing an entry reaches the same bars and no further.
    REQUIRE(set_time_signature(score, 2, make_time_signature(2, 4).value()));
    CHECK(score.time_map.size() == 3);
    CHECK(events_of(score, 0, 3)[0].duration() == Beat{1, 2});
    CHECK(events_of(score, 0, 4)[0].duration() == Beat{1, 1});

    auto g_major = score.key_map[0].key;
    g_major.root = SpelledPitch{4, 0, 4};
    g_major.accidentals = 1;
    REQUIRE(set_key_signature(score, {3, Beat{1, 4}}, g_major));
    REQUIRE(score.key_map.size() == 2);
    CHECK(score.key_map[0].key.accidentals == 0);
    CHECK(score.key_map[1].position == ScoreTime{3, Beat{1, 4}});
    CHECK(score.key_map[1].key == g_major);
}

TEST_CASE("Part operations place, order and direct Parts as requested", "[score-ir][mutation]") {
    auto score = make_base_score();
    const auto piano = score.parts[0].id;
    const auto flute = score.parts[1].id;
    auto oboe = score.parts[1].definition;
    oboe.name = "Oboe";
    REQUIRE(add_part(score, oboe, 1));
    REQUIRE(score.parts.size() == 3);
    CHECK(score.parts[0].id == piano);
    CHECK(score.parts[1].definition.name == "Oboe");
    CHECK(score.parts[2].id == flute);
    CHECK(content(score, 1, 1) == "- ");

    const std::vector<PartId> order{flute, piano, score.parts[1].id};
    REQUIRE(reorder_parts(score, order));
    CHECK(score.parts[0].id == flute);
    CHECK(score.parts[1].id == piano);
    CHECK(score.parts[2].definition.name == "Oboe");
    CHECK(content(score, 1, 1) == "C4 D4 E4 F4 ");

    const PartDirective mute{{1, Beat::zero()}, {2, Beat{1, 2}}, DirectiveType::ConSordino, 0};
    REQUIRE(set_part_directive(score, piano, mute));
    CHECK(score.parts[0].part_directives.empty());
    REQUIRE(score.parts[1].part_directives.size() == 1);
    const auto& stored = score.parts[1].part_directives[0];
    CHECK(stored.start == mute.start);
    CHECK(stored.end == mute.end);
    CHECK(stored.directive == DirectiveType::ConSordino);

    REQUIRE(set_texture_role(score, bars(1, 2), piano, TexturalRole::CounterMelody));
    REQUIRE(score.orchestration_annotations.size() == 1);
    CHECK(score.orchestration_annotations[0].part_id == piano);
    CHECK(score.orchestration_annotations[0].role == TexturalRole::CounterMelody);

    REQUIRE(add_voice(score, 3, piano, 1));
    const auto before = score.version;
    CHECK_FALSE(add_voice(score, 3, piano, 1));
    CHECK(score.version == before);
    CHECK(score.parts[1].measures[2].voices.size() == 2);
}

TEST_CASE("A region ends before its end point", "[score-ir][mutation]") {
    auto score = make_base_score();
    const ScoreRegion first_half{SCORE_START, {1, Beat{1, 2}}, {}};
    REQUIRE(transpose_region(score, first_half, DiatonicInterval{12, 7}));
    CHECK(content(score, 0, 1) == "C5 D5 E4 F4 ");
    CHECK(content(score, 0, 2) == "G4 ");
}

TEST_CASE("Removing the note after a tie removes the tie", "[score-ir][mutation][tie]") {
    // F4 of bar 1 becomes G4, tied into the G4 of bar 2.
    auto tied = make_base_score();
    REQUIRE(modify_pitch(tied, EventId{104}, 0, {4, 0, 4}));
    REQUIRE(set_tie(tied, EventId{104}, 0, true));
    REQUIRE(content(tied, 0, 1) == "C4 D4 E4 G4~ ");

    auto by_measure = tied;
    REQUIRE(delete_measures(by_measure, 2, 1));
    CHECK(content(by_measure, 0, 1) == "C4 D4 E4 G4 ");

    auto by_region = tied;
    REQUIRE(delete_region(by_region, bars(2, 2)));
    CHECK(content(by_region, 0, 1) == "C4 D4 E4 G4 ");

    auto by_event = tied;
    REQUIRE(delete_event(by_event, EventId{105}));
    CHECK(content(by_event, 0, 1) == "C4 D4 E4 G4 ");

    // The copy leaves its continuation behind; the original keeps it.
    auto by_copy = tied;
    REQUIRE(copy_region(by_copy, bars(1, 1), {3, Beat::zero()}));
    CHECK(content(by_copy, 0, 1) == "C4 D4 E4 G4~ ");
    CHECK(content(by_copy, 0, 3) == "C4 D4 E4 G4 ");

    // The same tie in a second Voice, whose continuation goes with the Voice of bar 2.
    auto by_voice = make_base_score();
    const auto piano = by_voice.parts[0].id;
    for (const std::uint32_t bar : {3U, 4U}) {
        REQUIRE(add_voice(by_voice, bar, piano, 1));
        auto& voice = by_voice.parts[0].measures[bar - 1].voices[1];
        auto group = group_of(by_voice, 2, 0);
        group.notes[0].tie_forward = bar == 3;
        voice.events[0].payload = group;
    }
    REQUIRE(is_compilable(by_voice));
    REQUIRE(remove_voice(by_voice, 4, piano, 1));
    CHECK_FALSE(std::get<NoteGroup>(by_voice.parts[0].measures[2].voices[1].events[0].payload)
                    .notes[0]
                    .tie_forward);
}

TEST_CASE("Doubling a triplet gives the copy its own tuplet identity", "[score-ir][mutation]") {
    auto score = make_base_score();
    const auto piano = score.parts[0].id;
    const auto flute = score.parts[1].id;
    for (std::uint8_t i = 0; i < 3; ++i)
        REQUIRE(insert_note(score,
                            piano,
                            3,
                            0,
                            Beat{i, 12},
                            Note{SpelledPitch{i, 0, 4}, VelocityValue{std::nullopt, 80}},
                            Beat{1, 12}));
    REQUIRE(double_at_interval(score, bars(3, 3, {piano}), flute, DiatonicInterval{12, 7}));
    CHECK(content(score, 1, 3) == "C5 D5 E5 - ");
    const auto source = std::get<NoteGroup>(events_of(score, 0, 3)[0].payload).tuplet_context;
    for (std::size_t i = 0; i < 3; ++i) {
        const auto copy = std::get<NoteGroup>(events_of(score, 1, 3)[i].payload).tuplet_context;
        REQUIRE(source.has_value());
        REQUIRE(copy.has_value());
        CHECK(copy->id != source->id);
        CHECK(copy->actual == 3);
        CHECK(copy->normal == 2);
    }
}

TEST_CASE("Inserted bars move analysis, rehearsal marks and stale regions behind them",
          "[score-ir][mutation][splice]") {
    auto score = make_base_score();
    HarmonicAnnotation annotation;
    annotation.position = {2, Beat::zero()};
    annotation.duration = Beat{1, 1};
    annotation.roman_numeral = "V";
    annotation.function = ScoreHarmonicFunction::Dominant;
    annotation.chord.notes = {MidiNote{55}, MidiNote{59}, MidiNote{62}};
    annotation.chord.root = 7;
    annotation.chord.quality = "major";
    annotation.key_context = score.key_map[0].key;
    score.harmonic_annotations = {annotation};
    score.rehearsal_marks = {RehearsalMark{{1, Beat::zero()}, "A"},
                             RehearsalMark{{3, Beat::zero()}, "B"}};
    score.stale_harmonic_regions = {bars(2, 3)};
    REQUIRE(is_compilable(score));

    REQUIRE(insert_measures(score, 1, 2));
    CHECK(score.harmonic_annotations[0].position == ScoreTime{4, Beat::zero()});
    CHECK(score.harmonic_annotations[0].duration == Beat{1, 1});
    CHECK(score.rehearsal_marks[0].position == ScoreTime{1, Beat::zero()});
    CHECK(score.rehearsal_marks[1].position == ScoreTime{5, Beat::zero()});
    CHECK(describe(score.stale_harmonic_regions) == "4-6 ");
    CHECK(content(score, 0, 2) == "- ");
    CHECK(content(score, 0, 4) == "G4 ");
}

TEST_CASE("Voice leading continues from the led voicing, keeps ties and stales both analyses",
          "[score-ir][mutation][voice-leading]") {
    const auto make = [](bool tied) {
        auto score = make_base_score();
        const auto annotate = [&](std::uint32_t bar, PitchClass root, std::vector<MidiNote> notes) {
            HarmonicAnnotation annotation;
            annotation.position = {bar, Beat::zero()};
            annotation.duration = Beat{1, 1};
            annotation.roman_numeral = "I";
            annotation.function = ScoreHarmonicFunction::Ambiguous;
            annotation.chord.notes = std::move(notes);
            annotation.chord.root = root;
            annotation.chord.quality = "major";
            annotation.key_context = score.key_map[0].key;
            score.harmonic_annotations.push_back(annotation);
        };
        annotate(1, 0, {60, 64, 67});
        annotate(2, 7, {55, 59, 62});
        const auto chord = [](std::uint64_t id, std::int8_t octave, bool tie) {
            NoteGroup group;
            group.duration = Beat{1, 1};
            for (const std::uint8_t letter : {0, 2, 4}) {
                Note note{SpelledPitch{letter, 0, octave}, VelocityValue{std::nullopt, 80}};
                note.tie_forward = tie;
                group.notes.push_back(note);
            }
            return Event{EventId{id}, Beat::zero(), group};
        };
        events_of(score, 0, 1) = {chord(101, 4, tied)};
        events_of(score, 0, 2) = {chord(102, tied ? 4 : 5, false)};
        REQUIRE(is_compilable(score));
        return score;
    };

    // The G chord is written as C5 E5 G5, but is reached from C4 E4 G4: G4 stays, the others
    // move down to B3 and D4.
    auto led = make(false);
    REQUIRE(apply_voice_leading(led, bars(1, 2), VoiceLeadingStyle::NearestTone));
    CHECK(content(led, 0, 1) == "C4 E4 G4 ");
    CHECK(content(led, 0, 2) == "B3 D4 G4 ");
    CHECK(describe(led.stale_harmonic_regions) == "1-3 ");
    CHECK(describe(led.stale_orchestration_regions) == "1-3 ");

    // A tied chord is not attacked at the change of harmony, so it keeps its notes.
    auto held = make(true);
    REQUIRE(apply_voice_leading(held, bars(1, 2), VoiceLeadingStyle::NearestTone));
    CHECK(content(held, 0, 1) == "C4~ E4~ G4~ ");
    CHECK(content(held, 0, 2) == "C4 E4 G4 ");
}

TEST_CASE("Deleting a beamed note removes its beam and says so", "[score-ir][mutation][beam]") {
    auto score = make_base_score();
    auto& voice = score.parts[0].measures[0].voices[0];
    const BeamGroupId beam_id{700};
    voice.events.clear();
    BeamGroup beam{beam_id, {}, {}};
    for (std::uint8_t i = 0; i < 3; ++i) {
        NoteGroup group;
        group.notes = {Note{SpelledPitch{i, 0, 4}, VelocityValue{std::nullopt, 80}}};
        group.duration = Beat{1, 8};
        group.beam_group = beam_id;
        voice.events.push_back(Event{EventId{710U + i}, Beat{i, 8}, group});
        beam.event_ids.push_back(EventId{710U + i});
    }
    voice.events.push_back(Event{EventId{720}, Beat{3, 8}, RestEvent{Beat{5, 8}, true}});
    voice.beam_groups = {beam};
    REQUIRE(is_compilable(score));

    const auto result = delete_event(score, EventId{711});
    REQUIRE(result);
    REQUIRE(result->diagnostics.size() == 1);
    CHECK(result->diagnostics[0].rule == "MUT1");
    CHECK(score.parts[0].measures[0].voices[0].beam_groups.empty());
    CHECK_FALSE(group_of(score, 1, 0).beam_group);
    CHECK(content(score, 0, 1) == "C4 - E4 - ");
    CHECK(is_compilable(score));
}
