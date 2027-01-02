#include <algorithm>
#include <map>
#include <set>
#include <sunny/core/score/projection.hpp>
#include <sunny/core/score/time.hpp>
#include <tuple>

namespace sunny::core {

namespace {

bool has_tie(const Measure& measure) {
    for (const auto& voice : measure.voices)
        for (const auto& event : voice.events)
            if (const auto* group = event.as_note_group();
                group && std::ranges::any_of(group->notes, &Note::tie_forward))
                return true;
    return false;
}

} // namespace

std::map<NoteRef, NoteRef> resolve_ties(const Score& score,
                                        const Part& part,
                                        const std::function<bool(const NoteRef&)>& accepts) {
    struct Source {
        SpelledPitch pitch;
        std::uint8_t voice; ///< Voice the tie continues in
        NoteRef note;
    };
    struct Target {
        std::uint8_t voice;
        const Event* event;
    };
    std::map<NoteRef, NoteRef> result;
    std::vector<Source> carried; // Ties reaching the barline
    for (const auto& measure : part.measures) {
        // Without a tie there is nothing to join in this bar.
        if (carried.empty() && !has_tie(measure)) continue;
        const auto length = measure_duration(score.time_map, measure);
        std::map<Beat, std::vector<Target>> onsets;
        for (const auto& voice : measure.voices)
            for (const auto& event : voice.events)
                if (event.is_note_group())
                    onsets[event.offset].push_back({voice.voice_index, &event});

        std::map<Beat, std::vector<Source>> open; // By the position where each ends
        if (!carried.empty()) open[Beat::zero()] = std::exchange(carried, {});
        for (const auto& [offset, targets] : onsets) {
            const auto arriving = open.find(offset);
            for (const auto& target : targets) {
                const auto& group = *target.event->as_note_group();
                for (std::size_t index = 0; index < group.notes.size(); ++index) {
                    const Note& note = group.notes[index];
                    const NoteRef ref{target.event->id.value, index};
                    if (arriving == open.end() || note.grace || (accepts && !accepts(ref)))
                        continue;
                    const auto source =
                        std::ranges::find_if(arriving->second, [&](const Source& candidate) {
                            return candidate.voice == target.voice && candidate.pitch == note.pitch;
                        });
                    if (source == arriving->second.end()) continue;
                    result.emplace(source->note, ref);
                    arriving->second.erase(source);
                }
            }
            for (const auto& target : targets) {
                const auto& group = *target.event->as_note_group();
                const auto end = checked_add(offset, group.duration);
                if (!end || group.duration <= Beat::zero()) continue;
                for (std::size_t index = 0; index < group.notes.size(); ++index) {
                    const Note& note = group.notes[index];
                    if (!note.tie_forward || note.grace) continue;
                    Source source{note.pitch,
                                  note.tie_voice.value_or(target.voice),
                                  {target.event->id.value, index}};
                    if (length && *end == *length)
                        carried.push_back(std::move(source));
                    else
                        open[*end].push_back(std::move(source));
                }
            }
        }
    }
    return result;
}

Result<std::vector<SymbolicNoteSpan>> project_symbolic_notes(const Score& score) {
    std::vector<SymbolicNoteSpan> result;
    for (const auto& part : score.parts) {
        const auto ties = resolve_ties(score, part);
        std::map<NoteRef, NoteRef> arriving; // Continuation to the note tied into it
        for (const auto& [source, target] : ties)
            arriving.emplace(target, source);
        std::map<std::uint8_t, Beat> previous_ends;
        for (const auto& measure : part.measures) {
            for (const auto& voice : measure.voices) {
                for (const auto& event : voice.events) {
                    if (!event.is_note_group() && !event.is_rest()) continue;
                    const ScoreTime position{measure.bar_number, event.offset};
                    auto start = score_time_to_absolute_beat(position, score.time_map);
                    if (!start) return std::unexpected(start.error());
                    if (*start < Beat::zero() || event.offset < Beat::zero() ||
                        event.duration() <= Beat::zero())
                        return std::unexpected(ErrorCode::InvariantViolation);
                    auto end = checked_add(*start, event.duration());
                    if (!end) return std::unexpected(end.error());
                    auto previous = previous_ends.find(voice.voice_index);
                    if (previous != previous_ends.end() && *start < previous->second)
                        return std::unexpected(ErrorCode::InvariantViolation);
                    previous_ends[voice.voice_index] = *end;

                    const auto* group = event.as_note_group();
                    if (!group) continue;
                    for (std::size_t index = 0; index < group->notes.size(); ++index) {
                        const auto& note = group->notes[index];
                        const NoteRef self{event.id.value, index};
                        if (note.tie_forward && (note.grace || !ties.contains(self)))
                            return std::unexpected(ErrorCode::InvariantViolation);
                        NoteRef head = self;
                        for (auto found = arriving.find(head); found != arriving.end();
                             found = arriving.find(head))
                            head = found->second;
                        result.push_back({part.id,
                                          voice.voice_index,
                                          event.id,
                                          index,
                                          position,
                                          note.pitch,
                                          *start,
                                          *end,
                                          head == self,
                                          note.grace.has_value(),
                                          note.grace,
                                          EventId{head.first},
                                          head.second});
                    }
                }
            }
        }
    }
    return result;
}

Result<std::vector<SymbolicNoteSpan>> fold_symbolic_ties(std::span<const SymbolicNoteSpan> notes) {
    // A tie may continue in another voice, so an attack is named by its Note
    // alone. Every head is placed before any continuation extends it.
    using Key = std::tuple<PartId, EventId, std::size_t>;
    std::vector<SymbolicNoteSpan> ordered(notes.begin(), notes.end());
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        return std::tie(a.part_id, a.voice_index, a.start) <
               std::tie(b.part_id, b.voice_index, b.start);
    });
    std::map<Key, std::size_t> heads;
    std::vector<SymbolicNoteSpan> result;
    std::vector<const SymbolicNoteSpan*> continuations;
    for (const auto& note : ordered) {
        if (note.start < Beat::zero() || note.end <= note.start)
            return std::unexpected(ErrorCode::InvariantViolation);
        if (!note.attack) {
            continuations.push_back(&note);
            continue;
        }
        if (!heads.emplace(Key{note.part_id, note.event_id, note.note_index}, result.size()).second)
            return std::unexpected(ErrorCode::InvariantViolation);
        result.push_back(note);
    }
    std::ranges::stable_sort(continuations, {}, [](const auto* note) { return note->start; });
    for (const auto* note : continuations) {
        const auto head =
            heads.find(Key{note->part_id, note->attack_event_id, note->attack_note_index});
        if (head == heads.end() || result[head->second].end != note->start ||
            result[head->second].pitch != note->pitch || note->grace)
            return std::unexpected(ErrorCode::InvariantViolation);
        result[head->second].end = note->end;
    }
    return result;
}

