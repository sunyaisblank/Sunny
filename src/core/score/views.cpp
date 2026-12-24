/**
 * @file views.cpp
 * @brief Score IR view system — implementation
 *
 */

#include "coherence.hpp"
#include "id_allocator.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <map>
#include <set>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/projection.hpp>
#include <sunny/core/score/queries.hpp>
#include <sunny/core/score/time.hpp>
#include <sunny/core/score/views.hpp>
#include <tuple>
#include <utility>

namespace sunny::core {

namespace {

/// Copy global maps and metadata from source score
Score copy_score_skeleton(const Score& source, ScoreId result_id) {
    Score result;
    result.id = result_id;
    result.metadata = source.metadata;
    result.tuning = source.tuning;
    result.tempo_map = source.tempo_map;
    result.key_map = source.key_map;
    result.time_map = source.time_map;
    result.section_map = source.section_map;
    result.rehearsal_marks = source.rehearsal_marks;
    result.harmonic_annotations = source.harmonic_annotations;
    // A reduction's events are new, so no source note reference applies.
    for (auto& annotation : result.harmonic_annotations)
        annotation.non_chord_tones.clear();
    result.version = 1;
    return result;
}

/// Drop each slur and glissando that loses either of its endpoints. This runs
/// before content is removed, while the pairs can still be told apart.
template <typename KeepsNote> void clear_cut_note_spans(Score& score, const KeepsNote& keeps_note) {
    struct NoteRef {
        Note* note;
        bool kept;
    };
    struct GroupRef {
        NoteGroup* group;
        bool kept;
    };
    for (auto& part : score.parts) {
        std::map<std::uint8_t, GroupRef> slurs;
        std::map<std::uint8_t, NoteRef> glissandi;
        for (auto& measure : part.measures)
            for (auto& voice : measure.voices)
                for (auto& event : voice.events) {
                    auto* group = std::get_if<NoteGroup>(&event.payload);
                    if (!group) continue;
                    bool group_kept = false;
                    for (std::size_t index = 0; index < group->notes.size(); ++index)
                        group_kept |= keeps_note(measure, event, index);
                    if (group->slur_end)
                        if (auto start = slurs.extract(voice.voice_index);
                            !start.empty() && !(start.mapped().kept && group_kept))
                            start.mapped().group->slur_start = group->slur_end = false;
                    if (group->slur_start)
                        slurs.insert_or_assign(voice.voice_index, GroupRef{group, group_kept});
                    for (std::size_t index = 0; index < group->notes.size(); ++index) {
                        auto& note = group->notes[index];
                        if (note.articulation != ArticulationType::GlissandoEnd) continue;
                        if (auto start = glissandi.extract(voice.voice_index);
                            !start.empty() &&
                            !(start.mapped().kept && keeps_note(measure, event, index))) {
                            start.mapped().note->articulation.reset();
                            note.articulation.reset();
                        }
                    }
                    for (std::size_t index = 0; index < group->notes.size(); ++index)
                        if (group->notes[index].articulation == ArticulationType::GlissandoStart)
                            glissandi.insert_or_assign(
                                voice.voice_index,
                                NoteRef{&group->notes[index], keeps_note(measure, event, index)});
                }
    }
}

/// Close lyric words and drop melismas that a view cuts, keeping every syllable
/// that is still present.
void close_lyric_lanes(Score& score) {
    struct Lane {
        LyricSyllable* open_word = nullptr;
        LyricSyllable* extended = nullptr;
        bool spans_note = false;
    };
    const auto end_word = [](Lane& lane) {
        if (auto* last = std::exchange(lane.open_word, nullptr))
            last->syllabic =
                last->syllabic == LyricSyllabic::Begin ? LyricSyllabic::Single : LyricSyllabic::End;
    };
    const auto end_melisma = [](Lane& lane) {
        auto* last = std::exchange(lane.extended, nullptr);
        if (last && !lane.spans_note) last->extend = false;
        lane.spans_note = false;
    };
    for (auto& part : score.parts) {
        std::map<std::tuple<std::uint8_t, std::uint8_t, std::uint16_t>, Lane> lanes;
        for (auto& measure : part.measures)
            for (auto& voice : measure.voices)
                for (auto& event : voice.events) {
                    auto* group = std::get_if<NoteGroup>(&event.payload);
                    if (!group || group->notes.empty() || group->notes.front().grace) continue;
                    auto& lyrics = group->notes.front().lyrics;
                    for (auto& [key, lane] : lanes)
                        if (std::get<0>(key) == voice.staff_index &&
                            std::get<1>(key) == voice.voice_index && lane.extended &&
                            std::ranges::find(lyrics, std::get<2>(key), &LyricSyllable::verse) ==
                                lyrics.end())
                            lane.spans_note = true;
                    for (auto& lyric : lyrics) {
                        auto& lane = lanes[{voice.staff_index, voice.voice_index, lyric.verse}];
                        end_melisma(lane);
                        const bool continues = lyric.syllabic == LyricSyllabic::Middle ||
                                               lyric.syllabic == LyricSyllabic::End;
                        if (!continues) end_word(lane);
                        if (continues && !lane.open_word)
                            lyric.syllabic = lyric.syllabic == LyricSyllabic::Middle
                                                 ? LyricSyllabic::Begin
                                                 : LyricSyllabic::Single;
                        const bool opens = lyric.syllabic == LyricSyllabic::Begin ||
                                           lyric.syllabic == LyricSyllabic::Middle;
                        lane.open_word = opens ? &lyric : nullptr;
                        if (lyric.extend) lane.extended = &lyric;
                    }
                }
        for (auto& [key, lane] : lanes) {
            end_word(lane);
            end_melisma(lane);
        }
    }
}

/// Drop references to notes and Parts that a view does not contain.
void drop_absent_references(Score& score) {
    std::set<PartId> parts;
    std::map<std::uint64_t, std::size_t> note_counts;
    for (const auto& part : score.parts) {
        parts.insert(part.id);
        for (const auto& measure : part.measures)
            for (const auto& voice : measure.voices)
                for (const auto& event : voice.events)
                    if (const auto* group = event.as_note_group())
                        note_counts[event.id.value] = group->notes.size();
    }
    for (auto& annotation : score.harmonic_annotations)
        std::erase_if(annotation.non_chord_tones, [&](const NonChordToneAnnotation& tone) {
            const auto found = note_counts.find(tone.event_id.value);
            return found == note_counts.end() || tone.note_index >= found->second;
        });
    const auto absent = [&](const std::optional<PartId>& part) {
        return part && !parts.contains(*part);
    };
    std::erase_if(score.orchestration_annotations, [&](const OrchestrationAnnotation& entry) {
        return !parts.contains(entry.part_id) || absent(entry.doubled_part) ||
               absent(entry.dialogue_partner);
    });
}

struct DirectionEndpoint {
    ScoreTime position;
    std::uint8_t staff;
    DirectionType type;
    EventId id;
};

/// The pedal and ottava endpoints of a Part in score order.
std::vector<DirectionEndpoint> direction_endpoints(const Part& part) {
    std::vector<DirectionEndpoint> result;
    for (const auto& measure : part.measures)
        for (const auto& voice : measure.voices)
            for (const auto& event : voice.events)
                if (const auto* direction = std::get_if<ScoreDirection>(&event.payload))
                    if (direction->type == DirectionType::PedalDown ||
                        direction->type == DirectionType::PedalUp ||
                        direction->type == DirectionType::OttavaStart ||
                        direction->type == DirectionType::OttavaEnd)
                        result.push_back({ScoreTime{measure.bar_number, event.offset},
                                          voice.staff_index,
                                          direction->type,
                                          event.id});
    std::ranges::stable_sort(result, {}, &DirectionEndpoint::position);
    return result;
}

/// The length that the measured events of a bar fill.
Beat filled_length(const Measure& measure) {
    Beat length = Beat::zero();
    for (const auto& voice : measure.voices)
        for (const auto& event : voice.events)
            length = std::max(length, event.offset + event.duration());
    return length;
}

/// Reduce the bars of a Part outside [first, last] to rests of the same length.
/// A pedal held into the first bar is taken again there; one held past the last
/// bar stays down to its end. An ottava that crosses either boundary is dropped.
/// A closing Direction at the start of a bar belongs to the bar before it, so
/// one after the last bar moves to its end and one at the first bar is dropped.
VoidResult blank_bars_outside(Part& part,
                              std::uint32_t first,
                              std::uint32_t last,
                              detail::FreshIdAllocator<EventId>& event_ids) {
    if (part.measures.size() < last) return std::unexpected(ErrorCode::InvariantViolation);
    const ScoreTime origin{first, Beat::zero()};
    const Measure* const next = last < part.measures.size() ? &part.measures[last] : nullptr;
    auto& final_bar = part.measures[last - 1];
    bool pedal_held = false;
    bool pedal_changes_at_origin = false;
    std::set<std::uint64_t> dropped;
    std::map<std::uint8_t, EventId> open_ottavas;
    for (const auto& endpoint : direction_endpoints(part)) {
        const bool inside = endpoint.position >= origin && endpoint.position.bar <= last;
        if (endpoint.type == DirectionType::PedalDown || endpoint.type == DirectionType::PedalUp) {
            if (endpoint.position < origin) pedal_held = endpoint.type == DirectionType::PedalDown;
            if (endpoint.position == origin) {
                pedal_changes_at_origin = true;
                if (endpoint.type == DirectionType::PedalUp) dropped.insert(endpoint.id.value);
            }
        } else if (inside && endpoint.type == DirectionType::OttavaStart) {
            open_ottavas.insert_or_assign(endpoint.staff, endpoint.id);
        } else if (inside && open_ottavas.erase(endpoint.staff) == 0) {
            dropped.insert(endpoint.id.value);
        }
    }

    std::vector<detail::EndMark> end_marks;
    if (next)
        for (const auto& voice : next->voices)
            for (const auto& event : voice.events) {
                const auto* direction = std::get_if<ScoreDirection>(&event.payload);
                if (!direction || event.offset != Beat::zero() ||
                    !is_closing_direction(direction->type))
                    continue;
                if (direction->type == DirectionType::OttavaEnd &&
                    (std::ranges::find(final_bar.voices, voice.staff_index, &Voice::staff_index) ==
                         final_bar.voices.end() ||
                     open_ottavas.erase(voice.staff_index) == 0))
                    continue;
                end_marks.push_back({voice.voice_index, voice.staff_index, event});
            }
    for (const auto& [staff, id] : open_ottavas)
        dropped.insert(id.value);
    if (first > 1)
        for (const auto& voice : part.measures[first - 1].voices)
            for (const auto& event : voice.events)
                if (const auto* direction = std::get_if<ScoreDirection>(&event.payload);
                    direction && event.offset == Beat::zero() &&
                    is_closing_direction(direction->type))
                    dropped.insert(event.id.value);

    for (auto& measure : part.measures) {
        const bool inside = measure.bar_number >= first && measure.bar_number <= last;
        for (auto& voice : measure.voices) {
            if (inside) {
                std::erase_if(voice.events,
                              [&](const Event& event) { return dropped.contains(event.id.value); });
                continue;
            }
            Beat length = Beat::zero();
            for (const auto& event : voice.events)
                length = std::max(length, event.offset + event.duration());
            voice.beam_groups.clear();
            // The rest takes over a measured event: a moved mark keeps its own identity.
            std::erase_if(voice.events,
                          [](const Event& event) { return event.duration() == Beat::zero(); });
            voice.events.resize(1);
            voice.events[0].offset = Beat::zero();
            voice.events[0].payload = RestEvent{length, true};
        }
        if (measure.bar_number == first && pedal_held && !pedal_changes_at_origin) {
            const auto id = event_ids.allocate();
            if (!id) return std::unexpected(id.error());
            ScoreDirection pedal{};
            pedal.type = DirectionType::PedalDown;
            auto& events = measure.voices.front().events;
            events.insert(events.begin(), Event{*id, Beat::zero(), pedal});
        }
    }
    // Pedal Directions and directives must agree before either cut is made.
    for (auto& directive : part.part_directives)
        directive.start = std::max(directive.start, origin);
    if (!end_marks.empty())
        detail::place_end_marks(final_bar, filled_length(final_bar), std::move(end_marks));
    return {};
}

/// Give the notes and hairpins of bars [first, last] the velocities they have in the
/// source, once the other bars and the dynamics they state are blank.
void keep_dynamics(const Part& source,
                   Part& part,
                   std::uint32_t first,
                   std::uint32_t last,
                   const TimeSignatureMap& time_map) {
    const auto marking = [](const Note& note) {
        return note.dynamic ? note.dynamic : note.velocity.written;
    };
    std::vector<std::pair<ScoreTime, NoteGroup*>> onsets;
    for (auto& measure : part.measures)
        for (auto& voice : measure.voices)
            for (auto& event : voice.events)
                if (auto* group = std::get_if<NoteGroup>(&event.payload))
                    onsets.emplace_back(ScoreTime{measure.bar_number, event.offset}, group);
    std::ranges::stable_sort(onsets, {}, &std::pair<ScoreTime, NoteGroup*>::first);

    // A level stated for one hairpin is in force at the next. A hairpin outside the bars
    // is left empty here and goes with the bars it was in.
    std::ranges::stable_sort(part.hairpins, {}, &Hairpin::start);
    const ScoreTime origin{first, Beat::zero()};
    const ScoreTime limit{last + 1, Beat::zero()};
    for (auto& hairpin : part.hairpins) {
        const Hairpin whole = hairpin;
        const auto velocity_at = [&](ScoreTime time) {
            return detail::hairpin_velocity(source, whole, time, time_map);
        };
        const auto error_of = [&](DynamicLevel level) {
            return std::abs(default_velocity(level) - velocity_at(hairpin.start));
        };
        hairpin.start = std::max(whole.start, origin);
        hairpin.end = std::min(whole.end, limit);
        const auto shown = query_dynamics_at(part, hairpin.start).value_or(DynamicLevel::mf);
        const auto opening = std::ranges::lower_bound(
            onsets, hairpin.start, {}, &std::pair<ScoreTime, NoteGroup*>::first);
        if (error_of(shown) > error_of(detail::nearest_level(velocity_at(hairpin.start))) &&
            opening != onsets.end() && opening->first < hairpin.end) {
            // Only a note can state the starting level, so the hairpin starts at one.
            hairpin.start = opening->first;
            const bool stated = std::any_of(opening, onsets.end(), [&](const auto& onset) {
                return onset.first == hairpin.start &&
                       std::ranges::any_of(onset.second->notes, [&](const Note& note) {
                           return marking(note).has_value();
                       });
            });
            if (!stated)
                opening->second->notes.front().dynamic =
                    detail::nearest_level(velocity_at(hairpin.start));
        }
        if (hairpin.end != whole.end)
            hairpin.target = detail::nearest_level(velocity_at(hairpin.end));
        else if (hairpin.start != whole.start)
            hairpin.target = detail::hairpin_target(source, whole);
    }

    // Visit each note that takes the current dynamic of its Voice.
    const auto each_unmarked = [&](auto& measures, const auto& visit) {
        std::map<std::uint8_t, DynamicLevel> levels;
        for (auto& measure : measures)
            for (auto& voice : measure.voices) {
                auto& level = levels.try_emplace(voice.voice_index, DynamicLevel::mf).first->second;
                for (auto& event : voice.events)
                    if (auto* group = std::get_if<NoteGroup>(&event.payload))
                        for (std::size_t index = 0; index < group->notes.size(); ++index) {
                            auto& note = group->notes[index];
                            if (const auto marked = marking(note))
                                level = *marked;
                            else if (!is_valid_velocity(note.velocity.value))
                                visit(std::pair{event.id.value, index}, note, level);
                        }
            }
    };
    std::map<std::pair<std::uint64_t, std::size_t>, std::uint8_t> heard;
    each_unmarked(source.measures, [&](const auto& key, const Note&, DynamicLevel level) {
        heard.emplace(key, default_velocity(level));
    });
    each_unmarked(part.measures, [&](const auto& key, Note& note, DynamicLevel level) {
        if (heard.at(key) != default_velocity(level)) note.velocity.value = heard.at(key);
    });
}

/// Get the active time signature at a given bar
const TimeSignatureEntry* find_time_sig(const TimeSignatureMap& time_map, std::uint32_t bar) {
    const TimeSignatureEntry* active = nullptr;
    for (const auto& e : time_map) {
        if (e.bar <= bar)
            active = &e;
        else
            break;
    }
    return active;
}

/// Collect all notes from a measure across all voices
struct CollectedNote {
    Note note;
    Beat offset;
    Beat duration;
    bool is_lead = false; ///< Its Part has the role that its staff prefers
    PartId source_part{};
    std::uint8_t source_voice = 0;
};

std::vector<CollectedNote> collect_notes_from_measure(const Measure& measure, PartId part_id) {
    std::vector<CollectedNote> notes;
    for (const auto& voice : measure.voices) {
        for (const auto& event : voice.events) {
            const auto* ng = event.as_note_group();
            if (!ng) continue;
            for (auto note : ng->notes) {
                // Merged voices have no lyric lane and no glissando partner.
                note.lyrics.clear();
                if (note.articulation == ArticulationType::GlissandoStart ||
                    note.articulation == ArticulationType::GlissandoEnd)
                    note.articulation.reset();
                notes.push_back({std::move(note),
                                 event.offset,
                                 ng->duration,
                                 false,
                                 part_id,
                                 voice.voice_index});
            }
        }
    }
    return notes;
}

class DerivedEventIdCursor {
  public:
    [[nodiscard]] EventId allocate() noexcept {
        // A materialised vector of Event objects exhausts addressable memory
        // before this positive uint64 domain on Sunny's supported targets.
        if (next_ == std::numeric_limits<std::uint64_t>::max()) std::terminate();
        return EventId{next_++};
    }

