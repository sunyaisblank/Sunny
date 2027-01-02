/**
 * @file sound_preservation_test.cpp
 * @brief What an edit or view does not claim to change sounds as it did (SS-IR §11.1, §8.2)
 *
 * Each operation is applied to generated Scores. Source and result are compiled
 * to MIDI and compared note by note. What an operation may change is written
 * down here from the specification, with its section, and never read from a result.
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <sunny/core/score/midi_compiler.hpp>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/queries.hpp>
#include <sunny/core/score/serialization.hpp>
#include <sunny/core/score/time.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/core/score/views.hpp>
#include <tuple>

using namespace sunny::core;

namespace {

constexpr std::uint32_t BARS = 8;
constexpr PartId PIANO{100};
constexpr PartId VIOLIN{101};

ScoreTime bar_start(std::uint32_t bar) {
    return {bar, Beat::zero()};
}

const TimeSignature& metre(const Score& score, std::uint32_t bar) {
    return std::prev(std::ranges::upper_bound(score.time_map, bar, {}, &TimeSignatureEntry::bar))
        ->time_signature;
}

/// Ticks of a time at 480 to the quarter, from bar lengths alone.
std::int64_t tick_of(const Score& score, ScoreTime time) {
    Beat at = time.beat;
    for (std::uint32_t bar = 1; bar < time.bar; ++bar)
        at = at + metre(score, bar).measure_duration();
    return at.numerator() * 1920 / at.denominator();
}

std::optional<DynamicLevel> marking(const Note& note) {
    return note.dynamic ? note.dynamic : note.velocity.written;
}

// -----------------------------------------------------------------------------
// Generated Scores
// -----------------------------------------------------------------------------

/**
 * Eight bars for a two-staff piano and a violin with two Voices. Bars 1 to 4 are
 * 4/4 and the rest 3/4, one bar is regrouped in one Part, and the tempo has a ramp
 * into bar 4 and a step at bar 6. Each Voice keeps to its own octave, so no key is
 * struck twice at once. Hairpins, pedals, ottavas and directives often end at
 * barlines or at the Score end. No fermata reaches into the next note, which MIDI
 * could not strike again.
 */
class Composer {
  public:
    explicit Composer(std::uint32_t seed) : rng_{seed} {}

    std::uint32_t below(std::uint32_t bound) { return static_cast<std::uint32_t>(rng_() % bound); }
    bool one_in(std::uint32_t bound) { return below(bound) == 0; }

    ScoreTime point(const Score& score, std::uint32_t bar) {
        if (bar > BARS || one_in(2)) return bar_start(bar);
        const Beat length = metre(score, bar).measure_duration();
        return {bar, Beat{static_cast<std::int64_t>(below(length == Beat{1, 1} ? 8 : 6)), 8}};
    }

    Score compose(bool balanced) {
        Score score;
        score.id = ScoreId{1};
        score.metadata.title = "Preservation";
        score.metadata.total_bars = BARS;
        TempoEvent tempo;
        tempo.position = SCORE_START;
        tempo.bpm = make_bpm(120);
        tempo.beat_unit = tempo.old_unit = tempo.new_unit = BeatUnit::Quarter;
        tempo.transition_type = TempoTransitionType::Immediate;
        score.tempo_map = {tempo, tempo, tempo};
        score.tempo_map[1].position = bar_start(4);
        score.tempo_map[1].bpm = make_bpm(60);
        score.tempo_map[1].transition_type = TempoTransitionType::Linear;
        score.tempo_map[1].linear_duration = Beat{3, 1};
        score.tempo_map[2].position = bar_start(6);
        score.tempo_map[2].bpm = make_bpm(90);
        KeySignatureEntry key;
        key.position = SCORE_START;
        key.key.root = SpelledPitch{0, 0, 4};
        score.key_map = {key};
        score.time_map = {{1, *make_time_signature(4, 4)}, {5, *make_time_signature(3, 4)}};

        score.parts = {part(score, PIANO, InstrumentType::Piano, {5, 3}, 2),
                       part(score, VIOLIN, InstrumentType::Violin, {6, 4}, 1)};
        score.parts[1].definition.rendering.midi_channel = 2;
        score.parts[1].measures[1].local_time = *make_time_signature(2, 2);
        for (auto& part : score.parts)
            for (std::uint32_t bar = 1; bar <= BARS; bar += 2 + below(2)) {
                if (!balanced || one_in(3)) continue;
                OrchestrationAnnotation annotation;
                annotation.part_id = part.id;
                annotation.start = bar_start(bar);
                annotation.end = bar_start(std::min(bar + 2, BARS + 1));
                annotation.role = one_in(2) ? TexturalRole::Melody : TexturalRole::BassLine;
                annotation.dynamic_balance = static_cast<DynamicBalance>(below(3));
                score.orchestration_annotations.push_back(annotation);
            }
        for (std::uint32_t bar = 1; bar <= BARS; ++bar) {
            HarmonicAnnotation annotation;
            annotation.position = bar_start(bar);
            annotation.duration = metre(score, bar).measure_duration();
            annotation.chord.root = bar % 2 == 0 ? PitchClass{7} : PitchClass{0};
            annotation.chord.quality = "major";
            annotation.chord.notes = bar % 2 == 0 ? std::vector<MidiNote>{55, 59, 62}
                                                  : std::vector<MidiNote>{60, 64, 67};
            annotation.roman_numeral = bar % 2 == 0 ? "V" : "I";
            annotation.function =
                bar % 2 == 0 ? ScoreHarmonicFunction::Dominant : ScoreHarmonicFunction::Tonic;
            for (const auto& part : score.parts)
                for (const auto& voice : part.measures[bar - 1].voices)
                    for (const auto& event : voice.events)
                        if (const auto* group = event.as_note_group())
                            for (std::uint8_t i = 0; i < group->notes.size(); ++i)
                                if (one_in(5))
                                    annotation.non_chord_tones.push_back(
                                        {event.id, i, NonChordToneType::PassingTone});
            score.harmonic_annotations.push_back(annotation);
        }
        return score;
    }

    /// Bars [first, last] of a Part keep only their Directions.
    void silence(Score& score, PartId id, std::uint32_t first, std::uint32_t last) {
        auto& part = *std::ranges::find(score.parts, id, &Part::id);
        std::set<std::uint64_t> gone;
        for (std::uint32_t bar = first; bar <= std::min(last, BARS); ++bar)
            for (auto& voice : part.measures[bar - 1].voices) {
                const auto measured =
                    std::ranges::stable_partition(voice.events, [](const Event& event) {
                        return event.duration() == Beat::zero();
                    });
                for (const auto& event : measured)
                    gone.insert(event.id.value);
                voice.events.erase(measured.begin(), measured.end());
                const auto place =
                    std::ranges::upper_bound(voice.events, Beat::zero(), {}, &Event::offset);
                voice.events.insert(place,
                                    Event{EventId{++id_},
                                          Beat::zero(),
                                          RestEvent{metre(score, bar).measure_duration(), true}});
            }
        if (first > 1)
            for (auto& voice : part.measures[first - 2].voices)
                for (auto& event : voice.events)
                    if (auto* group = std::get_if<NoteGroup>(&event.payload);
                        group && event.offset + event.duration() ==
                                     metre(score, first - 1).measure_duration())
                        for (auto& note : group->notes)
                            note.tie_forward = false;
        for (auto& annotation : score.harmonic_annotations)
            std::erase_if(annotation.non_chord_tones, [&](const NonChordToneAnnotation& tone) {
                return gone.contains(tone.event_id.value);
            });
    }

