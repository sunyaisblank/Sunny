/**
 * @file batch_equivalence_test.cpp
 * @brief Randomized comparison of batch edits with single edits and full validation
 *
 * A batch validates only the bars it changes. Here each random batch is also
 * applied one element at a time, where every step gathers the identities and
 * validates the whole Score anew. Both must give the same serialized state,
 * diagnostics and error, and a rejected edit must leave no trace.
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/serialization.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/core/score/workflows.hpp>
#include <vector>

using namespace sunny::core;
using nlohmann::json;

namespace {

class Random {
  public:
    explicit Random(std::uint64_t seed) : engine_(seed) {}
    std::size_t below(std::size_t count) { return static_cast<std::size_t>(engine_() % count); }
    bool one_in(std::size_t count) { return below(count) == 0; }
    template <typename Value> Value pick(std::initializer_list<Value> values) {
        return *(values.begin() + static_cast<std::ptrdiff_t>(below(values.size())));
    }

  private:
    std::mt19937_64 engine_;
};

constexpr std::uint32_t BARS = 6;

SpelledPitch random_pitch(Random& random) {
    return {static_cast<std::uint8_t>(random.below(7)),
            static_cast<std::int8_t>(random.one_in(5) ? 1 : 0),
            static_cast<std::int8_t>(4 + random.below(2))};
}

/// Mostly free places, so that batches get far before they fail, if they do.
ScoreTime random_position(Random& random) {
    if (random.one_in(60)) return {random.pick({0U, BARS + 1}), Beat::zero()};
    const Beat grid = random.pick({Beat{1, 4}, Beat{1, 8}, Beat{1, 12}});
    return {
        static_cast<std::uint32_t>(1 + random.below(BARS)),
        Beat{grid.numerator() * static_cast<std::int64_t>(random.below(4)), grid.denominator()}};
}

Beat random_duration(Random& random) {
    if (random.one_in(80)) return Beat::zero();
    return random.pick(
        {Beat{1, 4}, Beat{1, 4}, Beat{1, 8}, Beat{1, 8}, Beat{1, 16}, Beat{1, 12}, Beat{1, 2}});
}

std::optional<ArticulationType> random_articulation(Random& random) {
    if (random.one_in(25))
        return random.pick({ArticulationType::GlissandoStart, ArticulationType::GlissandoEnd});
    if (random.one_in(3))
        return random.pick({ArticulationType::Staccato, ArticulationType::Accent});
    return std::nullopt;
}

Note random_note(Random& random) {
    Note note;
    note.pitch = random_pitch(random);
    note.articulation = random_articulation(random);
    if (random.one_in(4)) note.dynamic = random.pick({DynamicLevel::p, DynamicLevel::f});
    if (random.one_in(4)) note.velocity = {std::nullopt, 70};
    if (random.one_in(12)) note.tie_forward = true;
    if (random.one_in(40)) note.tie_voice = 1;
    if (random.one_in(30)) note.grace = GraceType::Acciaccatura;
    if (random.one_in(20))
        note.lyrics = {
            {"la",
             static_cast<std::uint16_t>(1 + random.below(2)),
             random.pick({LyricSyllabic::Single, LyricSyllabic::Begin, LyricSyllabic::End}),
             random.one_in(3)}};
    if (random.one_in(200)) note.pitch.letter = 9;
    return note;
}

Score initial_score() {
    ScoreSpec spec;
    spec.title = "Random";
    spec.total_bars = BARS;
    spec.bpm = 96;
    spec.key_root = SpelledPitch{0, 0, 4};
    for (const auto* name : {"Upper", "Lower"}) {
        spec.parts.emplace_back();
        spec.parts.back().name = name;
        spec.parts.back().instrument_type = InstrumentType::Piano;
    }
    spec.parts.back().staff_count = 2;
    auto score = create_score(spec);
    REQUIRE(score.has_value());
    REQUIRE(set_time_signature(*score, 3, TimeSignature{{3}, 4}).has_value());
    REQUIRE(set_time_signature(*score, 5, TimeSignature{{4}, 4}).has_value());
    for (std::uint32_t bar = 1; bar <= BARS; ++bar)
        REQUIRE(add_voice(*score, bar, score->parts[0].id, 1).has_value());
    return std::move(*score);
}

std::vector<EventId> note_ids(const Score& score) {
    std::vector<EventId> ids;
    for (const auto& part : score.parts)
        for (const auto& measure : part.measures)
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events)
                    if (event.is_note_group()) ids.push_back(event.id);
    return ids;
}

/// Put slurs, beams, hairpins and annotations in the Score, for the edits to meet.
void decorate(Score& score, Random& random) {
    const auto attempt = [&](const auto& edit) {
        Score candidate = score;
        edit(candidate);
        if (is_compilable(candidate)) score = std::move(candidate);
    };
    for (int count = 0; count < 12; ++count) {
        const auto part = random.below(score.parts.size());
        const auto bar = random.below(BARS);
        const auto kind = random.below(4);
        attempt([&](Score& candidate) {
            auto& voices = candidate.parts[part].measures[bar].voices;
            auto& voice = voices[random.below(voices.size())];
            std::vector<Event*> groups;
            for (auto& event : voice.events)
                if (event.is_note_group()) groups.push_back(&event);
            if (kind == 0 && groups.size() > 1) {
                std::get<NoteGroup>(groups.front()->payload).slur_start = true;
                std::get<NoteGroup>(groups.back()->payload).slur_end = true;
            } else if (kind == 1 && groups.size() > 1 && voice.beam_groups.empty()) {
                const auto& used = collect_score_identities(candidate).beams;
                const BeamGroupId id{used.empty() ? 1 : used.rbegin()->value + 1};
                voice.beam_groups.push_back({id, {groups[0]->id, groups[1]->id}, {}});
                for (const auto index : {0U, 1U})
                    std::get<NoteGroup>(groups[index]->payload).beam_group = id;
            } else if (kind == 2) {
                const auto number = static_cast<std::uint32_t>(bar + 1);
                static_cast<void>(insert_hairpin(candidate,
                                                 candidate.parts[part].id,
                                                 {number, Beat::zero()},
                                                 {number, Beat{1, 2}},
                                                 HairpinType::Crescendo,
                                                 DynamicLevel::f));
            } else if (kind == 3) {
                static_cast<void>(insert_chord_symbol(candidate,
                                                      candidate.parts[part].id,
                                                      static_cast<std::uint32_t>(bar + 1),
                                                      0,
                                                      Beat{1, 4},
                                                      ChordSymbolEvent{.root = {0, 0, 4}}));
            }
        });
    }
}

using Edit = std::function<Result<MutationResult>(Score&, UndoStack*)>;

/// One edit as the library performs it, and as steps that each validate the whole Score.
struct Comparison {
    Edit edit;
    std::vector<Edit> steps;
};

Comparison insertions(std::vector<NoteInsertion> notes, Edit edit) {
    Comparison result{std::move(edit), {}};
    for (auto& note : notes)
        result.steps.emplace_back([note = std::move(note)](Score& score, UndoStack* undo) {
            if (note.notes.size() != 1) return insert_notes(score, {&note, 1}, undo);
            return insert_note(score,
                               note.part,
                               note.bar,
                               note.voice_index,
                               note.offset,
                               note.notes.front(),
                               note.duration,
                               undo);
        });
    return result;
}

/// Skips the deletions that leave an extended syllable without the notes it spans. They are
/// accepted without validation, and the comparison needs Scores that are valid.
Edit deletion(Edit edit) {
    return [edit = std::move(edit)](Score& score, UndoStack* undo) -> Result<MutationResult> {
        Score trial = score;
        const auto result = edit(trial, nullptr);
        if (result && is_compilable(score) && !is_compilable(trial))
            return std::unexpected(ErrorCode::InvariantViolation);
        return edit(score, undo);
    };
}

Comparison random_edit(const Score& score, Random& random) {
    const auto part = random.one_in(60) ? PartId{99} : score.parts[random.below(2)].id;
    const auto voice = static_cast<std::uint8_t>(random.one_in(40) ? 7 : random.below(2));
    const auto ids = note_ids(score);
    const auto event =
        ids.empty() || random.one_in(50) ? EventId{9999} : ids[random.below(ids.size())];
    const auto index = static_cast<std::uint8_t>(random.one_in(5) ? 1 : 0);
    ScoreRegion region{{static_cast<std::uint32_t>(1 + random.below(BARS)), Beat::zero()},
                       {static_cast<std::uint32_t>(2 + random.below(BARS)), Beat::zero()},
                       {}};
    if (random.one_in(2)) region.parts.push_back(part);

    switch (random.below(14)) {
    case 0:
    case 1:
    case 2: {
        std::vector<MelodyEntry> melody(1 + random.below(10));
        std::vector<NoteInsertion> notes;
        for (auto& entry : melody) {
            entry = {random_position(random),
                     random_pitch(random),
                     random_duration(random),
                     random.one_in(4) ? std::optional{DynamicLevel::mp} : std::nullopt,
                     random_articulation(random)};
            Note note;
            note.pitch = entry.pitch;
            note.dynamic = entry.dynamic;
            note.articulation = entry.articulation;
            notes.push_back(
                {part, entry.position.bar, voice, entry.position.beat, {note}, entry.duration});
        }
        auto comparison = insertions(std::move(notes), [=](Score& target, UndoStack* undo) {
            return write_melody(target, part, voice, melody, undo);
        });
        if (part == PartId{99}) // The melody names its Part once, and says so if it is absent.
            comparison.steps = {[](Score&, UndoStack*) -> Result<MutationResult> {
                return std::unexpected(ErrorCode::PartNotFound);
            }};
        return comparison;
    }
    case 3:
    case 4: {
        std::vector<HarmonyEntry> chords(1 + random.below(4));
        const std::vector<PartId> targets = {score.parts[0].id, score.parts[1].id};
        std::vector<NoteInsertion> notes;
        for (auto& chord : chords) {
            chord = {random_position(random), {}, random_duration(random)};
            for (std::size_t count = 1 + random.below(4); count > 0; --count)
                chord.voicing.push_back(random_pitch(random));
            for (std::size_t at = 0; at < std::min<std::size_t>(2, chord.voicing.size()); ++at) {
                std::vector<Note> members(at == 0 ? 1 : chord.voicing.size() - 1);
                for (std::size_t member = 0; member < members.size(); ++member)
                    members[member].pitch = chord.voicing[at + member];
                notes.push_back({targets[at],
                                 chord.position.bar,
                                 0,
                                 chord.position.beat,
                                 std::move(members),
                                 chord.duration});
            }
        }
        return insertions(std::move(notes), [=](Score& target, UndoStack* undo) {
            auto written = write_harmony(target, targets, chords, undo);
            return written;
        });
    }
    case 5:
    case 6:
    case 7: {
        std::vector<NoteInsertion> notes(1 + random.below(8));
        for (auto& note : notes) {
            const auto position = random_position(random);
            note = {part, position.bar, voice, position.beat, {}, random_duration(random)};
            note.notes.push_back(random_note(random));
            // A tie needs its end, which goes in first.
            if (note.notes[0].tie_forward && &note != notes.data() && random.one_in(2)) {
                auto& end = *(&note - 1);
                end = note;
                end.notes[0].tie_forward = false;
                if (random.one_in(2) && note.bar < BARS) {
                    note.duration = Beat{note.bar == 3 || note.bar == 4 ? 3 : 4, 4} - note.offset;
                    ++end.bar;
                    end.offset = Beat::zero();
                } else {
                    end.offset = note.offset + note.duration;
                }
            }
        }
        return insertions(notes, [=](Score& target, UndoStack* undo) {
            return insert_notes(target, notes, undo);
        });
    }
    case 8: {
        const auto articulation = random_articulation(random).value_or(ArticulationType::Tenuto);
        Comparison result{[=](Score& target, UndoStack* undo) {
                              return set_articulation(target, region, articulation, undo);
                          },
                          {}};
        if (region.start >= region.end || (!region.parts.empty() && part == PartId{99}))
            return result;
        for (const auto& source : score.parts)
            for (const auto& measure : source.measures)
                for (const auto& line : measure.voices)
                    for (const auto& item : line.events) {
                        const ScoreTime at{measure.bar_number, item.offset};
                        if (!item.is_note_group() || at < region.start || at >= region.end ||
                            (!region.parts.empty() && source.id != part))
                            continue;
                        const auto size = item.as_note_group()->notes.size();
                        for (std::uint8_t note = 0; note < size; ++note)
                            result.steps.emplace_back(
                                [id = item.id, note, articulation](Score& target, UndoStack* undo) {
                                    return set_articulation(target, id, note, articulation, undo);
                                });
                    }
        return result;
    }
    case 9: {
        const auto pitch = random_pitch(random);
        const auto duration = random_duration(random);
        const auto articulation = random_articulation(random);
        const VelocityValue velocity{std::nullopt, static_cast<std::uint8_t>(random.below(132))};
        Comparison result{[=](Score& target, UndoStack* undo) {
                              return modify_note(target,
                                                 event,
                                                 index,
                                                 pitch,
                                                 duration,
                                                 velocity,
                                                 std::uint8_t{30},
                                                 articulation,
                                                 undo);
                          },
                          {[=](Score& target, UndoStack* undo) {
                               return modify_pitch(target, event, index, pitch, undo);
                           },
                           [=](Score& target, UndoStack* undo) {
                               return modify_duration(target, event, duration, undo);
                           },
                           [=](Score& target, UndoStack* undo) {
                               return modify_velocity(target, event, index, velocity, undo);
                           },
                           [=](Score& target, UndoStack* undo) {
                               return modify_release_velocity(target, event, index, 30, undo);
                           }}};
        if (articulation)
            result.steps.emplace_back([=](Score& target, UndoStack* undo) {
                return set_articulation(target, event, index, articulation, undo);
            });
        return result;
    }
    case 10:
        return {[=](Score& target, UndoStack* undo) {
                    return modify_pitch(target, event, index, SpelledPitch{2, 0, 4}, undo);
                },
                {}};
    case 11:
        return {deletion([=](Score& target, UndoStack* undo) {
                    return delete_event(target, event, undo);
                }),
                {}};
    case 12:
        return {deletion([=](Score& target, UndoStack* undo) {
                    return delete_region(target, region, undo);
                }),
                {}};
    default: {
        const auto tied = !random.one_in(4);
        return {[=](Score& target, UndoStack* undo) {
                    return set_tie(target, event, index, tied, undo);
                },
                {}};
    }
    }
}

std::string state(const Score& score) {
    return score_to_json(score).dump();
}

/// What undo restores: everything but the version and the identities in use.
std::string content(const Score& score) {
    auto encoded = score_to_json(score);
    encoded.erase("version");
    encoded.erase("identity_reservations");
    return encoded.dump();
}

std::string outcome(const Result<MutationResult>& result) {
    if (!result) return "error " + std::to_string(static_cast<int>(result.error()));
    std::string text = "ok";
    for (const auto& diagnostic : result->diagnostics)
        text += "|" + diagnostic.rule + diagnostic.message +
                (diagnostic.location ? std::to_string(diagnostic.location->bar) : "");
    return text;
}

/// The steps on a copy, kept only if all succeed.
Result<MutationResult> apply_steps(Score& score, const std::vector<Edit>& steps) {
    Score candidate = score;
    MutationResult all;
    for (const auto& step : steps) {
        auto result = step(candidate, nullptr);
        if (!result) return result;
        if (!is_compilable(candidate)) return std::unexpected(ErrorCode::InvariantViolation);
        for (auto& diagnostic : result->diagnostics)
            all.diagnostics.push_back(std::move(diagnostic));
    }
    score = std::move(candidate);
    return all;
}

struct Totals {
    std::size_t accepted = 0;
    std::size_t rejected = 0;
    std::size_t restored = 0;
};

/// Run one random history. `observe` sees the outcome and the state after every step.
Totals run_history(std::uint64_t seed,
                   std::size_t steps,
                   const std::function<void(const std::string&)>& observe = {}) {
    Random random(seed);
    Score score = initial_score();
    UndoStack history;
    history.capacity = 5;
    std::vector<std::string> undo_model;
    std::vector<std::string> redo_model;
    Totals totals;

    for (std::size_t step = 0; step < steps; ++step) {
        CAPTURE(seed, step);
        if (step % 150 == 149) { // Start again before the bars are full.
            score = initial_score();
            history.undo_entries.clear();
            history.redo_entries.clear();
            undo_model.clear();
            redo_model.clear();
        } else if (step % 50 == 20) {
            decorate(score, random);
            history.undo_entries.clear();
            history.redo_entries.clear();
            undo_model.clear();
            redo_model.clear();
        }
        REQUIRE(is_compilable(score));
        const auto before = state(score);

        if (random.one_in(6)) {
            const bool forward = random.one_in(2);
            auto& source = forward ? redo_model : undo_model;
            auto& other = forward ? undo_model : redo_model;
            const auto version = score.version;
            const auto previous = content(score);
            const auto result = forward ? redo(score, history) : undo(score, history);
            REQUIRE(result.has_value() == !source.empty());
            if (result) {
                REQUIRE(content(score) == source.back());
                REQUIRE(score.version == version + 1);
                source.pop_back();
                other.push_back(previous);
                ++totals.restored;
            } else {
                REQUIRE(state(score) == before);
            }
        } else {
            const auto comparison = random_edit(score, random);

            // The same edit on a Score that is invalid, has identity holes or few versions left.
            Score variant = score;
            switch (random.below(3)) {
            case 0:
                variant.parts[0].measures[random.below(BARS)].voices[0].events.pop_back();
                break;
            case 1:
                variant.identity_reservations = {};
                break;
            default:
                variant.version = std::numeric_limits<std::uint64_t>::max() - random.below(6);
                break;
            }
            Score variant_reference = variant;
            const auto variant_before = state(variant);
            const auto variant_result = comparison.edit(variant, nullptr);
            if (!comparison.steps.empty()) {
                const auto expected = apply_steps(variant_reference, comparison.steps);
                REQUIRE(variant_result.has_value() == expected.has_value());
                if (!expected) REQUIRE(variant_result.error() == expected.error());
                REQUIRE(state(variant) == state(variant_reference));
            }
            if (!variant_result) REQUIRE(state(variant) == variant_before);
            if (observe) observe(outcome(variant_result) + state(variant));

            Score reference = score;
            const auto previous = content(score);
            const auto version = score.version;
            const auto undo_count = history.undo_entries.size();
            const auto redo_count = history.redo_entries.size();
            const auto result = comparison.edit(score, &history);
            CAPTURE(outcome(result));
            if (!comparison.steps.empty()) {
                const auto expected = apply_steps(reference, comparison.steps);
                CAPTURE(outcome(expected));
                REQUIRE(result.has_value() == expected.has_value());
                if (!expected) REQUIRE(result.error() == expected.error());
                REQUIRE(state(score) == state(reference));
            }
            REQUIRE(is_compilable(score));
            if (!result) {
                REQUIRE(state(score) == before);
                REQUIRE(history.undo_entries.size() == undo_count);
                REQUIRE(history.redo_entries.size() == redo_count);
                ++totals.rejected;
            } else if (score.version != version) {
                undo_model.push_back(previous);
                if (undo_model.size() > history.capacity) undo_model.erase(undo_model.begin());
                redo_model.clear();
                ++totals.accepted;
            }
            if (observe) observe(outcome(result));
        }
        REQUIRE(history.undo_entries.size() == undo_model.size());
        REQUIRE(history.redo_entries.size() == redo_model.size());
        if (observe) observe(state(score));
    }
    return totals;
}

} // namespace

TEST_CASE("Random batches equal single edits under full validation",
          "[score-ir][mutation][workflow][regression]") {
    Totals totals;
    for (const std::uint64_t seed : {1U, 2U, 3U, 4U}) {
        const auto run = run_history(seed, 200);
        totals.accepted += run.accepted;
        totals.rejected += run.rejected;
        totals.restored += run.restored;
    }
    // The comparison is only worth something if it meets both outcomes often.
    CHECK(totals.accepted > 150);
    CHECK(totals.rejected > 150);
    CHECK(totals.restored > 50);
}