Result<std::vector<SymbolicSlice>>
partition_symbolic_notes(std::span<const SymbolicNoteSpan> notes,
                         std::span<const Beat> extra_boundaries) {
    struct Boundary {
        std::vector<std::size_t> starts;
        std::vector<std::size_t> ends;
    };
    std::map<Beat, Boundary> boundaries;
    for (std::size_t index = 0; index < notes.size(); ++index) {
        const auto& note = notes[index];
        if (note.start < Beat::zero() || note.end <= note.start)
            return std::unexpected(ErrorCode::InvariantViolation);
        boundaries[note.start].starts.push_back(index);
        boundaries[note.end].ends.push_back(index);
    }
    for (Beat boundary : extra_boundaries) {
        if (boundary < Beat::zero()) return std::unexpected(ErrorCode::InvariantViolation);
        boundaries.try_emplace(boundary);
    }

    std::set<std::size_t> active;
    std::vector<SymbolicSlice> result;
    for (auto it = boundaries.begin(); it != boundaries.end(); ++it) {
        for (auto index : it->second.ends)
            active.erase(index);
        for (auto index : it->second.starts)
            active.insert(index);
        const auto next = std::next(it);
        if (next == boundaries.end()) break;
        SymbolicSlice slice;
        slice.start = it->first;
        slice.end = next->first;
        slice.sounding_indices.assign(active.begin(), active.end());
        for (auto index : it->second.starts) {
            if (notes[index].attack) slice.attack_indices.push_back(index);
        }
        result.push_back(std::move(slice));
    }
    return result;
}

} // namespace sunny::core