  private:
    std::mt19937 rng_;
    std::uint64_t id_ = 1000;

    Part part(const Score& score,
              PartId id,
              InstrumentType instrument,
              std::array<std::int8_t, 2> octaves,
              std::uint8_t staves) {
        Part part;
        part.id = id;
        part.definition.name = "Part";
        part.definition.abbreviation = "P.";
        part.definition.instrument_type = instrument;
        part.definition.range = PitchRange{SpelledPitch{5, 0, 0},
                                           SpelledPitch{0, 0, 8},
                                           SpelledPitch{0, 0, 2},
                                           SpelledPitch{0, 0, 7}};
        part.definition.staff_count = staves;
        for (std::uint32_t bar = 1; bar <= BARS; ++bar) {
            Measure measure{bar, {}, std::nullopt, std::nullopt};
            for (std::uint8_t lane = 0; lane < 2; ++lane) {
                Voice voice{lane, fill(metre(score, bar).measure_duration(), octaves[lane]), {}};
                voice.staff_index = staves == 2 ? lane : 0;
                measure.voices.push_back(std::move(voice));
            }
            part.measures.push_back(std::move(measure));
        }
        tie_some(part);
        const auto spans = [&](const auto& add) {
            for (std::uint32_t bar = 1 + below(3); bar <= BARS;) {
                const ScoreTime start = point(score, bar);
                const ScoreTime end = point(score, std::min(bar + 1 + below(3), BARS + 1));
                add(start, end);
                bar = end.bar + 1 + below(2);
            }
        };
        spans([&](ScoreTime start, ScoreTime end) {
            Hairpin hairpin{start,
                            end,
                            one_in(2) ? HairpinType::Crescendo : HairpinType::Diminuendo,
                            std::nullopt};
            if (!one_in(3)) hairpin.target = static_cast<DynamicLevel>(below(14));
            part.hairpins.push_back(hairpin);
        });
        const std::uint32_t pedalling = below(3); // Directions, directives, or both.
        spans([&](ScoreTime start, ScoreTime end) {
            if (pedalling != 1) {
                mark(part, start, staves - 1U, DirectionType::PedalDown);
                // A pedal may stay down to the Score end.
                if (end.bar <= BARS || !one_in(3))
                    mark(part, end, staves - 1U, DirectionType::PedalUp);
            }
            if (pedalling != 0)
                part.part_directives.push_back({start, end, DirectiveType::SustainingPedal, 0});
        });
        spans([&](ScoreTime start, ScoreTime end) {
            mark(part, start, 0, DirectionType::OttavaStart);
            mark(part, end, 0, DirectionType::OttavaEnd);
            if (end.beat == Beat::zero()) mark(part, end, 0, DirectionType::DoubleBarline);
            part.part_directives.push_back({start, end, DirectiveType::UnaCorda, 0});
        });
        return part;
    }

    /// Notes and rests on an eighth-note grid, with some eighth-note triplets.
    std::vector<Event> fill(Beat length, std::int8_t octave) {
        std::vector<Event> events;
        const auto add = [&](Beat at, Beat duration) {
            if (one_in(4)) {
                events.push_back(Event{EventId{++id_}, at, RestEvent{duration, true}});
                return;
            }
            NoteGroup group;
            group.duration = duration;
            const auto letter = static_cast<std::uint8_t>(below(2));
            for (std::uint8_t i = 0; i <= (one_in(3) ? 1 : 0); ++i) {
                Note note{SpelledPitch{static_cast<std::uint8_t>(letter + 2 * i), 0, octave},
                          VelocityValue{}};
                if (one_in(5)) note.velocity.value = static_cast<std::uint8_t>(1 + below(127));
                if (one_in(8)) {
                    const auto level = static_cast<DynamicLevel>(below(14));
                    if (one_in(2))
                        note.dynamic = level;
                    else
                        note.velocity.written = level;
                }
                if (one_in(6)) note.articulation = static_cast<ArticulationType>(below(8));
                group.notes.push_back(note);
            }
            events.push_back(Event{EventId{++id_}, at, group});
        };
        for (Beat at = Beat::zero(); at < length;) {
            if (one_in(6) && at + Beat{1, 4} <= length) {
                for (int member = 0; member < 3; ++member, at = at + Beat{1, 12})
                    add(at, Beat{1, 12});
                continue;
            }
            const Beat duration = std::min(Beat{1 + below(3), 8}, length - at);
            add(at, duration);
            at = at + duration;
        }
        return events;
    }

    void tie_some(Part& part) {
        for (std::size_t lane = 0; lane < 2; ++lane) {
            Event* previous = nullptr;
            for (auto& measure : part.measures)
                for (auto& event : measure.voices[lane].events) {
                    auto* from = previous ? std::get_if<NoteGroup>(&previous->payload) : nullptr;
                    auto* to = std::get_if<NoteGroup>(&event.payload);
                    if (from && to && one_in(6)) {
                        to->notes.resize(1);
                        to->notes[0].pitch = from->notes[0].pitch;
                        from->notes[0].tie_forward = true;
                    }
                    previous = &event;
                }
        }
    }

    void mark(Part& part, ScoreTime at, std::size_t lane, DirectionType type) {
        ScoreDirection direction;
        direction.type = type;
        if (type == DirectionType::OttavaStart) direction.ottava_shift = 12;
        const bool ends_score = at.bar > BARS;
        auto& events = part.measures[(ends_score ? BARS : at.bar) - 1].voices[lane].events;
        const Beat offset = ends_score ? Beat{3, 4} : at.beat;
        // What closes the music before a barline stands ahead of what opens the next bar.
        auto place = std::ranges::lower_bound(events, offset, {}, &Event::offset);
        while (!is_closing_direction(type) && place != events.end() && place->offset == offset &&
               place->is_direction())
            ++place;
        events.insert(place, Event{EventId{++id_}, offset, direction});
    }
};

// -----------------------------------------------------------------------------
// What sounds
// -----------------------------------------------------------------------------

/// A sounding note. The last three fields are the pedal when it starts and just
/// before its key is released, and the tempo in quarters where it starts.
struct Sound {
    std::int64_t tick;
    std::int64_t duration;
    int pitch;
    int velocity;
    bool pedal_at_start;
    bool pedal_at_release;
    double tempo;
};