  private:
    std::uint64_t next_ = 1;
};

EventId allocate_view_event_id(DerivedEventIdCursor& event_ids) {
    return event_ids.allocate();
}

/// Build a Voice from collected notes, grouping simultaneous notes into chords
/// and filling gaps with rests. The notes vector is sorted by offset internally.
Result<Voice> build_voice_from_collected(std::vector<CollectedNote>& notes,
                                         Beat measure_dur,
                                         std::uint8_t voice_index,
                                         DerivedEventIdCursor& event_ids) {
    Voice voice{voice_index, {}, {}};

    if (notes.empty()) {
        voice.events.push_back(
            Event{allocate_view_event_id(event_ids), Beat::zero(), RestEvent{measure_dur, true}});
        return voice;
    }

    std::vector<SymbolicNoteSpan> spans;
    spans.reserve(notes.size());
    for (const auto& note : notes) {
        auto end = checked_add(note.offset, note.duration);
        if (!end) return std::unexpected(end.error());
        SymbolicNoteSpan span;
        span.pitch = note.note.pitch;
        span.start = note.offset;
        span.end = *end;
        spans.push_back(span);
    }
    const std::array<Beat, 2> bounds{Beat::zero(), measure_dur};
    auto slices = partition_symbolic_notes(spans, bounds);
    if (!slices) return std::unexpected(slices.error());
    for (const auto& slice : *slices) {
        auto duration = checked_sub(slice.end, slice.start);
        if (!duration) return std::unexpected(duration.error());
        if (slice.sounding_indices.empty()) {
            voice.events.push_back(
                Event{allocate_view_event_id(event_ids), slice.start, RestEvent{*duration, true}});
        } else {
            NoteGroup group;
            group.duration = *duration;
            for (auto index : slice.sounding_indices) {
                Note note = notes[index].note;
                // Splitting an ordinary allocation creates a continuation, not
                // a new attack. Tuplet scaling is already in the exact duration;
                // the derived notation respells segments without the old bracket.
                if (!note.grace && slice.end < spans[index].end) note.tie_forward = true;
                if (spans[index].start < slice.start) {
                    // Markings belong to the attack, not to a tied continuation.
                    note.articulation.reset();
                    note.dynamic.reset();
                    note.ornament.reset();
                    note.technical.clear();
                }
                group.notes.push_back(std::move(note));
            }
            voice.events.push_back(
                Event{allocate_view_event_id(event_ids), slice.start, std::move(group)});
        }
    }
    return voice;
}

using SourceVoice = std::tuple<PartId, std::uint8_t, std::uint8_t>;
using ReductionLanes = std::map<SourceVoice, std::uint8_t>;

/** Assign whole source voices so duration ties retain their lane across bars. */
Result<ReductionLanes> assign_reduction_lanes(std::span<const SymbolicNoteSpan> spans,
                                              const std::set<PartId>& parts) {
    std::map<SourceVoice, std::vector<SymbolicNoteSpan>> sources;
    for (const auto& span : spans) {
        if (!parts.empty() && !parts.contains(span.part_id)) continue;
        const std::uint8_t staff = midi_value(span.pitch) >= 60 ? 0 : 1;
        sources[{span.part_id, span.voice_index, staff}].push_back(span);
    }
    std::array<std::vector<std::vector<SymbolicNoteSpan>>, 2> lanes;
    lanes[0].resize(1);
    lanes[1].resize(1);
    std::array<std::vector<std::uint8_t>, 2> indices{{{0}, {1}}};
    std::uint16_t next = 2;
    ReductionLanes result;
    for (const auto& [source, notes] : sources) {
        const auto staff = std::get<2>(source);
        const auto compatible = [&](const std::vector<SymbolicNoteSpan>& lane) {
            for (const auto& note : notes) {
                for (const auto& existing : lane) {
                    if (note.start >= existing.end || existing.start >= note.end) continue;
                    if (note.pitch == existing.pitch || note.grace_type != existing.grace_type)
                        return false;
                    if (note.grace && (note.start != existing.start || note.end != existing.end))
                        return false;
                }
            }
            return true;
        };
        auto lane = std::find_if(lanes[staff].begin(), lanes[staff].end(), compatible);
        if (lane == lanes[staff].end()) {
            if (next > std::numeric_limits<std::uint8_t>::max())
                return std::unexpected(ErrorCode::ExcessiveVoices);
            lanes[staff].push_back(notes);
            indices[staff].push_back(static_cast<std::uint8_t>(next++));
            result[source] = indices[staff].back();
        } else {
            const auto index = static_cast<std::size_t>(lane - lanes[staff].begin());
            lane->insert(lane->end(), notes.begin(), notes.end());
            result[source] = indices[staff][index];
        }
    }
    return result;
}

/** Keep grace types and independent overlapping unisons in their assigned voices. */
Result<std::vector<Voice>> build_staff_voices(std::vector<CollectedNote>& notes,
                                              Beat measure_dur,
                                              std::uint8_t primary_index,
                                              std::uint8_t staff_index,
                                              const ReductionLanes& assignments,
                                              DerivedEventIdCursor& event_ids) {
    std::map<std::uint8_t, std::vector<CollectedNote>> lanes;
    lanes.try_emplace(primary_index);
    for (const auto& [source, index] : assignments) {
        if (std::get<2>(source) == staff_index) lanes.try_emplace(index);
    }
    for (const auto& note : notes) {
        const auto lane = assignments.find({note.source_part, note.source_voice, staff_index});
        if (lane == assignments.end()) return std::unexpected(ErrorCode::InvariantViolation);
        lanes[lane->second].push_back(note);
    }
    std::vector<Voice> result;
    for (auto& [index, lane] : lanes) {
        auto voice = build_voice_from_collected(lane, measure_dur, index, event_ids);
        if (!voice) return std::unexpected(voice.error());
        voice->staff_index = staff_index;
        result.push_back(std::move(*voice));
    }
    return result;
}

/// Display name for an InstrumentFamily.
std::string family_display_name(InstrumentFamily f) {
    switch (f) {
    case InstrumentFamily::Strings:
        return "Strings";
    case InstrumentFamily::Woodwinds:
        return "Woodwinds";
    case InstrumentFamily::Brass:
        return "Brass";
    case InstrumentFamily::Percussion:
        return "Percussion";
    case InstrumentFamily::Keyboard:
        return "Keyboard";
    case InstrumentFamily::Voice:
        return "Voices";
    case InstrumentFamily::Electronic:
        return "Electronic";
    }
    return "Other";
}

/// Check if any measure in a part contains note events.
bool part_has_notes(const Part& part) {
    for (const auto& m : part.measures) {
        for (const auto& v : m.voices) {
            for (const auto& e : v.events) {
                if (e.is_note_group()) return true;
            }
        }
    }
    return false;
}

/// Keep one note of each pitch class, and at most four notes, at each onset of a
/// staff. The leading Part's notes come first, then the outermost.
void thin_staff(std::vector<CollectedNote>& notes, bool is_treble) {
    constexpr std::size_t MAX_NOTES_PER_ONSET = 4;
    std::ranges::stable_sort(notes, [&](const CollectedNote& a, const CollectedNote& b) {
        if (a.offset != b.offset) return a.offset < b.offset;
        if (a.is_lead != b.is_lead) return a.is_lead;
        const int a_pitch = midi_value(a.note.pitch);
        const int b_pitch = midi_value(b.note.pitch);
        return is_treble ? a_pitch > b_pitch : a_pitch < b_pitch;
    });

    std::vector<CollectedNote> result;
    std::set<PitchClass> kept;
    for (auto& note : notes) {
        if (!result.empty() && result.back().offset != note.offset) kept.clear();
        if (kept.size() == MAX_NOTES_PER_ONSET || !kept.insert(pc(note.note.pitch)).second)
            continue;
        result.push_back(std::move(note));
    }
    notes = std::move(result);
}

/// Whether a Part carries a textural role at a score position.
bool has_role_at(const Score& score, PartId part_id, TexturalRole role, ScoreTime position) {
    return std::ranges::any_of(
        score.orchestration_annotations, [&](const OrchestrationAnnotation& annotation) {
            return annotation.part_id == part_id && annotation.role == role &&
                   annotation.start <= position && position < annotation.end;
        });
}

/// Mark inner voices with cue-sized noteheads in a collected note vector.
/// At each unique offset, the highest and lowest notes retain their notehead;
/// all intermediate notes receive NoteHeadType::Cue.
void mark_inner_cue(std::vector<CollectedNote>& notes) {
    if (notes.empty()) return;

    // Sort by offset then by MIDI value
    std::sort(notes.begin(), notes.end(), [](const CollectedNote& a, const CollectedNote& b) {
        if (a.offset != b.offset) return a.offset < b.offset;
        return midi_value(a.note.pitch) < midi_value(b.note.pitch);
    });

    std::size_t i = 0;
    while (i < notes.size()) {
        Beat current_offset = notes[i].offset;
        std::size_t j = i;
        while (j < notes.size() && notes[j].offset == current_offset)
            ++j;

        std::size_t count = j - i;
        if (count > 2) {
            // Mark all except first (lowest) and last (highest) as Cue
            for (std::size_t k = i + 1; k < j - 1; ++k) {
                notes[k].note.notation_head = NoteHeadType::Cue;
            }
        }
        i = j;
    }
}

} // anonymous namespace

// =============================================================================
// piano_reduction
// =============================================================================

Result<Score> piano_reduction(const Score& score, ScoreId result_id) {
    auto source_intervals = project_symbolic_notes(score);
    if (!source_intervals) return std::unexpected(source_intervals.error());
    Score result = copy_score_skeleton(score, result_id);
    DerivedEventIdCursor event_ids;

    if (score.metadata.total_bars == 0) return result;
    auto lane_plan = assign_reduction_lanes(*source_intervals, {});
    if (!lane_plan) return std::unexpected(lane_plan.error());

    Part piano;
    piano.id = PartId{900000};
    piano.definition.name = "Piano Reduction";
    piano.definition.abbreviation = "Pno.";
    piano.definition.instrument_type = InstrumentType::Piano;
    piano.definition.staff_count = 2;
    piano.definition.clef = Clef::Treble;
    piano.definition.staff_clefs = {Clef::Treble, Clef::Bass};
    piano.definition.range = PitchRange{
        SpelledPitch{5, 0, 0}, SpelledPitch{0, 0, 8}, SpelledPitch{0, 0, 2}, SpelledPitch{0, 0, 7}};
    // A reduction retains symbolic pitches even when a pianist cannot play
    // their register; the comfortable range still supplies that advisory.
    for (const auto& source : score.parts) {
        if (midi_value(source.definition.range.absolute_low) <
            midi_value(piano.definition.range.absolute_low))
            piano.definition.range.absolute_low = source.definition.range.absolute_low;
        if (midi_value(source.definition.range.absolute_high) >
            midi_value(piano.definition.range.absolute_high))
            piano.definition.range.absolute_high = source.definition.range.absolute_high;
    }

    const bool has_orchestration = !score.orchestration_annotations.empty();

    for (std::uint32_t bar = 1; bar <= score.metadata.total_bars; ++bar) {
        const auto* ts_entry = find_time_sig(score.time_map, bar);
        Beat measure_dur = ts_entry ? ts_entry->time_signature.measure_duration() : Beat{1, 1};

        // Collect notes from all parts at this bar
        std::vector<CollectedNote> treble_notes;
        std::vector<CollectedNote> bass_notes;

        for (const auto& part : score.parts) {
            if (bar - 1 >= part.measures.size()) continue;
            auto collected = collect_notes_from_measure(part.measures[bar - 1], part.id);
            for (auto& cn : collected) {
                const bool is_treble = midi_value(cn.note.pitch) >= 60;
                cn.is_lead = has_role_at(score,
                                         part.id,
                                         is_treble ? TexturalRole::Melody : TexturalRole::BassLine,
                                         ScoreTime{bar, cn.offset});
                (is_treble ? treble_notes : bass_notes).push_back(std::move(cn));
            }
        }

        if (has_orchestration) {
            thin_staff(treble_notes, true);
            thin_staff(bass_notes, false);
        }

        auto voices = build_staff_voices(treble_notes, measure_dur, 0, 0, *lane_plan, event_ids);
        auto bass_voices = build_staff_voices(bass_notes, measure_dur, 1, 1, *lane_plan, event_ids);
        if (!voices) return std::unexpected(voices.error());
        if (!bass_voices) return std::unexpected(bass_voices.error());
        voices->insert(voices->end(), bass_voices->begin(), bass_voices->end());
        std::sort(voices->begin(), voices->end(), [](const Voice& a, const Voice& b) {
            return a.voice_index < b.voice_index;
        });
        Measure measure{bar, std::move(*voices), std::nullopt, std::nullopt};
        piano.measures.push_back(std::move(measure));
    }

    result.parts.push_back(std::move(piano));
    // The voice limit may have dropped the continuation of a tied note.
    detail::clear_severed_ties(result);
    return result;
}

// =============================================================================
// short_score
// =============================================================================

Result<Score> short_score(const Score& score, ScoreId result_id) {
    auto source_intervals = project_symbolic_notes(score);
    if (!source_intervals) return std::unexpected(source_intervals.error());
    Score result = copy_score_skeleton(score, result_id);
    DerivedEventIdCursor event_ids;

    // Group parts by instrument family
    std::map<InstrumentFamily, std::vector<const Part*>> family_groups;
    for (const auto& part : score.parts) {
        auto family = instrument_family(part.definition.instrument_type);
        family_groups[family].push_back(&part);
    }

    std::uint64_t part_id_counter = 900001;

    for (auto& [family, parts] : family_groups) {
        // Skip families with no note content
        bool has_notes = false;
        for (const auto* part : parts) {
            if (part_has_notes(*part)) {
                has_notes = true;
                break;
            }
        }
        if (!has_notes) continue;
        std::set<PartId> family_ids;
        for (const auto* part : parts)
            family_ids.insert(part->id);
        auto lane_plan = assign_reduction_lanes(*source_intervals, family_ids);
        if (!lane_plan) return std::unexpected(lane_plan.error());

        Part family_part;
        family_part.id = PartId{part_id_counter++};
        family_part.definition.name = family_display_name(family);
        family_part.definition.abbreviation = family_display_name(family).substr(0, 4) + ".";
        family_part.definition.instrument_type = parts[0]->definition.instrument_type;
        family_part.definition.range = parts[0]->definition.range;
        for (const auto* source : parts) {
            const auto& range = source->definition.range;
            auto& target = family_part.definition.range;
            if (midi_value(range.absolute_low) < midi_value(target.absolute_low))
                target.absolute_low = range.absolute_low;
            if (midi_value(range.absolute_high) > midi_value(target.absolute_high))
                target.absolute_high = range.absolute_high;
            if (midi_value(range.comfortable_low) < midi_value(target.comfortable_low))
                target.comfortable_low = range.comfortable_low;
            if (midi_value(range.comfortable_high) > midi_value(target.comfortable_high))
                target.comfortable_high = range.comfortable_high;
        }
        family_part.definition.staff_count = 2;
        family_part.definition.staff_clefs = {Clef::Treble, Clef::Bass};

        for (std::uint32_t bar = 1; bar <= score.metadata.total_bars; ++bar) {
            const auto* ts_entry = find_time_sig(score.time_map, bar);
            Beat measure_dur = ts_entry ? ts_entry->time_signature.measure_duration() : Beat{1, 1};

            std::vector<CollectedNote> treble_notes;
            std::vector<CollectedNote> bass_notes;

            for (const auto* part : parts) {
                if (bar - 1 >= part->measures.size()) continue;
                auto collected = collect_notes_from_measure(part->measures[bar - 1], part->id);
                for (const auto& cn : collected) {
                    int mv = midi_value(cn.note.pitch);
                    if (mv >= 60) {
                        treble_notes.push_back(cn);
                    } else {
                        bass_notes.push_back(cn);
                    }
                }
            }

            // Mark inner voices with cue noteheads
            mark_inner_cue(treble_notes);
            mark_inner_cue(bass_notes);

            auto voices =
                build_staff_voices(treble_notes, measure_dur, 0, 0, *lane_plan, event_ids);
            auto bass_voices =
                build_staff_voices(bass_notes, measure_dur, 1, 1, *lane_plan, event_ids);
            if (!voices) return std::unexpected(voices.error());
            if (!bass_voices) return std::unexpected(bass_voices.error());
            voices->insert(voices->end(), bass_voices->begin(), bass_voices->end());
            std::sort(voices->begin(), voices->end(), [](const Voice& a, const Voice& b) {
                return a.voice_index < b.voice_index;
            });
            Measure measure{bar, std::move(*voices), std::nullopt, std::nullopt};
            family_part.measures.push_back(std::move(measure));
        }

        result.parts.push_back(std::move(family_part));
    }

    // Score invariant: at least one Part
    if (result.parts.empty()) {
        Part empty;
        empty.id = PartId{part_id_counter};
        empty.definition.name = "Empty";
        empty.definition.abbreviation = "Emp.";
        empty.definition.instrument_type = InstrumentType::Custom;

        for (std::uint32_t bar = 1; bar <= score.metadata.total_bars; ++bar) {
            const auto* ts_entry = find_time_sig(score.time_map, bar);
            Beat measure_dur = ts_entry ? ts_entry->time_signature.measure_duration() : Beat{1, 1};

            RestEvent rest{measure_dur, true};
            Event event{allocate_view_event_id(event_ids), Beat::zero(), rest};
            Voice voice{0, {event}, {}};
            Measure measure{bar, {voice}, std::nullopt, std::nullopt};
            empty.measures.push_back(measure);
        }
        result.parts.push_back(std::move(empty));
    }

    return result;
}

// =============================================================================
// part_extract
// =============================================================================

namespace {

/// Check whether every event in a voice is a rest
bool voice_is_all_rests(const Voice& voice) {
    for (const auto& event : voice.events) {
        if (event.is_note_group()) return false;
    }
    return true;
}

/// Find the highest sounding MIDI note across all parts except excluded_id
/// at the downbeat of the given bar. Returns nullopt if no note found.
std::optional<SpelledPitch>
find_cue_pitch(const Score& score, PartId excluded_id, std::uint32_t bar) {
    // First try: look for a Melody-role part via orchestration annotations
    ScoreRegion bar_region;
    bar_region.start = ScoreTime{bar, Beat::zero()};
    bar_region.end = ScoreTime{bar + 1, Beat::zero()};

    auto melody_parts = query_parts_with_role(score, TexturalRole::Melody, bar_region);
    for (const auto& melody_pid : melody_parts) {
        if (melody_pid == excluded_id) continue;
        auto melody = query_melody_for(score, melody_pid, bar_region);
        if (!melody.empty()) return melody[0].pitch;
    }

    // Fallback: scan all other parts for the highest sounding note at the downbeat
    int best_midi = -1;
    SpelledPitch best_pitch{};
    for (const auto& part : score.parts) {
        if (part.id == excluded_id) continue;
        if (bar - 1 >= part.measures.size()) continue;
        const auto& measure = part.measures[bar - 1];
        for (const auto& voice : measure.voices) {
            for (const auto& event : voice.events) {
                const auto* ng = event.as_note_group();
                if (!ng) continue;
                // Consider notes at the downbeat (offset == 0)
                if (event.offset > Beat::zero()) continue;
                for (const auto& note : ng->notes) {
                    int mv = midi_value(note.pitch);
                    if (mv > best_midi) {
                        best_midi = mv;
                        best_pitch = note.pitch;
                    }
                }
            }
        }
    }
    if (best_midi >= 0) return best_pitch;
    return std::nullopt;
}

} // anonymous namespace

Result<Score>
part_extract(const Score& score, ScoreId result_id, PartId part_id, std::uint32_t rest_threshold) {
    Score result = copy_score_skeleton(score, result_id);

    for (const auto& part : score.parts) {
        if (part.id == part_id) {
            result.parts.push_back(part);
            auto event_ids = detail::event_id_allocator(result);

            // Filter orchestration annotations to this part
            result.orchestration_annotations.clear();
            for (const auto& ann : score.orchestration_annotations) {
                if (ann.part_id == part_id) {
                    result.orchestration_annotations.push_back(ann);
                }
            }

            result.harmonic_annotations = score.harmonic_annotations;
            drop_absent_references(result);

            // Insert cue notes after long rest runs
            auto& measures = result.parts[0].measures;
            const auto voice_in = [&](std::uint32_t bar, std::uint8_t index) -> Voice* {
                auto& voices = measures[bar - 1].voices;
                const auto found = std::ranges::find(voices, index, &Voice::voice_index);
                return found == voices.end() ? nullptr : &*found;
            };
            const auto insert_cue = [&](std::uint32_t bar, std::uint8_t index) -> VoidResult {
                const auto pitch = find_cue_pitch(score, part_id, bar);
                Voice* voice = voice_in(bar, index);
                if (!pitch || !voice || voice->events.empty()) return {};
                const auto* rest = voice->events[0].as_rest();
                if (!rest || rest->tuplet_context) return {};

                const auto* ts = find_time_sig(score.time_map, bar);
                const Beat beat =
                    ts ? Beat::normalise(1, ts->time_signature.denominator()) : Beat{1, 4};
                const Beat silence = rest->duration;
                const Beat length = std::min(beat, silence);
                const auto cue_id = event_ids.allocate();
                if (!cue_id) return std::unexpected(cue_id.error());

                Note cue;
                cue.pitch = *pitch;
                cue.notation_head = NoteHeadType::Cue;
                NoteGroup group;
                group.notes.push_back(std::move(cue));
                group.duration = length;
                voice->beam_groups.clear();
                voice->events[0] = Event{*cue_id, Beat::zero(), std::move(group)};
                if (silence > length) {
                    const auto rest_id = event_ids.allocate();
                    if (!rest_id) return std::unexpected(rest_id.error());
                    voice->events.insert(
                        voice->events.begin() + 1,
                        Event{*rest_id, length, RestEvent{silence - length, true}});
                }
                return {};
            };

            std::set<std::uint8_t> voice_indices;
            for (const auto& measure : measures)
                for (const auto& voice : measure.voices)
                    voice_indices.insert(voice.voice_index);
            const auto bars = static_cast<std::uint32_t>(measures.size());
            for (const auto index : voice_indices) {
                std::uint32_t run_length = 0;
                for (std::uint32_t bar = 1; bar <= bars + 1 && rest_threshold > 0; ++bar) {
                    const Voice* voice = bar <= bars ? voice_in(bar, index) : nullptr;
                    if (bar <= bars && (!voice || voice_is_all_rests(*voice))) {
                        ++run_length;
                        continue;
                    }
                    if (run_length >= rest_threshold)
                        if (auto inserted = insert_cue(bar - 1, index); !inserted)
                            return std::unexpected(inserted.error());
                    run_length = 0;
                }
            }

            return result;
        }
    }

    return std::unexpected(ErrorCode::PartNotFound);
}

// =============================================================================
// harmonic_skeleton
// =============================================================================

Score harmonic_skeleton(const Score& score, ScoreId result_id) {
    Score result = copy_score_skeleton(score, result_id);
    result.parts = score.parts;

    std::set<std::pair<std::uint64_t, std::size_t>> non_chord_tones;
    for (const auto& annotation : score.harmonic_annotations)
        for (const auto& tone : annotation.non_chord_tones)
            non_chord_tones.insert({tone.event_id.value, tone.note_index});
    const auto keeps_note = [&](const Measure&, const Event& event, std::size_t index) {
        return !event.as_note_group()->notes[index].grace &&
               !non_chord_tones.contains({event.id.value, index});
    };
    clear_cut_note_spans(result, keeps_note);

    for (auto& part : result.parts)
        for (auto& measure : part.measures)
            for (auto& voice : measure.voices)
                for (auto& event : voice.events) {
                    auto* group = std::get_if<NoteGroup>(&event.payload);
                    if (!group || group->notes.empty()) continue;
                    // Lyrics belong to the first note that remains.
                    auto lyrics = std::exchange(group->notes.front().lyrics, {});
                    std::vector<Note> kept;
                    for (std::size_t index = 0; index < group->notes.size(); ++index)
                        if (keeps_note(measure, event, index)) {
                            kept.push_back(group->notes[index]);
                            kept.back().ornament.reset();
                        }
                    if (kept.empty()) {
                        event.payload = RestEvent{group->duration, true, group->tuplet_context};
                        continue;
                    }
                    kept.front().lyrics = std::move(lyrics);
                    group->notes = std::move(kept);
                }

    detail::clear_severed_ties(result);
    close_lyric_lanes(result);
    return result;
}

// =============================================================================
// region_view
// =============================================================================

Result<Score> region_view(const Score& score, ScoreId result_id, const ScoreRegion& region) {
    if (region.start.bar == 0 || region.end.bar == 0 || region.end <= region.start ||
        region.start.bar > score.metadata.total_bars ||
        (region.end.beat == Beat::zero()
             ? region.end.bar > static_cast<std::uint64_t>(score.metadata.total_bars) + 1
             : region.end.bar > score.metadata.total_bars))
        return std::unexpected(ErrorCode::InvalidRegion);

    for (const auto& requested_part : region.parts) {
        const auto found = std::ranges::any_of(
            score.parts, [&](const Part& part) { return part.id == requested_part; });
        if (!found) return std::unexpected(ErrorCode::PartNotFound);
    }

    std::uint32_t start_bar = region.start.bar;
    std::uint32_t end_bar = region.end.bar;
    // Include the end bar if the beat offset is non-zero
    if (region.end.beat > Beat::zero()) {
        end_bar = region.end.bar;
    } else if (end_bar > start_bar) {
        end_bar = end_bar - 1;
    }

    Score result = score;
    result.id = result_id;
    result.version = 1;
    result.identity_reservations = {};
    if (!region.parts.empty())
        std::erase_if(result.parts, [&](const Part& part) {
            return std::ranges::find(region.parts, part.id) == region.parts.end();
        });

    // An analysis already in force at the first bar holds from there.
    const ScoreTime origin{start_bar, Beat::zero()};
    const auto origin_beat = score_time_to_absolute_beat(origin, score.time_map);
    if (!origin_beat) return std::unexpected(origin_beat.error());
    for (auto& annotation : result.harmonic_annotations) {
        if (annotation.position >= origin) continue;
        const auto at = score_time_to_absolute_beat(annotation.position, score.time_map);
        const auto end = at ? checked_add(*at, annotation.duration) : at;
        if (!end) return std::unexpected(end.error());
        if (*end <= *origin_beat) continue;
        annotation.position = origin;
        annotation.duration = *end - *origin_beat;
    }

    // Empty the bars outside the region first, so that a large score costs one
    // rest per Voice and bar to splice and only spans inside it stay paired.
    clear_cut_note_spans(result, [&](const Measure& measure, const Event&, std::size_t) {
        return measure.bar_number >= start_bar && measure.bar_number <= end_bar;
    });
    auto event_ids = detail::event_id_allocator(result);
    for (auto& part : result.parts) {
        if (auto blanked = blank_bars_outside(part, start_bar, end_bar, event_ids); !blanked)
            return std::unexpected(blanked.error());
        const auto source = std::ranges::find(score.parts, part.id, &Part::id);
        keep_dynamics(*source, part, start_bar, end_bar, score.time_map);
    }
    drop_absent_references(result);
    close_lyric_lanes(result);

    if (end_bar < result.metadata.total_bars)
        if (auto tail = delete_measures(result, end_bar + 1, result.metadata.total_bars - end_bar);
            !tail)
            return std::unexpected(tail.error());
    if (start_bar > 1)
        if (auto head = delete_measures(result, 1, start_bar - 1); !head)
            return std::unexpected(head.error());
    result.version = 1;
    result.identity_reservations = {};
    return result;
}

} // namespace sunny::core