/// A note is known by its Part, its event and its index there.
using Key = std::tuple<std::uint64_t, std::uint64_t, std::size_t>;

std::map<Key, Sound> sounds(const Score& score) {
    const auto compiled = compile_to_midi(score, 480);
    REQUIRE(compiled);
    std::map<ScoreTime, double> tempi;
    std::map<std::uint64_t, ScoreTime> places;
    for (const auto& part : score.parts)
        for (const auto& measure : part.measures)
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events)
                    places.emplace(event.id.value, ScoreTime{measure.bar_number, event.offset});
    const auto pedal = [&](PartId part, std::int64_t tick) {
        bool down = false;
        for (const auto& change : compiled->midi.control_changes)
            if (change.part_id == part && change.controller == 64 && change.tick <= tick)
                down = change.value >= 64;
        return down;
    };
    std::map<Key, Sound> result;
    for (const auto& note : compiled->midi.notes) {
        const auto at = places.at(note.attack_event_id.value);
        if (!tempi.contains(at)) {
            const auto rate = effective_quarter_tempo_at(at, score.tempo_map, score.time_map);
            REQUIRE(rate);
            tempi[at] =
                static_cast<double>(rate->numerator()) / static_cast<double>(rate->denominator());
        }
        result.emplace(Key{note.part_id.value, note.attack_event_id.value, note.attack_note_index},
                       Sound{note.tick,
                             note.duration_ticks,
                             note.note,
                             note.velocity,
                             pedal(note.part_id, note.tick),
                             pedal(note.part_id, note.tick + note.duration_ticks - 1),
                             tempi[at]});
    }
    return result;
}

/// A sounding note of the source with what the specification says about it.
struct Source {
    const Part& part;
    std::uint8_t voice;
    ScoreTime at;
    EventId event;
    std::size_t index;
    const Note& note;
    std::set<std::uint64_t> chain; ///< The event and those its tie leads to
    const Hairpin* hairpin;        ///< In force at its start
    std::int64_t from;             ///< Written extent in ticks, ties included
    std::int64_t until;
};

std::vector<Source> notes_of(const Score& score) {
    std::vector<Source> result;
    for (const auto& part : score.parts)
        for (std::uint8_t lane = 0; lane < 2; ++lane) {
            std::vector<Source> open; // Notes tied to the next event.
            for (const auto& measure : part.measures)
                for (const auto& event : measure.voices[lane].events) {
                    if (event.duration() == Beat::zero()) continue;
                    const auto* group = event.as_note_group();
                    std::vector<Source> tied;
                    for (std::size_t i = 0; group && i < group->notes.size(); ++i) {
                        const auto& note = group->notes[i];
                        const auto head = std::ranges::find_if(open, [&](const Source& entry) {
                            return entry.note.pitch == note.pitch;
                        });
                        if (head != open.end()) {
                            auto& entry = result[head->index];
                            entry.chain.insert(event.id.value);
                            entry.until = tick_of(score, {measure.bar_number, event.offset}) +
                                          tick_of(score, {1, event.duration()});
                            if (note.tie_forward) tied.push_back(*head);
                            continue;
                        }
                        const ScoreTime at{measure.bar_number, event.offset};
                        const auto hairpin =
                            std::ranges::find_if(part.hairpins, [&](const Hairpin& entry) {
                                return entry.start <= at && at < entry.end;
                            });
                        result.push_back(
                            {part,
                             lane,
                             at,
                             event.id,
                             i,
                             note,
                             {event.id.value},
                             hairpin == part.hairpins.end() ? nullptr : &*hairpin,
                             tick_of(score, at),
                             tick_of(score, at) + tick_of(score, {1, event.duration()})});
                        if (note.tie_forward) {
                            tied.push_back(result.back());
                            tied.back().index = result.size() - 1;
                        }
                    }
                    open = std::move(tied);
                }
        }
    return result;
}

/// A note by its event and its index there.
using NoteId = std::pair<std::uint64_t, std::size_t>;

/// What gives the dynamic that a hairpin starts from (§9.5): the latest marking in the
/// Part at or before its start, or the hairpin that has ended since and left its level.
struct StartingLevel {
    std::optional<NoteId> mark;
    const Hairpin* hairpin = nullptr;
};
StartingLevel starting_level(const Part& part, ScoreTime start) {
    std::optional<NoteId> owner;
    ScoreTime latest = SCORE_START;
    for (const auto& measure : part.measures)
        for (const auto& voice : measure.voices)
            for (const auto& event : voice.events) {
                const ScoreTime at{measure.bar_number, event.offset};
                const auto* group = event.as_note_group();
                if (!group || at > start || at < latest) continue;
                for (std::size_t i = 0; i < group->notes.size(); ++i)
                    if (marking(group->notes[i])) {
                        owner = NoteId{event.id.value, i};
                        latest = at;
                    }
            }
    const Hairpin* last = nullptr;
    for (const auto& hairpin : part.hairpins)
        // It leaves a level only if no dynamic is stated in it, and then the latest
        // marking stands no later than its start.
        if (hairpin.end <= start && (!owner || latest <= hairpin.start) &&
            (!last || last->end < hairpin.end))
            last = &hairpin;
    if (last) return {std::nullopt, last};
    return {owner, nullptr};
}

/// What an operation claims to change about one note.
struct Claim {
    bool gone = false;
    bool pitch = false;
    bool duration = false;
    bool pedal = false;
    bool tempo = false;
    int velocity = 0; ///< Greatest difference allowed
};
constexpr int ANY = 127;

struct Edit {
    std::function<bool(Score&)> apply;
    std::function<Claim(const Source&)> claims = [](const Source&) { return Claim{}; };
    std::function<ScoreTime(ScoreTime)> moved = [](ScoreTime time) { return time; };
};

/// Whether one of the pedals that sound with a note has lost a Direction, and with
/// it the pedal as a whole (§4.7, §11.2).
bool pedal_lost(const Score& score, const Source& note, const std::set<std::uint64_t>& gone) {
    std::map<std::int64_t, std::pair<DirectionType, bool>> points;
    for (const auto& measure : note.part.measures)
        for (const auto& voice : measure.voices)
            for (const auto& event : voice.events)
                if (const auto* direction = std::get_if<ScoreDirection>(&event.payload))
                    if (direction->type == DirectionType::PedalDown ||
                        direction->type == DirectionType::PedalUp)
                        points[tick_of(score, event_position(score, measure, event))] = {
                            direction->type, gone.contains(event.id.value)};
    for (auto down = points.begin(); down != points.end(); ++down) {
        if (down->second.first != DirectionType::PedalDown) continue;
        const auto up = std::next(down);
        const bool open = up == points.end();
        if ((down->second.second || (!open && up->second.second)) && down->first < note.until &&
            (open || note.from < up->first))
            return true;
    }
    return false;
}

/// The allowance for hairpins once some marks have gone or been added (§11.1). A
/// hairpin that lost its starting level starts at the nearest one, within 8, unless
/// a note already states a dynamic where it now starts. Marks that an operation adds
/// ahead of a hairpin come with their own allowance.
int hairpin_allowance(const Source& source,
                      const std::function<bool(NoteId)>& gone,
                      const std::function<int(ScoreTime)>& added = {},
                      const std::function<bool(const Hairpin&)>& cut = {},
                      bool start_cut = false) {
    if (!source.hairpin) return 0;
    const auto start = source.hairpin->start;
    const auto [owner, before] = starting_level(source.part, start);
    const bool lost = start_cut || (owner && gone(*owner)) || (before && cut && cut(*before));
    const int extra = added ? added(start) : 0;
    if (extra == ANY || (extra == 0 && !lost)) return extra;
    std::optional<ScoreTime> opening;
    bool stated = false;
    for (const auto& measure : source.part.measures)
        for (const auto& voice : measure.voices)
            for (const auto& event : voice.events) {
                const ScoreTime at{measure.bar_number, event.offset};
                const auto* group = event.as_note_group();
                for (std::size_t i = 0; group && at >= start && i < group->notes.size(); ++i) {
                    if (gone({event.id.value, i}) || (opening && at > *opening)) continue;
                    if (!opening || at < *opening) stated = false;
                    opening = at;
                    stated |= marking(group->notes[i]).has_value();
                }
            }
    return stated ? ANY : 8;
}

/// Every note of some events.
std::function<bool(NoteId)> all_of(std::set<std::uint64_t> events) {
    return [events = std::move(events)](NoteId note) { return events.contains(note.first); };
}

} // namespace

TEST_CASE("an edit changes the sound of nothing that it does not name",
          "[score-ir][mutation][property][preservation]") {
    constexpr int OPERATIONS = 45;
    constexpr int TRIALS = 100 * OPERATIONS;
    std::map<int, int> accepted;
    std::map<int, int> compared;
    for (int trial = 0; trial < TRIALS; ++trial) {
        Composer composer{static_cast<std::uint32_t>(trial) + 20261224U};
        const auto below = [&](std::uint32_t bound) { return composer.below(bound); };
        const bool balanced = trial % 2 == 0;
        Score source = composer.compose(balanced);
        const int operation = trial % OPERATIONS;
        const std::uint32_t first = 1 + below(BARS - 1);
        const ScoreTime from = composer.point(source, first);
        const ScoreTime until =
            composer.point(source, first + 1 + below(std::min(3U, BARS - first + 1)));
        const PartId chosen = below(2) == 0 ? PIANO : VIOLIN;
        const PartId other = chosen == PIANO ? VIOLIN : PIANO;
        const ScoreRegion region{from, until, {chosen}};
        const std::uint32_t bar = 1 + below(BARS);
        const std::uint32_t count = 1 + below(3);
        const ScoreTime target = composer.point(source, bar);
        // Copies need silence where they land. A metre needs one length for every Part.
        if (operation >= 12 && operation <= 15)
            composer.silence(source, chosen, bar, bar + until.bar - first);
        if (operation >= 16 && operation <= 19) composer.silence(source, other, first, until.bar);
        if (operation == 4) source.parts[1].measures[1].local_time.reset();
        REQUIRE(is_compilable(source));
        const auto notes = notes_of(source);
        REQUIRE(notes.size() > 10);
        const auto& picked = notes[below(static_cast<std::uint32_t>(notes.size()))];
        const auto in_region = [=](const Source& note) {
            return note.part.id == chosen && note.at >= from && note.at < until;
        };
        const auto picked_note = [&](const Source& note) {
            return note.event == picked.event && note.index == picked.index;
        };
        // A closing Direction at the start of a deletion belongs to the music before it (§4.7).
        const auto closes = [&](const Event& event, ScoreTime start) {
            const auto* direction = std::get_if<ScoreDirection>(&event.payload);
            return direction && is_closing_direction(direction->type) && start != SCORE_START &&
                   std::ranges::any_of(source.parts, [&](const Part& part) {
                       return std::ranges::any_of(part.measures, [&](const Measure& measure) {
                           return std::ranges::any_of(measure.voices, [&](const Voice& voice) {
                               return std::ranges::find(voice.events, event.id, &Event::id) !=
                                          voice.events.end() &&
                                      event_position(source, measure, event) == start;
                           });
                       });
                   });
        };
        std::map<std::uint64_t, std::pair<PartId, ScoreTime>> places;
        std::set<std::uint64_t> region_events;
        for (const auto& part : source.parts)
            for (const auto& measure : part.measures)
                for (const auto& voice : measure.voices)
                    for (const auto& event : voice.events) {
                        const ScoreTime at = event_position(source, measure, event);
                        places[event.id.value] = {part.id, at};
                        if (part.id == chosen && at >= from && at < until && !closes(event, from))
                            region_events.insert(event.id.value);
                    }
        const auto touches = [](const Source& note, const std::set<std::uint64_t>& events) {
            return std::ranges::any_of(note.chain,
                                       [&](std::uint64_t id) { return events.contains(id); });
        };

        // An event that goes takes its ties and the pedal it opens or closes (§11.2).
        const auto removes = [&source, touches](std::set<std::uint64_t> gone) {
            return [&source, touches, gone = std::move(gone)](const Source& note) {
                Claim claim;
                claim.gone = gone.contains(note.event.value);
                claim.duration = touches(note, gone);
                claim.velocity = hairpin_allowance(note, all_of(gone));
                claim.pedal = claim.duration || pedal_lost(source, note, gone);
                return claim;
            };
        };
        // A marking governs the Voice after it until the next, and the hairpins that
        // start from it (§9.5). Stating one is what these operations do.
        const auto states = [](ScoreTime start, ScoreTime end, PartId part) {
            return [=](const Source& note) {
                Claim claim;
                if (note.part.id != part || note.at < start) return claim;
                const bool own = marking(note.note) || note.note.velocity.value != 0;
                if (note.at < end || (note.hairpin ? note.hairpin->start >= start : !own))
                    claim.velocity = ANY;
                return claim;
            };
        };
        // A copied marking may open a hairpin where it lands. One that starts later starts
        // from its former level again (§11.1).
        const auto copies =
            [](PartId part, std::set<std::uint64_t> gone, ScoreTime landing, ScoreTime end) {
                return [=](const Source& note) {
                    Claim claim;
                    if (note.part.id == part)
                        claim.velocity =
                            hairpin_allowance(note, all_of(gone), [&](ScoreTime start) {
                                return start < landing ? 0 : start < end ? ANY : 8;
                            });
                    return claim;
                };
            };

        const DiatonicInterval third{4, 2};
        Edit edit;
        switch (operation) {
        case 0:
        case 1: {
            // §4.7, §11.3: what crosses the inserted bars stretches; nothing else does.
            const ScoreTime splice = bar_start(bar + 1);
            edit.apply = [=](Score& score) {
                return insert_measures(score, bar, count).has_value();
            };
            edit.moved = [=](ScoreTime time) {
                return time < splice ? time : ScoreTime{time.bar + count, time.beat};
            };
            edit.claims = [=](const Source& note) {
                Claim claim;
                if (note.hairpin && note.hairpin->start < splice && splice < note.hairpin->end)
                    claim.velocity = ANY;
                claim.tempo = splice < bar_start(4) &&
                              note.at < bar_start(4); // The ramp from bar 1 to bar 4.
                return claim;
            };
            break;
        }
        case 2:
        case 3: {
            // §11.3: what stood in the bars goes, and the notes that stay keep their
            // velocities. A hairpin that ended in the bars is cut within 8, one that goes on
            // after them is squeezed, and one that starts in them starts after them, from its
            // former level or the nearest to the one it had reached. A ramp that ended in them
            // holds its starting tempo.
            const ScoreTime splice = bar_start(bar);
            const ScoreTime resume = bar_start(bar + count);
            const auto deleted = [=](ScoreTime time) { return time >= splice && time < resume; };
            std::set<std::uint64_t> gone;
            for (const auto& part : source.parts)
                for (const auto& measure : part.measures)
                    for (const auto& voice : measure.voices)
                        for (const auto& event : voice.events)
                            if (deleted(places.at(event.id.value).second) && !closes(event, splice))
                                gone.insert(event.id.value);
            edit.apply = [=](Score& score) {
                return delete_measures(score, bar, count).has_value();
            };
            edit.moved = [=](ScoreTime time) {
                return time < splice ? time : ScoreTime{time.bar - count, time.beat};
            };
            // A hairpin that starts in the bars starts again, and may then end at another
            // level than the dynamic stated in it, from which a later one starts.
            const auto restarted = [=](const Source& note) {
                return note.hairpin &&
                       std::ranges::any_of(note.part.hairpins, [&](const Hairpin& hairpin) {
                           return deleted(hairpin.start) && hairpin.start <= note.hairpin->start &&
                                  (&hairpin == note.hairpin || hairpin.end > resume);
                       });
            };
            edit.claims = [=](const Source& note) {
                Claim claim = removes(gone)(note);
                claim.velocity = hairpin_allowance(
                    note,
                    all_of(gone),
                    {},
                    [&](const Hairpin& hairpin) {
                        return splice < hairpin.end && hairpin.end <= resume;
                    },
                    restarted(note));
                if (note.hairpin) {
                    const auto [start, end] = std::pair{note.hairpin->start, note.hairpin->end};
                    if (start < splice && splice < end) claim.velocity = end <= resume ? 8 : ANY;
                    if (deleted(start)) claim.velocity = ANY;
                }
                // A ramp that ends where the bars go stays if the tempo it reaches does.
                claim.tempo = bar > 1 && note.at < splice &&
                              (bar < 4 || (bar == 4 && resume >= bar_start(6)));
                return claim;
            };
            break;
        }
        case 4: {
            // §11.3: the bars from here to the next metre change take the new length,
            // and what spans one of them spans that length.
            const TimeSignature longer = *make_time_signature(5 + static_cast<int>(below(3)), 4);
            const std::uint32_t last = bar < 5 ? 4 : BARS;
            edit.apply = [=](Score& score) {
                return set_time_signature(score, bar, longer).has_value();
            };
            edit.claims = [=](const Source& note) {
                Claim claim;
                if (note.hairpin) {
                    const auto within = std::max(bar, note.hairpin->start.bar);
                    if (within <= last && note.hairpin->end >= bar_start(within + 1))
                        claim.velocity = ANY;
                }
                claim.tempo = bar < 4 && note.at < bar_start(4);
                return claim;
            };
            break;
        }
        case 5:
        case 6: {
            const auto id = picked.event;
            edit.apply = [=](Score& score) { return delete_event(score, id).has_value(); };
            edit.claims = removes({id.value});
            break;
        }
        case 7: {
            // A pedal goes with either of its Directions.
            std::vector<std::uint64_t> pedals;
            for (const auto& part : source.parts)
                for (const auto& measure : part.measures)
                    for (const auto& voice : measure.voices)
                        for (const auto& event : voice.events)
                            if (const auto* direction = std::get_if<ScoreDirection>(&event.payload);
                                direction && (direction->type == DirectionType::PedalDown ||
                                              direction->type == DirectionType::PedalUp))
                                pedals.push_back(event.id.value);
            if (pedals.empty()) continue;
            const EventId id{pedals[below(static_cast<std::uint32_t>(pedals.size()))]};
            edit.apply = [=](Score& score) { return delete_event(score, id).has_value(); };
            edit.claims = removes({id.value});
            break;
        }
        case 8:
        case 9:
            edit.apply = [=](Score& score) { return delete_region(score, region).has_value(); };
            edit.claims = removes(region_events);
            break;
        case 10:
        case 11: {
            const auto lane = static_cast<std::uint8_t>(below(2));
            std::set<std::uint64_t> gone;
            for (const auto& part : source.parts)
                if (part.id == chosen)
                    for (const auto& event : part.measures[bar - 1].voices[lane].events)
                        gone.insert(event.id.value);
            edit.apply = [=](Score& score) {
                return remove_voice(score, bar, chosen, lane).has_value();
            };
            edit.claims = removes(gone);
            break;
        }
        case 12:
        case 13:
        case 14:
        case 15: {
            const bool move = operation >= 14;
            edit.apply = [=](Score& score) {
                return (move ? move_region(score, region, target)
                             : copy_region(score, region, target))
                    .has_value();
            };
            std::set<std::uint64_t> gone;
            for (const auto& note : notes)
                for (const auto id : note.chain)
                    if (move && region_events.contains(id)) gone.insert(id);
            edit.claims = [=](const Source& note) {
                Claim claim =
                    copies(chosen, gone, target, bar_start(bar + until.bar - first + 1))(note);
                claim.gone = gone.contains(note.event.value);
                claim.duration = claim.pedal = touches(note, gone);
                return claim;
            };
            break;
        }
        case 16:
        case 17:
            edit.apply = [=](Score& score) {
                return reorchestrate(score, region, other).has_value();
            };
            edit.claims = copies(other, {}, from, until);
            break;
        case 18:
        case 19:
            edit.apply = [=](Score& score) {
                return double_at_interval(score, region, other, third).has_value();
            };
            edit.claims = copies(other, {}, from, until);
            break;
        case 20:
        case 21:
            // Payloads are reversed within bars; a tie cut at the region's edge rejects.
            edit.apply = [=](Score& score) { return retrograde_region(score, region).has_value(); };
            edit.claims = [=](const Source& note) {
                Claim claim;
                if (note.part.id != chosen) return claim;
                claim.gone = in_region(note);
                claim.duration = claim.pedal = touches(note, region_events);
                claim.velocity =
                    hairpin_allowance(note, all_of(region_events), [&](ScoreTime start) {
                        return start < from ? 0 : start < until ? ANY : 8;
                    });
                return claim;
            };
            break;
        case 22:
            edit.apply = [=](Score& score) {
                return transpose_region(score, region, third).has_value();
            };
            edit.claims = [=](const Source& note) { return Claim{.pitch = in_region(note)}; };
            break;
        case 23:
            edit.apply = [=](Score& score) {
                return invert_region(score, region, SpelledPitch{4, 0, 4}).has_value();
            };
            edit.claims = [=](const Source& note) { return Claim{.pitch = in_region(note)}; };
            break;
        case 24:
            edit.apply = [=](Score& score) {
                return apply_voice_leading(score, region, VoiceLeadingStyle::NearestTone)
                    .has_value();
            };
            edit.claims = [=](const Source& note) { return Claim{.pitch = in_region(note)}; };
            break;
        case 25:
        case 26: {
            // Growth needs a rest behind the note, so look for one that has it.
            const Beat twice{2, 1};
            ScoreRegion resized = region;
            for (std::size_t i = 0; operation == 25 && i < notes.size(); ++i) {
                const auto at = notes[i].at;
                const ScoreRegion alone{at, {at.bar, at.beat + Beat{1, 24}}, {notes[i].part.id}};
                if (Score draft = source; !augment_region(draft, alone, twice)) continue;
                resized = alone;
                if (below(4) == 0) break;
            }
            std::set<std::uint64_t> named;
            for (const auto& [id, place] : places)
                if (place.first == resized.parts[0] && place.second >= resized.start &&
                    place.second < resized.end)
                    named.insert(id);
            edit.apply = [=](Score& score) {
                return (operation == 25 ? augment_region(score, resized, twice)
                                        : diminute_region(score, resized, twice))
                    .has_value();
            };
            edit.claims = [=](const Source& note) {
                const bool changed = touches(note, named);
                return Claim{.duration = changed, .pedal = changed};
            };
            break;
        }
        case 27:
            edit.apply = [=](Score& score) {
                return scale_velocity_region(score, region, 0.5).has_value();
            };
            edit.claims = [=](const Source& note) {
                return Claim{.velocity = in_region(note) ? ANY : 0};
            };
            break;
        case 28:
            // §11.1: every note there outside a hairpin takes the level.
            edit.apply = [=, &notes](Score& score) {
                if (!set_dynamic_region(score, region, DynamicLevel::ff)) return false;
                const auto heard = sounds(score);
                for (const auto& note : notes)
                    if (!balanced && in_region(note) && !note.hairpin && !note.note.articulation)
                        CHECK(
                            heard.at({note.part.id.value, note.event.value, note.index}).velocity ==
                            default_velocity(DynamicLevel::ff));
                return true;
            };
            edit.claims = states(from, until, chosen);
            break;
        case 29: {
            const auto at = picked.at;
            const auto part = picked.part.id;
            edit.apply = [=](Score& score) {
                return set_dynamic(score, part, at, DynamicLevel::pp).has_value();
            };
            edit.claims = [=](const Source& note) {
                return states(at, ScoreTime{at.bar, at.beat + Beat{1, 1920}}, part)(note);
            };
            break;
        }
        case 30: {
            edit.apply = [=](Score& score) {
                return insert_hairpin(score, chosen, from, until, HairpinType::Crescendo)
                    .has_value();
            };
            edit.claims = [=](const Source& note) {
                // Its level stays in force after it (§9.5).
                Claim claim = states(from, until, chosen)(note);
                if (in_region(note)) claim.velocity = ANY;
                return claim;
            };
            break;
        }
        case 31: {
            // §11.2: the note takes the number, and one in a hairpin rejects it.
            const auto [id, index] = std::pair{picked.event, picked.index};
            const VelocityValue value{std::nullopt, static_cast<std::uint8_t>(1 + below(127))};
            const bool in_hairpin = picked.hairpin != nullptr;
            const bool plain = !balanced && !picked.note.articulation;
            const Key key{picked.part.id.value, id.value, index};
            edit.apply = [=](Score& score) {
                const auto edited =
                    modify_velocity(score, id, static_cast<std::uint8_t>(index), value);
                CHECK(edited.has_value() == !in_hairpin);
                if (edited && plain) CHECK(sounds(score).at(key).velocity == value.value);
                return edited.has_value();
            };
            edit.claims = [=](const Source& note) {
                Claim claim{.velocity = hairpin_allowance(note, [&](NoteId other) {
                                return other == NoteId{id.value, index};
                            })};
                if (picked_note(note)) claim.velocity = ANY;
                return claim;
            };
            break;
        }
        case 32: {
            const auto [id, index] = std::pair{picked.event, picked.index};
            edit.apply = [=](Score& score) {
                return set_articulation(
                           score, id, static_cast<std::uint8_t>(index), ArticulationType::Marcato)
                    .has_value();
            };
            edit.claims = [=](const Source& note) {
                const bool named = picked_note(note);
                return Claim{.duration = named, .pedal = named, .velocity = named ? ANY : 0};
            };
            break;
        }
        case 33: {
            const auto id = picked.event;
            edit.apply = [=](Score& score) {
                return transpose_event(score, id, third).has_value();
            };
            edit.claims = [=](const Source& note) { return Claim{.pitch = note.event == id}; };
            break;
        }
        case 34: {
            const auto id = picked.event;
            edit.apply = [=](Score& score) {
                return modify_duration(score, id, Beat{1, 16}).has_value();
            };
            edit.claims = [=](const Source& note) {
                const bool named = note.chain.contains(id.value);
                return Claim{.duration = named, .pedal = named};
            };
            break;
        }
        case 35: {
            const auto [id, index] = std::pair{picked.event, picked.index};
            const bool tied = picked.note.tie_forward;
            edit.apply = [=](Score& score) {
                return (!tied || set_tie(score, id, static_cast<std::uint8_t>(index), false)) &&
                       modify_pitch(score, id, static_cast<std::uint8_t>(index), {6, 0, 5}) &&
                       modify_release_velocity(score, id, static_cast<std::uint8_t>(index), 1);
            };
            edit.claims = [=](const Source& note) {
                const bool named = picked_note(note);
                return Claim{.pitch = named, .duration = named, .pedal = named};
            };
            break;
        }
        case 36:
            edit.apply = [=](Score& score) {
                Note note;
                note.pitch = SpelledPitch{5, 0, 7};
                return insert_note(score, chosen, from.bar, 0, from.beat, note, Beat{1, 8})
                           .has_value() &&
                       insert_chord_symbol(score,
                                           chosen,
                                           from.bar,
                                           0,
                                           from.beat,
                                           [] {
                                               ChordSymbolEvent chord;
                                               chord.root = SpelledPitch{0, 0, 4};
                                               chord.quality = "major";
                                               return chord;
                                           }())
                           .has_value();
            };
            break;
        case 37:
            edit.apply = [=](Score& score) {
                return add_voice(score, bar, chosen, 5).has_value() &&
                       reorder_parts(score, {VIOLIN, PIANO}).has_value() &&
                       add_part(score, score.parts[0].definition, 1).has_value() &&
                       set_part_directive(score, chosen, {from, until, DirectiveType::Mute, 0})
                           .has_value() &&
                       set_key_signature(score, bar_start(bar), score.key_map[0].key).has_value();
            };
            break;
        case 38:
            edit.apply = [=](Score& score) { return remove_part(score, chosen).has_value(); };
            edit.claims = [=](const Source& note) { return Claim{.gone = note.part.id == chosen}; };
            break;
        case 39:
            // §11.4: a pedal directive is what it says.
            edit.apply = [=](Score& score) {
                return set_part_directive(
                           score, chosen, {from, until, DirectiveType::SustainingPedal, 0})
                    .has_value();
            };
            edit.claims = [=](const Source& note) {
                return Claim{.pedal = note.part.id == chosen};
            };
            break;
        case 40:
            edit.apply = [=](Score& score) {
                return assign_instrument(score, chosen, InstrumentType::Viola).has_value() &&
                       set_score_tuning(score, score.tuning).has_value();
            };
            break;
        case 41:
            edit.apply = [=](Score& score) {
                ArticulationMapping mapping;
                mapping.type = ArticulationMapping::Type::VelocityLayer;
                mapping.velocity_min = 1;
                mapping.velocity_max = 9;
                return set_articulation_mapping(score, chosen, ArticulationType::Staccato, mapping)
                    .has_value();
            };
            edit.claims = [=](const Source& note) {
                const bool named =
                    note.part.id == chosen && note.note.articulation == ArticulationType::Staccato;
                return Claim{.duration = named, .pedal = named, .velocity = named ? ANY : 0};
            };
            break;
        case 42:
            edit.apply = [](Score& score) {
                auto tempo = score.tempo_map;
                tempo.resize(1);
                return set_tempo_map(score, tempo).has_value();
            };
            edit.claims = [](const Source&) { return Claim{.tempo = true}; };
            break;
        case 43:
            // An annotation keeps its balance when its role changes.
            if (source.orchestration_annotations.empty()) continue;
            edit.apply = [](Score& score) {
                const auto annotation = score.orchestration_annotations.front();
                return set_texture_role(score,
                                        {annotation.start, annotation.end, {}},
                                        annotation.part_id,
                                        TexturalRole::Obligato)
                    .has_value();
            };
            break;
        default: {
            std::vector<EventId> triplet;
            for (const auto& part : source.parts)
                for (const auto& measure : part.measures)
                    for (const auto& voice : measure.voices)
                        for (const auto& event : voice.events)
                            if (event.duration() == Beat{1, 12} && triplet.size() < 3)
                                triplet.push_back(event.id);
            const bool dissolve = below(2) == 0;
            edit.apply = [=](Score& score) {
                const auto made = create_tuplet_group(score, triplet, 3, 2, Beat{1, 8}, Beat{1, 4});
                return made && (!dissolve || remove_tuplet_group(score, *made).has_value());
            };
        }
        }

        Score edited = source;
        INFO("operation " << operation << ", trial " << trial);
        if (!edit.apply(edited)) continue;
        ++accepted[operation];
        REQUIRE(is_compilable(edited));
        const auto before = sounds(source);
        const auto after = sounds(edited);
        for (const auto& note : notes) {
            const Key key{note.part.id.value, note.event.value, note.index};
            const auto expected = before.find(key);
            REQUIRE(expected != before.end());
            const Claim claim = edit.claims(note);
            const auto actual = after.find(key);
            if (claim.gone) continue;
            INFO("Part " << note.part.id.value << " event " << note.event.value << " bar "
                         << note.at.bar << " beat " << note.at.beat.numerator() << "/"
                         << note.at.beat.denominator());
            REQUIRE(actual != after.end());
            ++compared[operation];
            const auto& [tick, duration, pitch, velocity, start, release, tempo] = actual->second;
            const auto& old = expected->second;
            CHECK(tick == tick_of(edited, edit.moved(note.at)));
            if (!claim.pitch) CHECK(pitch == old.pitch);
            if (!claim.duration) CHECK(duration == old.duration);
            CHECK(std::abs(velocity - old.velocity) <= claim.velocity);
            if (!claim.pedal) {
                CHECK(start == old.pedal_at_start);
                CHECK(release == old.pedal_at_release);
            }
            if (!claim.tempo) CHECK(tempo == old.tempo);
        }
    }
    for (int operation = 0; operation < OPERATIONS; ++operation) {
        INFO("operation " << operation);
        CHECK(accepted[operation] >= 5);
        CHECK(compared[operation] >= 100);
    }
}

TEST_CASE("deleting the bars just inserted restores the music",
          "[score-ir][mutation][property][preservation]") {
    int accepted = 0;
    for (std::uint32_t trial = 0; trial < 400; ++trial) {
        Composer composer{trial + 7000U};
        Score source = composer.compose(true);
        source.section_map = {
            {SectionId{1}, "A", SCORE_START, bar_start(4), {}, std::nullopt},
            {SectionId{2}, "B", bar_start(4), bar_start(BARS + 1), {}, std::nullopt}};
        REQUIRE(is_compilable(source));
        const std::uint32_t bar = 1 + composer.below(BARS);
        const std::uint32_t count = 1 + composer.below(3);
        INFO("trial " << trial << ", " << count << " bars after bar " << bar);
        Score edited = source;
        if (!insert_measures(edited, bar, count)) {
            // A tie cannot reach over the new bars, and nothing else stands in the way.
            CHECK(std::ranges::any_of(notes_of(source), [&](const Source& note) {
                const auto splice = tick_of(source, bar_start(bar + 1));
                return note.from < splice && splice < note.until;
            }));
            CHECK(score_to_json(edited) == score_to_json(source));
            continue;
        }
        ++accepted;
        CHECK(is_compilable(edited));
        REQUIRE(delete_measures(edited, bar + 1, count));
        // The splice states the metre, key and tempo in force; all else is as it was.
        auto expected = source;
        edited.version = expected.version;
        edited.identity_reservations = {};
        for (std::uint32_t at = 1; at <= BARS; ++at)
            CHECK(metre(edited, at) == metre(expected, at));
        const auto sound = sounds(source);
        const auto kept = sounds(edited);
        REQUIRE(sound.size() == kept.size());
        // Bars taken out of the middle of a ramp end it (§11.3).
        if (bar >= 3)
            for (const auto& [key, note] : sound)
                CHECK(note.tempo == kept.at(key).tempo);
        expected.time_map = edited.time_map;
        expected.key_map = edited.key_map;
        expected.tempo_map = edited.tempo_map;
        const auto difference =
            nlohmann::json::diff(score_to_json(expected), score_to_json(edited));
        CHECK(difference.dump() == "[]");
    }
    CHECK(accepted > 200);
}

TEST_CASE("a view sounds as its source does", "[score-ir][view][property][preservation]") {
    // Tick, pitch, velocity, duration; a reduction gives its notes new identities.
    using Heard = std::tuple<std::int64_t, int, int, std::int64_t>;
    int restated = 0;
    int thinned = 0;
    for (std::uint32_t trial = 0; trial < 600; ++trial) {
        Composer composer{trial + 90000U};
        const bool balanced = trial % 2 == 0;
        const Score source = composer.compose(balanced);
        REQUIRE(is_compilable(source));
        INFO("trial " << trial);
        const auto before = sounds(source);
        const auto notes = notes_of(source);

        // §8.2.1, §8.2.2: every note of a merged view has its source velocity. Without
        // annotations a reduction keeps every note; a short score always does.
        std::vector<Heard> all;
        for (const auto& [key, note] : before)
            all.emplace_back(note.tick, note.pitch, note.velocity, note.duration);
        std::ranges::sort(all);
        const auto merged = [&](const Result<Score>& view) {
            REQUIRE(view);
            REQUIRE(is_compilable(*view));
            CHECK(std::ranges::all_of(view->parts,
                                      [](const Part& part) { return part.hairpins.empty(); }));
            std::vector<Heard> result;
            for (const auto& [key, note] : sounds(*view))
                result.emplace_back(note.tick, note.pitch, note.velocity, note.duration);
            std::ranges::sort(result);
            return result;
        };
        const bool soft = std::ranges::any_of(notes, [&](const Source& note) {
            // The floor of §8.2.1: an accent alone may exceed a very soft, balanced note.
            return note.note.articulation && balanced &&
                   before.at({note.part.id.value, note.event.value, note.index}).velocity <= 41;
        });
        if (!soft) CHECK(merged(short_score(source, ScoreId{2})) == all);
        const auto piano = merged(piano_reduction(source, ScoreId{2}));
        if (source.orchestration_annotations.empty()) {
            CHECK(piano == all);
        } else if (!soft) {
            // Thinning leaves notes out, and a tie goes with a continuation left out.
            for (const auto& [tick, pitch, velocity, duration] : piano) {
                const bool found = std::ranges::any_of(notes, [&](const Source& note) {
                    const auto& heard =
                        before.at({note.part.id.value, note.event.value, note.index});
                    return heard.pitch == pitch && heard.velocity == velocity &&
                           (note.chain.size() == 1
                                ? heard.tick == tick && heard.duration == duration
                                : note.from <= tick && tick < note.until);
                });
                if (!found) {
                    // A continuation whose attack was left out attacks at its own velocity.
                    const bool continuation = std::ranges::any_of(notes, [&](const Source& note) {
                        return note.chain.size() > 1 && note.from < tick && tick < note.until &&
                               midi_value(note.note.pitch) == pitch;
                    });
                    CHECK(continuation);
                }
                ++thinned;
            }
        }

        // §8.2.3: a Part extract is the Part.
        for (const auto id : {PIANO, VIOLIN}) {
            const auto view = part_extract(source, ScoreId{2}, id, 1);
            REQUIRE(view);
            REQUIRE(is_compilable(*view));
            const auto after = sounds(*view);
            for (const auto& [key, note] : before) {
                if (std::get<0>(key) != id.value) continue;
                REQUIRE(after.contains(key));
                const auto& kept = after.at(key);
                CHECK(std::tie(kept.tick,
                               kept.duration,
                               kept.pitch,
                               kept.velocity,
                               kept.pedal_at_start,
                               kept.pedal_at_release,
                               kept.tempo) == std::tie(note.tick,
                                                       note.duration,
                                                       note.pitch,
                                                       note.velocity,
                                                       note.pedal_at_start,
                                                       note.pedal_at_release,
                                                       note.tempo));
            }
        }

        // §8.2.4: chord tones keep their velocity, within 8 in a hairpin whose starting
        // dynamic has gone. A tie goes with its continuation.
        {
            const auto view = harmonic_skeleton(source, ScoreId{2});
            REQUIRE(is_compilable(view));
            std::map<std::pair<std::uint64_t, int>, Sound> after;
            for (const auto& [key, note] : sounds(view))
                after.emplace(std::pair{std::get<1>(key), note.pitch}, note);
            std::set<NoteId> removed;
            for (const auto& annotation : source.harmonic_annotations)
                for (const auto& tone : annotation.non_chord_tones)
                    removed.insert({tone.event_id.value, tone.note_index});
            const auto view_of = [&](PartId id) -> const Part& {
                return *std::ranges::find(view.parts, id, &Part::id);
            };
            for (const auto& note : notes) {
                if (removed.contains({note.event.value, note.index})) continue;
                const auto& old = before.at({note.part.id.value, note.event.value, note.index});
                const auto found = after.find({note.event.value, old.pitch});
                REQUIRE(found != after.end());
                const auto& kept = found->second;
                CHECK(kept.tick == old.tick);
                CHECK(kept.tempo == old.tempo);
                CHECK(kept.pedal_at_start == old.pedal_at_start);
                if (note.chain.size() == 1) {
                    CHECK(kept.duration == old.duration);
                    CHECK(kept.pedal_at_release == old.pedal_at_release);
                }
                int allowance = 0;
                if (note.hairpin) {
                    allowance = hairpin_allowance(
                        note, [&](NoteId other) { return removed.contains(other); });
                    if (allowance != 0) ++restated;
                }
                CHECK(std::abs(kept.velocity - old.velocity) <= allowance);
                CHECK(view_of(note.part.id).hairpins.size() == note.part.hairpins.size());
            }
        }

        // §8.2.5: bars taken out sound as they did, within 8 in a cut hairpin.
        {
            const std::uint32_t first = 1 + composer.below(BARS);
            const std::uint32_t last = first + composer.below(BARS + 1 - first);
            const auto view =
                region_view(source, ScoreId{2}, {bar_start(first), bar_start(last + 1), {}});
            REQUIRE(view);
            REQUIRE(is_compilable(*view));
            const auto after = sounds(*view);
            const auto origin = tick_of(source, bar_start(first));
            const auto end = tick_of(source, bar_start(last + 1));
            for (const auto& note : notes) {
                if (note.at.bar < first || note.at.bar > last) continue;
                const Key key{note.part.id.value, note.event.value, note.index};
                const auto& old = before.at(key);
                REQUIRE(after.contains(key));
                const auto& kept = after.at(key);
                CHECK(kept.tick == old.tick - origin);
                CHECK(kept.pitch == old.pitch);
                CHECK(kept.pedal_at_start == old.pedal_at_start);
                if (note.until <= end) {
                    CHECK(kept.duration == old.duration);
                    CHECK(kept.pedal_at_release == old.pedal_at_release);
                }
                if (!note.hairpin) CHECK(kept.velocity == old.velocity);
            }
        }
    }
    CHECK(restated > 100);
    CHECK(thinned > 1000);
}
